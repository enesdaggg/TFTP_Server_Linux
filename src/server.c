#include "server.h"

#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "log.h"
#include "packet.h"
#include "signals.h"
#include "transfer.h"

/*
 * UDP source addresses can be faked, so limit the number of child processes.
 * After an upload, a child stays for a few seconds to repeat the final ACK.
 * Such children count only towards MAX_CHILDREN.
 */
#define MAX_TRANSFERS 64
#define MAX_CHILDREN  256

struct server {
    int fd;
    const struct transfer_config *config;
    pid_t children[MAX_CHILDREN]; /* 0 marks a free slot */
    atomic_bool *finished;        /* Shared memory: set by each child when its file is complete */
};

int server_open(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(port),
    };
    int enable = 1; /* Tells us which local address each request was sent to */
    if (setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &enable, sizeof(enable)) < 0 ||
        bind(fd, (const struct sockaddr *)&address, sizeof(address)) < 0) {
        int saved_errno = errno;
        close(fd);
        errno = saved_errno;
        return -1;
    }
    return fd;
}

static void reject(const struct sockaddr_in *client, struct in_addr local, const char *reason)
{
    uint8_t packet[TFTP_PACKET_MAX];
    size_t length = tftp_build_error(packet, TFTP_ERR_ILLEGAL_OPERATION, reason);

    log_client(client, "rejected: %s", reason);
    int fd = transfer_open_socket(client, local);
    if (fd >= 0) {
        (void)send(fd, packet, length, 0);
        close(fd);
    }
}

/* Returns the packet length, or -1 if there is no packet to handle. */
static ssize_t receive_packet(int fd, uint8_t packet[TFTP_PACKET_MAX], struct sockaddr_in *client,
                              struct in_addr *local)
{
    union {
        char buffer[CMSG_SPACE(sizeof(struct in_pktinfo))];
        struct cmsghdr align;
    } control;
    struct iovec data = {.iov_base = packet, .iov_len = TFTP_PACKET_MAX};
    struct msghdr message = {
        .msg_name = client,
        .msg_namelen = sizeof(*client),
        .msg_iov = &data,
        .msg_iovlen = 1,
        .msg_control = control.buffer,
        .msg_controllen = sizeof(control.buffer),
    };

    ssize_t length = recvmsg(fd, &message, MSG_DONTWAIT);
    if (length < 0) {
        if (errno != EAGAIN && errno != EINTR)
            perror("recvmsg");
        return -1;
    }

    const struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (header == NULL || header->cmsg_level != IPPROTO_IP || header->cmsg_type != IP_PKTINFO)
        return -1;

    struct in_pktinfo info;
    memcpy(&info, CMSG_DATA(header), sizeof(info));
    *local = info.ipi_spec_dst;
    /* These differ for broadcasts, which must be ignored (RFC 1123, section 4.2.3.5). */
    return info.ipi_addr.s_addr == info.ipi_spec_dst.s_addr ? length : -1;
}

/* Returns a free child slot, or -1 if a limit is reached. */
static int find_slot(const struct server *server)
{
    int slot = -1;
    int active = 0;

    for (int i = 0; i < MAX_CHILDREN; i++) {
        if (server->children[i] == 0)
            slot = i;
        else if (!atomic_load(&server->finished[i]))
            active++;
    }
    return active < MAX_TRANSFERS ? slot : -1;
}

static void handle_packet(struct server *server)
{
    uint8_t packet[TFTP_PACKET_MAX];
    struct sockaddr_in client;
    struct in_addr local;

    ssize_t length = receive_packet(server->fd, packet, &client, &local);
    if (length < 0)
        return;

    /* Never answer an ERROR with an ERROR: two servers could loop forever. */
    if (tftp_packet_opcode(packet, (size_t)length) == TFTP_ERROR)
        return;

    struct tftp_request request;
    const char *problem = tftp_parse_request(packet, (size_t)length, &request);
    if (problem != NULL) {
        reject(&client, local, problem);
        return;
    }

    /* No answer: the client will repeat its request. */
    int slot = find_slot(server);
    if (slot < 0) {
        log_client(&client, "dropped: too many active transfers");
        return;
    }

    atomic_store(&server->finished[slot], false);
    pid_t pid = fork();
    if (pid < 0) {
        log_client(&client, "dropped: fork: %s", strerror(errno));
        return;
    }
    if (pid == 0) {
        close(server->fd);
        bool ok = transfer_run(server->config, &request, &client, local, &server->finished[slot]);
        exit(ok ? EXIT_SUCCESS : EXIT_FAILURE);
    }
    server->children[slot] = pid;
}

static void reap_children(struct server *server)
{
    pid_t pid;
    while ((pid = waitpid(-1, NULL, WNOHANG)) > 0) {
        for (int i = 0; i < MAX_CHILDREN; i++) {
            if (server->children[i] == pid)
                server->children[i] = 0;
        }
    }
}

int server_run(int fd, const struct transfer_config *config)
{
    struct server server = {.fd = fd, .config = config};
    size_t shared_size = MAX_CHILDREN * sizeof(*server.finished);
    int result = 0;

    server.finished =
        mmap(NULL, shared_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (server.finished == MAP_FAILED) {
        perror("mmap");
        return -1;
    }

    while (!signals_stop_requested()) {
        reap_children(&server);

        if (signals_wait_readable(fd, -1) > 0) {
            handle_packet(&server);
        } else if (errno != EINTR) {
            perror("ppoll");
            result = -1;
            break;
        }
    }

    puts("Shutting down");
    for (int i = 0; i < MAX_CHILDREN; i++) {
        if (server.children[i] != 0)
            kill(server.children[i], SIGTERM);
    }
    while (wait(NULL) > 0)
        ;
    munmap(server.finished, shared_size);
    return result;
}
