/*
 * Custom USB HID interface (HID_1) exposing split peripheral battery levels
 * over Linux /dev/hidraw* for dongle builds.
 *
 * Report ID 0x01 (both Input push-on-change and Feature on-demand poll):
 *     byte 0: Report ID (0x01)
 *     byte 1: peripheral 0 battery percentage (0..100, 0xFF = unknown)
 *     byte 2: peripheral 1 battery percentage (0..100, 0xFF = unknown)
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/class/usb_hid.h>
#include <zephyr/logging/log.h>

#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>

LOG_MODULE_REGISTER(zmk_split_battery, CONFIG_ZMK_LOG_LEVEL);

#define REPORT_ID_BATTERY        0x01
#define BATTERY_UNKNOWN          0xFF

#define HID_GET_REPORT_TYPE_MASK 0xff00
#define HID_GET_REPORT_ID_MASK   0x00ff
#define HID_REPORT_TYPE_INPUT    0x0100
#define HID_REPORT_TYPE_FEATURE  0x0300

static const uint8_t hid_report_desc[] = {
    0x06, 0x00, 0xFF,        /* Usage Page (Vendor-Defined 0xFF00)  */
    0x09, 0x01,              /* Usage (0x01) — split battery device */
    0xA1, 0x01,              /* Collection (Application)            */
    0x85, REPORT_ID_BATTERY, /*   Report ID (1)                     */
    0x15, 0x00,              /*   Logical Minimum (0)               */
    0x26, 0xFF, 0x00,        /*   Logical Maximum (255)             */
    0x75, 0x08,              /*   Report Size (8)                   */
    0x95, 0x01,              /*   Report Count (1)                  */
    0x09, 0x01,              /*   Usage (0x01) — peripheral 0       */
    0x81, 0x02,              /*   Input (Data, Variable, Absolute)  */
    0x09, 0x02,              /*   Usage (0x02) — peripheral 1       */
    0x81, 0x02,              /*   Input (Data, Variable, Absolute)  */
    0x09, 0x01,              /*   Usage (0x01) — peripheral 0       */
    0xB1, 0x02,              /*   Feature (Data, Variable, Absolute)*/
    0x09, 0x02,              /*   Usage (0x02) — peripheral 1       */
    0xB1, 0x02,              /*   Feature (Data, Variable, Absolute)*/
    0xC0,                    /* End Collection                      */
};

static const struct device *hid_dev;
static K_SEM_DEFINE(report_sem, 1, 1);
static uint8_t levels[2] = { BATTERY_UNKNOWN, BATTERY_UNKNOWN };
static uint8_t get_report_buf[3] = { REPORT_ID_BATTERY, BATTERY_UNKNOWN, BATTERY_UNKNOWN };

static void int_in_ready_cb(const struct device *dev)
{
    ARG_UNUSED(dev);
    k_sem_give(&report_sem);
}

static int get_report_cb(const struct device *dev, struct usb_setup_packet *setup,
                         int32_t *len, uint8_t **data)
{
    ARG_UNUSED(dev);
    uint16_t type = setup->wValue & HID_GET_REPORT_TYPE_MASK;
    uint16_t id = setup->wValue & HID_GET_REPORT_ID_MASK;

    if ((type == HID_REPORT_TYPE_FEATURE || type == HID_REPORT_TYPE_INPUT) &&
        id == REPORT_ID_BATTERY) {
        get_report_buf[0] = REPORT_ID_BATTERY;
        get_report_buf[1] = levels[0];
        get_report_buf[2] = levels[1];
        *data = get_report_buf;
        *len = sizeof(get_report_buf);
        return 0;
    }

    return -ENOTSUP;
}

static const struct hid_ops ops = {
    .get_report = get_report_cb,
    .int_in_ready = int_in_ready_cb,
};

static int send_report(void)
{
    if (!hid_dev) {
        return -ENODEV;
    }

    uint8_t buf[3] = { REPORT_ID_BATTERY, levels[0], levels[1] };

    if (k_sem_take(&report_sem, K_MSEC(100)) != 0) {
        LOG_WRN("battery report semaphore busy");
        return -EBUSY;
    }

    int err = hid_int_ep_write(hid_dev, buf, sizeof(buf), NULL);
    if (err) {
        k_sem_give(&report_sem);
        LOG_ERR("hid_int_ep_write failed: %d", err);
    }

    return err;
}

static int zmk_split_battery_hid_init(void)
{
    hid_dev = device_get_binding("HID_1");
    if (!hid_dev) {
        LOG_ERR("device_get_binding(HID_1) returned NULL — "
                "is CONFIG_USB_HID_DEVICE_COUNT >= 2?");
        return -ENODEV;
    }

    usb_hid_register_device(hid_dev, hid_report_desc, sizeof(hid_report_desc), &ops);
    int err = usb_hid_init(hid_dev);
    if (err) {
        LOG_ERR("usb_hid_init(HID_1) failed: %d", err);
        return err;
    }

    LOG_INF("split battery HID interface initialized on HID_1");
    return 0;
}

SYS_INIT(zmk_split_battery_hid_init, APPLICATION, 91);

static int battery_listener(const zmk_event_t *eh)
{
    const struct zmk_peripheral_battery_state_changed *ev =
        as_zmk_peripheral_battery_state_changed(eh);
    if (!ev) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    if (ev->source < ARRAY_SIZE(levels)) {
        levels[ev->source] = ev->state_of_charge;
        send_report();
        LOG_DBG("battery update src=%u soc=%u", ev->source, ev->state_of_charge);
    } else {
        LOG_WRN("battery event from unexpected source=%u", ev->source);
    }

    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(zmk_split_battery_listener, battery_listener);
ZMK_SUBSCRIPTION(zmk_split_battery_listener, zmk_peripheral_battery_state_changed);
