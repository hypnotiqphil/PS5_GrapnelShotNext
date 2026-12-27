/* (Grapnel Shot Next, 27/12/2026) A std::mutex its holder takes again does not end the title, on the console.

   The thread library answers such a lock with EDEADLK there (on a PC the thread stands for ever), libc++'s std::mutex::lock throws,
   and nobody catches it. After ten minutes of play the render thread did it: the look at what was read ahead held pools_mu and asked
   which pool a pointer lies in, which is answered without the lock nearly always (gpu/vk/vk_memory.cpp memory_ahead_look).

   Such a place is a mistake of ours: pc-try's relock.py looks for them in the whole renderer. But what the lock guards is this
   thread's already, so the game goes on: the lock counts as taken once more, the unlock that belongs to it gives only that back, and
   the log names the place. Any other answer goes to libc++'s own lock, which throws as it did.

   Linked with --wrap of std::mutex::lock and std::mutex::unlock (builder/crates/build-compile/src/ps5.rs): a std::mutex is its
   pthread_mutex_t and nothing else in this libc++. tests/test_ps5_relock.py. */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

void hos_ps5_trail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void hos_ps5_stack_words(const void *frame, char *out, size_t n);   /* host/posix/ps5_platform.c */

void __real__ZNSt3__15mutex4lockEv(pthread_mutex_t *m);
void __real__ZNSt3__15mutex6unlockEv(pthread_mutex_t *m);
void __wrap__ZNSt3__15mutex4lockEv(pthread_mutex_t *m);
void __wrap__ZNSt3__15mutex6unlockEv(pthread_mutex_t *m);

enum { MOST = 16 };
/* the locks taken again and not given back yet. The holder is part of it: in a wait for a condition the lock is another thread's for a
   while, and what that one gives back is the lock itself */
static struct { _Atomic(pthread_mutex_t *) mu; _Atomic(uintptr_t) by; int n; } again[MOST];   /* (n: the holder's alone) */
static atomic_int again_n;
static atomic_long told;

static uintptr_t me(void) { return (uintptr_t)pthread_self(); }

static __attribute__((noinline)) void tell(pthread_mutex_t *m, const void *from, const void *frame) {
    static _Atomic(uintptr_t) places[MOST];
    const long n = atomic_fetch_add(&told, 1) + 1;
    int fresh = 0;
    for (int i = 0; i < MOST && !fresh; i++) {
        uintptr_t was = 0;
        if (atomic_compare_exchange_strong(&places[i], &was, (uintptr_t)from)) fresh = 1;
        else if (was == (uintptr_t)from) break;
    }
    long ten = 1;
    while (ten < n) ten *= 10;
    if (!fresh && ten != n) return;
    char words[200] = "";
    hos_ps5_stack_words(frame, words, sizeof words);
    hos_ps5_trail("relock: a lock its holder took again, %ld so far; the game goes on with it held (the lock at %#lx, taken from %#lx; the stack's "
                  "words into the eboot:%s)", n, (unsigned long)(uintptr_t)m, (unsigned long)(uintptr_t)from, words);
}

static int take_again(pthread_mutex_t *m) {
    for (int i = 0; i < MOST; i++)
        if (atomic_load(&again[i].mu) == m && atomic_load(&again[i].by) == me()) return ++again[i].n;
    for (int i = 0; i < MOST; i++) {
        uintptr_t none = 0;
        if (!atomic_compare_exchange_strong(&again[i].by, &none, me())) continue;
        again[i].n = 1;
        atomic_store(&again[i].mu, m);
        atomic_fetch_add(&again_n, 1);
        return 1;
    }
    return 0;
}

static int give_again(pthread_mutex_t *m) {
    for (int i = 0; i < MOST; i++) {
        if (atomic_load(&again[i].mu) != m || atomic_load(&again[i].by) != me()) continue;
        if (!--again[i].n) {
            atomic_store(&again[i].mu, NULL);
            atomic_store(&again[i].by, 0);
            atomic_fetch_sub(&again_n, 1);
        }
        return 1;
    }
    return 0;
}

static __attribute__((noinline)) void not_taken(pthread_mutex_t *m, int e, const void *from) {
    if (e == EDEADLK && take_again(m)) tell(m, from, __builtin_frame_address(0));
    else __real__ZNSt3__15mutex4lockEv(m);   /* (the same answer, and its exception) */
}

void __wrap__ZNSt3__15mutex4lockEv(pthread_mutex_t *m) {
    const int e = pthread_mutex_lock(m);
    if (__builtin_expect(e, 0)) not_taken(m, e, __builtin_return_address(0));
}

void __wrap__ZNSt3__15mutex6unlockEv(pthread_mutex_t *m) {
    if (__builtin_expect(atomic_load_explicit(&again_n, memory_order_relaxed), 0) && give_again(m)) return;
    __real__ZNSt3__15mutex6unlockEv(m);
}
