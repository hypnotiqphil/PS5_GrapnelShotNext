/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ps5_flush.h: what every stream still holds written out, for a given time at most (28/12/2026).

   fflush(NULL) takes each stream's lock in turn, and hookshot_log.txt's is held by its writer nearly all the time: the console's disk takes about a second for each of its writes, and a game that
   is being closed goes on logging. Quit asked the shell to close the title after such a flush, and on the PS5 the flush had not come back 8 s later: the shell was never asked, and the title then
   ended by itself, which the system counts as a crash. So the flush is a thread's, and whoever leaves waits for it no longer than this. */
#ifndef HOS_PS5_FLUSH_H
#define HOS_PS5_FLUSH_H
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

enum { kHosPs5FlushWaitMs = 1000 };

static void *hos_ps5_flush_main(void *done) {
    fflush(NULL);
    __atomic_store_n((int *)done, 1, __ATOMIC_RELEASE);
    return NULL;
}
/* 1: all of it is out; 0: not within ms, or no thread for it (whoever writes a file that must be whole closes it itself: the close work is done by then) */
static inline int hos_ps5_flush_streams(unsigned ms) {
    static int done;   /* (the thread's, which may outlive this call) */
    pthread_t t;
    __atomic_store_n(&done, 0, __ATOMIC_RELAXED);
    if (pthread_create(&t, NULL, hos_ps5_flush_main, &done)) return 0;
    pthread_detach(t);
    for (unsigned waited = 0; waited < ms && !__atomic_load_n(&done, __ATOMIC_ACQUIRE); waited += 5) usleep(5000);
    return __atomic_load_n(&done, __ATOMIC_ACQUIRE);
}
#endif
