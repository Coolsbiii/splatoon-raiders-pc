// The game's own updater (updater.c): finds a newer release on GitHub, downloads its setup, checks it and starts it. The
// rows are on the F1 menu's Menu tab.
#pragma once

enum {
    UPDATER_OFF,          // not a copy the setup installed, or a system without releases: nothing to update
    UPDATER_IDLE,         // not looked yet
    UPDATER_CHECKING,
    UPDATER_CURRENT,      // no newer release
    UPDATER_AVAILABLE,    // a press downloads it
    UPDATER_DOWNLOADING,
    UPDATER_UNPACKING,    // checked and unpacked
    UPDATER_READY,        // a press starts its setup and closes the game
    UPDATER_FAILED        // the log says why; a press looks again
};

typedef struct {
    int state;
    int percent;          // of the download
    char version[32];     // the newer release, "" when none is known
} UpdaterStatus;

// The menu opened: the first time in a run this looks for a newer release, unless update_check is 0.
void updater_menu_opened(void);
void updater_status(UpdaterStatus *out);
// The player pressed the row: does what the state calls for. 1 when the new setup was started and the game must close.
int updater_press(void);
