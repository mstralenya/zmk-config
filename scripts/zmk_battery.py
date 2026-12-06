#!/usr/bin/env python3
"""Read ZMK dongle split battery levels over Linux /dev/hidraw* (Usage Page 0xFF00)."""

import argparse
import fcntl
import glob
import json
import os
import sys

HID_ID = "0003:00001D50:0000615E"
DESC_PREFIX = b"\x06\x00\xff\x09\x01"
REPORT_ID = 0x01
BATTERY_UNKNOWN = 0xFF


def hidiocgfeature(length: int) -> int:
    return 0xC0000000 | (length << 16) | (ord("H") << 8) | 0x07


def find_battery_hidraw() -> str | None:
    for sys_path in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
        uevent_path = os.path.join(sys_path, "device", "uevent")
        desc_path = os.path.join(sys_path, "device", "report_descriptor")
        try:
            with open(uevent_path, "r", encoding="utf-8") as f:
                if f"HID_ID={HID_ID}" not in f.read():
                    continue
            with open(desc_path, "rb") as f:
                if not f.read(len(DESC_PREFIX)).startswith(DESC_PREFIX):
                    continue
            return os.path.join("/dev", os.path.basename(sys_path))
        except OSError:
            continue
    return None


def read_levels(dev_path: str) -> tuple[int | None, int | None]:
    buf = bytearray([REPORT_ID, 0x00, 0x00])
    with open(dev_path, "rb+", buffering=0) as f:
        fcntl.ioctl(f, hidiocgfeature(len(buf)), buf, True)
    p0 = None if buf[1] == BATTERY_UNKNOWN else buf[1]
    p1 = None if buf[2] == BATTERY_UNKNOWN else buf[2]
    return p0, p1


def fmt(val: int | None) -> str:
    return "?" if val is None else f"{val}%"


def main() -> int:
    parser = argparse.ArgumentParser(description="Read ZMK dongle battery levels over hidraw")
    parser.add_argument("--swap", action="store_true", help="Swap left/right order")
    parser.add_argument("--json", action="store_true", help="Output Waybar-compatible JSON")
    args = parser.parse_args()

    dev = find_battery_hidraw()
    if not dev:
        if args.json:
            print(json.dumps({"text": "", "class": "disconnected"}))
        else:
            print("ZMK battery HID interface not found", file=sys.stderr)
        return 1

    try:
        left, right = read_levels(dev)
    except PermissionError:
        print(f"Permission denied opening {dev} (add a udev rule)", file=sys.stderr)
        return 1

    if args.swap:
        left, right = right, left

    if args.json:
        print(
            json.dumps(
                {
                    "text": f"L:{fmt(left)} R:{fmt(right)}",
                    "tooltip": f"Leeloo v2 ({dev})\nLeft: {fmt(left)}\nRight: {fmt(right)}",
                    "class": "connected",
                }
            )
        )
    else:
        print(f"L: {fmt(left)}  R: {fmt(right)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
