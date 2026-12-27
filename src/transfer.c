#include "transfer.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "log.h"
#include "netascii.h"
#include "signals.h"
#include "storage.h"

#define FIRST_TIMEOUT_MS 1000  /* Doubles after each attempt (RFC 1123, section 4.2.3.2) */
#define MAX_ATTEMPTS     5     /* Times a packet is sent before giving up */
#define LINGER_MS        15000 /* Wait after the final ACK; curl repeats after 5 seconds */

/* One extra byte shows that a packet was too long; the kernel cuts it silently. */
#define RECEIVE_SIZE (TFTP_PACKET_MAX + 1)

struct transfer {
    int fd;
    const struct transfer_config *config;
    const struct sockaddr_in *client;
    atomic_bool *finished;
    enum tftp_mode mode;
    struct netascii netascii;
};

static int64_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void send_error(const struct transfer *t, enum tftp_error_code code, const char *message)
{
    uint8_t packet[TFTP_PACKET_MAX];
    size_t length = tftp_build_error(packet, code, message);

    log_client(t->client, "error: %s", message);
    /* ERROR packets are never acknowledged or sent again. */
    (void)send(t->fd, packet, length, 0);
}

static void send_errno(const struct transfer *t, int error)
{
    enum tftp_error_code code = TFTP_ERR_UNDEFINED;

    switch (error) {
    case ENOENT:
        code = TFTP_ERR_NOT_FOUND;
        break;
    case EACCES:
    case EPERM:
    case EROFS:
    case ENOTDIR:
        code = TFTP_ERR_ACCESS;
        break;
    case ENOSPC:
    case EDQUOT:
    case EFBIG:
        code = TFTP_ERR_DISK_FULL;
        break;
    case EEXIST:
        code = TFTP_ERR_FILE_EXISTS;
        break;
    default:
        break;
    }
    send_error(t, code, strerror(error));
}

/* Returns the packet length, or -1 on error (ETIMEDOUT after the deadline). */
static ssize_t receive_until(const struct transfer *t, uint8_t *packet, int64_t deadline)
{
    for (;;) {
        /* Checked first, so a flood of packets cannot extend the deadline. */
        int64_t remaining = deadline - now_ms();
        if (remaining <= 0) {
            errno = ETIMEDOUT;
            return -1;
        }

        int ready = signals_wait_readable(t->fd, (int)remaining);
        if (ready > 0)
            return recv(t->fd, packet, RECEIVE_SIZE, 0);
        if (ready < 0 && (errno != EINTR || signals_stop_requested()))
            return -1;
    }
}

static bool is_valid_answer(const uint8_t *packet, size_t length, enum tftp_opcode expected)
{
    size_t max_length = expected == TFTP_ACK ? TFTP_HEADER_SIZE : TFTP_PACKET_MAX;
    return tftp_packet_opcode(packet, length) == expected && length <= max_length;
}

/*
 * Sends a packet and waits for its answer: ACK(n) for DATA(n), DATA(n+1) for ACK(n).
 * Sends it again on timeout. Returns the answer's length, or -1 if the transfer
 * failed. Failures are already logged and reported to the client.
 */
static ssize_t exchange(const struct transfer *t, const uint8_t *packet, size_t length,
                        enum tftp_opcode expected, uint16_t expected_block, uint8_t *reply)
{
    int timeout_ms = FIRST_TIMEOUT_MS;

    for (int attempt = 0; attempt < MAX_ATTEMPTS; attempt++, timeout_ms *= 2) {
        if (send(t->fd, packet, length, 0) < 0)
            goto socket_error;

        int64_t deadline = now_ms() + timeout_ms;
        ssize_t received;
        while ((received = receive_until(t, reply, deadline)) >= 0) {
            if (tftp_packet_opcode(reply, (size_t)received) == TFTP_ERROR) {
                log_client(t->client, "client aborted with error %u: %.*s",
                           tftp_packet_number(reply), (int)received - TFTP_HEADER_SIZE,
                           (const char *)reply + TFTP_HEADER_SIZE);
                return -1;
            }
            if (!is_valid_answer(reply, (size_t)received, expected)) {
                send_error(t, TFTP_ERR_ILLEGAL_OPERATION, "Invalid packet during transfer");
                return -1;
            }
            if (tftp_packet_number(reply) == expected_block)
                return received;

            /*
             * An old packet arrived. Repeated DATA means our ACK was lost, so send it
             * again. Never answer a repeated ACK: every later block would be sent
             * twice (RFC 1123, section 4.2.3.1).
             */
            if (expected == TFTP_DATA &&
                tftp_packet_number(reply) == (uint16_t)(expected_block - 1) &&
                send(t->fd, packet, length, 0) < 0)
                goto socket_error;
        }
        if (errno != ETIMEDOUT)
            goto socket_error;
    }
    log_client(t->client, "error: transfer timed out");
    return -1;

socket_error:
    if (signals_stop_requested())
        send_error(t, TFTP_ERR_UNDEFINED, "Server is shutting down");
    else
        log_client(t->client, "error: %s", strerror(errno));
    return -1;
}

static bool send_file(struct transfer *t, FILE *file)
{
    uint8_t packet[TFTP_PACKET_MAX];
    uint8_t reply[RECEIVE_SIZE];
    uint8_t *data = packet + TFTP_HEADER_SIZE;
    unsigned long long total = 0;
    uint16_t block = 0; /* Wraps to 0 after 65535, for files over 32 MB */
    size_t length;

    do {
        length = t->mode == TFTP_MODE_NETASCII
                     ? netascii_read(&t->netascii, file, data, TFTP_BLOCK_SIZE)
                     : fread(data, 1, TFTP_BLOCK_SIZE, file);
        if (ferror(file)) {
            send_errno(t, errno);
            return false;
        }

        block++;
        tftp_write_header(packet, TFTP_DATA, block);
        if (exchange(t, packet, TFTP_HEADER_SIZE + length, TFTP_ACK, block, reply) < 0)
            return false;
        total += length;
    } while (length == TFTP_BLOCK_SIZE);

    log_client(t->client, "done: sent %llu bytes", total);
    return true;
}

/* If the final ACK is lost, the client repeats the last block. Stay a while to answer it. */
static void linger(const struct transfer *t, const uint8_t *ack, uint16_t last_block)
{
    uint8_t packet[RECEIVE_SIZE];
    int64_t deadline = now_ms() + LINGER_MS;
    ssize_t received;

    while ((received = receive_until(t, packet, deadline)) >= 0) {
        if (is_valid_answer(packet, (size_t)received, TFTP_DATA) &&
            tftp_packet_number(packet) == last_block)
            (void)send(t->fd, ack, TFTP_HEADER_SIZE, 0);
    }
}

static bool receive_file(struct transfer *t, struct upload *upload)
{
    uint8_t ack[TFTP_HEADER_SIZE];
    uint8_t packet[RECEIVE_SIZE];
    unsigned long long total = 0;
    uint16_t block = 0;
    size_t length;

    tftp_write_header(ack, TFTP_ACK, block); /* A WRQ is answered with ACK 0 */
    do {
        block++;
        ssize_t received = exchange(t, ack, sizeof(ack), TFTP_DATA, block, packet);
        if (received < 0) {
            storage_upload_abort(upload);
            return false;
        }

        const uint8_t *data = packet + TFTP_HEADER_SIZE;
        length = (size_t)received - TFTP_HEADER_SIZE;
        total += length;
        if (t->config->max_upload != 0 && total > t->config->max_upload) {
            send_error(t, TFTP_ERR_DISK_FULL, "File is larger than the upload limit");
            storage_upload_abort(upload);
            return false;
        }

        if (t->mode == TFTP_MODE_NETASCII)
            netascii_write(&t->netascii, upload->file, data, length);
        else
            fwrite(data, 1, length, upload->file);

        if (length < TFTP_BLOCK_SIZE)
            netascii_finish(&t->netascii, upload->file);
        if (ferror(upload->file)) {
            send_errno(t, errno);
            storage_upload_abort(upload);
            return false;
        }

        tftp_write_header(ack, TFTP_ACK, block);
    } while (length == TFTP_BLOCK_SIZE);

    /* Save the file before the final ACK, so the client learns about errors. */
    if (storage_upload_commit(upload) < 0) {
        send_errno(t, errno);
        return false;
    }
    atomic_store(t->finished, true);
    if (send(t->fd, ack, sizeof(ack), 0) < 0)
        log_client(t->client, "warning: file saved, but the final ACK failed: %s", strerror(errno));
    log_client(t->client, "done: received %llu bytes", total);

    linger(t, ack, block);
    return true;
}

static bool run_request(struct transfer *t, const struct tftp_request *request)
{
    const char *path = storage_resolve(t->config->root, request->filename);
    if (path == NULL) {
        send_error(t, TFTP_ERR_ACCESS, "File name is outside the shared directory");
        return false;
    }

    if (request->opcode == TFTP_WRQ) {
        struct upload upload;
        if (storage_upload_begin(&upload, path) < 0) {
            send_errno(t, errno);
            return false;
        }
        return receive_file(t, &upload);
    }

    FILE *file = storage_open(path);
    if (file == NULL) {
        send_errno(t, errno);
        return false;
    }
    bool ok = send_file(t, file);
    fclose(file);
    return ok;
}

int transfer_open_socket(const struct sockaddr_in *client, struct in_addr local)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_in source = {.sin_family = AF_INET, .sin_addr = local};
    /* After connect(), the kernel drops packets from other addresses and ports. */
    if (bind(fd, (const struct sockaddr *)&source, sizeof(source)) < 0 ||
        connect(fd, (const struct sockaddr *)client, sizeof(*client)) < 0) {
        int saved_errno = errno;
        close(fd);
        errno = saved_errno;
        return -1;
    }
    return fd;
}

bool transfer_run(const struct transfer_config *config, const struct tftp_request *request,
                  const struct sockaddr_in *client, struct in_addr local, atomic_bool *finished)
{
    log_client(client, "%s \"%s\" (%s)", request->opcode == TFTP_RRQ ? "read" : "write",
               request->filename, request->mode == TFTP_MODE_OCTET ? "octet" : "netascii");

    struct transfer t = {
        .fd = transfer_open_socket(client, local),
        .config = config,
        .client = client,
        .finished = finished,
        .mode = request->mode,
    };
    if (t.fd < 0) {
        log_client(client, "error: cannot reach client: %s", strerror(errno));
        return false;
    }

    bool ok = run_request(&t, request);
    close(t.fd);
    return ok;
}
