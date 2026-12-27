#ifndef TFTP_TRANSFER_H
#define TFTP_TRANSFER_H

#include <netinet/in.h>
#include <stdatomic.h>
#include <stdbool.h>

#include "packet.h"

struct transfer_config {
    const char *root;              /* Absolute path of the shared directory */
    unsigned long long max_upload; /* In bytes; 0 means no limit */
};

/*
 * Opens a socket that talks only to client. local is the address the client sent
 * its request to; replies must come from it. Returns -1 on error.
 */
int transfer_open_socket(const struct sockaddr_in *client, struct in_addr local);

/*
 * Handles one RRQ/WRQ request from start to end, on a new socket. Sets finished
 * when the file is complete, which can be a few seconds before returning.
 * Returns true if the transfer completed.
 */
bool transfer_run(const struct transfer_config *config, const struct tftp_request *request,
                  const struct sockaddr_in *client, struct in_addr local, atomic_bool *finished);

#endif
