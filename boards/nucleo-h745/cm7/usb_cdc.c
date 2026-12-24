/* ============================================================
 *  usb_cdc.c — see usb_cdc.h. The OTG core in device mode, without
 *  DMA: the CPU moves every packet through the core's FIFOs, from the
 *  interrupt. The init order follows ST's (RM0399, and its USB driver).
 *
 *  Endpoints: 0 control; 1 bulk IN and OUT (the data); 2 interrupt IN
 *  (CDC's notifications, which this never sends, but the class wants).
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "usb_cdc.h"
#include "board.h"
#include "h745.h"
#include "vm/host_platform.h"

#include <string.h>

enum { EP0_SIZE = 64, DATA_SIZE = 64, NOTIFY_SIZE = 16 };
enum { EP_DATA = 1, EP_NOTIFY = 2, EP_COUNT = 9 };   /* the core has 9 each way */

/* The core's 4 KB of FIFO RAM, in words: one receive FIFO for every OUT
 * endpoint, and a transmit FIFO for each IN one. */
enum { RX_WORDS = 128, TX0_WORDS = 64, TX1_WORDS = 128, TX2_WORDS = 16 };

/* ---- Descriptors -------------------------------------------------------- */

static const uint8_t k_device[18] = {
    18, 1,                  /* device */
    0x00, 0x02,             /* USB 2.0 */
    0x02, 0x00, 0x00,       /* class: communications */
    EP0_SIZE,
    0x09, 0x12, 0x01, 0x00, /* 1209:0001, pid.codes's test ID */
    0x00, 0x01,             /* device version 1.00 */
    1, 2, 3,                /* strings: maker, product, serial */
    1,                      /* configurations */
};

static const uint8_t k_config[67] = {
    9, 2, 67, 0, 2, 1, 0, 0x80, 50,  /* 2 interfaces, bus powered, 100 mA */
    /* Interface 0: communications, ACM, no AT command protocol (so
     * ModemManager leaves the port alone). */
    9, 4, 0, 0, 1, 0x02, 0x02, 0x00, 0,
    5, 0x24, 0x00, 0x10, 0x01,       /* CDC header, version 1.10 */
    5, 0x24, 0x01, 0x00, 1,          /* call management: data on interface 1 */
    4, 0x24, 0x02, 0x02,             /* ACM: line coding and control lines */
    5, 0x24, 0x06, 0, 1,             /* union: interface 0 controls 1 */
    7, 5, 0x80 | EP_NOTIFY, 3, NOTIFY_SIZE, 0, 16,
    /* Interface 1: data */
    9, 4, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 5, EP_DATA, 2, DATA_SIZE, 0, 0,
    7, 5, 0x80 | EP_DATA, 2, DATA_SIZE, 0, 0,
};

static uint8_t g_string[2 + 2 * 32];

/* A string descriptor, built in g_string; its length. */
static uint32_t make_string(uint8_t index) {
    char        serial[25];
    const char *s;
    if (index == 0) {                      /* the languages: US English */
        static const uint8_t langs[4] = { 4, 3, 0x09, 0x04 };
        memcpy(g_string, langs, sizeof langs);
        return sizeof langs;
    }
    if (index == 1) s = "Microgarbage OS";
    else if (index == 2) s = "Nucleo-H745ZI-Q console";
    else {                                 /* the chip's unique ID, in hex */
        static const char hex[] = "0123456789ABCDEF";
        for (int w = 0; w < 3; w++)
            for (int d = 0; d < 8; d++)
                serial[w * 8 + d] = hex[(UID_WORD(w) >> (28 - 4 * d)) & 0xFu];
        serial[24] = 0;
        s = serial;
    }
    uint32_t n = 0;
    for (; s[n] && n < 32; n++) {
        g_string[2 + 2 * n] = (uint8_t)s[n];
        g_string[3 + 2 * n] = 0;
    }
    g_string[0] = (uint8_t)(2 + 2 * n);
    g_string[1] = 3;
    return 2 + 2 * n;
}

/* ---- State ---------------------------------------------------------------- */

static enum { EP0_IDLE, EP0_DATA_IN, EP0_STATUS_OUT, EP0_DATA_OUT, EP0_STATUS_IN } g_stage;
static uint8_t  g_setup[8];
static uint8_t  g_ep0_out[EP0_SIZE];       /* a control write's data */
static uint32_t g_ep0_out_len;
static bool     g_zlp;                     /* a control read still owes a zero-length packet */
static uint8_t  g_config_value;
static uint8_t  g_line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 };   /* 115200 8N1 */
static volatile bool     g_configured, g_dtr;
static volatile uint32_t g_resets;

/* From the host: the interrupt writes rx_head, the program reads rx_tail.
 * Endpoint 1 OUT is only armed with room for a whole packet; otherwise
 * it NAKs the host until usb_cdc_getc makes room. */
static uint8_t           g_rx[512];
static volatile uint32_t g_rx_head, g_rx_tail;
static volatile bool     g_rx_paused;

/* To the host: the program writes tx_head, the interrupt reads tx_tail. */
static uint8_t           g_tx[2048];
static volatile uint32_t g_tx_head, g_tx_tail;
static volatile bool     g_tx_busy;

static uint32_t irq_save(void) {
    uint32_t primask;
    __asm__ volatile("mrs %0, primask\n cpsid i" : "=r"(primask) :: "memory");
    return primask;
}

static void irq_restore(uint32_t primask) {
    __asm__ volatile("msr primask, %0" :: "r"(primask) : "memory");
}

/* ---- FIFOs and endpoints ---------------------------------------------- */

/* Pops n bytes from the receive FIFO, keeping the first cap. */
static void fifo_read(uint8_t *dst, uint32_t n, uint32_t cap) {
    for (uint32_t i = 0; i < n; i += 4) {
        uint32_t w = OTG_FIFO(0);
        for (uint32_t k = 0; k < 4 && i + k < n; k++)
            if (i + k < cap) dst[i + k] = (uint8_t)(w >> (8 * k));
    }
}

static void fifo_write(uint32_t ep, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0; i < n; i += 4) {
        uint32_t w = 0;
        for (uint32_t k = 0; k < 4 && i + k < n; k++) w |= (uint32_t)src[i + k] << (8 * k);
        OTG_FIFO(ep) = w;
    }
}

/* Sends len bytes on an IN endpoint, all at once: the core splits them
 * into packets. Each endpoint's FIFO holds its largest transfer. */
static void ep_in_start(uint32_t ep, const uint8_t *data, uint32_t len, uint32_t mps) {
    uint32_t packets = len ? (len + mps - 1) / mps : 1;
    OTG_DIEPTSIZ(ep) = (packets << 19) | len;
    OTG_DIEPCTL(ep) |= OTG_EPCTL_EPENA | OTG_EPCTL_CNAK;
    fifo_write(ep, data, len);
}

/* Endpoint 0 OUT: room for 3 SETUPs (which the core takes even while the
 * endpoint is off), and when enable, a data or status packet too. */
static void ep0_out_arm(bool enable) {
    if (OTG_DOEPCTL(0) & OTG_EPCTL_EPENA) return;   /* already armed */
    OTG_DOEPTSIZ(0) = (3u << 29) | (1u << 19) | EP0_SIZE;
    if (enable) OTG_DOEPCTL(0) |= OTG_EPCTL_EPENA | OTG_EPCTL_CNAK;
}

static void data_out_arm(void) {
    OTG_DOEPTSIZ(EP_DATA) = (1u << 19) | DATA_SIZE;
    OTG_DOEPCTL(EP_DATA) |= OTG_EPCTL_EPENA | OTG_EPCTL_CNAK;
}

static uint32_t rx_room(void) {
    return (g_rx_tail - g_rx_head - 1u) % sizeof g_rx;
}

/* Starts the next IN packet, if there's data and none is in flight. Runs
 * in the interrupt, or with it masked. */
static void tx_kick(void) {
    if (g_tx_busy || !g_configured) return;
    uint32_t head = g_tx_head, tail = g_tx_tail, n = 0;
    uint8_t  packet[DATA_SIZE];
    while (tail != head && n < DATA_SIZE) {
        packet[n++] = g_tx[tail];
        tail = (tail + 1u) % sizeof g_tx;
    }
    if (!n) return;
    g_tx_tail = tail;
    g_tx_busy = true;
    ep_in_start(EP_DATA, packet, n, DATA_SIZE);
}

/* ---- Control transfers on endpoint 0 ------------------------------------ */

static void ep0_stall(void) {
    OTG_DIEPCTL(0) |= OTG_EPCTL_STALL;     /* the core clears it at the next SETUP */
    OTG_DOEPCTL(0) |= OTG_EPCTL_STALL;
    g_stage = EP0_IDLE;
    ep0_out_arm(false);
}

static void ep0_send(const uint8_t *data, uint32_t len, uint16_t asked) {
    if (len > asked) len = asked;
    g_zlp   = len && len < asked && len % EP0_SIZE == 0;
    g_stage = EP0_DATA_IN;
    ep_in_start(0, data, len, EP0_SIZE);
}

static void ep0_ack(void) {                /* the status stage: an empty IN */
    g_stage = EP0_STATUS_IN;
    ep_in_start(0, NULL, 0, EP0_SIZE);
}

static void set_configuration(uint8_t value) {
    g_config_value = value;
    if (value == 0) {
        g_configured = g_dtr = false;
        OTG_DIEPCTL(EP_DATA) &= ~OTG_EPCTL_USBAEP;
        OTG_DOEPCTL(EP_DATA) &= ~OTG_EPCTL_USBAEP;
        OTG_DIEPCTL(EP_NOTIFY) &= ~OTG_EPCTL_USBAEP;
        return;
    }
    OTG_DIEPCTL(EP_DATA) = OTG_EPCTL_USBAEP | (2u << 18) | (EP_DATA << 22) | OTG_EPCTL_SD0PID | DATA_SIZE;
    OTG_DOEPCTL(EP_DATA) = OTG_EPCTL_USBAEP | (2u << 18) | OTG_EPCTL_SD0PID | DATA_SIZE;
    OTG_DIEPCTL(EP_NOTIFY) = OTG_EPCTL_USBAEP | (3u << 18) | (EP_NOTIFY << 22) | OTG_EPCTL_SD0PID | NOTIFY_SIZE;
    OTG_DAINTMSK |= (1u << EP_DATA) | (1u << (16 + EP_DATA));
    g_rx_head = g_rx_tail = 0;
    g_tx_tail = g_tx_head;
    g_rx_paused = g_tx_busy = false;
    g_configured = true;
    data_out_arm();
}

static void handle_setup(void) {
    static const uint8_t zero[2] = { 0, 0 };
    uint8_t  type = g_setup[0], request = g_setup[1];
    uint16_t value  = (uint16_t)(g_setup[2] | g_setup[3] << 8);
    uint16_t length = (uint16_t)(g_setup[6] | g_setup[7] << 8);

    switch (type) {
    case 0x80:                             /* standard, device, to the host */
        if (request == 6) {                /* GET_DESCRIPTOR */
            uint8_t kind = (uint8_t)(value >> 8), index = (uint8_t)value;
            if (kind == 1) { ep0_send(k_device, sizeof k_device, length); return; }
            if (kind == 2) { ep0_send(k_config, sizeof k_config, length); return; }
            if (kind == 3 && index <= 3) { ep0_send(g_string, make_string(index), length); return; }
            break;                         /* others (the qualifier: full speed only): stall */
        }
        if (request == 0) { ep0_send(zero, 2, length); return; }              /* GET_STATUS */
        if (request == 8) { ep0_send(&g_config_value, 1, length); return; }   /* GET_CONFIGURATION */
        break;
    case 0x81: case 0x82:                  /* interface or endpoint, to the host */
        if (request == 0) { ep0_send(zero, 2, length); return; }              /* GET_STATUS */
        if (request == 10) { ep0_send(zero, 1, length); return; }             /* GET_INTERFACE */
        break;
    case 0x00:                             /* standard, device, from the host */
        if (request == 5) {                /* SET_ADDRESS: the core applies it after the status stage */
            OTG_DCFG = (OTG_DCFG & ~(0x7Fu << 4)) | ((value & 0x7Fu) << 4);
            { ep0_ack(); return; }
        }
        if (request == 9 && value <= 1) {  /* SET_CONFIGURATION */
            set_configuration((uint8_t)value);
            { ep0_ack(); return; }
        }
        break;
    case 0x01:                             /* SET_INTERFACE, alternate 0 */
        if (request == 11 && value == 0) { ep0_ack(); return; }
        break;
    case 0x02:                             /* CLEAR_FEATURE (ENDPOINT_HALT): nothing halts */
        if (request == 1) { ep0_ack(); return; }
        break;
    case 0x21:                             /* CDC, interface, from the host */
        if (request == 0x20 && length == sizeof g_line_coding) {        /* SET_LINE_CODING */
            g_stage = EP0_DATA_OUT;
            g_ep0_out_len = 0;
            ep0_out_arm(true);
            return;
        }
        if (request == 0x22) {             /* SET_CONTROL_LINE_STATE: DTR [0], RTS [1] */
            g_dtr = value & 1u;
            { ep0_ack(); return; }
        }
        if (request == 0x23) { ep0_ack(); return; }                          /* SEND_BREAK */
        break;
    case 0xA1:                             /* CDC, interface, to the host */
        if (request == 0x21) { ep0_send(g_line_coding, sizeof g_line_coding, length); return; }
        break;
    }
    ep0_stall();
}

static void ep0_in_done(void) {
    if (g_stage == EP0_DATA_IN) {
        if (g_zlp) {
            g_zlp = false;
            ep_in_start(0, NULL, 0, EP0_SIZE);
            return;
        }
        g_stage = EP0_STATUS_OUT;          /* the host's empty OUT, next */
        ep0_out_arm(true);
    } else if (g_stage == EP0_STATUS_IN) {
        g_stage = EP0_IDLE;
        ep0_out_arm(false);
    }
}

static void ep0_out_done(void) {
    if (g_stage == EP0_DATA_OUT) {
        if (g_ep0_out_len >= sizeof g_line_coding)
            memcpy(g_line_coding, g_ep0_out, sizeof g_line_coding);
        ep0_ack();
    } else if (g_stage == EP0_STATUS_OUT) {
        g_stage = EP0_IDLE;
        ep0_out_arm(false);
    }
}

/* ---- The interrupt ---------------------------------------------------- */

static void flush_tx_fifos(void) {
    OTG_GRSTCTL = OTG_GRSTCTL_TXFFLSH | (0x10u << 6);   /* all of them */
    for (uint32_t i = 0; i < 100000u && (OTG_GRSTCTL & OTG_GRSTCTL_TXFFLSH); i++) {}
}

static void bus_reset(void) {
    OTG_DCTL &= ~1u;                       /* RWUSIG */
    flush_tx_fifos();
    for (uint32_t ep = 0; ep < EP_COUNT; ep++) {
        OTG_DIEPINT(ep) = 0xFB7Fu;
        OTG_DOEPINT(ep) = 0xFB7Fu;
        OTG_DIEPCTL(ep) &= ~OTG_EPCTL_STALL;
        OTG_DOEPCTL(ep) = (OTG_DOEPCTL(ep) & ~OTG_EPCTL_STALL) | OTG_EPCTL_SNAK;
    }
    OTG_DAINTMSK = (1u << 0) | (1u << 16);
    OTG_DIEPMSK  = OTG_EPINT_XFRC;
    OTG_DOEPMSK  = OTG_EPINT_XFRC | OTG_DOEPINT_STUP;
    OTG_DCFG &= ~(0x7Fu << 4);             /* address 0 */
    g_configured = g_dtr = false;
    g_config_value = 0;
    g_stage = EP0_IDLE;
    g_tx_busy = false;
    g_resets++;
    ep0_out_arm(false);
}

static void enumeration_done(void) {
    OTG_DIEPCTL(0) &= ~0x7FFu;             /* MPSIZ 0: 64-byte packets */
    OTG_DCTL |= 1u << 8;                   /* CGINAK */
    OTG_GUSBCFG = (OTG_GUSBCFG & ~(0xFu << 10)) | (6u << 10);   /* TRDT for AHB >= 32 MHz */
}

static void rx_pop(void) {
    uint32_t st = OTG_GRXSTSP;
    uint32_t ep = st & 0xFu, n = (st >> 4) & 0x7FFu, kind = (st >> 17) & 0xFu;
    if (kind == 6) {                       /* a SETUP's 8 bytes */
        fifo_read(g_setup, n, sizeof g_setup);
    } else if (kind == 2) {                /* an OUT packet */
        uint8_t packet[64];
        fifo_read(packet, n, sizeof packet);
        if (n > sizeof packet) n = sizeof packet;
        if (ep == 0) {
            uint32_t take = n < sizeof g_ep0_out - g_ep0_out_len ? n : sizeof g_ep0_out - g_ep0_out_len;
            memcpy(g_ep0_out + g_ep0_out_len, packet, take);
            g_ep0_out_len += take;
        } else if (ep == EP_DATA) {
            uint32_t head = g_rx_head;
            for (uint32_t i = 0; i < n && rx_room(); i++) {
                g_rx[head] = packet[i];
                head = (head + 1u) % sizeof g_rx;
                g_rx_head = head;
            }
        }
    }                                      /* the rest carry no data */
}

void OTG_FS_IRQHandler(void) {
    uint32_t sts = OTG_GINTSTS & OTG_GINTMSK;

    if (sts & OTG_GINT_RXFLVL) {
        OTG_GINTMSK &= ~OTG_GINT_RXFLVL;
        while (OTG_GINTSTS & OTG_GINT_RXFLVL) rx_pop();
        OTG_GINTMSK |= OTG_GINT_RXFLVL;
    }
    if (sts & OTG_GINT_OEPINT) {
        uint32_t daint = OTG_DAINT & OTG_DAINTMSK;
        if (daint & (1u << 16)) {
            uint32_t f = OTG_DOEPINT(0);
            OTG_DOEPINT(0) = f;
            if (f & OTG_EPINT_XFRC) ep0_out_done();     /* before a SETUP that follows it */
            if (f & OTG_DOEPINT_STUP) handle_setup();
        }
        if (daint & (1u << (16 + EP_DATA))) {
            uint32_t f = OTG_DOEPINT(EP_DATA);
            OTG_DOEPINT(EP_DATA) = f;
            if (f & OTG_EPINT_XFRC) {
                if (rx_room() >= DATA_SIZE) data_out_arm();
                else g_rx_paused = true;
            }
        }
    }
    if (sts & OTG_GINT_IEPINT) {
        uint32_t daint = OTG_DAINT & OTG_DAINTMSK;
        if (daint & (1u << 0)) {
            uint32_t f = OTG_DIEPINT(0);
            OTG_DIEPINT(0) = f & 0xFB7Fu;
            if (f & OTG_EPINT_XFRC) ep0_in_done();
        }
        if (daint & (1u << EP_DATA)) {
            uint32_t f = OTG_DIEPINT(EP_DATA);
            OTG_DIEPINT(EP_DATA) = f & 0xFB7Fu;
            if (f & OTG_EPINT_XFRC) {
                g_tx_busy = false;
                tx_kick();
            }
        }
    }
    if (sts & OTG_GINT_USBRST) {
        OTG_GINTSTS = OTG_GINT_USBRST;
        bus_reset();
    }
    if (sts & OTG_GINT_ENUMDNE) {
        OTG_GINTSTS = OTG_GINT_ENUMDNE;
        enumeration_done();
    }
}

/* ---- Init, and the program's side --------------------------------------- */

static bool wait_ms(volatile uint32_t *reg, uint32_t mask, uint32_t want, uint32_t ms) {
    uint32_t start = host_platform_monotonic_ms(NULL);
    while ((*reg & mask) != want)
        if (host_platform_monotonic_ms(NULL) - start > ms) return false;
    return true;
}

const char *usb_cdc_init(void) {
    /* 1. The transceiver's 3.3 V, and the 48 MHz clock: the HSI48, which
     * the CRS trims to the host's start-of-frame packets once they come
     * (from USB2, this core: not the CRS's default, USB1). */
    PWR_CR3 |= PWR_CR3_USB33DEN;
    if (!wait_ms(&PWR_CR3, PWR_CR3_USB33RDY, PWR_CR3_USB33RDY, 10))
        return "no 3.3 V for the USB transceiver (USB33RDY)";
    if (board_clock()->usb48) {
        RCC_D2CCIP2R = (RCC_D2CCIP2R & ~(3u << 20)) | (2u << 20);   /* PLL3 Q, from the HSE */
    } else {
        RCC_CR |= RCC_CR_HSI48ON;
        if (!wait_ms(&RCC_CR, RCC_CR_HSI48RDY, RCC_CR_HSI48RDY, 10))
            return "the HSI48 never became ready";
        RCC_D2CCIP2R = (RCC_D2CCIP2R & ~(3u << 20)) | (3u << 20);
        RCC_APB1HENR |= RCC_APB1HENR_CRSEN;
        (void)RCC_APB1HENR;
        CRS_CFGR = (CRS_CFGR & ~(3u << 28)) | (3u << 28);
        CRS_CR |= CRS_CR_AUTOTRIMEN | CRS_CR_CEN;
    }

    /* 2. The pins: PA11 DM and PA12 DP, AF10. VBUS (PA9) isn't sensed:
     * the core is told a session is valid instead. */
    RCC_AHB4ENR |= 1u << PORT_A;
    (void)RCC_AHB4ENR;
    board_pin_af(PORT_A, 11, 10);
    board_pin_af(PORT_A, 12, 10);
    GPIO_OSPEEDR(PORT_A) |= (3u << 22) | (3u << 24);   /* very high speed */

    /* 3. The core: its internal PHY, a reset, the transceiver on, then
     * device mode. */
    RCC_AHB1ENR |= RCC_AHB1ENR_USB2OTGFSEN;
    (void)RCC_AHB1ENR;
    /* The ULPI clock is for an external PHY. Left on in sleep (its reset
     * value), the core stops hearing the bus whenever the M7 sits in WFI,
     * which the main loop does every millisecond: the host's packets go
     * unanswered and it gives up with -71 errors. */
    RCC_AHB1LPENR &= ~RCC_AHB1LPENR_USB2ULPI;
    RCC_C1_AHB1LPENR &= ~RCC_AHB1LPENR_USB2ULPI;
    OTG_GAHBCFG &= ~1u;
    OTG_GUSBCFG |= 1u << 6;                /* PHYSEL: the internal full-speed PHY */
    if (!wait_ms(&OTG_GRSTCTL, OTG_GRSTCTL_AHBIDL, OTG_GRSTCTL_AHBIDL, 10))
        return "the USB core never went idle";
    OTG_GRSTCTL |= OTG_GRSTCTL_CSRST;
    if (!wait_ms(&OTG_GRSTCTL, OTG_GRSTCTL_CSRST, 0, 10))
        return "the USB core didn't reset";
    OTG_GCCFG |= 1u << 16;                 /* PWRDWN: the transceiver on */
    OTG_GUSBCFG = (OTG_GUSBCFG & ~((1u << 29) | (1u << 30) | (0xFu << 10))) | (1u << 30) | (6u << 10);
    if (!wait_ms(&OTG_GINTSTS, OTG_GINT_CMOD, 0, 200))
        return "the USB core didn't go to device mode";

    /* 4. Device mode, disconnected while it's set up. */
    OTG_DCTL |= 1u << 1;                   /* SDIS */
    OTG_GCCFG &= ~(1u << 21);              /* VBDEN off */
    OTG_GOTGCTL |= (1u << 6) | (1u << 7);  /* BVALOEN, BVALOVAL */
    OTG_PCGCCTL = 0;
    OTG_DCFG = (OTG_DCFG & ~3u) | 3u;      /* full speed, the internal PHY */
    OTG_GRXFSIZ  = RX_WORDS;
    OTG_DIEPTXF0 = (TX0_WORDS << 16) | RX_WORDS;
    OTG_DIEPTXF(1) = (TX1_WORDS << 16) | (RX_WORDS + TX0_WORDS);
    OTG_DIEPTXF(2) = (TX2_WORDS << 16) | (RX_WORDS + TX0_WORDS + TX1_WORDS);
    flush_tx_fifos();
    OTG_GRSTCTL = OTG_GRSTCTL_RXFFLSH;
    wait_ms(&OTG_GRSTCTL, OTG_GRSTCTL_RXFFLSH, 0, 10);
    OTG_DIEPMSK = OTG_DOEPMSK = OTG_DAINTMSK = 0;
    for (uint32_t ep = 0; ep < EP_COUNT; ep++) {
        OTG_DIEPCTL(ep) = OTG_DOEPCTL(ep) = 0;
        OTG_DIEPTSIZ(ep) = OTG_DOEPTSIZ(ep) = 0;
        OTG_DIEPINT(ep) = OTG_DOEPINT(ep) = 0xFB7Fu;
    }
    OTG_GINTMSK = 0;
    OTG_GINTSTS = 0xBFFFFFFFu;
    OTG_GINTMSK = OTG_GINT_RXFLVL | OTG_GINT_USBRST | OTG_GINT_ENUMDNE | OTG_GINT_IEPINT | OTG_GINT_OEPINT;

    /* 5. The interrupt on, then connect: the pull-up on DP. */
    NVIC_ISER(OTG_FS_IRQ / 32u) = 1u << (OTG_FS_IRQ % 32u);
    OTG_GAHBCFG |= 1u;
    OTG_DCTL &= ~(1u << 1);
    return NULL;
}

bool usb_cdc_open(void) {
    return g_configured && g_dtr;
}

void usb_cdc_write(const char *data, size_t len) {
    if (!usb_cdc_open()) return;
    uint32_t head = g_tx_head;
    while (len--) {
        uint32_t next = (head + 1u) % sizeof g_tx;
        if (next == g_tx_tail) break;      /* full: drop the rest */
        g_tx[head] = (uint8_t)*data++;
        head = next;
    }
    __asm__ volatile("" ::: "memory");
    g_tx_head = head;
    uint32_t primask = irq_save();
    tx_kick();
    irq_restore(primask);
}

size_t usb_cdc_tx_room(void) {
    return (g_tx_tail - g_tx_head - 1u) % sizeof g_tx;
}

int usb_cdc_getc(void) {
    uint32_t tail = g_rx_tail;
    if (tail == g_rx_head) return -1;
    int c = g_rx[tail];
    g_rx_tail = (tail + 1u) % sizeof g_rx;
    if (g_rx_paused && rx_room() >= DATA_SIZE) {
        uint32_t primask = irq_save();
        if (g_rx_paused) {
            g_rx_paused = false;
            data_out_arm();
        }
        irq_restore(primask);
    }
    return c;
}

UsbCdcStatus usb_cdc_status(void) {
    return (UsbCdcStatus){
        .configured = g_configured,
        .dtr        = g_dtr,
        .baud       = (uint32_t)g_line_coding[0] | (uint32_t)g_line_coding[1] << 8 |
                      (uint32_t)g_line_coding[2] << 16 | (uint32_t)g_line_coding[3] << 24,
        .resets     = g_resets,
        .crs_isr    = CRS_ISR,
    };
}
