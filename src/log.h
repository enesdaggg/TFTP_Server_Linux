#ifndef TFTP_LOG_H
#define TFTP_LOG_H

#include <netinet/in.h>

/*
 * Prints "client_ip:port message". Control characters are replaced with '?',
 * because file names come from the client and could fake log lines.
 */
__attribute__((format(printf, 2, 3))) void log_client(const struct sockaddr_in *client,
                                                      const char *format, ...);

#endif
