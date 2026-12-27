/*
 * SIGINT, SIGTERM and SIGCHLD are blocked except inside signals_wait_readable(),
 * so a signal cannot get lost between checking the stop flag and waiting.
 */
#ifndef TFTP_SIGNALS_H
#define TFTP_SIGNALS_H

#include <stdbool.h>

int signals_init(void);

/* True after SIGINT or SIGTERM. */
bool signals_stop_requested(void);

/*
 * Waits until fd is readable. A negative timeout waits forever.
 * Returns 1 if readable, 0 on timeout, -1 on error (EINTR after a signal).
 * Always fails with EINTR once a stop was requested.
 */
int signals_wait_readable(int fd, int timeout_ms);

#endif
