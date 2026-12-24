/* Kaizen's own end of the USB cable on an X-E2 4.11, with Fuji's software paused.
 * It takes over the connection Fuji already set up, between two commands, and answers the same
 * vendor requests, so host tools and the open session carry on. Nothing is reset. Packets from
 * the host are read one at a time; data to the host goes by DMA straight from RAM, as Fuji does
 * it (words written to the bulk port by hand arrive as an empty packet). All of it is polled. */
#include "machine.h"

#ifdef KZ_XE2_EMULATOR
// No USB host in the stock-card rehearsal. Use its zeroed scratch page.
#define USB16(o) (*(volatile uint16_t *)(0x40620000u + (o)))
#define USB32(o) (*(volatile uint32_t *)(0x40620000u + (o)))
#else
#define USB16(o) (*(volatile uint16_t *)(0xfff54000u + (o)))
#define USB32(o) (*(volatile uint32_t *)(0xfff54000u + (o)))
#endif
enum { LINK_PACKET = 512, LINK_BUFFER = 4096 + 64, LINK_ADVERTISED = 4096 };
enum {  /* the first byte of the 12-byte vendor request */
    LINK_RECLAIM = 0x1d, LINK_OPEN = 0xc0, LINK_PING = 0xc2, LINK_CLOSE = 0xc4,
    LINK_COMMAND = 0xd0, LINK_REPLY = 0xd1, LINK_WRITE = 0xe0, LINK_READ = 0xe1,
};
struct link {
    uint8_t in[LINK_BUFFER] __attribute__((aligned(4)));    /* one command from the host */
    uint8_t out[LINK_BUFFER] __attribute__((aligned(4)));
    uint32_t want, got;             /* bytes of the command announced and received */
    uint8_t *into;                  /* bulk write: where the rest goes, once its address came */
    uint32_t ready;                 /* reply bytes waiting in `out` for the host to ask */
    uint32_t asked;                 /* bytes the host asked for and has not been given */
    bool sending, dma;              /* a transfer to the host is under way; by DMA, or empty */
    bool bulk_write, ep0_out;
    bool busy, copying;             /* a command, or a bulk read, is being carried out */
    uint16_t session;
    uint32_t commands, packets_in, sent, stalls, last_setup[2];
};

static void link_ack(uint16_t low, uint16_t middle, uint16_t high)
{
    USB16(0x54) = (uint16_t)~low;
    USB16(0x58) = (uint16_t)~middle;
    USB16(0x5c) = (uint16_t)~high;
}

/* The controller's interrupt stays off meanwhile: Kaizen looks for itself. */
enum { LINK_IRQ = 84 };
#define LINK_IRQ_PENDING REG(0xfffb30e0u + LINK_IRQ / 32 * 4)
static void link_irq(bool on)
{
    ((void (*)(uint32_t core, uint32_t line))(on ? 0x432a8 : 0x43308))(0, LINK_IRQ);
}

/* Is Fuji between two exchanges? Its interrupt handler masks everything until its task has seen to
 * an event, and what the masks let through is still to be handled. Interrupts must be off. */
static bool link_quiet(void)
{
    uint16_t low = USB16(0x40), middle = USB16(0x44), high = USB16(0x48);
    return !(low == 0xffff && middle == 0xffff && high == 0xffff) &&
           !((USB16(0x2c) & ~low) | (USB16(0x30) & ~middle) | (USB16(0x34) & ~high));
}

static void link_fetch(uint32_t fifo, uint8_t *to, uint32_t bytes)
{
    while (bytes) {
        uint32_t word = USB32(fifo), n = bytes < 4 ? bytes : 4;
        for (uint32_t i = 0; i < n; i++)
            *to++ = (uint8_t)(word >> 8 * i);
        bytes -= n;
    }
}

/* An empty packet. Port 0: control, 1: bulk to the host. */
static void link_empty(uint32_t port)
{
    USB32(0x111c) = 0x10;
    USB16(0x88) = (uint16_t)(1u << port);
}

/* The DMA channel Fuji uses towards the host. It reads RAM, not the caches. */
#define DMA(o) REG(0xfff55800u + (o))
static void link_dma_stop(void)
{
    DMA(0x0c) = 1;
    DMA(0x04) = 0x10000;
    DMA(0x04) &= ~1u;
    for (int i = 0; DMA(0x10) & 7 && i < 100000; i++) {}
    DMA(0x44) = 1;
    USB16(0x70) &= (uint16_t)~2u;
}

static void link_send(struct link *l, uint32_t from, uint32_t bytes)
{
    link_ack(8, 0, 0x40);                   /* what an earlier transfer left set */
    l->sending = true;
    l->dma = bytes != 0;
    if (!bytes) {
        link_empty(1);
        return;
    }
    barrier();
    DMA(0x04) = 0x10000;
    DMA(0x20) = (DMA(0x20) & ~0x10703000u) | 0x80401000u;
    DMA(0x24) = from & 0x3ffffffc;
    DMA(0x28) = (bytes + 63) & ~63u;
    DMA(0x0c) = 1;
    DMA(0x44) = 1;
    DMA(0x04) |= 1;
    USB32(0x1114) = 0x101;
    for (uint32_t t = TIMER; TIMER == t || TIMER == t + 1;) {}     /* Fuji waits 1 us here */
    USB16(0x70) |= 2;
    USB16(0x80) = 0x10;
    USB16(0x80) = 0x20;
    USB32(0x1124) = bytes;
    USB32(0x1108) = (USB32(0x1108) & ~0x10u) | 1;
    USB32(0x110c) = 1;
}

/* `out` as the DMA and the program that fills it see it, past the cache. */
#define LINK_OUT(l) ((uint8_t *)((uint32_t)(l)->out | 0x40000000u))
static void link_send_copy(struct link *l, uint32_t from, uint32_t bytes);

/* An address the host may read in bulk: any aligned RAM directly, anything else via `out`. */
static void link_read(struct link *l, uint32_t from, uint32_t bytes)
{
    if (!(from & 3) && from < 0x80000000u && (from & 0x3fffffff) + bytes <= 0x10000000u) {
        ((void (*)(uint32_t))0x4263c)(0);   /* what this core has only in its cache */
        link_send(l, from, bytes);
    } else if (bytes <= LINK_BUFFER)
        link_send_copy(l, from, bytes);
    else
        link_send(l, 0, 0);                 /* refused */
}

/* Give the host the reply once both the reply and the request for it are there. */
static void link_match(struct link *l)
{
    if (l->ready && l->asked && !l->sending) {
        link_send(l, (uint32_t)l->out, l->ready < l->asked ? l->ready : l->asked);
        l->ready = l->asked = 0;
    }
}

static uint32_t link_be(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

static void link_vendor(struct link *l, const uint8_t *e)
{
    uint8_t *out = LINK_OUT(l);
    uint32_t offset = link_be(e + 2), size = link_be(e + 6);
    if (e[0] != LINK_OPEN && e[0] != LINK_RECLAIM)      /* Fuji gave the host this number */
        l->session = (uint16_t)(e[10] << 8 | e[11]);
    switch (e[0]) {
    case LINK_OPEN:
        out[0] = (uint8_t)l->session; out[1] = (uint8_t)(l->session >> 8);
        out[2] = out[3] = out[4] = out[5] = out[7] = 0;
        out[6] = LINK_ADVERTISED >> 8;
        l->want = l->got = 0;
        l->ready = l->asked = 8;
        break;
    case LINK_PING: case LINK_CLOSE:
        out[0] = (uint8_t)l->session; out[1] = (uint8_t)(l->session >> 8);
        l->ready = l->asked = 2;
        break;
    case LINK_RECLAIM:
        out[0] = 0x29; out[1] = 0;
        l->ready = l->asked = 2;
        break;
    case LINK_COMMAND:
        l->want = size <= LINK_BUFFER ? size : 0;
        l->got = l->ready = l->asked = 0;
        l->bulk_write = false;
        break;
    case LINK_REPLY:
        l->asked = size;
        break;
    case LINK_WRITE:    /* the first four bytes are the address for the rest */
        l->want = size;
        l->got = l->ready = l->asked = 0;
        l->bulk_write = true;
        break;
    case LINK_READ:     /* the offset is an address */
        link_read(l, offset, size);
        break;
    }
    link_match(l);
}

static void link_setup(struct link *l)
{
    uint32_t first = USB32(0x188), second = USB32(0x188), length = second >> 16;
    l->last_setup[0] = first;
    l->last_setup[1] = second;
    l->ep0_out = (first & 0xff) == 0x43 && length == 12;
    if (l->ep0_out) {                       /* let the 12 bytes in */
        USB16(0x004) &= (uint16_t)~4u;
        USB16(0x1ec) = 0;
    } else if ((first & 0xffff) == 0x0102 && !length) {     /* clear an endpoint's halt */
        uint32_t reg = (second & 0xff) == 0x82 ? 0x1f4 : (second & 0xff) == 1 ? 0x1f0 : 0;
        if (reg) {
            USB16(reg) = 1;
            USB16(reg) = 0;
        }
        link_empty(0);
    } else {
        l->stalls++;
        USB16(0x008) = 0x10;
    }
}

enum link_event { LINK_NOTHING, LINK_BUSY, LINK_GOT_COMMAND, LINK_LOST };

/* Move at most one packet each way. LINK_GOT_COMMAND: `in` holds a whole command.
 * LINK_LOST: the host reset the bus or the cable went; Fuji's software must deal with it. */
static enum link_event link_poll(struct link *l)
{
    uint32_t low = USB16(0x2c), middle = USB16(0x30), high = USB16(0x34);
    enum link_event event = LINK_NOTHING;

    if (high & 0x5000)
        return LINK_LOST;
    if (high & 2) {                         /* a control request finished */
        link_ack(2, 0, 2);
        event = LINK_BUSY;
    }
    if (low & 0x2000) {
        link_ack(0x2000, 0, 0);
        link_setup(l);
        event = LINK_BUSY;
    } else if (low & 1) {
        uint8_t e[64];
        uint32_t n = USB16(0x184);
        link_ack(1, 0, 0);
        USB16(0x004) |= 4;
        link_fetch(0x180, e, n < sizeof e ? n : sizeof e);
        link_empty(0);
        if (l->ep0_out && n == 12)
            link_vendor(l, e);
        l->ep0_out = false;
        event = LINK_BUSY;
    } else if (low & 2)
        link_ack(2, 0, 0);

    if (middle & 4)                         /* the host asked before there was anything */
        link_ack(0, 4, 0);

    if (l->sending) {
        event = LINK_BUSY;
        if (l->dma ? high & 0x40 : low & 8) {
            link_ack(8, 0, 0x40);
            if (l->dma) link_dma_stop();
            l->sending = false;
            l->sent++;
        }
    }

    if (low & 4 && l->got < l->want && !l->busy) {
        uint32_t n = USB16(0x194), room = l->want - l->got;
        uint8_t packet[LINK_PACKET] __attribute__((aligned(4))), *p = packet;
        USB16(0x004) |= 8;
        if (n > LINK_PACKET) n = LINK_PACKET;
        link_fetch(0x190, packet, n);
        USB16(0x004) &= (uint16_t)~8u;
        l->packets_in++;
        event = LINK_BUSY;
        if (n > room) n = room;
        if (l->bulk_write && !l->got) {
            l->into = (uint8_t *)(packet[0] | packet[1] << 8 | packet[2] << 16 | (uint32_t)packet[3] << 24);
            l->got = 4;
            p += 4;
            n -= 4;
        }
        if (l->bulk_write) {
            for (uint32_t i = 0; i < n; i++) *l->into++ = p[i];
            l->got += n;
        } else {
            for (uint32_t i = 0; i < n; i++) l->in[l->got++] = p[i];
            if (l->got == l->want)
                event = LINK_GOT_COMMAND;
        }
    }
    LINK_IRQ_PENDING = 1u << LINK_IRQ % 32;
    return event;
}

/* Put `bytes` of LINK_OUT before the host. */
static void link_reply(struct link *l, uint32_t bytes)
{
    l->ready = bytes;
    l->want = l->got = 0;
    link_match(l);
}

/* Between two exchanges with the host: nothing announced, on its way or owed. */
static bool link_idle(const struct link *l)
{
    return !l->sending && !l->ready && !l->asked && !l->want && !l->ep0_out;
}

/* Leave nothing behind that Fuji's interrupt handler would take for its own. */
static void link_leave(bool lost)
{
    if (!lost) {
        link_ack(2 | 8, 4, 2 | 0x40);
        LINK_IRQ_PENDING = 1u << LINK_IRQ % 32;
    }
    link_irq(true);
}
