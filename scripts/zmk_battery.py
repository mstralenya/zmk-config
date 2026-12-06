#!/usr/bin/env python3
"""Read ZMK dongle split battery + charging levels over Linux /dev/hidraw* (Usage Page 0xFF00)."""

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


def read_status(dev_path: str) -> tuple[int | None, int | None, bool, bool]:
    with open(dev_path, "rb+", buffering=0) as f:
        try:
            buf = bytearray([REPORT_ID, 0xFF, 0xFF, 0xFF, 0xFF])
            n = fcntl.ioctl(f, hidiocgfeature(len(buf)), buf, True)
        except OSError:
            buf = bytearray([REPORT_ID, 0xFF, 0xFF])
            n = fcntl.ioctl(f, hidiocgfeature(len(buf)), buf, True)

    p0 = None if buf[1] == BATTERY_UNKNOWN else buf[1]
    p1 = None if buf[2] == BATTERY_UNKNOWN else buf[2]
    c0 = n >= 5 and buf[3] == 1
    c1 = n >= 5 and buf[4] == 1
    return p0, p1, c0, c1


def fmt(val: int | None, chg: bool = False) -> str:
    if val is None:
        return "?"
    return f"{val}%+" if chg else f"{val}%"


def main() -> int:
    parser = argparse.ArgumentParser(description="Read ZMK dongle battery & charging over hidraw")
    parser.add_argument("--swap", action="store_true", help="Swap left/right order")
    parser.add_argument("--json", action="store_true", help="Output structured JSON")
    args = parser.parse_args()

    dev = find_battery_hidraw()
    if not dev:
        if args.json:
            print(json.dumps({"connected": False, "text": "", "class": "disconnected"}))
        else:
            print("ZMK battery HID interface not found", file=sys.stderr)
        return 1

    try:
        left, right, left_chg, right_chg = read_status(dev)
    except PermissionError:
        print(f"Permission denied opening {dev} (add a udev rule)", file=sys.stderr)
        return 1

    if args.swap:
        left, right = right, left
        left_chg, right_chg = right_chg, left_chg

    if args.json:
        print(
            json.dumps(
                {
                    "connected": True,
                    "left": left,
                    "right": right,
                    "left_charging": left_chg,
                    "right_charging": right_chg,
                    "text": f"L:{fmt(left, left_chg)} R:{fmt(right, right_chg)}",
                    "tooltip": f"Leeloo v2 ({dev})\nLeft: {fmt(left, left_chg)}\nRight: {fmt(right, right_chg)}",
                    "class": "connected",
                }
            )
        )
    else:
        print(f"L: {fmt(left, left_chg)}  R: {fmt(right, right_chg)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
