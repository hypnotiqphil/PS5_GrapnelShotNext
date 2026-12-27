"""A std::mutex its holder takes again does not end the title on the console (host/posix/ps5_relock.c; no game, no console).

With mutexes that answer such a lock as the console's do (EDEADLK): it counts as taken once more, and is another thread's only after
the last unlock; a wait for a condition in between lets another thread have it, and what that one gives back is the lock itself; more
of them at once than there is room for, and every other answer, go to the C++ library's own lock, which throws; the log names a place
once, and the total at 1, 10, 100. And that the console's build has the file and wraps the two functions."""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TEST = r"""
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "SOURCE"
static int real_locks, lines;
static char last[600];
void hos_ps5_trail(const char *fmt, ...) { va_list v; va_start(v, fmt); vsnprintf(last, sizeof last, fmt, v); va_end(v); lines++; }
void hos_ps5_stack_words(const void *frame, char *out, size_t n) { (void)frame; snprintf(out, n, " 0x1234"); }
void __real__ZNSt3__15mutex4lockEv(pthread_mutex_t *m) { (void)m; real_locks++; }
void __real__ZNSt3__15mutex6unlockEv(pthread_mutex_t *m) { pthread_mutex_unlock(m); }
#define lock(m) __wrap__ZNSt3__15mutex4lockEv(m)
#define unlock(m) __wrap__ZNSt3__15mutex6unlockEv(m)
#define CHECK(x) ((x) ? (void)0 : (fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x), exit(1)))
static void make(pthread_mutex_t *m) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a), pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(m, &a);
}
static void *try_it(void *m) {   /* (another thread: 1 when the lock is free) */
    if (pthread_mutex_trylock(m)) return NULL;
    pthread_mutex_unlock(m);
    return m;
}
static int free_for_another(pthread_mutex_t *m) {
    pthread_t t;
    void *r;
    pthread_create(&t, NULL, try_it, m), pthread_join(t, &r);
    return r != NULL;
}
static pthread_mutex_t w;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int go;
static void *waker(void *p) {   /* (has the lock while its first holder waits, gives it back, and again) */
    for (int i = 0; i < 3; i++) lock(&w), unlock(&w);
    lock(&w), go = 1, pthread_cond_signal(&cv), unlock(&w);
    return p;
}
static int shared;
static void *worker(void *p) {   /* (many threads, each taking it twice now and then: one at a time all the same) */
    for (int i = 0; i < 20000; i++) {
        lock(&w);
        const int twice = i % 7 == 0;
        if (twice) lock(&w);
        const int was = shared;
        shared = was + 1;
        if (twice) unlock(&w);
        CHECK(shared == was + 1);
        unlock(&w);
    }
    return p;
}
int main(void) {
    pthread_mutex_t m, many[MOST + 1];
    make(&m), make(&w);
    lock(&m), CHECK(!free_for_another(&m));
    lock(&m), lock(&m);
    CHECK(lines >= 1 && strstr(last, "0x1234") && atomic_load(&again_n) == 1);
    unlock(&m), CHECK(!free_for_another(&m));
    unlock(&m), CHECK(!free_for_another(&m) && !atomic_load(&again_n));
    unlock(&m), CHECK(free_for_another(&m) && !real_locks);
    /* a wait in between */
    pthread_t t;
    lock(&w), lock(&w);
    pthread_create(&t, NULL, waker, NULL);
    while (!go) pthread_cond_wait(&cv, &w);
    pthread_join(t, NULL);
    unlock(&w), CHECK(!free_for_another(&w));
    unlock(&w), CHECK(free_for_another(&w));
    /* one place: a line for the first, and at 10, 100 */
    lines = 0, atomic_store(&told, 0);
    lock(&m);
    for (int i = 0; i < 1000; i++) lock(&m), unlock(&m);
    unlock(&m);
    CHECK(lines >= 3 && lines <= 5);
    /* no room for more, and another answer: the library's own */
    for (int i = 0; i <= MOST; i++) make(&many[i]), lock(&many[i]);
    for (int i = 0; i <= MOST; i++) lock(&many[i]);
    CHECK(real_locks == 1 && atomic_load(&again_n) == MOST);
    for (int i = 0; i < MOST; i++) unlock(&many[i]), unlock(&many[i]), CHECK(free_for_another(&many[i]));
    unlock(&many[MOST]), CHECK(!atomic_load(&again_n));
    /* many threads */
    pthread_t all[6];
    for (int i = 0; i < 6; i++) pthread_create(&all[i], NULL, worker, NULL);
    for (int i = 0; i < 6; i++) pthread_join(all[i], NULL);
    CHECK(shared == 6 * 20000 && !atomic_load(&again_n) && free_for_another(&w));
    printf("a lock taken again goes on: %ld times, given back in order\n", atomic_load(&told));
    return 0;
}
"""


def build_has_it():
    link = (ROOT / "builder/crates/build-compile/src/ps5.rs").read_text(encoding="utf-8")
    names = re.search(r"pub const POSIX_SOURCES: \[&str; (\d+)\] = \[(.*?)\];", link, re.S)
    listed = re.findall(r'"([\w.]+)"', names[2])
    assert int(names[1]) == len(listed) and "ps5_relock.c" in listed, "the console's build does not compile ps5_relock.c"
    wraps = re.findall(r'"(\w+)"', re.search(r"const RELOCK_WRAPS: \[&str; 2\] = \[(.*?)\];", link, re.S)[1])
    assert wraps == ["_ZNSt3__15mutex4lockEv", "_ZNSt3__15mutex6unlockEv"]
    assert "args.extend(RELOCK_WRAPS.iter()" in link, "std::mutex is not wrapped at the link"
    source = (ROOT / "host/posix/ps5_relock.c").read_text(encoding="utf-8")
    for n in wraps:
        assert f"__wrap_{n}(" in source and f"__real_{n}(" in source


def main():
    argparse.ArgumentParser(description=__doc__).parse_args()
    build_has_it()
    with tempfile.TemporaryDirectory(prefix="ps5-relock-") as tmp:
        c = Path(tmp) / "test.c"
        c.write_text(TEST.replace("SOURCE", str(ROOT / "host/posix/ps5_relock.c")), encoding="utf-8")
        for name, flags in [("plain", []), ("tsan", ["-g", "-fsanitize=thread"]), ("asan", ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"])]:
            exe = str(Path(tmp) / name)
            made = subprocess.run(["gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *flags, str(c), "-pthread", "-o", exe], capture_output=True, text=True)
            if made.returncode and "san" in name and "cannot find" in made.stderr:
                print(f"({name}: no such sanitizer here: left out)")
                continue
            assert made.returncode == 0, made.stderr
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            if name == "tsan" and "double lock of a mutex" in r.stderr and "FAIL" not in r.stderr and "data race" not in r.stderr:
                r.returncode = 0   # (that is what is tried here)
            assert r.returncode == 0, f"{name}: {r.stdout}{r.stderr[-3000:]}"
            print(f"{name}: {r.stdout.strip().splitlines()[-1]}")
    print("ok")


if __name__ == "__main__":
    main()
