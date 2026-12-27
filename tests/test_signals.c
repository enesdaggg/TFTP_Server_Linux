/* Pending signals must be noticed even when packets are already waiting. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#include "signals.h"

int main(void)
{
    int fds[2];
    if (pipe(fds) < 0 || write(fds[1], "x", 1) != 1 || signals_init() < 0) {
        perror("setup");
        return 1;
    }

    if (signals_wait_readable(fds[0], 1000) != 1 || signals_stop_requested()) {
        fputs("expected a readable descriptor and no stop request\n", stderr);
        return 1;
    }

    raise(SIGCHLD);
    if (signals_wait_readable(fds[0], 1000) != -1 || errno != EINTR || signals_stop_requested()) {
        fputs("SIGCHLD did not interrupt the wait\n", stderr);
        return 1;
    }
    if (signals_wait_readable(fds[0], 1000) != 1) {
        fputs("the wait did not recover after SIGCHLD\n", stderr);
        return 1;
    }

    raise(SIGTERM);
    if (signals_wait_readable(fds[0], 1000) != -1 || errno != EINTR || !signals_stop_requested()) {
        fputs("SIGTERM was not noticed while data was waiting\n", stderr);
        return 1;
    }
    return 0;
}
