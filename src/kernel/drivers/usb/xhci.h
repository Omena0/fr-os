/*
 * xhci.h - the registers and structures of a USB controller, from the specification of the
 * "eXtensible Host Controller Interface".
 */
#ifndef XHCI_H
#define XHCI_H

#include <types.h>

/* ----------------------------------------------------------- registers ----- */

/* Capabilities, from the start of the BAR. */
#define CAP_LENGTH              0x00    /* 8 bits: where the operational registers are */
#define CAP_PARAMS_1            0x04
#define   MAX_SLOTS(p)            ((p) & 0xFF)
#define   MAX_PORTS(p)            ((p) >> 24)
#define CAP_PARAMS_2            0x08
#define   SCRATCH_PAGES(p)        (((p) >> 21 & 0x1F) << 5 | (p) >> 27)
#define CAP_FEATURES            0x10
#define   HAS_64_BIT              (1u << 0)
#define   LARGE_CONTEXTS          (1u << 2)
#define   EXTENDED_AT(f)          (((f) >> 16) * 4)
#define CAP_DOORBELLS           0x14
#define CAP_RUNTIME             0x18

/* Operational. */
#define OP_COMMAND              0x00
#define   COMMAND_RUN             (1u << 0)
#define   COMMAND_RESET           (1u << 1)
#define   COMMAND_IRQ             (1u << 2)
#define OP_STATUS               0x04
#define   STATUS_HALTED           (1u << 0)
#define   STATUS_MEMORY_ERROR     (1u << 2)
#define   STATUS_IRQ              (1u << 3)
#define   STATUS_NOT_READY        (1u << 11)
#define   STATUS_ERROR            (1u << 12)
#define OP_PAGE_SIZE            0x08    /* bit 0 is 4096 bytes */
#define OP_COMMAND_RING         0x18    /* 64 */
#define OP_CONTEXTS             0x30    /* 64 */
#define OP_CONFIG               0x38
#define OP_PORT(port)           (0x400 + 0x10 * ((port) - 1))

#define PORT_CONNECTED          (1u << 0)
#define PORT_ENABLED            (1u << 1)       /* writing 1 turns it off */
#define PORT_RESET              (1u << 4)
#define PORT_POWER              (1u << 9)
#define PORT_SPEED(p)           ((p) >> 10 & 0xF)
#define PORT_CONNECT_CHANGED    (1u << 17)
#define PORT_CHANGES            0x00FE0000u     /* writing 1 clears them */
#define PORT_WARM_RESET         (1u << 31)
/* What can be written back without doing anything. */
#define PORT_KEEP               0x0E00C200u

/* Runtime: those of the first interrupter. */
#define RUN_IRQ                 0x20
#define   IRQ_PENDING             (1u << 0)
#define   IRQ_ENABLE              (1u << 1)
#define RUN_IRQ_INTERVAL        0x24    /* in units of 250 ns */
#define RUN_SEGMENTS            0x28    /* how many parts the event ring has */
#define RUN_SEGMENT_TABLE       0x30    /* 64 */
#define RUN_EVENTS              0x38    /* 64: up to where we have read */
#define   EVENTS_BUSY             (1u << 3)

/* Extended capabilities: a list of them. */
#define EXTENDED_ID(c)          ((c) & 0xFF)
#define EXTENDED_NEXT(c)        (((c) >> 8 & 0xFF) * 4)
#define   EXTENDED_FIRMWARE       1
#define   EXTENDED_PROTOCOL       2
#define FIRMWARE_OWNS           (1u << 16)
#define SYSTEM_OWNS             (1u << 24)
#define FIRMWARE_CONTROL        0x04            /* interrupts for the firmware */
#define   FIRMWARE_KEEP           0x000E1FEEu   /* all but what turns them on */
#define   FIRMWARE_EVENTS         0xE0000000u   /* writing 1 clears them */
#define PROTOCOL_MAJOR(c)       ((c) >> 24)
#define PROTOCOL_PORTS          0x08            /* the first one, and how many << 8 */

/* ------------------------------------------------------------- rings ------- */

/* A "transfer request block": an entry of any ring. */
struct trb {
    u64 parameter;
    u32 status;
    u32 control;
};

enum trb_type {
    TRB_NORMAL = 1, TRB_SETUP, TRB_DATA, TRB_STATUS, TRB_LINK = 6,
    TRB_ENABLE_SLOT = 9, TRB_DISABLE_SLOT, TRB_ADDRESS_DEVICE, TRB_CONFIGURE, TRB_EVALUATE,
    TRB_RESET_ENDPOINT, TRB_STOP_ENDPOINT, TRB_SET_DEQUEUE,
    TRB_EVENT_TRANSFER = 32, TRB_EVENT_COMMAND, TRB_EVENT_PORT,
};

#define TRB_CYCLE               (1u << 0)       /* changes each time around the ring */
#define TRB_TOGGLE              (1u << 1)       /* of a link: the cycle changes here */
#define TRB_SHORT_IRQ           (1u << 2)       /* also if less than that came */
#define TRB_CHAIN               (1u << 4)       /* the next one belongs to it */
#define TRB_IRQ                 (1u << 5)
#define TRB_IMMEDIATE           (1u << 6)       /* the parameter is the data */
#define TRB_TYPE(t)             ((u32)(t) << 10)
#define TRB_GET_TYPE(c)         ((c) >> 10 & 0x3F)
#define TRB_IN                  (1u << 16)
#define TRB_SETUP_OUT           (2u << 16)      /* data follows, in this direction */
#define TRB_SETUP_IN            (3u << 16)
#define TRB_ENDPOINT(n)         ((u32)(n) << 16)
#define TRB_GET_ENDPOINT(c)     ((c) >> 16 & 0x1F)
#define TRB_SLOT(n)             ((u32)(n) << 24)
#define TRB_GET_SLOT(c)         ((c) >> 24)

/* Of an event, in its status. */
#define EVENT_CODE(s)           ((s) >> 24)
#define EVENT_LEFT(s)           ((s) & 0xFFFFFF)        /* bytes that were not transferred */

enum completion {
    DONE_OK = 1, DONE_STALL = 6, DONE_SHORT = 13, DONE_UNDERRUN = 14, DONE_OVERRUN = 15,
    DONE_STOPPED = 26, DONE_STOPPED_LENGTH = 27, DONE_STOPPED_SHORT = 28,
};

/* ---------------------------------------------------------- contexts ------- */

/* What the controller knows about a device: a context for the device and one for each of
 * its endpoints, each 32 or 64 bytes. An endpoint has the number 2 * n, and 1 more for
 * input; the control endpoint is 1. */
#define CONTEXTS                32
#define CONTROL_ENDPOINT        1

/* Before those that we give to the controller there is one more that says which count. */
enum { INPUT_DROP, INPUT_ADD };

enum { SLOT_ROUTE, SLOT_PORT, SLOT_TRANSLATOR, SLOT_STATE };
#define   SLOT_SPEED(s)           ((u32)(s) << 20)
#define   SLOT_IS_HUB             (1u << 26)
#define   SLOT_LAST(n)            ((u32)(n) << 27)
#define   SLOT_LAST_MASK          (0x1Fu << 27)
#define   SLOT_ROOT_PORT(p)       ((u32)(p) << 16)
#define   SLOT_HUB_PORTS(n)       ((u32)(n) << 24)
#define   SLOT_TRANSLATOR_PORT(p) ((u32)(p) << 8)
#define   SLOT_THINK_TIME(t)      ((u32)(t) << 16)

enum { ENDPOINT_INTERVAL, ENDPOINT_KIND, ENDPOINT_RING, ENDPOINT_RING_HIGH, ENDPOINT_LENGTH };
#define   ENDPOINT_STATE(c)       ((c) & 7)
#define   ENDPOINT_ERRORS         (3u << 1)     /* try three times */
#define   ENDPOINT_TYPE(t)        ((u32)(t) << 3)
#define   ENDPOINT_BURST(b)       ((u32)(b) << 8)
#define   ENDPOINT_PACKET(n)      ((u32)(n) << 16)

enum { STATE_RUNNING = 1, STATE_HALTED, STATE_STOPPED, STATE_ERROR };

#endif /* XHCI_H */
