/* TFTP server for Linux (RFC 1350). */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "server.h"
#include "signals.h"
#include "storage.h"

#define DEFAULT_PORT 69

static void print_usage(FILE *stream, const char *program)
{
    fprintf(stream,
            "Usage: %s [options] <directory> [port]\n"
            "\n"
            "Serve files in <directory> over TFTP. Clients can read and overwrite them.\n"
            "The default port is %d; ports below 1024 normally need extra privileges.\n"
            "\n"
            "Options:\n"
            "  -m, --max-upload SIZE  refuse larger uploads, for example 500K, 100M or 2G\n"
            "  -h, --help             show this help\n",
            program, DEFAULT_PORT);
}

static bool parse_port(const char *text, uint16_t *port)
{
    char *end;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 1 || value > 65535)
        return false;
    *port = (uint16_t)value;
    return true;
}

/* Accepts a positive number of bytes with an optional K, M or G suffix. */
static bool parse_size(const char *text, unsigned long long *size)
{
    static const char suffixes[] = "KMG";
    char *end;

    if (!isdigit((unsigned char)text[0])) /* strtoull() would accept "-1" */
        return false;
    errno = 0;
    unsigned long long value = strtoull(text, &end, 10);
    if (errno != 0 || value == 0)
        return false;

    unsigned shift = 0;
    if (*end != '\0') {
        const char *suffix = strchr(suffixes, toupper((unsigned char)*end));
        if (suffix == NULL || end[1] != '\0')
            return false;
        shift = 10 * (unsigned)(suffix - suffixes + 1);
    }
    if (value > ULLONG_MAX >> shift)
        return false;
    *size = value << shift;
    return true;
}

/* Lists the IPv4 addresses clients can use, without loopback. */
static void print_addresses(uint16_t port)
{
    struct ifaddrs *interfaces;
    if (getifaddrs(&interfaces) < 0) {
        perror("getifaddrs");
        return;
    }

    for (const struct ifaddrs *i = interfaces; i != NULL; i = i->ifa_next) {
        if (i->ifa_addr == NULL || i->ifa_addr->sa_family != AF_INET ||
            (i->ifa_flags & IFF_LOOPBACK) != 0)
            continue;

        struct sockaddr_in address;
        char text[INET_ADDRSTRLEN];
        memcpy(&address, i->ifa_addr, sizeof(address));
        inet_ntop(AF_INET, &address.sin_addr, text, sizeof(text));
        printf("  %s:%u (%s)\n", text, port, i->ifa_name);
    }
    freeifaddrs(interfaces);
}

int main(int argc, char *argv[])
{
    static const struct option options[] = {
        {"max-upload", required_argument, NULL, 'm'},
        {"help", no_argument, NULL, 'h'},
        {0},
    };
    struct transfer_config config = {0};
    int option;

    while ((option = getopt_long(argc, argv, "m:h", options, NULL)) != -1) {
        switch (option) {
        case 'm':
            if (!parse_size(optarg, &config.max_upload)) {
                fprintf(stderr, "Invalid size: %s\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'h':
            print_usage(stdout, argv[0]);
            return EXIT_SUCCESS;
        default:
            print_usage(stderr, argv[0]);
            return EXIT_FAILURE;
        }
    }

    int positional = argc - optind;
    if (positional < 1 || positional > 2) {
        print_usage(stderr, argv[0]);
        return EXIT_FAILURE;
    }

    uint16_t port = DEFAULT_PORT;
    if (positional == 2 && !parse_port(argv[optind + 1], &port)) {
        fprintf(stderr, "Invalid port: %s\n", argv[optind + 1]);
        return EXIT_FAILURE;
    }

    char *root = realpath(argv[optind], NULL);
    if (root == NULL || chdir(root) < 0) {
        fprintf(stderr, "%s: %s\n", argv[optind], strerror(errno));
        free(root);
        return EXIT_FAILURE;
    }
    config.root = root;

    if (storage_check_support() < 0) {
        fprintf(stderr, "openat2: %s (Linux 5.6 or newer is required)\n", strerror(errno));
        free(root);
        return EXIT_FAILURE;
    }

    /* Write line by line even when the output is not a terminal. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    int status = EXIT_FAILURE;
    if (signals_init() < 0) {
        perror("signals");
        free(root);
        return status;
    }

    int fd = server_open(port);
    if (fd < 0) {
        fprintf(stderr, "Cannot listen on UDP port %u: %s\n", port, strerror(errno));
        if (errno == EACCES)
            fputs("Use a port above 1023 or grant CAP_NET_BIND_SERVICE (see README).\n", stderr);
    } else {
        printf("Serving %s on UDP port %u, press Ctrl+C to stop\n", root, port);
        print_addresses(port);
        if (server_run(fd, &config) == 0)
            status = EXIT_SUCCESS;
        close(fd);
    }

    free(root);
    return status;
}
