#ifndef CHI_TINY   /* headless tiny profile: this driver is left out (see include/kernel.h) */
/* Independent virtio-mmio keyboard and mouse queues, polled by the timer. */
#include "kernel.h"

#define VIRTIO_BASE 0x0a000000UL
#define VIRTIO_STEP 0x200
#define N 16
#define DSB() __asm__ volatile("dsb sy" ::: "memory")

struct ev { uint16_t type, code; uint32_t value; };
struct input_device {
    uint8_t vq[8192] __attribute__((aligned(4096)));
    struct ev events[N] __attribute__((aligned(16)));
    volatile uint32_t *regs;
    uint16_t avail_idx, last_used;
    int ready;
};
static struct input_device devices[2];
static unsigned count;

static inline uint32_t rd(struct input_device *dev, uint32_t off) { return dev->regs[off / 4]; }
static inline void wr(struct input_device *dev, uint32_t off, uint32_t v) { dev->regs[off / 4] = v; }

static int probe(void) {
    if (arch_map_device(VIRTIO_BASE, 32 * VIRTIO_STEP)) return -1;
    for (int i = 0; i < 32 && count < 2; i++) {
        volatile uint32_t *b = (volatile uint32_t *)P2V(VIRTIO_BASE + i * VIRTIO_STEP);
        if (b[0] == 0x74726976 && b[2] == 18) devices[count++].regs = b;      /* "virt", device id 18 = input */
    }
    return count ? 0 : -1;
}

static void post(struct input_device *dev, int id) {
    volatile uint16_t *avail = (volatile uint16_t *)(dev->vq + N * 16);
    avail[2 + (dev->avail_idx % N)] = id;
    DSB();
    avail[1] = ++dev->avail_idx;
    DSB();
    wr(dev, 0x50, 0);                                                          /* notify queue 0 */
}

static int setup(struct input_device *dev) {
    uint32_t ver = rd(dev, 4);
    wr(dev, 0x70, 0); wr(dev, 0x70, 1); wr(dev, 0x70, 3);                                /* reset, ACKNOWLEDGE, DRIVER */
    uint64_t q = V2P((uintptr_t)dev->vq);
    if (ver == 1) {                                                       /* legacy */
        wr(dev, 0x20, 0); wr(dev, 0x28, 4096); wr(dev, 0x30, 0);
        if (rd(dev, 0x34) < N) return -1;
        wr(dev, 0x38, N); wr(dev, 0x3c, 4096); wr(dev, 0x40, q >> 12);
    } else {                                                              /* modern */
        wr(dev, 0x24, 0); wr(dev, 0x20, 0); wr(dev, 0x24, 1); wr(dev, 0x20, 1);               /* VIRTIO_F_VERSION_1 */
        wr(dev, 0x70, 0xB);
        if (!(rd(dev, 0x70) & 8)) return -1;
        wr(dev, 0x30, 0);
        if (rd(dev, 0x34) < N) return -1;
        wr(dev, 0x38, N);
        uint64_t avail = q + N * 16, used = q + 4096;
        wr(dev, 0x80, (uint32_t)q);     wr(dev, 0x84, q >> 32);
        wr(dev, 0x90, (uint32_t)avail); wr(dev, 0x94, avail >> 32);
        wr(dev, 0xA0, (uint32_t)used);  wr(dev, 0xA4, used >> 32);
        wr(dev, 0x44, 1);
    }
    volatile struct { uint64_t addr; uint32_t len; uint16_t flags, next; } *d = (void *)dev->vq;
    for (int i = 0; i < N; i++) {                                         /* N device-writable 8-byte buffers */
        d[i].addr = V2P((uintptr_t)&dev->events[i]); d[i].len = sizeof(struct ev); d[i].flags = 2; d[i].next = 0;
    }
    wr(dev, 0x70, rd(dev, 0x70) | 4);                                               /* DRIVER_OK */
    for (int i = 0; i < N; i++) post(dev, i);
    return 0;
}

/* Linux evdev code -> (scancode-set-1 code, extended) for keys outside 1..88 */
static int ext_key(unsigned code, unsigned char *sc) {
    switch (code) {
    case 96: *sc = 0x1C; return 1;   case 97: *sc = 0x1D; return 1;   case 98: *sc = 0x35; return 1;
    case 100: *sc = 0x38; return 1;  case 102: *sc = 0x47; return 1;  case 103: *sc = 0x48; return 1;
    case 104: *sc = 0x49; return 1;  case 105: *sc = 0x4B; return 1;  case 106: *sc = 0x4D; return 1;
    case 107: *sc = 0x4F; return 1;  case 108: *sc = 0x50; return 1;  case 109: *sc = 0x51; return 1;
    case 110: *sc = 0x52; return 1;  case 111: *sc = 0x53; return 1;
    }
    return 0;
}

static void poll_device(struct input_device *dev) {
    volatile uint16_t *used = (volatile uint16_t *)(dev->vq + 4096);
    while (dev->last_used != used[1]) {
        DSB();
        volatile uint32_t *e = (volatile uint32_t *)(dev->vq + 4096 + 4 + 8 * (dev->last_used % N));
        uint32_t id = e[0] % N;
        struct ev ev = dev->events[id];
        if (ev.type == 2 && ev.code < 2) input_rel(ev.code, (int32_t)ev.value);
        else if (ev.type == 1 && ev.code >= 0x110 && ev.code <= 0x112)
            input_btn(ev.code - 0x110, ev.value != 0);
        else if (ev.type == 1) {                                               /* EV_KEY: value 0 up, 1 down, 2 repeat */
            unsigned char sc;
            if (ev.code >= 1 && ev.code <= 88) kbd_scancode(ev.code, ev.value == 0, 0);
            else if (ext_key(ev.code, &sc)) kbd_scancode(sc, ev.value == 0, 1);
        }
        dev->last_used++;
        post(dev, id);                                                         /* hand the buffer back */
    }
    if (rd(dev, 0x60)) wr(dev, 0x64, rd(dev, 0x60));                                     /* ack the (unused) interrupt line */
}

static int init(void) {
    int ready = 0;
    for (unsigned i = 0; i < count; i++) {
        devices[i].ready = setup(&devices[i]) == 0;
        ready += devices[i].ready;
    }
    return ready ? 0 : -1;
}

static void poll(void) {
    for (unsigned i = 0; i < count; i++)
        if (devices[i].ready) poll_device(&devices[i]);
}

static struct kdriver drv = { "virtio-kbd", "virtio-input keyboard (virtio-mmio, polled)", DRV_INPUT, 10, probe, init, poll, 0 };
KDRIVER(drv);
#endif
