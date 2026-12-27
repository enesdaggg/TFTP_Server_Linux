#ifndef TFTP_SERVER_H
#define TFTP_SERVER_H

#include <stdint.h>

#include "transfer.h"

/* Opens a UDP socket on all interfaces. Returns -1 on error. */
int server_open(uint16_t port);

/*
 * Serves requests until SIGINT or SIGTERM, each in its own child process, then
 * stops active transfers. The shared directory must be the
 * current directory.
 */
int server_run(int fd, const struct transfer_config *config);

#endif
