/* ============================================================
 *  vm_console.c — see vm_console.h.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "vm_console.h"
#include "usb_cdc.h"
#include "vm/host_platform.h"

#include <stdint.h>

enum { WAIT_MS = 50 };

/* Queues all of data, waiting for room; false if the port closed or
 * the host stopped reading for WAIT_MS. */
static bool send(const char *data, size_t len) {
    uint32_t start = host_platform_monotonic_ms(NULL);
    while (len) {
        if (!usb_cdc_open()) return false;
        size_t room = usb_cdc_tx_room();
        if (!room) {
            if (host_platform_monotonic_ms(NULL) - start > WAIT_MS) return false;
            __asm__ volatile("wfi");       /* each packet sent wakes it */
            continue;
        }
        if (room > len) room = len;
        usb_cdc_write(data, room);
        data += room;
        len -= room;
        start = host_platform_monotonic_ms(NULL);
    }
    return true;
}

static int console_read(VmHostTransport *t, void *buf, unsigned cap) {
    (void)t;
    unsigned char *out = buf;
    unsigned n = 0;
    int c;
    while (n < cap && (c = usb_cdc_getc()) >= 0) out[n++] = (unsigned char)c;
    return (int)n;
}

/* Reports every byte written, even the ones dropped: a guest has no use
 * for a short count from a terminal nobody's watching. A \n that comes
 * after a \r already (the shell writes \r\n) stays as it is. */
static char g_last;

static int console_write(VmHostTransport *t, const void *buf, unsigned n) {
    (void)t;
    const char *p = buf, *run = p, *end = p + n;
    bool ok = true;
    for (; p < end && ok; p++) {
        char prev = p > (const char *)buf ? p[-1] : g_last;
        if (*p != '\n' || prev == '\r') continue;
        ok = send(run, (size_t)(p - run)) && send("\r\n", 2);
        run = p + 1;
    }
    if (ok && run < end) send(run, (size_t)(end - run));
    if (n) g_last = ((const char *)buf)[n - 1];
    return (int)n;
}

static int console_flush(VmHostTransport *t) { (void)t; return 0; }

/* The terminal at the far end does its own line discipline: the
 * guests get bytes as they're typed already. */
static int console_set_raw(VmHostTransport *t, bool enable) { (void)t; (void)enable; return 0; }

static VmHostTransport g_usb = {
    .read_nonblock = console_read,
    .write         = console_write,
    .flush         = console_flush,
    .set_raw       = console_set_raw,
    .close         = 0,
    .is_terminal   = true,
    .ctx           = 0,
};

VmHostTransport *vm_console_usb(void) { return &g_usb; }
