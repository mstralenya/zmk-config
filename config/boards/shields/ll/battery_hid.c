/*
 * Custom USB HID interface (HID_1) on ll_dongle exposing Left & Right
 * battery levels and USB charging status over Linux /dev/hidraw*.
 *
 * Report ID 0x01 (both Input push-on-change and Feature on-demand poll):
 *     byte 0: Report ID (0x01)
 *     byte 1: Left  battery %       (0..100, 0xFF = unknown)
 *     byte 2: Right battery %       (0..100, 0xFF = unknown)
 *     byte 3: Left  charging status (0 = battery, 1 = USB powered, 0xFF = unknown)
 *     byte 4: Right charging status (0 = battery, 1 = USB powered, 0xFF = unknown)
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/class/usb_hid.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/logging/log.h>

#include "battery_status_uuid.h"

LOG_MODULE_REGISTER(zmk_split_battery, CONFIG_ZMK_LOG_LEVEL);

#define REPORT_ID_BATTERY        0x01
#define HID_GET_REPORT_TYPE_MASK 0xff00
#define HID_GET_REPORT_ID_MASK   0x00ff
#define HID_REPORT_TYPE_INPUT    0x0100
#define HID_REPORT_TYPE_FEATURE  0x0300

static const uint8_t hid_report_desc[] = {
    0x06, 0x00, 0xFF,        /* Usage Page (Vendor-Defined 0xFF00)   */
    0x09, 0x01,              /* Usage (0x01) — split battery device  */
    0xA1, 0x01,              /* Collection (Application)             */
    0x85, REPORT_ID_BATTERY, /*   Report ID (1)                      */
    0x15, 0x00,              /*   Logical Minimum (0)                */
    0x26, 0xFF, 0x00,        /*   Logical Maximum (255)              */
    0x75, 0x08,              /*   Report Size (8)                    */
    0x95, 0x04,              /*   Report Count (4)                   */
    0x09, 0x01,              /*   Usage (0x01) — left battery        */
    0x09, 0x02,              /*   Usage (0x02) — right battery       */
    0x09, 0x03,              /*   Usage (0x03) — left charging       */
    0x09, 0x04,              /*   Usage (0x04) — right charging      */
    0x81, 0x02,              /*   Input (Data, Variable, Absolute)   */
    0x09, 0x01,              /*   Usage (0x01) — left battery        */
    0x09, 0x02,              /*   Usage (0x02) — right battery       */
    0x09, 0x03,              /*   Usage (0x03) — left charging       */
    0x09, 0x04,              /*   Usage (0x04) — right charging      */
    0xB1, 0x02,              /*   Feature (Data, Variable, Absolute) */
    0xC0,                    /* End Collection                       */
};

static const struct device *hid_dev;
static K_SEM_DEFINE(report_sem, 1, 1);

static uint8_t levels[2]   = { LL_BATT_UNKNOWN, LL_BATT_UNKNOWN };
static uint8_t charging[2] = { LL_BATT_UNKNOWN, LL_BATT_UNKNOWN };
static uint8_t get_report_buf[5] = {
    REPORT_ID_BATTERY,
    LL_BATT_UNKNOWN, LL_BATT_UNKNOWN,
    LL_BATT_UNKNOWN, LL_BATT_UNKNOWN,
};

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
        get_report_buf[3] = charging[0];
        get_report_buf[4] = charging[1];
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

    uint8_t buf[5] = {
        REPORT_ID_BATTERY,
        levels[0], levels[1],
        charging[0], charging[1],
    };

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

/* ---- BLE GATT client for peripheral [side, soc, charging] ---- */

struct peer_ctx {
    struct bt_conn *conn;
    uint8_t side;
    struct bt_uuid_128 char_uuid;
    struct bt_gatt_discover_params disc_params;
    struct bt_gatt_discover_params sub_disc_params;
    struct bt_gatt_subscribe_params sub_params;
    struct bt_gatt_read_params read_params;
    struct k_work_delayable start_work;
};

static struct peer_ctx peers[2];

static struct peer_ctx *peer_for_conn(struct bt_conn *conn)
{
    for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
        if (peers[i].conn == conn) {
            return &peers[i];
        }
    }
    return NULL;
}

static void apply_peer_payload(struct peer_ctx *p, const uint8_t *buf, uint16_t len)
{
    if (!buf || len < 3) {
        return;
    }

    uint8_t side = buf[0];
    uint8_t soc = buf[1];
    uint8_t chg = buf[2];

    if (side >= ARRAY_SIZE(levels)) {
        return;
    }

    p->side = side;
    levels[side] = soc;
    charging[side] = chg;
    send_report();
}

static uint8_t notify_cb(struct bt_conn *conn, struct bt_gatt_subscribe_params *params,
                         const void *data, uint16_t length)
{
    ARG_UNUSED(params);
    if (!data) {
        return BT_GATT_ITER_STOP;
    }

    struct peer_ctx *p = peer_for_conn(conn);
    if (p) {
        apply_peer_payload(p, (const uint8_t *)data, length);
    }
    return BT_GATT_ITER_CONTINUE;
}

static uint8_t read_cb(struct bt_conn *conn, uint8_t err,
                       struct bt_gatt_read_params *params,
                       const void *data, uint16_t length)
{
    ARG_UNUSED(params);
    if (!err && data) {
        struct peer_ctx *p = peer_for_conn(conn);
        if (p) {
            apply_peer_payload(p, (const uint8_t *)data, length);
        }
    }
    return BT_GATT_ITER_STOP;
}

static uint8_t discover_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                           struct bt_gatt_discover_params *params)
{
    ARG_UNUSED(params);
    if (!attr) {
        return BT_GATT_ITER_STOP;
    }

    struct peer_ctx *p = peer_for_conn(conn);
    if (!p) {
        return BT_GATT_ITER_STOP;
    }

    uint16_t val_handle = bt_gatt_attr_value_handle(attr);

    p->sub_params.disc_params = &p->sub_disc_params;
    p->sub_params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
    p->sub_params.value_handle = val_handle;
    p->sub_params.ccc_handle = 0;
    p->sub_params.notify = notify_cb;
    p->sub_params.value = BT_GATT_CCC_NOTIFY;
    int err = bt_gatt_subscribe(conn, &p->sub_params);
    if (err && err != -EALREADY) {
        LOG_ERR("ll_batt subscribe failed: %d", err);
    }

    p->read_params.func = read_cb;
    p->read_params.handle_count = 1;
    p->read_params.single.handle = val_handle;
    p->read_params.single.offset = 0;
    err = bt_gatt_read(conn, &p->read_params);
    if (err) {
        LOG_ERR("ll_batt initial read failed: %d", err);
    }

    return BT_GATT_ITER_STOP;
}

static void start_discover_work(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct peer_ctx *p = CONTAINER_OF(dwork, struct peer_ctx, start_work);

    if (!p->conn) {
        return;
    }

    struct bt_uuid_128 target = BT_UUID_INIT_128(LL_BATT_CHAR_UUID_VAL);
    p->char_uuid = target;

    p->disc_params.uuid = &p->char_uuid.uuid;
    p->disc_params.func = discover_cb;
    p->disc_params.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
    p->disc_params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
    p->disc_params.type = BT_GATT_DISCOVER_CHARACTERISTIC;

    int err = bt_gatt_discover(p->conn, &p->disc_params);
    if (err) {
        LOG_ERR("ll_batt discover failed: %d", err);
    }
}

static void on_connected(struct bt_conn *conn, uint8_t err)
{
    if (err) {
        return;
    }

    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) != 0 || info.role != BT_CONN_ROLE_CENTRAL) {
        return;
    }

    for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
        if (!peers[i].conn) {
            peers[i].conn = bt_conn_ref(conn);
            peers[i].side = LL_BATT_UNKNOWN;
            k_work_schedule(&peers[i].start_work, K_MSEC(1500));
            return;
        }
    }
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
    ARG_UNUSED(reason);
    struct peer_ctx *p = peer_for_conn(conn);
    if (!p) {
        return;
    }

    k_work_cancel_delayable(&p->start_work);
    if (p->side < ARRAY_SIZE(levels)) {
        levels[p->side] = LL_BATT_UNKNOWN;
        charging[p->side] = LL_BATT_UNKNOWN;
        send_report();
    }

    bt_conn_unref(p->conn);
    p->conn = NULL;
    p->side = LL_BATT_UNKNOWN;
}

BT_CONN_CB_DEFINE(ll_batt_conn_cb) = {
    .connected = on_connected,
    .disconnected = on_disconnected,
};

static int zmk_split_battery_hid_init(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
        peers[i].side = LL_BATT_UNKNOWN;
        k_work_init_delayable(&peers[i].start_work, start_discover_work);
    }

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

    LOG_INF("split battery+charging HID interface initialized on HID_1");
    return 0;
}

SYS_INIT(zmk_split_battery_hid_init, APPLICATION, 91);
