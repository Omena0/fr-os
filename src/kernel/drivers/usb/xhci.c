/*
 * xhci.c - the USB controller of PCs since about 2012, for devices of all speeds.
 *
 * Everything goes through rings in memory: one for commands to the controller, one for each
 * endpoint of each device, and one where the controller says what has happened. usb.h says
 * what runs where: nearly all that waits is in the thread of USB, so there is one page for
 * the contexts that we send, and one for the data of control transfers. Only repairing an
 * endpoint can happen elsewhere at the same time, and uses neither.
 *
 * `lock` is for the rings. `events_lock` is held while events are handled, also while the
 * functions of transfers that are done are called, and is taken first.
 */
#include "xhci.h"
#include <klog.h>
#include <kstring.h>
#include <ktime.h>
#include <module.h>
#include <pci.h>
#include <pmm.h>
#include <spinlock.h>
#include <uapi/errno.h>
#include <usb.h>
#include <vmm.h>
#include <wait.h>
#include <waitqueue.h>

MODULE_DESCRIPTION("USB controllers (xHCI)");
MODULE_DEPENDS("usbcore");

KLOG_SUBSYSTEM("xhci");

#define MAX_REGISTERS       (1024u * 1024)
#define RING_ENTRIES        (PAGE_SIZE / sizeof(struct trb))
#define RING_USABLE         (RING_ENTRIES - 1)          /* the last one leads to the first */
#define MAX_SCRATCH         (PAGE_SIZE / sizeof(u64))
#define IRQ_INTERVAL        160                         /* 40 us */

#define RESET_TIMEOUT_US    1000000
#define COMMAND_TIMEOUT_NS  (5 * NSEC_PER_SEC)
#define CONTROL_TIMEOUT_NS  (5 * NSEC_PER_SEC)

struct ring {
    struct trb *trbs;
    unsigned next;              /* to write */
    unsigned used;
    u32 cycle;
};

struct endpoint {
    struct ring ring;
    struct list_head transfers; /* on their way, the oldest first */
    bool closed, halted;
};

struct device {
    unsigned slot;
    u32 *contexts;              /* written by the controller */
    u32 route;                  /* 4 bits for the port of each hub */
    unsigned root_port;
    u32 translator;             /* the hub that translates for a slow device */
    struct endpoint *endpoints[CONTEXTS];
};

/* Something that somebody waits for. */
struct outcome {
    bool done;
    u32 status, control;        /* as in the event */
};

/* A command on its way. */
struct command {
    u64 address;                /* in the ring */
    struct outcome outcome;
    struct list_head list;
};

/* A control transfer on its way. */
struct control {
    struct usb_transfer transfer;
    struct outcome outcome;
};

/* The pages that the controller has with us. */
enum { PAGE_CONTEXTS, PAGE_COMMANDS, PAGE_EVENTS, PAGE_SEGMENTS, PAGE_SCRATCH, PAGE_INPUT,
       PAGE_DATA, PAGES };

struct xhci {
    struct usb_host host;
    struct pci_device *pci;
    volatile u8 *regs;
    size_t regs_size;
    u32 operational, runtime, doorbells;
    unsigned context_size;      /* in units of 4 bytes */
    unsigned slots;
    void *pages[PAGES];
    u64 *scratch;               /* addresses of pages, in PAGE_SCRATCH */
    unsigned scratch_count;
    u32 super_ports[8];         /* ports for USB 3, each as a bit */
    bool has_irq;
    bool dead;                  /* does not answer any more */

    spinlock_t events_lock, lock;
    struct ring commands;
    unsigned event_next;
    u32 event_cycle;
    struct list_head waiting;   /* struct command */
    struct wait_queue wake;
    struct device *devices[256];        /* by slot */
};

/* ----------------------------------------------------------- registers ----- */

static u32 read32(const struct xhci *x, u32 reg)
{
    return *(volatile u32 *)(x->regs + reg);
}

static void write32(struct xhci *x, u32 reg, u32 value)
{
    *(volatile u32 *)(x->regs + reg) = value;
}

static void write64(struct xhci *x, u32 reg, u64 value)
{
    write32(x, reg, (u32)value);
    write32(x, reg + 4, (u32)(value >> 32));
}

static u32 op_read(const struct xhci *x, u32 reg)
{
    return read32(x, x->operational + reg);
}

static void op_write(struct xhci *x, u32 reg, u32 value)
{
    write32(x, x->operational + reg, value);
}

static void ring_doorbell(struct xhci *x, unsigned slot, unsigned endpoint)
{
    cpu_barrier();
    write32(x, x->doorbells + 4 * slot, endpoint);
}

struct register_wait {
    const struct xhci *xhci;
    u32 reg, mask, value;
};

static bool register_is(void *arg)
{
    const struct register_wait *w = arg;

    return (read32(w->xhci, w->reg) & w->mask) == w->value;
}

static int wait_register(const struct xhci *x, u32 reg, u32 mask, u32 value)
{
    struct register_wait wait = { x, reg, mask, value };

    return wait_poll(register_is, &wait, RESET_TIMEOUT_US) ? 0 : -ETIMEDOUT;
}

/* --------------------------------------------------------------- rings ----- */

static void ring_init(struct ring *ring, void *page)
{
    *ring = (struct ring){ .trbs = page, .cycle = TRB_CYCLE };
}

static u64 ring_position(const struct ring *ring)
{
    return virt_to_phys_direct((virt_addr_t)(uintptr_t)&ring->trbs[ring->next]);
}

/* Add an entry. With `hold`, it does not belong to the controller until ring_release(). */
static unsigned ring_put(struct ring *ring, u64 parameter, u32 status, u32 control, bool hold)
{
    unsigned at = ring->next;
    volatile struct trb *trb = &ring->trbs[at];

    trb->parameter = parameter;
    trb->status = status;
    cpu_barrier();
    trb->control = control | (hold ? ring->cycle ^ TRB_CYCLE : ring->cycle);
    ring->used++;
    if (++ring->next == RING_USABLE) {
        trb = &ring->trbs[RING_USABLE];
        trb->parameter = virt_to_phys_direct((virt_addr_t)(uintptr_t)ring->trbs);
        trb->status = 0;
        cpu_barrier();
        trb->control = TRB_TYPE(TRB_LINK) | TRB_TOGGLE | (control & TRB_CHAIN) | ring->cycle;
        ring->next = 0;
        ring->cycle ^= TRB_CYCLE;
    }
    return at;
}

static void ring_release(struct ring *ring, unsigned at)
{
    cpu_barrier();
    ((volatile struct trb *)&ring->trbs[at])->control ^= TRB_CYCLE;
}

/* -------------------------------------------------------------- events ----- */

static bool transfer_has(const struct usb_transfer *t, unsigned at)
{
    return (at + RING_USABLE - t->first) % RING_USABLE < t->count;
}

/* How much of a transfer was done before the entry `at`, which had `left` bytes to go. */
static u32 transferred(const struct endpoint *ep, const struct usb_transfer *t, unsigned at,
                       u32 left)
{
    u32 sum = 0;

    for (unsigned i = t->first;; i = (i + 1) % RING_USABLE) {
        const struct trb *trb = &ep->ring.trbs[i];
        u32 type = TRB_GET_TYPE(trb->control);

        if (type == TRB_NORMAL || type == TRB_DATA)
            sum += trb->status & 0x1FFFF;
        if (i == at)
            return type == TRB_NORMAL || type == TRB_DATA ? sum - MIN(sum, left) : sum;
    }
}

static void finish(struct endpoint *ep, struct usb_transfer *t, int status,
                   struct list_head *done)
{
    t->status = status;
    ep->ring.used -= t->count;
    list_del(&t->list);
    list_add_tail(&t->list, done);
}

static void finish_all(struct endpoint *ep, int status, struct list_head *done)
{
    struct usb_transfer *t, *next;

    list_for_each_entry_safe(t, next, &ep->transfers, list)
        finish(ep, t, status, done);
}

static void transfer_event(struct xhci *x, const struct trb *event, struct list_head *done)
{
    struct device *dev = x->devices[TRB_GET_SLOT(event->control)];
    struct endpoint *ep = dev ? dev->endpoints[TRB_GET_ENDPOINT(event->control)] : NULL;
    u32 code = EVENT_CODE(event->status);
    struct usb_transfer *t, *found = NULL;
    u64 offset;
    unsigned at;

    /* When an endpoint is stopped, whoever did that cleans up. */
    if (!ep || (code >= DONE_STOPPED && code <= DONE_STOPPED_SHORT) ||
        code == DONE_UNDERRUN || code == DONE_OVERRUN)
        return;
    offset = event->parameter - virt_to_phys_direct((virt_addr_t)(uintptr_t)ep->ring.trbs);
    at = (unsigned)(offset / sizeof(struct trb));
    if (offset < PAGE_SIZE)
        list_for_each_entry(t, &ep->transfers, list)
            if (transfer_has(t, at)) {
                found = t;
                break;
            }
    if (code != DONE_OK && code != DONE_SHORT) {
        ep->halted = true;
        if (found)
            found->actual = transferred(ep, found, at, EVENT_LEFT(event->status));
        finish_all(ep, code == DONE_STALL ? -EPIPE : -EIO, done);
        return;
    }
    /* After less data than expected there can be a second event, for the last entry. */
    if (!found)
        return;
    if (TRB_GET_TYPE(ep->ring.trbs[at].control) != TRB_STATUS)
        found->actual = transferred(ep, found, at, EVENT_LEFT(event->status));
    else if (found->actual == ~0u)
        found->actual = found->length;
    /* A control transfer goes on after its data. */
    if (TRB_GET_TYPE(ep->ring.trbs[at].control) != TRB_DATA)
        finish(ep, found, 0, done);
}

static void set_outcome(struct xhci *x, struct outcome *outcome, u32 status, u32 control)
{
    outcome->status = status;
    outcome->control = control;
    __atomic_store_n(&outcome->done, true, __ATOMIC_RELEASE);
    wait_queue_wake(&x->wake);
}

static void command_event(struct xhci *x, const struct trb *event)
{
    struct command *c, *next;

    list_for_each_entry_safe(c, next, &x->waiting, list)
        if (c->address == event->parameter) {
            list_del_init(&c->list);
            set_outcome(x, &c->outcome, event->status, event->control);
        }
}

static void handle_events(struct xhci *x)
{
    struct list_head done = LIST_HEAD_INIT(done);
    struct trb *events = x->pages[PAGE_EVENTS];
    u64 flags = spinlock_irqsave(&x->events_lock);

    /* In this order: an event that comes in between is then an interrupt again. */
    op_write(x, OP_STATUS, STATUS_IRQ);
    write32(x, x->runtime + RUN_IRQ, IRQ_PENDING | IRQ_ENABLE);

    spinlock_acquire(&x->lock);
    for (;;) {
        volatile struct trb *from = &events[x->event_next];
        struct trb event;

        event.control = from->control;
        if ((event.control & TRB_CYCLE) != x->event_cycle)
            break;
        cpu_barrier();
        event.parameter = from->parameter;
        event.status = from->status;
        if (++x->event_next == RING_ENTRIES) {
            x->event_next = 0;
            x->event_cycle ^= TRB_CYCLE;
        }
        switch (TRB_GET_TYPE(event.control)) {
        case TRB_EVENT_TRANSFER:
            transfer_event(x, &event, &done);
            break;
        case TRB_EVENT_COMMAND:
            command_event(x, &event);
            break;
        case TRB_EVENT_PORT:
            usb_port_changed(&x->host.hub, (unsigned)(event.parameter >> 24 & 0xFF));
            break;
        }
    }
    write64(x, x->runtime + RUN_EVENTS,
            virt_to_phys_direct((virt_addr_t)(uintptr_t)&events[x->event_next]) | EVENTS_BUSY);
    spinlock_release(&x->lock);

    while (!list_empty(&done)) {
        struct usb_transfer *t = list_entry(done.next, struct usb_transfer, list);

        list_del_init(&t->list);
        t->done(t);
    }
    spinlock_unlock_irqrestore(&x->events_lock, flags);
}

static void xhci_irq(void *arg)
{
    struct xhci *x = arg;

    if (read32(x, x->runtime + RUN_IRQ) & IRQ_PENDING || op_read(x, OP_STATUS) & STATUS_IRQ)
        handle_events(x);
}

/* Returns whether it came in time. */
static bool wait_outcome(struct xhci *x, struct outcome *outcome, u64 timeout_ns)
{
    u64 deadline = ktime_mono_ns() + timeout_ns;
    bool can_sleep = wait_can_sleep();
    struct waiter_entry entry;
    struct waiter waiter;

    waiter_init(&waiter);
    waiter_add(&waiter, &entry, &x->wake);
    for (;;) {
        waiter_reset(&waiter);
        if (__atomic_load_n(&outcome->done, __ATOMIC_ACQUIRE) || ktime_mono_ns() >= deadline)
            break;
        if (can_sleep) {
            waiter_sleep(&waiter, deadline);
        } else {
            handle_events(x);
            pause_cpu();
        }
    }
    wait_queue_remove(&entry.entry);
    /* It may be there, and only the interrupt was lost. */
    if (!outcome->done)
        handle_events(x);
    return __atomic_load_n(&outcome->done, __ATOMIC_ACQUIRE);
}

/* ------------------------------------------------------------ commands ----- */

/* Returns the slot that it was about, or a negative errno. */
static int command(struct xhci *x, u64 parameter, u32 status, u32 control)
{
    struct command c = { .outcome = { .done = false } };
    bool done;
    u32 code;
    u64 flags;

    if (x->dead)
        return -EIO;
    /* The ring has room for more of them than there can be at a time. */
    flags = spinlock_irqsave(&x->lock);
    c.address = ring_position(&x->commands);
    list_add_tail(&c.list, &x->waiting);
    ring_put(&x->commands, parameter, status, control, false);
    spinlock_unlock_irqrestore(&x->lock, flags);
    ring_doorbell(x, 0, 0);

    done = wait_outcome(x, &c.outcome, COMMAND_TIMEOUT_NS);
    flags = spinlock_irqsave(&x->lock);         /* nobody writes to `c` any more */
    if (!done)
        list_del(&c.list);
    spinlock_unlock_irqrestore(&x->lock, flags);
    if (!done) {
        klog(KLOG_ERROR, "no answer to command %u (status %08x), giving up the controller",
             TRB_GET_TYPE(control), op_read(x, OP_STATUS));
        x->dead = true;
        return -ETIMEDOUT;
    }
    code = EVENT_CODE(c.outcome.status);
    if (code != DONE_OK) {
        klog(KLOG_DEBUG, "command %u failed: %u", TRB_GET_TYPE(control), code);
        return -EIO;
    }
    return (int)TRB_GET_SLOT(c.outcome.control);
}

static u32 *context(const struct xhci *x, u32 *contexts, unsigned index)
{
    return contexts + index * x->context_size;
}

static u32 *input_context(const struct xhci *x, unsigned index)
{
    return context(x, x->pages[PAGE_INPUT], index + 1);
}

/* Begin to say something new about a device: `add` and `drop` have a bit for each context. */
static void input_begin(struct xhci *x, const struct device *dev, u32 add, u32 drop)
{
    u32 *input = x->pages[PAGE_INPUT], *slot = input_context(x, 0);

    memset(input, 0, PAGE_SIZE);
    input[INPUT_ADD] = add;
    input[INPUT_DROP] = drop;
    memcpy(slot, dev->contexts, 3 * sizeof(u32));
}

static int input_send(struct xhci *x, const struct device *dev, enum trb_type type)
{
    u64 input = virt_to_phys_direct((virt_addr_t)(uintptr_t)x->pages[PAGE_INPUT]);
    int rc = command(x, input, 0, TRB_TYPE(type) | TRB_SLOT(dev->slot));

    return rc < 0 ? rc : 0;
}

/* ----------------------------------------------------------- endpoints ----- */

static unsigned endpoint_index(const struct usb_endpoint *e)
{
    return e->type == USB_CONTROL ? CONTROL_ENDPOINT
                                  : (e->address & 0xFu) * 2 + !!(e->address & USB_FROM_DEVICE);
}

static struct endpoint *endpoint_create(void)
{
    struct endpoint *ep = kmalloc_zeroed(sizeof(*ep));
    struct page *page = ep ? pmm_alloc_pages(0, GFP_KERNEL | GFP_ZERO) : NULL;

    if (!page) {
        kfree(ep, sizeof(*ep));
        return NULL;
    }
    ring_init(&ep->ring, phys_to_virt(page_to_phys(page)));
    list_init(&ep->transfers);
    return ep;
}

static void free_page(void *page)
{
    if (page)
        pmm_free_pages(phys_to_page(virt_to_phys_direct((virt_addr_t)(uintptr_t)page)), 0);
}

static void endpoint_free(struct endpoint *ep)
{
    if (!ep)
        return;
    free_page(ep->ring.trbs);
    kfree(ep, sizeof(*ep));
}

/* How often to ask an endpoint: every 125 us times 2 to the power of this. */
static unsigned interval(enum usb_speed speed, const struct usb_endpoint *e)
{
    unsigned n = e->interval ? e->interval : 1, power = 3;

    if (e->type != USB_INTERRUPT && e->type != USB_ISOCHRONOUS)
        return 0;
    if (speed >= USB_SPEED_HIGH)
        return MIN(n, 16u) - 1;
    if (e->type == USB_ISOCHRONOUS)
        return MIN(n, 16u) + 2;
    while (power < 10 && 2u << power <= n * 8)          /* it is in milliseconds */
        power++;
    return power;
}

static void fill_endpoint(struct xhci *x, unsigned index, const struct usb_endpoint *e,
                          enum usb_speed speed, const struct ring *ring)
{
    static const u8 types[] = { [USB_CONTROL] = 4, [USB_ISOCHRONOUS] = 1, [USB_BULK] = 2,
                                [USB_INTERRUPT] = 3 };
    bool input = e->type != USB_CONTROL && e->address & USB_FROM_DEVICE;
    bool periodic = e->type == USB_INTERRUPT || e->type == USB_ISOCHRONOUS;
    u32 *c = input_context(x, index), most = e->packet_size * (e->burst + 1u);
    u64 position = ring_position(ring) | ring->cycle;

    c[ENDPOINT_INTERVAL] = interval(speed, e) << 16;
    c[ENDPOINT_KIND] = (e->type == USB_ISOCHRONOUS ? 0 : ENDPOINT_ERRORS) |
                       ENDPOINT_TYPE(types[e->type] + (input ? 4 : 0)) |
                       ENDPOINT_BURST(e->burst) | ENDPOINT_PACKET(e->packet_size);
    c[ENDPOINT_RING] = (u32)position;
    c[ENDPOINT_RING_HIGH] = (u32)(position >> 32);
    c[ENDPOINT_LENGTH] = e->type == USB_CONTROL ? 8 : periodic ? most << 16 | most : 3072;
}

/* End all transfers without calling their functions. */
static void endpoint_drop(struct xhci *x, struct endpoint *ep)
{
    struct list_head dropped = LIST_HEAD_INIT(dropped);
    u64 flags = spinlock_irqsave(&x->events_lock);      /* none of them runs now */

    spinlock_acquire(&x->lock);
    finish_all(ep, -ENODEV, &dropped);
    spinlock_release(&x->lock);
    spinlock_unlock_irqrestore(&x->events_lock, flags);
}

/* Have the controller forget what it was doing with an endpoint, and go on at the place
 * where we write next. All transfers of it are dropped. */
static int endpoint_restart(struct xhci *x, struct device *dev, unsigned index)
{
    struct endpoint *ep = dev->endpoints[index];
    u32 target = TRB_SLOT(dev->slot) | TRB_ENDPOINT(index);
    u32 state = ENDPOINT_STATE(*(volatile u32 *)context(x, dev->contexts, index));
    int rc = 0;

    if (state == STATE_HALTED)
        rc = command(x, 0, 0, TRB_TYPE(TRB_RESET_ENDPOINT) | target);
    else if (state == STATE_RUNNING)
        rc = command(x, 0, 0, TRB_TYPE(TRB_STOP_ENDPOINT) | target);
    /* If it has halted in this moment, stopping it fails. */
    if (rc == -EIO && !x->dead && state == STATE_RUNNING)
        rc = command(x, 0, 0, TRB_TYPE(TRB_RESET_ENDPOINT) | target);
    if (rc >= 0)
        rc = command(x, ring_position(&ep->ring) | ep->ring.cycle, 0,
                     TRB_TYPE(TRB_SET_DEQUEUE) | target);
    endpoint_drop(x, ep);
    if (rc < 0)
        return rc;
    __atomic_store_n(&ep->halted, false, __ATOMIC_SEQ_CST);
    return 0;
}

static int xhci_submit(struct usb_transfer *t)
{
    struct xhci *x = t->device->host->private;
    struct device *dev = t->device->host_data;
    unsigned index = endpoint_index(t->endpoint);
    struct endpoint *ep = dev->endpoints[index];
    uintptr_t at = (uintptr_t)t->data;
    u32 left = t->length, packet = t->endpoint->packet_size;
    unsigned pages = (unsigned)(((at & (PAGE_SIZE - 1)) + left + PAGE_SIZE - 1) / PAGE_SIZE);
    int rc = 0;
    u64 flags;

    if (!ep || !packet)
        return -EINVAL;
    for (unsigned i = 0; i < pages; i++)
        if (!kernel_ptr_to_phys((void *)((at & ~(PAGE_SIZE - 1)) + i * PAGE_SIZE)))
            return -EFAULT;
    t->count = MAX(pages, 1u);
    t->actual = 0;
    t->status = 0;
    flags = spinlock_irqsave(&x->lock);
    if (ep->closed || x->dead)
        rc = -ENODEV;
    else if (ep->halted)
        rc = -EPIPE;
    else if (ep->ring.used + t->count > RING_USABLE - 1)
        rc = -EAGAIN;
    if (rc < 0) {
        spinlock_unlock_irqrestore(&x->lock, flags);
        return rc;
    }
    t->first = ep->ring.next;
    for (unsigned i = 0; i < t->count; i++) {
        u32 n = MIN(left, (u32)(PAGE_SIZE - (at & (PAGE_SIZE - 1)))), packets;
        bool last = i == t->count - 1;

        left -= n;
        packets = MIN((left + packet - 1) / packet, 31u);
        ring_put(&ep->ring, n ? kernel_ptr_to_phys((void *)at) : 0, n | packets << 17,
                 TRB_TYPE(TRB_NORMAL) | TRB_SHORT_IRQ | (last ? TRB_IRQ : TRB_CHAIN), i == 0);
        at += n;
    }
    list_add_tail(&t->list, &ep->transfers);
    ring_release(&ep->ring, t->first);
    spinlock_unlock_irqrestore(&x->lock, flags);
    ring_doorbell(x, dev->slot, index);
    return 0;
}

static int xhci_clear_halt(struct usb_device *usb, const struct usb_endpoint *e)
{
    struct xhci *x = usb->host->private;
    struct device *dev = usb->host_data;
    struct endpoint *ep = dev->endpoints[endpoint_index(e)];

    return ep ? endpoint_restart(x, dev, endpoint_index(e)) : -EINVAL;
}

/* The highest endpoint that is there, except for one. */
static unsigned last_endpoint(const struct device *dev, unsigned except)
{
    for (unsigned i = CONTEXTS - 1; i > CONTROL_ENDPOINT; i--)
        if (dev->endpoints[i] && i != except)
            return i;
    return CONTROL_ENDPOINT;
}

static void set_last(struct xhci *x, unsigned last)
{
    u32 *slot = input_context(x, 0);

    slot[SLOT_ROUTE] = (slot[SLOT_ROUTE] & ~SLOT_LAST_MASK) | SLOT_LAST(last);
}

static int xhci_open(struct usb_device *usb, const struct usb_endpoint *e)
{
    struct xhci *x = usb->host->private;
    struct device *dev = usb->host_data;
    unsigned index = endpoint_index(e);
    struct endpoint *ep;
    int rc;

    if (index <= CONTROL_ENDPOINT || !e->packet_size)
        return -EINVAL;
    if (dev->endpoints[index])
        return -EBUSY;
    ep = endpoint_create();
    if (!ep)
        return -ENOMEM;
    input_begin(x, dev, 1u << index | 1, 0);
    set_last(x, MAX(index, last_endpoint(dev, 0)));
    fill_endpoint(x, index, e, usb->speed, &ep->ring);
    rc = input_send(x, dev, TRB_CONFIGURE);
    if (rc < 0) {
        endpoint_free(ep);
        return rc;
    }
    __atomic_store_n(&dev->endpoints[index], ep, __ATOMIC_RELEASE);
    return 0;
}

static void xhci_close(struct usb_device *usb, const struct usb_endpoint *e)
{
    struct xhci *x = usb->host->private;
    struct device *dev = usb->host_data;
    unsigned index = endpoint_index(e);
    struct endpoint *ep = dev->endpoints[index];
    u64 flags;

    if (!ep || index == CONTROL_ENDPOINT)
        return;
    flags = spinlock_irqsave(&x->lock);
    ep->closed = true;
    spinlock_unlock_irqrestore(&x->lock, flags);
    endpoint_restart(x, dev, index);
    input_begin(x, dev, 1, 1u << index);
    set_last(x, last_endpoint(dev, index));
    input_send(x, dev, TRB_CONFIGURE);

    flags = spinlock_irqsave(&x->events_lock);
    spinlock_acquire(&x->lock);
    dev->endpoints[index] = NULL;
    spinlock_release(&x->lock);
    spinlock_unlock_irqrestore(&x->events_lock, flags);
    /* A controller that is dead could still write to it. */
    if (!x->dead)
        endpoint_free(ep);
}

/* --------------------------------------------------- control transfers ----- */

static void control_done(struct usb_transfer *t)
{
    struct control *c = list_entry(t, struct control, transfer);

    set_outcome(t->private, &c->outcome, 0, 0);
}

static int xhci_control(struct usb_device *usb, u8 type, u8 request, u16 value, u16 index,
                        void *data, u16 length)
{
    static const struct usb_endpoint endpoint = { .type = USB_CONTROL };
    struct xhci *x = usb->host->private;
    struct device *dev = usb->host_data;
    struct endpoint *ep = dev->endpoints[CONTROL_ENDPOINT];
    bool input = type & USB_FROM_DEVICE;
    void *buffer = x->pages[PAGE_DATA];
    struct control c = {
        .transfer = {
            .device = usb, .endpoint = &endpoint, .length = length, .done = control_done,
            .private = x, .actual = ~0u, .count = length ? 3 : 2,
        },
    };
    struct usb_transfer *t = &c.transfer;
    bool done;
    u64 flags;

    if (length > PAGE_SIZE)
        return -EINVAL;
    if (x->dead)
        return -EIO;
    if (length && !input)
        memcpy(buffer, data, length);

    flags = spinlock_irqsave(&x->lock);
    t->first = ring_put(&ep->ring, type | (u64)request << 8 | (u64)value << 16 |
                                   (u64)index << 32 | (u64)length << 48, 8,
                        TRB_TYPE(TRB_SETUP) | TRB_IMMEDIATE |
                        (!length ? 0 : input ? TRB_SETUP_IN : TRB_SETUP_OUT), true);
    if (length)
        ring_put(&ep->ring, virt_to_phys_direct((virt_addr_t)(uintptr_t)buffer), length,
                 TRB_TYPE(TRB_DATA) | TRB_SHORT_IRQ | (input ? TRB_IN : 0), false);
    ring_put(&ep->ring, 0, 0,
             TRB_TYPE(TRB_STATUS) | TRB_IRQ | (length && input ? 0 : TRB_IN), false);
    list_add_tail(&t->list, &ep->transfers);
    ring_release(&ep->ring, t->first);
    spinlock_unlock_irqrestore(&x->lock, flags);
    ring_doorbell(x, dev->slot, CONTROL_ENDPOINT);

    done = wait_outcome(x, &c.outcome, CONTROL_TIMEOUT_NS);
    if (!done || t->status < 0) {
        endpoint_restart(x, dev, CONTROL_ENDPOINT);
        return done ? t->status : -ETIMEDOUT;
    }
    if (length && input)
        memcpy(data, buffer, t->actual);
    return (int)t->actual;
}

/* ------------------------------------------------------------- devices ----- */

static void find_way(const struct usb_device *usb, struct device *dev)
{
    const struct usb_device *hub = usb->parent->device;
    const struct device *up;

    if (!hub) {
        dev->root_port = usb->port;
        return;
    }
    up = hub->host_data;
    dev->root_port = up->root_port;
    dev->route = up->route | usb->port << 4 * (usb->parent->depth - 1);
    if (usb->speed != USB_SPEED_LOW && usb->speed != USB_SPEED_FULL)
        return;
    dev->translator = hub->speed == USB_SPEED_HIGH
                          ? up->slot | SLOT_TRANSLATOR_PORT(usb->port) : up->translator;
}

static void device_free(struct xhci *x, struct device *dev)
{
    u64 flags;

    if (dev->slot) {
        command(x, 0, 0, TRB_TYPE(TRB_DISABLE_SLOT) | TRB_SLOT(dev->slot));
        flags = spinlock_irqsave(&x->events_lock);
        spinlock_acquire(&x->lock);
        x->devices[dev->slot] = NULL;
        spinlock_release(&x->lock);
        spinlock_unlock_irqrestore(&x->events_lock, flags);
        /* Its memory is lost if nobody knows whether the controller is done with it. */
        if (x->dead)
            return;
        ((u64 *)x->pages[PAGE_CONTEXTS])[dev->slot] = 0;
    }
    for (unsigned i = 0; i < CONTEXTS; i++)
        endpoint_free(dev->endpoints[i]);
    free_page(dev->contexts);
    kfree(dev, sizeof(*dev));
}

static int xhci_add_device(struct usb_device *usb)
{
    /* The smallest that there is, until the device has said how large they are. */
    struct usb_endpoint control = {
        .type = USB_CONTROL,
        .packet_size = usb->speed >= USB_SPEED_SUPER ? 512 : usb->speed == USB_SPEED_HIGH ? 64 : 8,
    };
    struct xhci *x = usb->host->private;
    struct device *dev = kmalloc_zeroed(sizeof(*dev));
    struct page *page = dev ? pmm_alloc_pages(0, GFP_KERNEL | GFP_ZERO) : NULL;
    u32 *slot;
    int rc;

    if (!page) {
        kfree(dev, sizeof(*dev));
        return -ENOMEM;
    }
    dev->contexts = phys_to_virt(page_to_phys(page));
    find_way(usb, dev);
    dev->endpoints[CONTROL_ENDPOINT] = endpoint_create();
    rc = dev->endpoints[CONTROL_ENDPOINT] ? command(x, 0, 0, TRB_TYPE(TRB_ENABLE_SLOT)) : -ENOMEM;
    if (rc <= 0 || (unsigned)rc > x->slots) {
        device_free(x, dev);
        return rc < 0 ? rc : -EIO;
    }
    dev->slot = (unsigned)rc;
    ((u64 *)x->pages[PAGE_CONTEXTS])[dev->slot] = page_to_phys(page);
    __atomic_store_n(&x->devices[dev->slot], dev, __ATOMIC_RELEASE);

    input_begin(x, dev, 1u << CONTROL_ENDPOINT | 1, 0);
    slot = input_context(x, 0);
    slot[SLOT_ROUTE] = dev->route | SLOT_SPEED(usb->speed) | SLOT_LAST(CONTROL_ENDPOINT);
    slot[SLOT_PORT] = SLOT_ROOT_PORT(dev->root_port);
    slot[SLOT_TRANSLATOR] = dev->translator;
    fill_endpoint(x, CONTROL_ENDPOINT, &control, usb->speed,
                  &dev->endpoints[CONTROL_ENDPOINT]->ring);
    rc = input_send(x, dev, TRB_ADDRESS_DEVICE);
    if (rc < 0) {
        device_free(x, dev);
        return rc;
    }
    usb->host_data = dev;
    return 0;
}

static void xhci_remove_device(struct usb_device *usb)
{
    device_free(usb->host->private, usb->host_data);
    usb->host_data = NULL;
}

static int xhci_set_control_size(struct usb_device *usb, unsigned packet_size)
{
    struct usb_endpoint control = { .type = USB_CONTROL, .packet_size = (u16)packet_size };
    struct xhci *x = usb->host->private;
    struct device *dev = usb->host_data;

    input_begin(x, dev, 1u << CONTROL_ENDPOINT, 0);
    fill_endpoint(x, CONTROL_ENDPOINT, &control, usb->speed,
                  &dev->endpoints[CONTROL_ENDPOINT]->ring);
    return input_send(x, dev, TRB_EVALUATE);
}

static int xhci_set_hub(struct usb_device *usb, unsigned ports, unsigned think_time)
{
    struct xhci *x = usb->host->private;
    u32 *slot = input_context(x, 0);

    input_begin(x, usb->host_data, 1, 0);
    slot[SLOT_ROUTE] |= SLOT_IS_HUB;
    slot[SLOT_PORT] |= SLOT_HUB_PORTS(ports);
    if (usb->speed == USB_SPEED_HIGH)
        slot[SLOT_TRANSLATOR] |= SLOT_THINK_TIME(think_time);
    return input_send(x, usb->host_data, TRB_CONFIGURE);
}

/* --------------------------------------------------------------- ports ----- */

static int xhci_port_status(struct usb_hub *hub, unsigned port, struct usb_port_status *status)
{
    struct xhci *x = hub->host->private;
    u32 value = op_read(x, OP_PORT(port));

    if (value == ~0u)
        return -ENODEV;
    if (value & PORT_CHANGES)
        op_write(x, OP_PORT(port), (value & PORT_KEEP) | (value & PORT_CHANGES));
    *status = (struct usb_port_status){
        .connected = value & PORT_CONNECTED,
        .enabled = value & PORT_ENABLED,
        .resetting = value & PORT_RESET,
        .connection_changed = value & PORT_CONNECT_CHANGED,
        .speed = PORT_SPEED(value),
    };
    return 0;
}

static int xhci_port_reset(struct usb_hub *hub, unsigned port)
{
    struct xhci *x = hub->host->private;
    u32 value = op_read(x, OP_PORT(port));
    bool super = x->super_ports[port / 32] >> (port % 32) & 1;
    u64 deadline = ktime_mono_ns() + NSEC_PER_SEC / 2;

    /* A connection of USB 3 that did not come up by itself needs the stronger one. */
    op_write(x, OP_PORT(port), (value & PORT_KEEP) |
             (super && !(value & PORT_ENABLED) ? PORT_WARM_RESET : PORT_RESET));
    do {
        wait_sleep_us(10000);
        value = op_read(x, OP_PORT(port));
        if (!(value & PORT_CONNECTED))
            return -ENODEV;
        if (value & PORT_ENABLED && !(value & PORT_RESET))
            return 0;
    } while (ktime_mono_ns() < deadline);
    return -ETIMEDOUT;
}

static void xhci_poll(struct usb_host *host)
{
    handle_events(host->private);
}

static const struct usb_host_ops host_ops = {
    .ports = { .port_status = xhci_port_status, .port_reset = xhci_port_reset },
    .add_device = xhci_add_device,
    .remove_device = xhci_remove_device,
    .set_control_size = xhci_set_control_size,
    .set_hub = xhci_set_hub,
    .control = xhci_control,
    .open = xhci_open,
    .submit = xhci_submit,
    .clear_halt = xhci_clear_halt,
    .close = xhci_close,
    .poll = xhci_poll,
};

/* ---------------------------------------------------------- controller ----- */

/* The firmware uses the controller to make a USB keyboard look like a PS/2 one. */
static void take_from_firmware(struct xhci *x, u32 at)
{
    write32(x, at, read32(x, at) | SYSTEM_OWNS);
    if (wait_register(x, at, FIRMWARE_OWNS, 0) < 0) {
        klog(KLOG_WARN, "the firmware does not give up the controller");
        write32(x, at, read32(x, at) & ~FIRMWARE_OWNS);
    }
    write32(x, at + FIRMWARE_CONTROL,
            (read32(x, at + FIRMWARE_CONTROL) & FIRMWARE_KEEP) | FIRMWARE_EVENTS);
}

static void read_extended(struct xhci *x)
{
    u32 at = EXTENDED_AT(read32(x, CAP_FEATURES));

    while (at && at + 16 <= x->regs_size) {
        u32 value = read32(x, at);

        if (EXTENDED_ID(value) == EXTENDED_FIRMWARE) {
            take_from_firmware(x, at);
        } else if (EXTENDED_ID(value) == EXTENDED_PROTOCOL && PROTOCOL_MAJOR(value) >= 3) {
            u32 ports = read32(x, at + PROTOCOL_PORTS);

            for (u32 i = 0; i < (ports >> 8 & 0xFF); i++) {
                u32 port = (ports & 0xFF) + i;

                if (port < 256)
                    x->super_ports[port / 32] |= 1u << (port % 32);
            }
        }
        at = EXTENDED_NEXT(value) != 0 ? at + EXTENDED_NEXT(value) : 0;
    }
}

static int halt(struct xhci *x)
{
    op_write(x, OP_COMMAND, op_read(x, OP_COMMAND) & ~(COMMAND_RUN | COMMAND_IRQ));
    return wait_register(x, x->operational + OP_STATUS, STATUS_HALTED, STATUS_HALTED);
}

static int reset(struct xhci *x)
{
    int rc = wait_register(x, x->operational + OP_STATUS, STATUS_NOT_READY, 0);

    if (rc == 0)
        rc = halt(x);
    if (rc < 0)
        return rc;
    op_write(x, OP_COMMAND, COMMAND_RESET);
    wait_spin_us(1000);         /* some controllers of Intel hang if they are asked sooner */
    rc = wait_register(x, x->operational + OP_COMMAND, COMMAND_RESET, 0);
    return rc < 0 ? rc : wait_register(x, x->operational + OP_STATUS, STATUS_NOT_READY, 0);
}

static u64 page_address(const struct xhci *x, unsigned page)
{
    return virt_to_phys_direct((virt_addr_t)(uintptr_t)x->pages[page]);
}

static int get_memory(struct xhci *x, u32 features)
{
    unsigned scratch = SCRATCH_PAGES(read32(x, CAP_PARAMS_2));

    for (unsigned i = 0; i < PAGES; i++) {
        struct page *page = pmm_alloc_pages(0, GFP_KERNEL | GFP_ZERO);

        if (!page)
            return -ENOMEM;
        x->pages[i] = phys_to_virt(page_to_phys(page));
        if (!(features & HAS_64_BIT) && page_to_phys(page) >> 32)
            return -EOPNOTSUPP;
    }
    if (scratch > MAX_SCRATCH || !(op_read(x, OP_PAGE_SIZE) & 1))
        return -EOPNOTSUPP;
    x->scratch = x->pages[PAGE_SCRATCH];
    for (; x->scratch_count < scratch; x->scratch_count++) {
        struct page *page = pmm_alloc_pages(0, GFP_KERNEL | GFP_ZERO);

        if (!page)
            return -ENOMEM;
        x->scratch[x->scratch_count] = page_to_phys(page);
    }
    if (scratch)
        *(u64 *)x->pages[PAGE_CONTEXTS] = page_address(x, PAGE_SCRATCH);
    return 0;
}

static void start(struct xhci *x)
{
    struct { u64 address; u32 entries, reserved; } *segment = x->pages[PAGE_SEGMENTS];

    ring_init(&x->commands, x->pages[PAGE_COMMANDS]);
    x->event_cycle = TRB_CYCLE;
    segment->address = page_address(x, PAGE_EVENTS);
    segment->entries = RING_ENTRIES;

    op_write(x, OP_CONFIG, x->slots);
    write64(x, x->operational + OP_CONTEXTS, page_address(x, PAGE_CONTEXTS));
    write64(x, x->operational + OP_COMMAND_RING, page_address(x, PAGE_COMMANDS) | TRB_CYCLE);
    write32(x, x->runtime + RUN_SEGMENTS, 1);
    write64(x, x->runtime + RUN_EVENTS, page_address(x, PAGE_EVENTS) | EVENTS_BUSY);
    write64(x, x->runtime + RUN_SEGMENT_TABLE, page_address(x, PAGE_SEGMENTS));
    write32(x, x->runtime + RUN_IRQ_INTERVAL, IRQ_INTERVAL);
    write32(x, x->runtime + RUN_IRQ, IRQ_PENDING | IRQ_ENABLE);
    op_write(x, OP_COMMAND, COMMAND_RUN | COMMAND_IRQ);
}

static int setup(struct xhci *x)
{
    u32 params, features;
    int rc;

    pci_enable(x->pci);
    x->regs_size = (size_t)MIN(x->pci->bars[0].size, (u64)MAX_REGISTERS);
    x->regs = pci_map_bar(x->pci, 0, 0, x->regs_size);
    if (!x->regs)
        return -ENODEV;
    params = read32(x, CAP_PARAMS_1);
    features = read32(x, CAP_FEATURES);
    x->operational = read32(x, CAP_LENGTH) & 0xFF;
    x->runtime = read32(x, CAP_RUNTIME) & ~0x1Fu;
    x->doorbells = read32(x, CAP_DOORBELLS) & ~3u;
    x->slots = MAX_SLOTS(params);
    x->context_size = features & LARGE_CONTEXTS ? 16 : 8;
    x->host.ports = MAX_PORTS(params);
    if (params == ~0u || !x->host.ports ||
        x->operational + OP_PORT(x->host.ports + 1) > x->regs_size ||
        x->runtime + RUN_EVENTS + 8 > x->regs_size ||
        x->doorbells + 4 * (x->slots + 1) > x->regs_size)
        return -ENODEV;

    read_extended(x);
    rc = reset(x);
    if (rc == 0)
        rc = get_memory(x, features);
    if (rc == 0)
        rc = pci_irq_request(x->pci, xhci_irq, x, "xhci");
    if (rc < 0)
        return rc;
    x->has_irq = true;
    start(x);
    return usb_host_add(&x->host);
}

static void xhci_free(struct xhci *x)
{
    bool halted = true;

    if (x->regs && x->operational)
        halted = halt(x) == 0;
    if (x->has_irq)
        pci_irq_free(x->pci, x);
    if (x->regs)
        mmio_unmap(x->regs, x->regs_size);
    if (!halted)
        return;                 /* it could still write to our memory */
    for (unsigned i = 0; i < x->scratch_count; i++)
        pmm_free_pages(phys_to_page(x->scratch[i]), 0);
    for (unsigned i = 0; i < PAGES; i++)
        free_page(x->pages[i]);
    kfree(x, sizeof(*x));
}

static int xhci_probe(struct pci_device *pci)
{
    struct xhci *x = kmalloc_zeroed(sizeof(*x));
    int rc;

    if (!x)
        return -ENOMEM;
    x->pci = pci;
    x->host.ops = &host_ops;
    x->host.private = x;
    wait_queue_init(&x->wake);
    list_init(&x->waiting);
    rc = setup(x);
    if (rc < 0) {
        klog(KLOG_WARN, "error %d", -rc);
        xhci_free(x);
        return rc;
    }
    pci->driver_data = x;
    klog(KLOG_INFO, "%u ports, up to %u devices", x->host.ports, x->slots);
    return 0;
}

static void xhci_remove(struct pci_device *pci)
{
    struct xhci *x = pci->driver_data;

    usb_host_remove(&x->host);
    xhci_free(x);
}

static const struct pci_id ids[] = {
    { .vendor = PCI_ANY, .device = PCI_ANY, .class_code = 0x0C0330, .class_mask = 0xFFFFFF },
    { 0 },
};
MODULE_PCI_TABLE(ids);

static const struct pci_driver driver = {
    .name = "xhci", .ids = ids, .probe = xhci_probe, .remove = xhci_remove,
};

static int xhci_init(void)
{
    pci_register_driver(&driver);
    return 0;
}

static void xhci_exit(void)
{
    pci_unregister_driver(&driver);
}

module_init(xhci_init);
module_exit(xhci_exit);
