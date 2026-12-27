#include "log.h"

#include <arpa/inet.h>
#include <stdarg.h>
#include <stdio.h>

void log_client(const struct sockaddr_in *client, const char *format, ...)
{
    char message[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    for (char *p = message; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7f)
            *p = '?';
    }

    char address[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &client->sin_addr, address, sizeof(address));
    printf("%s:%u %s\n", address, ntohs(client->sin_port), message);
}
