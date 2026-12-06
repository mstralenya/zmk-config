/*
 * Peripheral GATT service for ll_left / ll_right.
 * Publishes [side, state_of_charge, usb_charging] to ll_dongle over BLE.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/logging/log.h>

#include <zmk/battery.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>

#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
#include <zmk/usb.h>
#include <zmk/events/usb_conn_state_changed.h>
#elif IS_ENABLED(CONFIG_SOC_FAMILY_NORDIC_NRF)
#include <nrfx.h>
#endif

#include "battery_status_uuid.h"

LOG_MODULE_REGISTER(ll_batt_periph, CONFIG_ZMK_LOG_LEVEL);

#if IS_ENABLED(CONFIG_SHIELD_LL_LEFT)
#define THIS_SIDE LL_BATT_SIDE_LEFT
#else
#define THIS_SIDE LL_BATT_SIDE_RIGHT
#endif

static uint8_t payload[3] = { THIS_SIDE, LL_BATT_UNKNOWN, 0 };
static bool notify_enabled;

static uint8_t read_usb_charging(void)
{
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    return zmk_usb_is_powered() ? 1 : 0;
#elif defined(NRF_POWER) && defined(POWER_USBREGSTATUS_VBUSDETECT_Msk)
    return (NRF_POWER->USBREGSTATUS & POWER_USBREGSTATUS_VBUSDETECT_Msk) ? 1 : 0;
#else
    return 0;
#endif
}

static void refresh_payload(void)
{
    payload[0] = THIS_SIDE;
    payload[1] = zmk_battery_state_of_charge();
    payload[2] = read_usb_charging();
}

static ssize_t read_status_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                              void *buf, uint16_t len, uint16_t offset)
{
    refresh_payload();
    return bt_gatt_attr_read(conn, attr, buf, len, offset, payload, sizeof(payload));
}

static void ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ARG_UNUSED(attr);
    notify_enabled = (value == BT_GATT_CCC_NOTIFY);
}

BT_GATT_SERVICE_DEFINE(
    ll_batt_svc,
    BT_GATT_PRIMARY_SERVICE(LL_BATT_SVC_UUID),
    BT_GATT_CHARACTERISTIC(LL_BATT_CHAR_UUID,
                           BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ,
                           read_status_cb, NULL, payload),
    BT_GATT_CCC(ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

static void notify_if_changed(bool force)
{
    uint8_t new_soc = zmk_battery_state_of_charge();
    uint8_t new_chg = read_usb_charging();

    if (!force && new_soc == payload[1] && new_chg == payload[2]) {
        return;
    }

    payload[0] = THIS_SIDE;
    payload[1] = new_soc;
    payload[2] = new_chg;

    if (notify_enabled) {
        bt_gatt_notify(NULL, &ll_batt_svc.attrs[1], payload, sizeof(payload));
    }
}

static void usb_poll_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(usb_poll_work, usb_poll_work_handler);

static void usb_poll_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);
    notify_if_changed(false);
    k_work_schedule(&usb_poll_work, K_SECONDS(2));
}

static int periph_batt_listener(const zmk_event_t *eh)
{
    ARG_UNUSED(eh);
    notify_if_changed(true);
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(ll_batt_periph_listener, periph_batt_listener);
ZMK_SUBSCRIPTION(ll_batt_periph_listener, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(ll_batt_periph_listener, zmk_usb_conn_state_changed);
#endif

static int ll_batt_periph_init(void)
{
    refresh_payload();
    k_work_schedule(&usb_poll_work, K_SECONDS(2));
    return 0;
}

SYS_INIT(ll_batt_periph_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
