/* PS/2 keyboard (i8042), scancode set 1 (the controller translates for us).  Key -> character
 * translation is shared with other keyboards: see kernel/kbd.c. */
#include "kernel.h"
#include "drivers/x86io.h"

#define KBD_DATA 0x60
#define KBD_STAT 0x64

static int ext;
static unsigned mouse_pos, buttons;
static uint8_t packet[3];
static int awaiting_ack;

static void mouse_byte(uint8_t byte) {
    if (awaiting_ack) {
        if (byte == 0xfa) awaiting_ack = 0;
        return;
    }
    if (!mouse_pos && !(byte & 8)) return;
    packet[mouse_pos++] = byte;
    if (mouse_pos != 3) return;
    mouse_pos = 0;
    unsigned status = packet[0];
    if (!(status & 0x40)) input_rel(0, (int)packet[1] - ((status & 0x10) ? 256 : 0));
    if (!(status & 0x80)) input_rel(1, ((status & 0x20) ? 256 : 0) - (int)packet[2]);
    for (unsigned i = 0; i < 3; i++)
        if ((status ^ buttons) & (1u << i)) input_btn(i, status & (1u << i));
    buttons = status & 7;
}

static void drain(void) {
    for (int n = 0; n < 64; n++) {
        uint8_t st = inb(KBD_STAT);
        if (!(st & 1)) return;
        uint8_t sc = inb(KBD_DATA);
        if (st & 0x20) { mouse_byte(sc); continue; }
        if (sc == 0xE0) { ext = 1; continue; }
        if (sc == 0xE1 || sc == 0xFA || sc == 0xFE) { ext = 0; continue; }                      /* pause / ack / resend (0xAA is left-Shift release: keep it) */
        kbd_scancode(sc & 0x7F, sc & 0x80, ext);
        ext = 0;
    }
}
static void irq(unsigned n) { drain(); }

static void kbc_wait(void) { for (int i = 0; i < 100000 && (inb(KBD_STAT) & 2); i++) { } }

static int probe(void) { return inb(KBD_STAT) == 0xFF ? -1 : 0; }      /* floating bus: no controller */
static int init(void) {
    for (int i = 0; i < 16 && (inb(KBD_STAT) & 1); i++) inb(KBD_DATA);  /* flush */
    kbc_wait(); outb(KBD_STAT, 0xAE);                                   /* enable first port */
    kbc_wait(); outb(KBD_STAT, 0xA8);                                   /* enable auxiliary port */
    kbc_wait(); outb(KBD_STAT, 0x20);                                   /* read config byte */
    for (int i = 0; i < 100000 && !(inb(KBD_STAT) & 1); i++) { }
    uint8_t cfg = inb(KBD_DATA);
    int aux = !(cfg & 0x20) && irq_register(12, irq) == 0;
    if (aux) cfg |= 2;
    cfg |= 0x01 | 0x40;                                                 /* IRQ1 on, set-1 translation */
    cfg &= ~0x10;                                                       /* clock enabled */
    kbc_wait(); outb(KBD_STAT, 0x60);
    kbc_wait(); outb(KBD_DATA, cfg);
    kbc_wait(); outb(KBD_DATA, 0xF4);                                   /* keyboard: enable scanning */
    if (aux) {
        awaiting_ack = 1;
        kbc_wait(); outb(KBD_STAT, 0xD4);
        kbc_wait(); outb(KBD_DATA, 0xF4);
        outb(0xA1, inb(0xA1) & ~0x10);
        outb(0x21, inb(0x21) & ~0x04);
    }
    if (irq_register(1, irq)) return -1;
    outb(0x21, inb(0x21) & ~0x02);                                      /* unmask IRQ1 on the master PIC */
    return 0;
}
static struct kdriver drv = { "ps2-kbd", "i8042 PS/2 keyboard", DRV_INPUT, 10, probe, init, drain, 0 };
KDRIVER(drv);
