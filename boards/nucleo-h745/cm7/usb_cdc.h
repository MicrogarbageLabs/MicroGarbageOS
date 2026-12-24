/* ============================================================
 *  usb_cdc.h — a USB serial port on the Nucleo's user USB (CN13): a
 *  CDC ACM device, which Linux shows as /dev/ttyACMn and Windows as a
 *  COM port, with no driver to install.
 *
 *  Full speed, on the H745's USB2 OTG_FS core and its internal PHY,
 *  clocked by the HSI48, which the CRS keeps trimmed to the host's
 *  start-of-frame packets. The USB ID is pid.codes's test ID
 *  (1209:0001), which is only for testing on your own desk.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef BOARD_USB_CDC_H
#define BOARD_USB_CDC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The clock, the transceiver and the core, then it connects to the
 * host. NULL, or why it couldn't. */
const char *usb_cdc_init(void);

/* Whether a terminal has the port open: the host configured the device
 * and set DTR, which terminals (PuTTY included) do when they open it. */
bool usb_cdc_open(void);

/* Queues bytes for the host, and never waits: what doesn't fit, or
 * what's written while no terminal has the port open, is dropped. */
void usb_cdc_write(const char *data, size_t len);

/* How many bytes usb_cdc_write can take right now without dropping any. */
size_t usb_cdc_tx_room(void);

/* A byte from the host, or -1 if none has come. */
int usb_cdc_getc(void);

typedef struct {
    bool     configured;     /* the host set configuration 1 */
    bool     dtr;
    uint32_t baud;           /* what the terminal set; the link ignores it */
    uint32_t resets;         /* bus resets seen */
    uint32_t crs_isr;        /* the CRS's status: SYNCOKF [0] once it trims */
} UsbCdcStatus;
UsbCdcStatus usb_cdc_status(void);

void OTG_FS_IRQHandler(void);

#endif /* BOARD_USB_CDC_H */
