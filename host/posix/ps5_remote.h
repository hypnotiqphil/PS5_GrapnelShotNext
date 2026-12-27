/* (Grapnel Shot Next) A start of the title made from a PC on the same network, to play and try the game with nobody at the console:
   host/posix/ps5_remote.c. Off unless such a start was made: the title opens no port, and any other start knows nothing of it.

   How one goes: a small program sent to the console's ELF loader writes HOS_REMOTE_FILE into the data folder and starts the title.
   The title takes that file away before it uses it, so it counts for one start, and only for one made in the last two minutes. The
   file has a line of its own first, then settings (NAME=VALUE) that go before those of hookshot_env.txt for this start alone:

     grapnel-next-remote 1 <key: 32 hex digits> <the console's uptime, s> <its clock, s> <the PC's IPv4 address> <port>

   Such a start has its saves and options in HOS_REMOTE_DIR of the data folder; the player's are not opened. It calls the PC (never
   the other way round), says "grapnel-next 1 <key>", and waits: "beat" now and then says the PC is still there, "go" makes the
   connection a client of the control bridge (host/control.c), and the next one is opened. With the PC gone for HOS_REMOTE_ALONE_S,
   or when somebody presses a button of the console's own controller, the title closes by itself. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define HOS_REMOTE_FILE "remote-start.txt"
#define HOS_REMOTE_DIR "remote"
#define HOS_REMOTE_RUNNING "running.txt"   /* in HOS_REMOTE_DIR while such a start runs: its key and process, for the program that ends one that hangs */
#define HOS_REMOTE_FRESH_S 120
#ifndef HOS_REMOTE_ALONE_S
#define HOS_REMOTE_ALONE_S 45
#endif

/* (hos_main.c, before the settings file is read) the start's file taken, its settings put in the environment: 1, else 0 (the
   player's own start). line: what to log, empty when there was no file */
int hos_ps5_remote_take(const char *data_root, char *line, size_t cap);
int hos_ps5_remote_on(void);
/* the folder the player's saves (user/) and options (settings/) are in: the data root, or such a start's own */
const char *hos_ps5_player_root(const char *data_root);
/* (control.c, once the bridge is up) the calls to the PC begin; quit closes the title as the bridge's own quit does */
void hos_ps5_remote_link(void (*quit)(void));
/* (nn_hid.c, each read of the pads) the buttons held on the console's own controllers */
void hos_ps5_remote_pressed(uint64_t buttons);
