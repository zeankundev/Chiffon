#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include "uapi/chiffon_abi.h"

static volatile sig_atomic_t stopping;
static int tty = -1;
static unsigned char key_down[256], btn_down[4];

static void restore(void) {
    if (tty >= 0) ioctl(tty, CHI_KBDSETMODE, CHI_KBDMODE_TTY);
}

/* Give the console its keyboard back immediately, even if main() is
 * blocked in read() or the signal landed just before read(). The main
 * loop re-checks `stopping` right after read() returns. */
static void stop(int sig) {
    (void)sig;
    stopping = 1;
    restore();
}

static int on_x_error(Display *d, XErrorEvent *e) {
    char t[128];
    XGetErrorText(d, e->error_code, t, sizeof t);
    fprintf(stderr, "xinput-bridge: X error: %s (request %d)\n", t, e->request_code);
    return 0;                       /* default handler would exit() */
}
static int on_x_io_error(Display *d) {
    (void)d;
    restore();
    _exit(1);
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

static void release_all(Display *d) {
    for (int k = 0; k < 256; k++)
        if (key_down[k]) XTestFakeKeyEvent(d, k, False, 0);
    for (int b = 1; b < 4; b++)
        if (btn_down[b]) XTestFakeButtonEvent(d, b, False, 0);
    XFlush(d);
}

int main(int argc, char **argv) {
    const char *indev  = argc > 1 ? argv[1] : "/dev/input/event0";
    const char *ttydev = argc > 2 ? argv[2] : "/dev/tty0";

    XSetErrorHandler(on_x_error);
    XSetIOErrorHandler(on_x_io_error);
    signal(SIGPIPE, SIG_IGN);

    Display *display = NULL;
    int event, error, major, minor;
    for (int i = 0; i < 50 && !display; i++) {      /* X may still be starting */
        display = XOpenDisplay(NULL);
        if (!display) {
            struct timespec ts = { 0, 100 * 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
    }
    if (!display || !XTestQueryExtension(display, &event, &error, &major, &minor)) {
        fputs("xinput-bridge: XTEST display unavailable\n", stderr);
        return 1;
    }
    /* Window managers can grab the server while waiting for a button release.
     * Input injection must remain runnable during that grab to avoid deadlock. */
    XTestGrabControl(display, True);
    XSync(display, False);

    int input = open(indev, O_RDONLY);
    if (input < 0) { perror(indev); return 1; }
    int t = open(ttydev, O_RDWR | O_NOCTTY);
    if (t < 0) { perror(ttydev); return 1; }

    struct sigaction action;
    memset(&action, 0, sizeof action);          /* no SA_RESTART: read() gets EINTR */
    action.sa_handler = stop;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGHUP, &action, NULL) ||
        sigaction(SIGTERM, &action, NULL)) {
        perror("xinput-bridge sigaction");
        return 1;
    }

    /* Take the keyboard away from the TTY only once everything else works. */
    tty = t;
    if (atexit(restore) || ioctl(tty, CHI_KBDSETMODE, CHI_KBDMODE_DIRECT)) {
        perror("xinput-bridge KBDSETMODE");
        tty = -1;
        return 1;
    }

    int rc = 0;
    while (!stopping) {
        struct chi_input_event ev;
        ssize_t n = read(input, &ev, sizeof ev);
        if (stopping) break;                    /* don't inject after a stop request */
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) { fputs("xinput-bridge: input device closed\n", stderr); rc = 1; break; }
        if (n != sizeof ev) { perror("xinput-bridge event"); rc = 1; break; }

        if (ev.type == CHI_EV_KEY) {
            unsigned key = keycode(ev.code);
            if (key) {
                key_down[key] = !!ev.value;
                XTestFakeKeyEvent(display, key, !!ev.value, 0);
            }
        } else if (ev.type == CHI_EV_REL && ev.code < 2) {
            XTestFakeRelativeMotionEvent(display, ev.code ? 0 : ev.value, ev.code ? ev.value : 0, 0);
        } else if (ev.type == CHI_EV_BTN && ev.code < 3) {
            static const unsigned button[] = { 1, 3, 2 };
            btn_down[button[ev.code]] = !!ev.value;
            XTestFakeButtonEvent(display, button[ev.code], !!ev.value, 0);
        }
        XFlush(display);
    }

    restore();
    release_all(display);                       /* no stuck modifiers or buttons */
    XCloseDisplay(display);
    return rc;
}