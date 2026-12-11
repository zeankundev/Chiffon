/* Terminal layer, one struct tty per device (multisession):
 *   minor 0            /dev/ttyS0 (also /dev/console): the board's serial port
 *   minor 1..VT_SCREENS /dev/tty1..tty4: one screen each (framebuffer or VGA text)
 * Every tty has its own termios, input queue, line buffer and session leader.
 * Keyboard input goes to the active screen's tty; Alt+F1..F4 switches the active screen.
 * Ctrl-C / Ctrl-\ signal the processes whose controlling tty is this tty, except its session leader
 * (the shell that owns the terminal stays alive). */
#include "kernel.h"

#define ISIG 0x1
#define ICANON 0x2
#define ECHO 0x8
#define ECHOE 0x10
#define ECHOK 0x20
#define ECHONL 0x40
#define ECHOCTL 0x200
#define ICRNL 0x100
#define INLCR 0x40
#define IGNCR 0x80
#define OPOST 1
#define ONLCR 4
enum { VINTR, VQUIT, VERASE, VKILL, VEOF, VTIME, VMIN };

#define TIOCSCTTY 0x540E
#define TIOCNOTTY 0x5422

struct ktermios { uint32_t iflag, oflag, cflag, lflag; uint8_t line; uint8_t cc[19]; };

#define INQ 1024
#define KQ 128                             /* direct keyboard mode: queued key events per tty */
#define LINEMAX 256
#define NTTY (1 + VT_SCREENS)

struct tty {
    struct ktermios tio;
    int foreground, linux_kbdmode, muted;
    struct { uint8_t mode, waitv; int16_t relsig, acqsig, frsig; } vt_mode;
    int minor, leader;                     /* leader: pid of the session leader (never signalled by ^C) */
    char inq[INQ];
    size_t ihead, itail;
    char line[LINEMAX];
    size_t llen;
    int eof_flag;
    int kbdmode;                           /* CHI_KBDMODE_TTY or CHI_KBDMODE_DIRECT */
    int kowner;                            /* pid that asked for direct mode; the mode ends when it exits */
    struct chi_input_event kq[KQ];         /* direct mode: key events, 8-byte records */
    size_t khead, ktail;
};
static struct tty ttys[NTTY];

#define NPTY 16
struct pty {
    struct tty tty;
    char output[4096];
    size_t head, tail;
    int master, slaves, locked, slave_closed;
};
static struct pty *pairs[NPTY];

static struct tty *terminal(int m) {
    if (m >= 0 && m < NTTY) return &ttys[m];
    if (m >= NTTY && m < NTTY + NPTY && pairs[m - NTTY]) return &pairs[m - NTTY]->tty;
    return 0;
}

static void tty_defaults(struct tty *t, int m) {
    memset(t, 0, sizeof *t);
    t->minor = m;
    t->linux_kbdmode = 3; /* K_UNICODE */
    t->tio.iflag = ICRNL;
    t->tio.oflag = OPOST | ONLCR;
    t->tio.cflag = 0xBF;        /* B38400 | CS8 | CREAD | HUPCL */
    t->tio.lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | 0x800 | 0x8000;
    t->tio.cc[VINTR] = 3; t->tio.cc[VQUIT] = 0x1c; t->tio.cc[VERASE] = 0x7f;
    t->tio.cc[VKILL] = 0x15; t->tio.cc[VEOF] = 4; t->tio.cc[VMIN] = 1;
}

void tty_init(void) {
    for (int m = 0; m < NTTY; m++) tty_defaults(&ttys[m], m);
}

int tty_resolve(int minor) {
    if (minor == TTY_CTTY_MINOR) return cur && cur->ctty ? cur->ctty - 1 : -ENXIO;
    if (minor == TTY_ACTIVE_MINOR) return vt_active() + 1;
    return terminal(minor) ? minor : -ENODEV;
}

void tty_set_session(int minor, int pid) { if (minor >= 0 && minor < NTTY) ttys[minor].foreground = ttys[minor].leader = pid; }
int tty_foreground_group(int minor) {
    struct tty *t = terminal(minor);
    return t && t->foreground ? t->foreground : -1;
}
unsigned tty_device_number(int minor) {
    if (!terminal(minor)) return 0;
    if (minor >= NTTY) return (136 << 8) | (minor - NTTY);
    return (4 << 8) | (minor == TTY_SERIAL_MINOR ? 64 : minor);
}

static void dev_putc(struct tty *t, int c) {
    if (t->minor >= NTTY) {
        struct pty *p = pairs[t->minor - NTTY];
        if (p->head - p->tail < sizeof p->output) p->output[p->head++ % sizeof p->output] = c;
        wakeup(p);
    } else if (t->minor == TTY_SERIAL_MINOR) console_serial_putc(c);
    else vt_write(t->minor - 1, c);
}
static void out(struct tty *t, int c) {
    if (c == '\n' && (t->tio.oflag & OPOST) && (t->tio.oflag & ONLCR)) dev_putc(t, '\r');
    dev_putc(t, c);
}
static void echo_char(struct tty *t, int c) {
    if (!(t->tio.lflag & ECHO)) return;
    if ((t->tio.lflag & ECHOCTL) && c < 32 && c != '\n' && c != '\t') { out(t, '^'); out(t, c + 64); }
    else out(t, c);
}
static void erase_echo(struct tty *t) {
    if (t->tio.lflag & ECHO) { out(t, '\b'); out(t, ' '); out(t, '\b'); }
}
static void commit(struct tty *t) {
    for (size_t i = 0; i < t->llen; i++)
        if (t->ihead - t->itail < INQ) t->inq[t->ihead++ % INQ] = t->line[i];
    t->llen = 0;
    wakeup(t);
}
static void signal_fg(struct tty *t, int sig) {
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &ptable[i];
        if (p->state != P_UNUSED && p->state != P_ZOMBIE && p->ctty == t->minor + 1 &&
            (t->foreground ? p->pgid == t->foreground && (p->pid != t->leader || t->minor >= NTTY) : p->pid != t->leader))
            proc_signal(p, sig);
    }
}

/* ---- direct keyboard mode (CHI_KBDMODE_DIRECT) ----------------------------------------------
 * Keys of the active screen skip the line discipline: no line buffer, no echo, no ^C / ^\ signals.
 * The reader gets struct chi_input_event records. Ownership: the mode belongs to the pid that set it,
 * and reverts to line mode as soon as that process is gone (checked when a key or a read comes in). */
static void kbd_reset(struct tty *t) {
    t->kbdmode = CHI_KBDMODE_TTY;
    t->kowner = 0;
    t->khead = t->ktail = 0;
}

static int kbd_direct(struct tty *t) {
    if (t->kbdmode != CHI_KBDMODE_DIRECT) return 0;
    for (int i = 0; i < NPROC; i++)
        if (ptable[i].pid == t->kowner && ptable[i].state != P_UNUSED && ptable[i].state != P_ZOMBIE) return 1;
    kbd_reset(t);                          /* owner exited: give the keyboard back to the line discipline */
    wakeup(t);
    return 0;
}

/* Called by the keyboard layer for every key of the active screen. Returns 1 when the key was taken
 * by direct mode (the caller must not translate it), 0 when the tty is in line mode. */
int tty_key_event(int minor, uint16_t code, int release) {
    if (minor < 0 || minor >= NTTY) return 0;
    struct tty *t = terminal(minor);
    if (!kbd_direct(t)) return t->muted || t->linux_kbdmode == 0 || t->linux_kbdmode == 4;
    if (t->khead - t->ktail < KQ) {        /* reader too slow: drop, never block the IRQ path */
        t->kq[t->khead++ % KQ] = (struct chi_input_event){ CHI_EV_KEY, code, release ? 0 : 1 };
        wakeup(t);
    }
    return 1;
}

void tty_rx(int minor, int c) {
    if (!terminal(minor)) return;
    struct tty *t = terminal(minor);
    struct ktermios *tio = &t->tio;
    if (c == '\r' && (tio->iflag & ICRNL)) c = '\n';
    else if (c == '\r' && (tio->iflag & IGNCR)) return;
    else if (c == '\n' && (tio->iflag & INLCR)) c = '\r';

    if (tio->lflag & ISIG) {
        if (c == tio->cc[VINTR]) { echo_char(t, c); out(t, '\n'); t->llen = 0; signal_fg(t, 2); return; }
        if (c == tio->cc[VQUIT]) { echo_char(t, c); out(t, '\n'); t->llen = 0; signal_fg(t, 3); return; }
    }
    if (tio->lflag & ICANON) {
        if (c == tio->cc[VERASE] || c == 8) { if (t->llen) { t->llen--; erase_echo(t); } return; }
        if (c == tio->cc[VKILL]) { while (t->llen) { t->llen--; erase_echo(t); } return; }
        if (c == tio->cc[VEOF]) { if (!t->llen) t->eof_flag = 1; commit(t); wakeup(t); return; }
        if (c == '\n') {
            if (t->llen < sizeof t->line) t->line[t->llen++] = '\n';
            if (tio->lflag & (ECHO | ECHONL)) out(t, '\n');
            commit(t); return;
        }
        if (t->llen < sizeof t->line - 1) { t->line[t->llen++] = c; echo_char(t, c); }
    } else {
        if (t->ihead - t->itail < INQ) t->inq[t->ihead++ % INQ] = c;
        echo_char(t, c);
        wakeup(t);
    }
}

void tty_input(int c) { tty_rx(vt_active() + 1, c); }

void console_poll(void) {
    int c;
    while ((c = board_console_getc()) >= 0) tty_rx(TTY_SERIAL_MINOR, c);
    drivers_poll();                                   /* input drivers that also poll (PS/2 keyboard) */
    console_flush();                                  /* paint what changed on the active screen */
}

int tty_readable(int minor) {
    if (!terminal(minor) || (minor >= NTTY && !pairs[minor - NTTY]->master)) return 1;
    struct tty *t = terminal(minor);
    if (kbd_direct(t)) return t->khead != t->ktail;
    return t->ihead != t->itail || ((t->tio.lflag & ICANON) && t->eof_flag);
}

ssize_t tty_read(int minor, void *buf, size_t n, int nonblock) {
    struct tty *t = terminal(minor);
    char *b = buf;
    uint64_t deadline = 0; int timed = 0;
    if (!n) return 0;
    for (;;) {
        if (minor >= NTTY && !pairs[minor - NTTY]->master) return -EIO;
        if (proc_signal_pending()) return -EINTR;
        if (kbd_direct(t)) {               /* direct mode: whole key-event records, never line data */
            if (n < sizeof(struct chi_input_event)) return -EINVAL;
            if (t->khead != t->ktail) {
                struct chi_input_event *ev = buf;
                size_t cnt = 0;
                while (t->khead != t->ktail && (cnt + 1) * sizeof *ev <= n) ev[cnt++] = t->kq[t->ktail++ % KQ];
                return cnt * sizeof *ev;
            }
            if (nonblock) return -EAGAIN;
            sleep_on(t);
            continue;
        }
        int canon = t->tio.lflag & ICANON;
        if (t->ihead != t->itail) {
            size_t got = 0;
            while (got < n && t->ihead != t->itail) {
                char c = t->inq[t->itail++ % INQ];
                b[got++] = c;
                if (canon && c == '\n') break;
            }
            return got;
        }
        if (canon && t->eof_flag) { t->eof_flag = 0; return 0; }
        if (!canon && t->tio.cc[VMIN] == 0) {
            if (!t->tio.cc[VTIME]) return 0;
            if (!timed) { timed = 1; deadline = ticks + t->tio.cc[VTIME] * (HZ / 10); }
            if (ticks >= deadline) return 0;
            sleep_on((void *)&ticks);
            continue;
        }
        if (nonblock) return -EAGAIN;
        sleep_on(t);
    }
}

ssize_t tty_write(int minor, const void *buf, size_t n) {
    struct tty *t = terminal(minor);
    const char *b = buf;
    for (size_t i = 0; i < n; i++) {
        if (minor >= NTTY) {
            struct pty *p = pairs[minor - NTTY];
            while (p->master && sizeof p->output - (p->head - p->tail) < 2) {
                if (proc_signal_pending()) return i ? (ssize_t)i : -EINTR;
                sleep_on(p);
            }
            if (!p->master) return i ? (ssize_t)i : -EIO;
        }
        out(t, b[i]);
    }
    return n;
}

long tty_ioctl(int minor, unsigned long cmd, uintptr_t arg) {
    struct tty *t = terminal(minor);
    switch (cmd) {
    case 0x5401:                                   /* TCGETS */
        if (!uwok(arg, sizeof t->tio)) return -EFAULT;
        memcpy((void *)arg, &t->tio, sizeof t->tio); return 0;
    case 0x5402: case 0x5403: case 0x5404:         /* TCSETS{,W,F} */
        if (!uok(arg, sizeof t->tio)) return -EFAULT;
        memcpy(&t->tio, (void *)arg, sizeof t->tio);
        if (cmd == 0x5404) { t->itail = t->ihead; t->llen = 0; }
        return 0;
    case 0x5413: {                                 /* TIOCGWINSZ */
        if (!uwok(arg, 8)) return -EFAULT;
        uint16_t *w = (uint16_t *)arg; int c = 80, r = 24; vt_size(&c, &r);
        w[0] = r; w[1] = c; w[2] = w[3] = 0; return 0; }
    case 0x5414: return 0;                         /* TIOCSWINSZ */
    case 0x541B:                                   /* FIONREAD */
        if (!uwok(arg, 4)) return -EFAULT;
        *(int *)arg = kbd_direct(t) ? (int)((t->khead - t->ktail) * sizeof(struct chi_input_event))
                                    : (int)(t->ihead - t->itail);
        return 0;
    case TIOCSCTTY:                                /* this tty becomes the caller's controlling terminal */
        cur->ctty = minor + 1; t->leader = cur->pid; t->foreground = cur->pgid; return 0;
    case TIOCNOTTY:
        if (cur->ctty == minor + 1) cur->ctty = 0;
        return 0;
    case CHI_KBDSETMODE:                           /* line discipline, or raw key events for this process */
        if (arg != CHI_KBDMODE_TTY && arg != CHI_KBDMODE_DIRECT) return -EINVAL;
        if (arg == CHI_KBDMODE_DIRECT) {           /* pending line input stays; pending key events are dropped */
            t->kbdmode = CHI_KBDMODE_DIRECT; t->kowner = cur->pid; t->khead = t->ktail = 0;
        } else {
            kbd_reset(t);
        }
        wakeup(t);
        return 0;
    case CHI_KBDGETMODE:
        if (!uwok(arg, 4)) return -EFAULT;
        *(int *)arg = kbd_direct(t) ? CHI_KBDMODE_DIRECT : CHI_KBDMODE_TTY; return 0;
    case CHI_KDSETMODE:                            /* a graphics program takes over the display */
        if (arg != CHI_KD_TEXT && arg != CHI_KD_GRAPHICS) return -EINVAL;
        vt_set_graphics(arg == CHI_KD_GRAPHICS); return 0;
    case CHI_KDGETMODE:
        if (!uwok(arg, 4)) return -EFAULT;
        *(int *)arg = vt_graphics(); return 0;
    case 0x540f: /* TIOCGPGRP */
        if (!uwok(arg, sizeof(int))) return -EFAULT;
        *(int *)arg = t->foreground;
        return 0;
    case 0x5410: /* TIOCSPGRP */
        if (!uok(arg, sizeof(int))) return -EFAULT;
        if (cur->ctty != minor + 1) return -ENOTTY;
        for (int i = 0; i < NPROC; i++) {
            struct proc *p = &ptable[i];
            if (p->state != P_UNUSED && p->ctty == cur->ctty && p->pgid == *(int *)arg) {
                t->foreground = p->pgid;
                return 0;
            }
        }
        return -EPERM;
    }
    if (minor < 1 || minor >= NTTY) return -ENOTTY;
    switch (cmd) {
    case 0x4b44: /* KDGKBMODE */
        if (!uwok(arg, sizeof(int))) return -EFAULT;
        *(int *)arg = kbd_direct(t) ? 0 : t->linux_kbdmode;
        return 0;
    case 0x4b45: /* KDSKBMODE */
        if (arg > 4) return -EINVAL;
        t->linux_kbdmode = arg;
        return 0;
    case 0x4b51: /* KDSKBMUTE */
        t->muted = !!arg;
        return 0;
    case 0x5601: /* VT_GETMODE */
        if (!uwok(arg, sizeof t->vt_mode)) return -EFAULT;
        memcpy((void *)arg, &t->vt_mode, sizeof t->vt_mode);
        return 0;
    case 0x5602: /* VT_SETMODE */
        if (!uok(arg, sizeof t->vt_mode)) return -EFAULT;
        memcpy(&t->vt_mode, (void *)arg, sizeof t->vt_mode);
        return 0;
    case 0x5603: { /* VT_GETSTATE */
        uint16_t state[3] = { vt_active() + 1, 0, (1u << (VT_SCREENS + 1)) - 2 };
        if (!uwok(arg, sizeof state)) return -EFAULT;
        memcpy((void *)arg, state, sizeof state);
        return 0;
    }
    case 0x5606: /* VT_ACTIVATE */
        if (!arg || arg > VT_SCREENS) return -EINVAL;
        vt_switch(arg - 1);
        return 0;
    case 0x5607: /* VT_WAITACTIVE */
        if (!arg || arg > VT_SCREENS) return -EINVAL;
        while ((unsigned)vt_active() + 1 != arg) {
            if (proc_signal_pending()) return -EINTR;
            sleep_on((void *)&ticks);
        }
        return 0;
    case 0x5605: return arg <= 2 ? 0 : -EINVAL; /* VT_RELDISP */
    default: return -ENOTTY;
    }
}

int pty_open(struct file *f) {
    if (f->flags & O_PATH) return 0;
    if (f->node->dev == DEV_PTMX) {
        for (int i = 0; i < NPTY; i++) {
            if (pairs[i]) continue;
            char path[24];
            ksnprintf(path, sizeof path, "/dev/pts/%d", i);
            if (node_find(path)) continue;
            struct pty *p = kmalloc(sizeof *p);
            if (!p) return -ENOMEM;
            struct node *n = node_create(path, S_IFCHR | 0620);
            if (!n) { kfree(p); return -ENOMEM; }
            memset(p, 0, sizeof *p);
            n->dev = DEV_TTY;
            n->minor = f->pty_minor = NTTY + i;
            tty_defaults(&p->tty, n->minor);
            p->locked = p->master = 1;
            pairs[i] = p;
            return 0;
        }
        return -ENOSPC;
    }
    if (f->node->dev == DEV_TTY) {
        int m = tty_resolve(f->node->minor);
        if (m >= NTTY) {
            struct pty *p = pairs[m - NTTY];
            if (!p || !p->master || p->locked) return -EIO;
            f->pty_minor = m;
            if (!(f->flags & O_NOCTTY) && !cur->ctty && cur->sid == cur->pid && !p->tty.leader) {
                cur->ctty = m + 1;
                p->tty.leader = cur->pid;
                p->tty.foreground = cur->pgid;
            }
            p->slaves++;
            p->slave_closed = 0;
        }
    }
    return 0;
}

void pty_close(struct file *f) {
    if (!f->pty_minor) return;
    int i = f->pty_minor - NTTY;
    struct pty *p = pairs[i];
    if (f->node->dev == DEV_PTMX) {
        p->master = 0;
        char path[24];
        ksnprintf(path, sizeof path, "/dev/pts/%d", i);
        struct node *n = node_find(path);
        if (n && n->dev == DEV_TTY && n->minor == f->pty_minor) node_unlink(n);
        for (int j = 0; j < NPROC; j++) {
            struct proc *q = &ptable[j];
            if (q->ctty != f->pty_minor + 1) continue;
            q->ctty = 0;
            if (q->pid == p->tty.leader) proc_signal(q, 1);
        }
        wakeup(&p->tty);
    } else if (!--p->slaves) p->slave_closed = 1;
    wakeup(p);
    if (!p->master && !p->slaves) { pairs[i] = 0; kfree(p); }
}

int pty_master_ready(struct file *f) {
    struct pty *p = pairs[f->pty_minor - NTTY];
    return p->head != p->tail || p->slave_closed;
}

ssize_t pty_master_read(struct file *f, void *buf, size_t n) {
    struct pty *p = pairs[f->pty_minor - NTTY];
    if (!n) return 0;
    while (!pty_master_ready(f)) {
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        if (proc_signal_pending()) return -EINTR;
        sleep_on(p);
    }
    size_t i = 0;
    while (i < n && p->tail != p->head) ((char *)buf)[i++] = p->output[p->tail++ % sizeof p->output];
    wakeup(p);
    return i ? (ssize_t)i : -EIO;
}

ssize_t pty_master_write(struct file *f, const void *buf, size_t n) {
    for (size_t i = 0; i < n; i++) tty_rx(f->pty_minor, ((const uint8_t *)buf)[i]);
    return n;
}

long pty_master_ioctl(struct file *f, unsigned long cmd, uintptr_t arg) {
    if (!f->pty_minor) return -EBADF;
    int i = f->pty_minor - NTTY;
    switch ((uint32_t)cmd) {
    case 0x80045430: /* TIOCGPTN */
        if (!uwok(arg, sizeof(int))) return -EFAULT;
        *(int *)arg = i;
        return 0;
    case 0x40045431: /* TIOCSPTLCK */
        if (!uok(arg, sizeof(int))) return -EFAULT;
        pairs[i]->locked = *(int *)arg != 0;
        return 0;
    default: return tty_ioctl(f->pty_minor, cmd, arg);
    }
}
