/* (Grapnel Shot Next) A start of the title made from a PC on the same network: what it is and how it goes is in ps5_remote.h.
   Plain POSIX, no console call of its own, so that a PC can try it (tests/test_ps5_remote.py). */
#include "ps5_remote.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void hos_log(const char *fmt, ...);
int hos_control_adopt(intptr_t h);   /* (host/control.c: the connection is the bridge's from then on) */

static struct {
    int on, port;
    uint32_t address;   /* (network order) */
    char key[33], host[16];
    char root[600];     /* the start's own folder */
    void (*quit)(void);
    volatile int pressed;
} R;

static double now_s(void) {   /* (the console's uptime: the same for every program there, whatever its clock says) */
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* a PC of this network: a private address (or this machine's own, for a test) */
static int private_address(uint32_t network_order) {
    const uint32_t a = ntohl(network_order);
    return a >> 24 == 10 || a >> 24 == 127 || a >> 20 == 0xac1 || a >> 16 == 0xc0a8;
}
static int key_good(const char *k) {
    if (strlen(k) != 32) return 0;
    for (; *k; k++)
        if (!((*k >= '0' && *k <= '9') || (*k >= 'a' && *k <= 'f'))) return 0;
    return 1;
}
/* a setting's name as the settings file has them; not the one that moves the data folder */
static int name_good(const char *s) {
    if (!*s || !strcmp(s, "HOOKSHOT_PS5_ROOT")) return 0;
    for (; *s; s++)
        if (!((*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_')) return 0;
    return 1;
}
static void running_file(char *out, size_t cap) { snprintf(out, cap, "%s/" HOS_REMOTE_RUNNING, R.root); }

int hos_ps5_remote_take(const char *data_root, char *line, size_t cap) {
    char path[700], text[8192];
    line[0] = 0;
    snprintf(path, sizeof path, "%s/" HOS_REMOTE_FILE, data_root);
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    size_t n = 0;
    for (ssize_t k; n < sizeof text - 1 && (k = read(fd, text + n, sizeof text - 1 - n)) > 0;) n += (size_t)k;
    close(fd);
    text[n] = 0;
    /* (gone before it counts: a file that stayed would make the player's next start one of these) */
    if (unlink(path)) {
        snprintf(line, cap, "remote: %s cannot be taken away (%d): not used, this start is the player's own", path, errno);
        return 0;
    }
    char key[64] = "", host[32] = "";
    double up = 0, wall = 0;
    int version = 0, port = 0;
    struct in_addr a;
    if (sscanf(text, "grapnel-next-remote %d %63s %lf %lf %31s %d", &version, key, &up, &wall, host, &port) != 6 || version != 1 ||
        !key_good(key) || port < 1 || port > 65535 || strlen(host) >= sizeof R.host || inet_pton(AF_INET, host, &a) != 1 ||
        !private_address(a.s_addr)) {
        snprintf(line, cap, "remote: %s is not one of a PC's starts: not used, this start is the player's own", path);
        return 0;
    }
    const double old = now_s() - up, old_wall = (double)time(NULL) - wall;
    if (!(old >= 0 && old <= HOS_REMOTE_FRESH_S) && !(old_wall >= -2 && old_wall <= HOS_REMOTE_FRESH_S)) {
        snprintf(line, cap, "remote: %s was written %.0f s ago (%.0f by the clock): too old, this start is the player's own", path, old, old_wall);
        return 0;
    }
    int set = 0;
    for (char *s = strchr(text, '\n'); s && *++s;) {
        char *end = strchr(s, '\n'), *eq = strchr(s, '=');
        if (end) *end = 0;
        if (eq && (!end || eq < end)) {
            size_t len = strlen(s);
            while (len && (s[len - 1] == '\r' || s[len - 1] == ' ')) s[--len] = 0;
            *eq = 0;
            if (name_good(s) && !setenv(s, eq + 1, 1)) set++;
        }
        s = end;
    }
    snprintf(R.root, sizeof R.root, "%s/" HOS_REMOTE_DIR, data_root);
    memcpy(R.key, key, sizeof R.key);   /* (32 digits: key_good; the address short enough: above) */
    memcpy(R.host, host, strlen(host) + 1);
    R.port = port, R.address = a.s_addr, R.on = 1;
    mkdir(R.root, 0777);
    running_file(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (f) fprintf(f, "%s %ld\n", R.key, (long)getpid()), fclose(f);
    snprintf(line, cap, "remote: this start was made from the PC at %s:%d, %.0f s ago (%.0f by the clock): %d settings of its own; saves and options in %s, the "
             "player's are not opened", R.host, R.port, old, old_wall, set, R.root);
    return 1;
}
int hos_ps5_remote_on(void) { return R.on; }
const char *hos_ps5_player_root(const char *data_root) { return R.on ? R.root : data_root; }
void hos_ps5_remote_pressed(uint64_t buttons) {
    if (R.on && buttons) R.pressed = 1;
}

/* ---- the calls to the PC, on a thread of their own ---- */
static void nap(int ms) {
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}
static int say(int fd, const char *text) {
    const size_t n = strlen(text);
    return send(fd, text, n, MSG_NOSIGNAL) == (ssize_t)n;
}
static int dial(int *why) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return *why = errno, -1;
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)R.port);
    to.sin_addr.s_addr = R.address;
    const int one = 1, flags = fcntl(fd, F_GETFL);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);   /* (a PC that is off would hold a connect for over a minute) */
    int bad = connect(fd, (const struct sockaddr *)&to, sizeof to) ? errno : 0;
    if (bad == EINPROGRESS || bad == EINTR) {
        struct pollfd p = {fd, POLLOUT, 0};
        socklen_t size = sizeof bad;
        if (poll(&p, 1, 3000) <= 0) bad = ETIMEDOUT;
        else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &bad, &size)) bad = errno;
    }
    fcntl(fd, F_SETFL, flags);
    if (!bad) return fd;
    *why = bad;
    close(fd);
    return -1;
}
static void over(const char *why) {
    hos_log("remote: %s: the title closes", why);
    char path[700];
    running_file(path, sizeof path);
    unlink(path);
    R.quit();
    for (;;) nap(1000);
}
static void *link_main(void *unused) {
    (void)unused;
    double heard = now_s();   /* (the PC's last word) */
    int calls = 0, told = 0;
    for (;;) {
        int why = 0, fd = dial(&why);
        if (R.pressed) {
            if (fd >= 0) say(fd, "player\n");
            over("a button of the console's own controller was pressed");
        }
        if (fd < 0) {
            if (!told++) hos_log("remote: %s:%d does not answer (%d)", R.host, R.port, why);
            if (now_s() - heard > HOS_REMOTE_ALONE_S) over("the PC that started it is gone");
            nap(500);
            continue;
        }
        char hello[64], word[16];
        snprintf(hello, sizeof hello, "grapnel-next 1 %s\n", R.key);
        int waiting = say(fd, hello), n = 0;
        while (waiting) {
            struct pollfd p = {fd, POLLIN, 0};
            const int r = poll(&p, 1, 100);
            if (R.pressed) {
                say(fd, "player\n");
                over("a button of the console's own controller was pressed");
            }
            if (now_s() - heard > HOS_REMOTE_ALONE_S) over("nothing was heard of the PC that started it");
            if (r <= 0) continue;
            char c;   /* (a byte at a time: what follows "go" is the bridge's) */
            if (recv(fd, &c, 1, 0) != 1) break;
            heard = now_s(), told = 0;
            if (c != '\n') {
                if (n < (int)sizeof word - 1) word[n++] = c;
                continue;
            }
            word[n] = 0, n = 0;
            if (!strcmp(word, "go")) {
                if (!calls++) hos_log("remote: the PC at %s:%d has the game", R.host, R.port);
                if (hos_control_adopt(fd)) fd = -1;
                waiting = 0;
            } else if (strcmp(word, "beat")) waiting = 0;
        }
        if (fd >= 0) close(fd), nap(200);
    }
    return NULL;
}
void hos_ps5_remote_link(void (*quit)(void)) {
    if (!R.on || R.quit) return;
    R.quit = quit;
    pthread_attr_t a;
    pthread_t t;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 << 10);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, link_main, NULL)) {
        hos_log("remote: no thread for the calls to the PC");
        quit();
    }
    pthread_attr_destroy(&a);
}
