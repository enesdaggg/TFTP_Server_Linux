#include "signals.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <time.h>

static volatile sig_atomic_t stop_requested;
static volatile sig_atomic_t signal_received;
static sigset_t wait_mask; /* Used while waiting; lets the signals through */

static void handle_signal(int signal_number)
{
    signal_received = 1;
    /* SIGCHLD only needs to interrupt the wait. */
    if (signal_number != SIGCHLD)
        stop_requested = 1;
}

int signals_init(void)
{
    static const int handled[] = {SIGINT, SIGTERM, SIGCHLD};
    const size_t count = sizeof(handled) / sizeof(handled[0]);

    /* Report these as write errors (EPIPE, EFBIG) instead of killing the process. */
    signal(SIGPIPE, SIG_IGN);
    signal(SIGXFSZ, SIG_IGN);

    struct sigaction action = {.sa_handler = handle_signal};
    sigemptyset(&action.sa_mask);

    sigset_t blocked;
    sigemptyset(&blocked);
    for (size_t i = 0; i < count; i++) {
        sigaddset(&blocked, handled[i]);
        if (sigaction(handled[i], &action, NULL) < 0)
            return -1;
    }

    if (sigprocmask(SIG_BLOCK, &blocked, &wait_mask) < 0)
        return -1;
    for (size_t i = 0; i < count; i++)
        sigdelset(&wait_mask, handled[i]);
    return 0;
}

bool signals_stop_requested(void)
{
    return stop_requested != 0;
}

int signals_wait_readable(int fd, int timeout_ms)
{
    /* ppoll() skips pending signals when fd is already readable, so let them in first. */
    sigset_t blocked;
    signal_received = 0;
    sigprocmask(SIG_SETMASK, &wait_mask, &blocked);
    sigprocmask(SIG_SETMASK, &blocked, NULL);
    if (signal_received || stop_requested) {
        errno = EINTR;
        return -1;
    }

    struct pollfd poll_fd = {.fd = fd, .events = POLLIN};
    struct timespec timeout = {
        .tv_sec = timeout_ms / 1000,
        .tv_nsec = (timeout_ms % 1000) * 1000000L,
    };
    return ppoll(&poll_fd, 1, timeout_ms < 0 ? NULL : &timeout, &wait_mask);
}
