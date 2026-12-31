// What the engine expects from Linux and the console does not have.
#pragma once
#include <pthread.h>
#include <time.h>
#include <sys/types.h>
#include <sys/socket.h>

// Waits without a limit: the program's own alarm() is the limit.
static inline int pthread_clockjoin_np(pthread_t thread, void **retval, clockid_t clock,
                                       const struct timespec *limit) {
    (void)clock; (void)limit;
    return pthread_join(thread, retval);
}
