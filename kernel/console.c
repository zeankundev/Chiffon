/* Console fan-out + boot log.  See include/console.h. */
#include "kernel.h"

static char klog[KLOG_SIZE];
static size_t klog_len;                      /* total bytes ever written (ring: last KLOG_SIZE kept) */
static size_t klog_cleared;
static struct console *consoles;

void console_putc(int c) {
    klog[klog_len++ % KLOG_SIZE] = (char)c;
    board_console_putc(c);                   /* the board's serial port is always console #0 */
    for (struct console *cn = consoles; cn; cn = cn->next) cn->write(c);
}

void console_serial_putc(int c) {
    board_console_putc(c);
    for (struct console *cn = consoles; cn; cn = cn->next) if (!cn->screen) cn->write(c);
}

void console_register(struct console *c) {
    c->next = 0;
    struct console **pp = &consoles;
    while (*pp) pp = &(*pp)->next;
    *pp = c;
    size_t n = klog_len < KLOG_SIZE ? klog_len : KLOG_SIZE, start = klog_len - n;    /* replay the boot log */
    for (size_t i = 0; i < n; i++) c->write(klog[(start + i) % KLOG_SIZE]);
}

void console_flush(void) {
    for (struct console *cn = consoles; cn; cn = cn->next) if (cn->flush) cn->flush();
}

size_t console_log_read(void *buf, size_t len, size_t offset, int newest) {
    size_t count = klog_len - klog_cleared;
    if (count > KLOG_SIZE) count = KLOG_SIZE;
    if (!buf) return count;
    if (offset >= count) return 0;
    if (len > count - offset) len = count - offset;
    size_t start = newest ? klog_len - len : klog_len - count + offset;
    for (size_t i = 0; i < len; i++) ((char *)buf)[i] = klog[(start + i) % KLOG_SIZE];
    return len;
}

void console_log_clear(void) {
    klog_cleared = klog_len;
}
