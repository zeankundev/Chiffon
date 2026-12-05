#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "uapi/chiffon_abi.h"

static volatile sig_atomic_t stopping;
static int tty = -1;
static void stop(int sig) { (void)sig; stopping = 1; }
static void restore(void) {
    if (tty >= 0) ioctl(tty, CHI_KBDSETMODE, CHI_KBDMODE_TTY);
}

static unsigned keycode(unsigned sc) {
    static const unsigned char extended[128] = {
        [0x1c]=96, [0x1d]=97, [0x35]=98, [0x37]=99, [0x38]=100,
        [0x47]=102, [0x48]=103, [0x49]=104, [0x4b]=105, [0x4d]=106,
        [0x4f]=107, [0x50]=108, [0x51]=109, [0x52]=110, [0x53]=111,
        [0x5b]=125, [0x5c]=126, [0x5d]=127
    };
    if (sc > 0 && sc <= 88) return sc + 8;
    if (sc >= 0x100 && sc < 0x180 && extended[sc & 127]) return extended[sc & 127] + 8;
    return 0;
}

int main(void) {
    Display *display = XOpenDisplay(NULL);
    int event, error, major, minor;
    if (!display || !XTestQueryExtension(display, &event, &error, &major, &minor)) {
        fputs("xinput-bridge: XTEST display unavailable\n", stderr);
        return 1;
    }
    /* Window managers can grab the server while waiting for a button release.
     * Input injection must remain runnable during that grab to avoid deadlock. */
    XTestGrabControl(display, True);
    XSync(display, False);
    int input = open("/dev/input/event0", O_RDONLY);
    tty = open("/dev/tty0", O_RDWR | O_NOCTTY);
    struct sigaction action = { .sa_handler = stop };
    sigemptyset(&action.sa_mask);
    if (input < 0 || tty < 0 || sigaction(SIGINT, &action, NULL) ||
        sigaction(SIGHUP, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
        atexit(restore) || ioctl(tty, CHI_KBDSETMODE, CHI_KBDMODE_DIRECT)) {
        perror("xinput-bridge setup");
        return 1;
    }
    while (!stopping) {
        struct chi_input_event ev;
        ssize_t n = read(input, &ev, sizeof ev);
        if (n < 0 && errno == EINTR) continue;
        if (n != sizeof ev) { perror("xinput-bridge event"); return 1; }
        if (ev.type == CHI_EV_KEY) {
            unsigned key = keycode(ev.code);
            if (key) XTestFakeKeyEvent(display, key, !!ev.value, 0);
        } else if (ev.type == CHI_EV_REL && ev.code < 2) {
            XTestFakeRelativeMotionEvent(display, ev.code ? 0 : ev.value, ev.code ? ev.value : 0, 0);
        } else if (ev.type == CHI_EV_BTN && ev.code < 3) {
            static const unsigned button[] = { 1, 3, 2 };
            XTestFakeButtonEvent(display, button[ev.code], !!ev.value, 0);
        }
        XFlush(display);
    }
    XCloseDisplay(display);
    return 0;
}
