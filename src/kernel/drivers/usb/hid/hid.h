/*
 * hid.h - "human interface devices": what is in the reports of keyboards and mice.
 *
 * A device describes its reports itself, in a small language. report.c reads that, and finds
 * what we know in the reports. usbhid.c gets them from the device.
 */
#ifndef HID_H
#define HID_H

#include <types.h>

/* What a field is about: a page, and a number in it. */
#define HID_USAGE(page, id)     ((u32)(page) << 16 | (id))
#define HID_PAGE(usage)         ((usage) >> 16)
#define HID_PAGE_KEYS           0x07
#define HID_PAGE_LEDS           0x08
#define HID_PAGE_BUTTONS        0x09
#define HID_PAGE_CONSUMER       0x0C
#define HID_POINTER             HID_USAGE(0x01, 0x01)
#define HID_MOUSE               HID_USAGE(0x01, 0x02)
#define HID_KEYBOARD            HID_USAGE(0x01, 0x06)
#define HID_KEYPAD              HID_USAGE(0x01, 0x07)
#define HID_X                   HID_USAGE(0x01, 0x30)
#define HID_Y                   HID_USAGE(0x01, 0x31)
#define HID_WHEEL               HID_USAGE(0x01, 0x38)
#define HID_CONSUMER_CONTROL    HID_USAGE(HID_PAGE_CONSUMER, 0x01)

#define HID_MAX_FIELDS  24
#define HID_MAX_USAGES  16
#define HID_MAX_REPORT  64u             /* bytes, with the number */
#define HID_MAX_ARRAY   32              /* keys in a report that lists them */

/* Some values in a report that follow each other. */
struct hid_field {
    u8 report;                  /* its number, or 0 if the device has only one */
    bool output;
    bool is_array;              /* each value is the number of something that is on */
    bool is_relative;
    u16 at, count;              /* where it begins, in bits, and how many values it has */
    u8 size;                    /* of each, in bits */
    s32 min, max;               /* as it is in the report */
    u32 usage_min, usage_max;   /* of the values, or of an array */
    u32 usages[HID_MAX_USAGES]; /* if they are not a range */
    unsigned usage_count;
    u32 application;            /* what the device is that it belongs to */
    u32 on[HID_MAX_ARRAY];      /* an array of keys: those that were down the last time */
};

struct hid {
    bool has_numbers;           /* a report begins with its number */
    bool has_keys, has_pointer;
    unsigned field_count;
    struct hid_field fields[HID_MAX_FIELDS];
    size_t input_size;          /* bytes of the longest report, with the number */
    u64 down[4];                /* modifiers and keys as single bits, by their number */
    unsigned buttons;
    u32 x, y, max_x, max_y;     /* of a tablet */
};

/* Returns -EINVAL if it cannot be understood, and -ENODEV if there is nothing for us. */
int hid_parse(struct hid *hid, const u8 *descriptor, size_t size);

/* Tell input.h what a report says. */
void hid_input(struct hid *hid, const u8 *report, size_t size);

/* Make the report that shows these LED_*. Returns its length with the number, which is its
 * first byte also if there are none, or 0 if the device has no such lights. */
size_t hid_leds(const struct hid *hid, unsigned leds, u8 report[HID_MAX_REPORT]);

#endif /* HID_H */
