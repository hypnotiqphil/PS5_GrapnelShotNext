/* A stand-in for the title: host/posix/ps5_remote.c and the control bridge (host/control.c, HOS_CONTROL_NO_GAME, its shots kept in memory as on the console)
   with a made-up game that counts frames. ps5_remote_title <data folder>: takes the start's file there; the player's own start ends at once. <data folder>/press:
   somebody presses a button. Built by tests/test_ps5_remote.py */
#include "control.h"
#include "ps5_remote.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int hos_control_pixels(void *ctx, const uint8_t *rgba, unsigned w, unsigned h);
int hos_control_mem_level(const char *v);

static volatile int64_t frames;
static int input_level;
void hos_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    char line[2000];
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    printf("%s\n", line);
    fflush(stdout);
}
static int64_t frame(void) { return frames; }
static int frame_info(int64_t *replayed, int64_t *draws, int *w, int *h) {
    *replayed = frames, *draws = frames * 900, *w = 2560, *h = 1440;
    return 1;
}
typedef struct { int64_t after; void (*done)(void *, int64_t, int); void *ctx; char path[64]; } Shot;
static void *shot_main(void *p) {
    Shot s = *(Shot *)p;
    free(p);
    while (frames <= s.after) usleep(1000);
    const unsigned w = 1280, h = 720;
    uint8_t *px = malloc((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) px[i * 4] = (uint8_t)i, px[i * 4 + 1] = (uint8_t)(i >> 8), px[i * 4 + 2] = (uint8_t)(i >> 16), px[i * 4 + 3] = 255;
    s.done(s.ctx, frames, !strncmp(s.path, "mem:", 4) && hos_control_pixels(s.ctx, px, w, h));
    free(px);
    return NULL;
}
static int shot(const char *path, int64_t after, void (*done)(void *, int64_t, int), void *ctx) {
    Shot *s = malloc(sizeof *s);
    s->after = after, s->done = done, s->ctx = ctx;
    snprintf(s->path, sizeof s->path, "%s", path);
    pthread_t t;
    if (pthread_create(&t, NULL, shot_main, s)) return free(s), 0;
    pthread_detach(t);
    return 1;
}
static void log_line(const char *line) { hos_log("%s", line); }
static void quit(void) {
    hos_log("title: closed after %lld frames", (long long)frames);
    _exit(0);
}
static const char *renderer(void) { return "none"; }
static int map(char *out, size_t cap) { return snprintf(out, cap, "Made_Up_Place") > 0; }
static int game_state(int *event, int *loading, int *child) { return *event = 0, *loading = 0, *child = 1, 1; }
static const HosControlGame game = {.frame = frame, .frame_info = frame_info, .shot = shot, .log = log_line, .quit = quit, .renderer = renderer,
                                    .version = "test", .map = map, .game_state = game_state};

int main(int argc, char **argv) {
    char line[900], path[700];
    const char *data = argc > 1 ? argv[1] : ".";
    (void)input_level;
    const int remote = hos_ps5_remote_take(data, line, sizeof line);
    hos_log("%s", line[0] ? line : "title: no start of a PC's");
    hos_log("title: the player's folder: %s; NEXT_A=%s NEXT_B=%s root=%s", hos_ps5_player_root(data), getenv("NEXT_A") ? getenv("NEXT_A") : "-",
            getenv("NEXT_B") ? getenv("NEXT_B") : "-", getenv("HOOKSHOT_PS5_ROOT") ? "MOVED" : "kept");
    if (!remote) return 0;
    snprintf(path, sizeof path, "%s/control", hos_ps5_player_root(data));
    if (!hos_control_serve(path, &game)) return 2;
    hos_ps5_remote_link(quit);
    snprintf(path, sizeof path, "%s/press", data);
    for (uint64_t last = 0;;) {
        uint64_t buttons = 0;
        int32_t stick[4] = {0};
        hos_control_input(&buttons, stick);
        if (buttons != last) hos_log("title: buttons %#llx", (unsigned long long)(last = buttons));
        if (frames % 16 == 0) hos_ps5_remote_pressed(access(path, F_OK) ? 0 : 1);
        usleep(8000);
        frames++;
    }
}
