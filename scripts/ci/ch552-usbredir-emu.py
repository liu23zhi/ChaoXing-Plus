#!/usr/bin/env python3
"""Userspace virtual CH552 Composite USB HID device over QEMU usbredir.

Implements the exact CH552 v3 Boot0+OnlyA Composite USB HID descriptors
(VID=0x1209, PID=0xC55D, bcdDevice=0x0300, 8-hex chip unique ID as USB serial):
  - Interface 0: HID Boot Keyboard (EP 0x81 IN, 8 B + EP0 LED Output report)
  - Interface 1: Vendor WebHID UsagePage 0xFF52 / Usage 0x02 (EP 0x82 IN / 0x02 OUT, 32 B)
with full Protocol v3 (0x30) CRC-16 command handling and a local HTTP control
endpoint for deterministic keyboard injection and hot-unplug/replug testing.
"""
from __future__ import annotations

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import signal
import socket
import struct
import sys
import threading
import time
from typing import Optional

# ── usbredir protocol constants (matching libusbredirparser 0.15 / usbredirproto.h) ──
USB_REDIR_SUCCESS = 0
USB_REDIR_CANCELLED = 1
USB_REDIR_INVAL = 2
USB_REDIR_IOERROR = 3
USB_REDIR_STALL = 4

USB_REDIR_TYPE_CONTROL = 0
USB_REDIR_TYPE_ISO = 1
USB_REDIR_TYPE_BULK = 2
USB_REDIR_TYPE_INTERRUPT = 3
USB_REDIR_TYPE_INVALID = 255

USB_REDIR_SPEED_FULL = 1

# Packet types
PKT_HELLO = 0
PKT_DEVICE_CONNECT = 1
PKT_DEVICE_DISCONNECT = 2
PKT_RESET = 3
PKT_INTERFACE_INFO = 4
PKT_EP_INFO = 5
PKT_SET_CONFIGURATION = 6
PKT_GET_CONFIGURATION = 7
PKT_CONFIGURATION_STATUS = 8
PKT_SET_ALT_SETTING = 9
PKT_GET_ALT_SETTING = 10
PKT_ALT_SETTING_STATUS = 11
PKT_START_INTERRUPT_RECEIVING = 15
PKT_STOP_INTERRUPT_RECEIVING = 16
PKT_INTERRUPT_RECEIVING_STATUS = 17
PKT_CANCEL_DATA_PACKET = 21
PKT_DEVICE_DISCONNECT_ACK = 24
PKT_CONTROL_PACKET = 100
PKT_BULK_PACKET = 101
PKT_ISO_PACKET = 102
PKT_INTERRUPT_PACKET = 103

# Capability bits
CAP_BULK_STREAMS = 0
CAP_CONNECT_DEVICE_VERSION = 1
CAP_FILTER = 2
CAP_DEVICE_DISCONNECT_ACK = 3
CAP_EP_INFO_MAX_PACKET_SIZE = 4
CAP_64BITS_IDS = 5
CAP_32BITS_BULK_LENGTH = 6
CAP_BULK_RECEIVING = 7

OUR_CAPS = (
    (1 << CAP_BULK_STREAMS)
    | (1 << CAP_CONNECT_DEVICE_VERSION)
    | (1 << CAP_DEVICE_DISCONNECT_ACK)
    | (1 << CAP_EP_INFO_MAX_PACKET_SIZE)
    | (1 << CAP_64BITS_IDS)
    | (1 << CAP_32BITS_BULK_LENGTH)
    | (1 << CAP_BULK_RECEIVING)
)

# ── Exact CH552 v3 USB Descriptors (byte-for-byte from firmware/Ch552WebHid/v2/UsbUnified.c) ──
EP0_SIZE = 8
KBD_SIZE = 8
VENDOR_SIZE = 32

CH552_VID = 0x1209
CH552_PID = 0xC55D
CH552_BCD_DEVICE = 0x0300

KBD_REPORT_DESC = bytes([
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02,
    0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0xE7,
    0x05, 0x07, 0x19, 0x00, 0x29, 0xE7, 0x81, 0x00,
    0xC0,
])

VENDOR_REPORT_DESC = bytes([
    0x06, 0x52, 0xFF, 0x09, 0x02, 0xA1, 0x01,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, VENDOR_SIZE,
    0x09, 0x03, 0x81, 0x02, 0x09, 0x04, 0x91, 0x02, 0xC0,
])

DEVICE_DESC = bytes([
    18, 1, 0x10, 0x01, 0, 0, 0, EP0_SIZE,
    CH552_VID & 0xFF, (CH552_VID >> 8) & 0xFF,
    CH552_PID & 0xFF, (CH552_PID >> 8) & 0xFF,
    CH552_BCD_DEVICE & 0xFF, (CH552_BCD_DEVICE >> 8) & 0xFF,
    0, 1, 2, 1,
])

CONFIG_DESC = bytes([
    9, 2, 66, 0, 2, 1, 0, 0x80, 50,
    9, 4, 0, 0, 1, 3, 1, 1, 0,
    9, 0x21, 0x11, 0x01, 0, 1, 0x22, len(KBD_REPORT_DESC), 0,
    7, 5, 0x81, 3, KBD_SIZE, 0, 1,
    9, 4, 1, 0, 2, 3, 0, 0, 0,
    9, 0x21, 0x11, 0x01, 0, 1, 0x22, len(VENDOR_REPORT_DESC), 0,
    7, 5, 0x82, 3, VENDOR_SIZE, 0, 1,
    7, 5, 0x02, 3, VENDOR_SIZE, 0, 1,
])

LANG_DESC = bytes([4, 3, 0x09, 0x04])

# ── Exact Protocol v3 (0x30) constants (from firmware/Ch552WebHid/v2/Layout.h) ──
BOARD_CH552 = 0x52
PROTOCOL_V3 = 0x30
LAYOUT_ID = 0x01
BOOT0_VERSION = 0x02
BOOT0_ABI = 0x01
BOOT1_VERSION = 0x01
APP_VERSION = 0x02
CFG_VERSION = 2
CFG_HDR_SIZE = 16
CFG_SIZE = 0x0800
CFG_MAX_CMD = CFG_SIZE - CFG_HDR_SIZE
CFG_ACTION_URL = 0
CFG_ACTION_SCRIPT = 1
CFG_FMT_HTTP = 1
CFG_FMT_SHORT = 4
NAME_MAX_BYTES = 64

JRN_CONFIRMED = 3
JRN_WIPED = 5
ROLE_NORMAL = 2
INFO_FLAG_APP_VALID = 0x04
INFO_FLAG_CFG_VALID = 0x08
INFO_FLAG_WIPED = 0x10

OBJ_CONFIG = 2
OBJ_NAME = 3
OBJ_IDENTITY = 6

OP_INFO = 1
OP_HOLD = 2
OP_ENTER_BOOT0 = 3
OP_BEGIN = 4
OP_DATA = 5
OP_COMMIT = 6
OP_READ = 8
OP_CANCEL = 9
OP_REBOOT = 13
OP_WIPE_DATA = 14

ST_OK = 0
ST_FRAME = 1
ST_TARGET = 2
ST_ORDER = 3
ST_POWER = 4
ST_CONTENT = 6

# ── Exact ASCII -> HID usage table (from firmware/Ch552WebHid/v2/OnlyAMain.c) ──
SHIFT_BIT = 0x80
KEY_MOD_LSHIFT = 0x02
LED_CAPS_LOCK = 0x02
USAGE_CAPSLOCK = 0x39

ASCII_HID_MAP = [
    0x2C, 0x1E | SHIFT_BIT, 0x34 | SHIFT_BIT, 0x20 | SHIFT_BIT, 0x21 | SHIFT_BIT, 0x22 | SHIFT_BIT,
    0x24 | SHIFT_BIT, 0x34, 0x26 | SHIFT_BIT, 0x27 | SHIFT_BIT, 0x25 | SHIFT_BIT, 0x2E | SHIFT_BIT,
    0x36, 0x2D, 0x37, 0x38,
    0x27, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
    0x33 | SHIFT_BIT, 0x33, 0x36 | SHIFT_BIT, 0x2E, 0x37 | SHIFT_BIT, 0x38 | SHIFT_BIT, 0x1F | SHIFT_BIT,
    0x04 | SHIFT_BIT, 0x05 | SHIFT_BIT, 0x06 | SHIFT_BIT, 0x07 | SHIFT_BIT, 0x08 | SHIFT_BIT, 0x09 | SHIFT_BIT,
    0x0A | SHIFT_BIT, 0x0B | SHIFT_BIT, 0x0C | SHIFT_BIT, 0x0D | SHIFT_BIT, 0x0E | SHIFT_BIT, 0x0F | SHIFT_BIT,
    0x10 | SHIFT_BIT, 0x11 | SHIFT_BIT, 0x12 | SHIFT_BIT, 0x13 | SHIFT_BIT, 0x14 | SHIFT_BIT, 0x15 | SHIFT_BIT,
    0x16 | SHIFT_BIT, 0x17 | SHIFT_BIT, 0x18 | SHIFT_BIT, 0x19 | SHIFT_BIT, 0x1A | SHIFT_BIT, 0x1B | SHIFT_BIT,
    0x1C | SHIFT_BIT, 0x1D | SHIFT_BIT,
    0x2F, 0x31, 0x30, 0x23 | SHIFT_BIT, 0x2D | SHIFT_BIT, 0x35,
    0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
    0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D,
    0x2F | SHIFT_BIT, 0x31 | SHIFT_BIT, 0x30 | SHIFT_BIT, 0x35 | SHIFT_BIT, 0x00,
]


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            crc = ((crc << 1) ^ (0x1021 if (crc & 0x8000) else 0)) & 0xFFFF
    return crc


def normalize_serial(raw: str) -> str:
    s = raw.strip().upper()
    if len(s) != 8 or any(c not in "0123456789ABCDEF" for c in s):
        raise ValueError(f"CH552 serial must be 8 hex chars, got: {raw!r}")
    if s in ("00000000", "FFFFFFFF"):
        raise ValueError(f"CH552 serial cannot be sentinel value: {s}")
    return s


def encode_usb_string_desc(text: str) -> bytes:
    utf16 = text.encode("utf-16-le")
    if len(utf16) > 64:
        utf16 = utf16[:64]
    return bytes([len(utf16) + 2, 3]) + utf16


def ep_to_index(ep: int) -> int:
    return ((ep & 0x80) >> 3) | (ep & 0x0F)


class Ch552DeviceState:
    """In-memory model of the CH552 Composite USB HID device and Protocol v3 state."""

    def __init__(self, serial: str = "1A2B3C4D", product: str = "ChaoXing-Plus-Tools"):
        self.serial = normalize_serial(serial)
        self.uid = bytes.fromhex(self.serial)
        self.default_product = product
        self.custom_name_utf16 = b""
        self.configured = 0
        self.alt_settings = {0: 0, 1: 0}
        self.kbd_protocol = 1
        self.kbd_idle_rate = 0
        self.vendor_idle_rate = 0
        self.kbd_leds = 0
        self.kbd_has_led = False
        self.kbd_led_events: list[int] = []
        self.last_kbd_report = bytes(KBD_SIZE)
        self.last_vendor_rx = bytes(VENDOR_SIZE)
        self.last_vendor_tx = bytes(VENDOR_SIZE)

        # Protocol v3 object & config state
        self.jrn_state = JRN_CONFIRMED
        self.jrn_gen = 1
        self.jrn_tx = 1
        self.active_obj = 0
        self.cur_tok = 0
        self.obj_len = 0
        self.obj_rx = 0
        self.expect_crc = 0
        self.staging = bytearray()

        self.cfg_valid = False
        self.cfg_blob = b""
        self.cfg_len = 0xFFFF
        self.cfg_max_uses = 0
        self.cfg_rem_uses = 0xFFFF
        self.boot0_digest = bytes.fromhex("1122334455667788")
        self.onlya_digest = bytes.fromhex("AABBCCDDEEFF0011")

        # Telemetry counters
        self.reset_count = 0
        self.serial_desc_reads = 0
        self.product_desc_reads = 0
        self.kbd_report_desc_reads = 0
        self.vendor_report_desc_reads = 0
        self.vendor_rx_count = 0
        self.vendor_tx_count = 0
        self.kbd_reports_sent = 0

    def product_text(self) -> str:
        if self.custom_name_utf16:
            return self.custom_name_utf16.decode("utf-16-le", errors="replace")
        return self.default_product

    def product_desc(self) -> bytes:
        if self.custom_name_utf16:
            return bytes([len(self.custom_name_utf16) + 2, 3]) + self.custom_name_utf16
        return encode_usb_string_desc(self.default_product)

    def serial_desc(self) -> bytes:
        return encode_usb_string_desc(self.serial)

    def _validate_name_utf16(self, data: bytes) -> bool:
        if len(data) > NAME_MAX_BYTES or (len(data) & 1):
            return False
        high = False
        for i in range(0, len(data), 2):
            c = data[i] | (data[i + 1] << 8)
            if c < 32 or (0x7F <= c <= 0x9F) or c in (0x2028, 0x2029):
                return False
            if (i == 0 or i + 2 == len(data)) and c == 32:
                return False
            if high != (0xDC00 <= c <= 0xDFFF):
                return False
            high = 0xD800 <= c <= 0xDBFF
        return not high

    def _validate_config(self, blob: bytes) -> Optional[tuple[int, int, int]]:
        if len(blob) < CFG_HDR_SIZE or len(blob) > CFG_SIZE:
            return None
        if blob[0:4] != b"TKHW" or blob[4] != CFG_VERSION:
            return None
        act, fmt = blob[5], blob[6]
        cmd_len = struct.unpack_from("<H", blob, 8)[0]
        if cmd_len > CFG_MAX_CMD or CFG_HDR_SIZE + cmd_len != len(blob):
            return None
        if act == CFG_ACTION_URL:
            if cmd_len != 0 or fmt != 0:
                return None
        elif act == CFG_ACTION_SCRIPT:
            if cmd_len == 0 or not (CFG_FMT_HTTP <= fmt <= CFG_FMT_SHORT):
                return None
        else:
            return None
        payload = blob[CFG_HDR_SIZE:CFG_HDR_SIZE + cmd_len]
        if any(ch < 0x20 or ch > 0x7E for ch in payload):
            return None
        calc_crc = crc16_ccitt(blob[0:12] + payload)
        stored_crc = struct.unpack_from("<H", blob, 12)[0]
        if calc_crc != stored_crc:
            return None
        max_uses = struct.unpack_from("<H", blob, 10)[0]
        return cmd_len, max_uses, stored_crc

    def _fill_info(self, pkt: bytearray) -> None:
        flags = ROLE_NORMAL | INFO_FLAG_APP_VALID
        rem = 0xFFFF
        if self.cfg_valid:
            flags |= INFO_FLAG_CFG_VALID
            if self.cfg_max_uses > 0:
                rem = self.cfg_rem_uses
        if self.jrn_state == JRN_WIPED:
            flags |= INFO_FLAG_WIPED
        pkt[7] = flags
        struct.pack_into("<HH", pkt, 8, self.jrn_gen, self.jrn_tx)
        pkt[12:16] = self.uid
        pkt[16] = BOARD_CH552
        pkt[17] = LAYOUT_ID
        pkt[18] = BOOT0_VERSION
        pkt[19] = BOOT1_VERSION
        pkt[20] = BOOT0_ABI
        pkt[21] = APP_VERSION
        pkt[22] = (self.jrn_state & 0x0F) | ((self.active_obj & 0x0F) << 4)
        pkt[23] = len(self.custom_name_utf16)
        struct.pack_into("<HHH", pkt, 24, self.cfg_len if self.cfg_valid else 0xFFFF,
                         self.cfg_max_uses if self.cfg_valid else 0, rem)

    def handle_vendor_packet(self, raw: bytes) -> bytes:
        if len(raw) < VENDOR_SIZE:
            raw = raw + bytes(VENDOR_SIZE - len(raw))
        pkt = bytearray(raw[:VENDOR_SIZE])
        self.last_vendor_rx = bytes(pkt)
        self.vendor_rx_count += 1

        op = pkt[3]
        obj = pkt[6]
        n = pkt[7]
        pos, tx = struct.unpack_from("<HH", pkt, 8)
        recv_crc = struct.unpack_from("<H", pkt, 30)[0]

        st = ST_OK
        if pkt[0:2] != b"TK" or pkt[2] != PROTOCOL_V3 or recv_crc != crc16_ccitt(bytes(pkt[:30])):
            st = ST_FRAME
        elif op == OP_INFO:
            st = ST_OK
        elif tx == 0:
            st = ST_ORDER
        elif op != OP_DATA and bytes(pkt[12:16]) != self.uid:
            st = ST_TARGET
        elif op in (OP_HOLD, OP_ENTER_BOOT0, OP_REBOOT):
            st = ST_ORDER if (op != OP_HOLD and self.active_obj) else ST_OK
        elif op == OP_READ:
            if obj == OBJ_IDENTITY:
                if pos != 0 or n != 16:
                    st = ST_TARGET
                else:
                    pkt[12:20] = self.boot0_digest
                    pkt[20:28] = self.onlya_digest
            elif obj == OBJ_CONFIG:
                if not self.cfg_valid:
                    st = ST_TARGET
                elif n > 16 or pos > len(self.cfg_blob) or n > len(self.cfg_blob) - pos:
                    st = ST_TARGET
                else:
                    pkt[12:12 + n] = self.cfg_blob[pos:pos + n]
            elif obj == OBJ_NAME:
                sz = len(self.custom_name_utf16)
                if n > 16 or pos > sz or n > sz - pos:
                    st = ST_TARGET
                else:
                    pkt[12:12 + n] = self.custom_name_utf16[pos:pos + n]
            else:
                st = ST_TARGET
        elif op == OP_WIPE_DATA:
            if n != 5:
                st = ST_POWER
            elif self.active_obj:
                st = ST_ORDER
            else:
                self.cfg_valid = False
                self.cfg_blob = b""
                self.cfg_len = 0xFFFF
                self.cfg_max_uses = 0
                self.cfg_rem_uses = 0xFFFF
                self.jrn_state = JRN_WIPED
                self.jrn_gen = (self.jrn_gen + 1) & 0xFFFF
                st = ST_OK
        elif op == OP_BEGIN:
            if n != 5:
                st = ST_POWER
            elif self.active_obj or tx == self.cur_tok:
                st = ST_ORDER
            elif obj == OBJ_CONFIG:
                if pos < CFG_HDR_SIZE or pos > CFG_SIZE:
                    st = ST_TARGET
                else:
                    self.cfg_valid = False
                    self.cfg_len = 0xFFFF
                    self.active_obj = obj
                    self.cur_tok = tx
                    self.obj_len = pos
                    self.obj_rx = 0
                    self.expect_crc = struct.unpack_from("<H", pkt, 16)[0]
                    self.staging = bytearray(pos)
            elif obj == OBJ_NAME:
                if pos > NAME_MAX_BYTES or (pos & 1):
                    st = ST_TARGET
                else:
                    self.active_obj = obj
                    self.cur_tok = tx
                    self.obj_len = pos
                    self.obj_rx = 0
                    self.expect_crc = struct.unpack_from("<H", pkt, 16)[0]
                    self.staging = bytearray(pos)
            else:
                st = ST_TARGET
        elif not self.active_obj or obj != self.active_obj or tx != self.cur_tok:
            st = ST_ORDER
        elif op == OP_CANCEL:
            self.active_obj = 0
            st = ST_OK
        elif op == OP_DATA:
            rem = self.obj_len - self.obj_rx
            if n == 0 or n > 16 or pos != self.obj_rx or n > rem or ((n & 1) and n != rem):
                st = ST_ORDER
            else:
                self.staging[pos:pos + n] = pkt[12:12 + n]
                self.obj_rx += n
                st = ST_OK
        elif op == OP_COMMIT:
            if self.obj_rx != self.obj_len:
                st = ST_ORDER
            else:
                self.active_obj = 0
                if obj == OBJ_NAME:
                    data = bytes(self.staging)
                    if not self._validate_name_utf16(data) or crc16_ccitt(data) != self.expect_crc:
                        st = ST_CONTENT
                    else:
                        self.custom_name_utf16 = data
                        st = ST_OK
                elif obj == OBJ_CONFIG:
                    blob = bytearray(self.staging)
                    blob[14] = 0x5A
                    blob[15] = 0xA5
                    parsed = self._validate_config(bytes(blob))
                    if not parsed or (self.expect_crc and parsed[2] != self.expect_crc):
                        st = ST_CONTENT
                    else:
                        cmd_len, max_uses, _ = parsed
                        self.cfg_blob = bytes(blob)
                        self.cfg_len = cmd_len
                        self.cfg_max_uses = max_uses
                        self.cfg_rem_uses = max_uses if max_uses > 0 else 0xFFFF
                        self.cfg_valid = True
                        self.jrn_state = JRN_CONFIRMED
                        st = ST_OK
        else:
            st = ST_ORDER

        pkt[3] = op | 0x80
        pkt[6] = st
        if pkt[3] == (OP_INFO | 0x80):
            self._fill_info(pkt)
        else:
            pkt[7] = ROLE_NORMAL
            if pkt[3] != (OP_READ | 0x80):
                struct.pack_into("<H", pkt, 8, self.obj_rx)
        struct.pack_into("<H", pkt, 30, crc16_ccitt(bytes(pkt[:30])))
        reply = bytes(pkt)
        self.last_vendor_tx = reply
        self.vendor_tx_count += 1
        return reply

    def handle_control(self, requesttype: int, request: int, value: int, index: int, length: int, data: bytes) -> tuple[int, bytes]:
        """Handle EP0 control transfer; returns (usb_redir_status, response_data)."""
        is_in = bool(requesttype & 0x80)
        low = value & 0xFF
        high = (value >> 8) & 0xFF

        if is_in:
            if request == 0x06:  # GET_DESCRIPTOR
                if requesttype == 0x80 and high == 3:
                    if low == 0:
                        return USB_REDIR_SUCCESS, LANG_DESC[:length]
                    if low == 1:
                        self.product_desc_reads += 1
                        return USB_REDIR_SUCCESS, self.product_desc()[:length]
                    if low == 2:
                        self.serial_desc_reads += 1
                        return USB_REDIR_SUCCESS, self.serial_desc()[:length]
                    return USB_REDIR_STALL, b""
                if requesttype == 0x80 and index == 0 and low == 0:
                    if high == 1:
                        return USB_REDIR_SUCCESS, DEVICE_DESC[:length]
                    if high == 2:
                        return USB_REDIR_SUCCESS, CONFIG_DESC[:length]
                    return USB_REDIR_STALL, b""
                if requesttype == 0x81 and index in (0, 1) and low == 0:
                    if high == 0x21:
                        off = 43 if index == 1 else 18
                        return USB_REDIR_SUCCESS, CONFIG_DESC[off:off + 9][:length]
                    if high == 0x22:
                        if index == 0:
                            self.kbd_report_desc_reads += 1
                            return USB_REDIR_SUCCESS, KBD_REPORT_DESC[:length]
                        self.vendor_report_desc_reads += 1
                        return USB_REDIR_SUCCESS, VENDOR_REPORT_DESC[:length]
                return USB_REDIR_STALL, b""

            if requesttype == 0xA1 and index in (0, 1):
                if request == 0x02:  # HID_GET_IDLE
                    rate = self.vendor_idle_rate if index == 1 else self.kbd_idle_rate
                    return USB_REDIR_SUCCESS, bytes([rate])[:length]
                if request == 0x03 and index == 0:  # HID_GET_PROTOCOL
                    return USB_REDIR_SUCCESS, bytes([self.kbd_protocol])[:length]
                if request == 0x01:  # HID_GET_REPORT
                    if index == 0 and high == 1:
                        return USB_REDIR_SUCCESS, self.last_kbd_report[:length]
                    if index == 1 and high in (1, 2):
                        buf = self.last_vendor_tx if high == 1 else self.last_vendor_rx
                        return USB_REDIR_SUCCESS, buf[:length]
                return USB_REDIR_STALL, b""

            if request == 0x00 and requesttype in (0x80, 0x81, 0x82):  # GET_STATUS
                return USB_REDIR_SUCCESS, b"\x00\x00"[:length]
            if request == 0x08 and requesttype == 0x80:  # GET_CONFIGURATION
                return USB_REDIR_SUCCESS, bytes([self.configured])[:length]
            if request == 0x0A and requesttype == 0x81 and index in (0, 1):  # GET_INTERFACE
                return USB_REDIR_SUCCESS, bytes([self.alt_settings.get(index, 0)])[:length]
            return USB_REDIR_STALL, b""

        # OUT control transfers
        if requesttype == 0x21 and index in (0, 1):
            if request == 0x0A:  # HID_SET_IDLE
                if index == 0:
                    self.kbd_idle_rate = high
                else:
                    self.vendor_idle_rate = high
                return USB_REDIR_SUCCESS, b""
            if request == 0x0B and index == 0:  # HID_SET_PROTOCOL
                self.kbd_protocol = low
                return USB_REDIR_SUCCESS, b""
            if request == 0x09 and high == 2:  # HID_SET_REPORT (Output)
                if index == 0 and len(data) >= 1:
                    self.kbd_leds = data[0]
                    self.kbd_has_led = True
                    self.kbd_led_events.append(data[0])
                    return USB_REDIR_SUCCESS, b""
                if index == 1 and len(data) == VENDOR_SIZE:
                    self.handle_vendor_packet(data)
                    return USB_REDIR_SUCCESS, b""
            return USB_REDIR_STALL, b""

        if request in (0x01, 0x03) and requesttype in (0x00, 0x01, 0x02):  # CLEAR/SET_FEATURE
            return USB_REDIR_SUCCESS, b""
        if request == 0x09 and requesttype == 0x00:  # SET_CONFIGURATION
            self.configured = low
            return USB_REDIR_SUCCESS, b""
        if request == 0x0B and requesttype == 0x01 and index in (0, 1):  # SET_INTERFACE
            self.alt_settings[index] = low
            return USB_REDIR_SUCCESS, b""
        return USB_REDIR_STALL, b""


class UsbRedirCh552Server:
    """QEMU usbredir Unix socket server presenting a virtual CH552 Composite HID device."""

    def __init__(self, sock_path: str, serial: str = "1A2B3C4D", product: str = "ChaoXing-Plus-Tools",
                 log_path: Optional[str] = None):
        self.sock_path = sock_path
        self.state = Ch552DeviceState(serial=serial, product=product)
        self.log_path = log_path
        self._log_lock = threading.Lock()
        self._tx_lock = threading.Lock()
        self._state_lock = threading.Lock()
        self._led_event = threading.Event()
        self._disconnect_ack = threading.Event()
        self.ready = threading.Event()
        self._stop = threading.Event()

        self._srv_sock: Optional[socket.socket] = None
        self._conn: Optional[socket.socket] = None
        self._peer_caps = 0
        self._use_64bit_ids = False
        self._attached = False
        self._int_in_active: dict[int, bool] = {0x81: False, 0x82: False}
        self._pending_vendor_tx: list[bytes] = []

    def log(self, msg: str) -> None:
        line = f"[{time.strftime('%H:%M:%S')}] {msg}"
        with self._log_lock:
            print(line, flush=True)
            if self.log_path:
                with open(self.log_path, "a", encoding="utf-8") as fh:
                    fh.write(line + "\n")

    def _has_cap(self, cap: int) -> bool:
        return bool((OUR_CAPS & self._peer_caps) & (1 << cap))

    def _pack_packet(self, pkt_type: int, pkt_id: int, payload: bytes, force_32bit_id: bool = False) -> bytes:
        if force_32bit_id or not self._use_64bit_ids:
            hdr = struct.pack("<III", pkt_type, len(payload), pkt_id & 0xFFFFFFFF)
        else:
            hdr = struct.pack("<IIQ", pkt_type, len(payload), pkt_id)
        return hdr + payload

    def _send_packet(self, pkt_type: int, pkt_id: int, payload: bytes = b"", force_32bit_id: bool = False) -> bool:
        with self._tx_lock:
            conn = self._conn
            if conn is None:
                return False
            raw = self._pack_packet(pkt_type, pkt_id, payload, force_32bit_id=force_32bit_id)
            try:
                conn.sendall(raw)
                return True
            except OSError as exc:
                self.log(f"send failed (type={pkt_type}): {exc}")
                return False

    def _build_hello_payload(self) -> bytes:
        ver = b"ch552-usbredir-emu 1.0".ljust(64, b"\x00")[:64]
        return ver + struct.pack("<I", OUR_CAPS)

    def _build_interface_info_payload(self) -> bytes:
        iface = bytearray(32)
        icls = bytearray(32)
        isub = bytearray(32)
        iproto = bytearray(32)
        # Interface 0: HID Boot Keyboard
        iface[0], icls[0], isub[0], iproto[0] = 0, 3, 1, 1
        # Interface 1: HID Vendor
        iface[1], icls[1], isub[1], iproto[1] = 1, 3, 0, 0
        return struct.pack("<I", 2) + bytes(iface) + bytes(icls) + bytes(isub) + bytes(iproto)

    def _build_ep_info_payload(self) -> bytes:
        ep_type = bytearray([USB_REDIR_TYPE_INVALID] * 32)
        ep_interval = bytearray(32)
        ep_iface = bytearray(32)
        ep_mps = [0] * 32
        ep_streams = [0] * 32

        # EP 0x81 IN (IF0 Boot Keyboard, 8 B, interval 1)
        i81 = ep_to_index(0x81)
        ep_type[i81] = USB_REDIR_TYPE_INTERRUPT
        ep_interval[i81] = 1
        ep_iface[i81] = 0
        ep_mps[i81] = KBD_SIZE

        # EP 0x82 IN (IF1 Vendor HID, 32 B, interval 1)
        i82 = ep_to_index(0x82)
        ep_type[i82] = USB_REDIR_TYPE_INTERRUPT
        ep_interval[i82] = 1
        ep_iface[i82] = 1
        ep_mps[i82] = VENDOR_SIZE

        # EP 0x02 OUT (IF1 Vendor HID, 32 B, interval 1)
        i02 = ep_to_index(0x02)
        ep_type[i02] = USB_REDIR_TYPE_INTERRUPT
        ep_interval[i02] = 1
        ep_iface[i02] = 1
        ep_mps[i02] = VENDOR_SIZE

        out = bytes(ep_type) + bytes(ep_interval) + bytes(ep_iface)
        if self._has_cap(CAP_EP_INFO_MAX_PACKET_SIZE):
            out += struct.pack("<32H", *ep_mps)
        if self._has_cap(CAP_BULK_STREAMS):
            out += struct.pack("<32I", *ep_streams)
        return out

    def _build_device_connect_payload(self) -> bytes:
        if self._has_cap(CAP_CONNECT_DEVICE_VERSION):
            return struct.pack(
                "<BBBBHHH",
                USB_REDIR_SPEED_FULL, 0, 0, 0,
                CH552_VID, CH552_PID, CH552_BCD_DEVICE,
            )
        return struct.pack(
            "<BBBBHH",
            USB_REDIR_SPEED_FULL, 0, 0, 0,
            CH552_VID, CH552_PID,
        )

    def attach_device(self) -> bool:
        if self._conn is None:
            return False
        if self._attached:
            return True
        self._send_packet(PKT_INTERFACE_INFO, 0, self._build_interface_info_payload())
        self._send_packet(PKT_EP_INFO, 0, self._build_ep_info_payload())
        ok = self._send_packet(PKT_DEVICE_CONNECT, 0, self._build_device_connect_payload())
        if ok:
            self._attached = True
            self.log(f"virtual CH552 attached (VID={CH552_VID:04X} PID={CH552_PID:04X} SN={self.state.serial})")
        return ok

    def disconnect_device(self) -> bool:
        if self._conn is None or not self._attached:
            self._attached = False
            return True
        self._int_in_active[0x81] = False
        self._int_in_active[0x82] = False
        self._disconnect_ack.clear()
        ok = self._send_packet(PKT_DEVICE_DISCONNECT, 0, b"")
        self._attached = False
        if ok and self._has_cap(CAP_DEVICE_DISCONNECT_ACK):
            self._disconnect_ack.wait(0.5)
        self.log("virtual CH552 disconnected (hot-unplug)")
        return ok

    def send_interrupt_in(self, ep: int, payload: bytes) -> bool:
        if not self._attached or not self._int_in_active.get(ep, False):
            return False
        hdr = struct.pack("<BBH", ep, USB_REDIR_SUCCESS, len(payload))
        return self._send_packet(PKT_INTERRUPT_PACKET, 0, hdr + payload)

    def send_kbd_report(self, mod: int, usage: int) -> bool:
        report = bytes([mod & 0xFF, 0, usage & 0xFF, 0, 0, 0, 0, 0])
        with self._state_lock:
            self.state.last_kbd_report = report
            self.state.kbd_reports_sent += 1
        return self.send_interrupt_in(0x81, report)

    def type_ascii_text(self, text: str, toggle_capslock: bool = True, key_delay_ms: int = 25) -> dict:
        """Type ASCII text over EP 0x81 using the exact OnlyAMain.c CapsLock + Shift logic."""
        if not self._attached or not self._int_in_active.get(0x81, False):
            raise RuntimeError("CH552 keyboard interface (EP 0x81) is not active")

        delay = max(0.005, key_delay_ms / 1000.0)
        caps_before = bool(self.state.kbd_leds & LED_CAPS_LOCK)
        caps_toggled_on = False
        led_saw_on = False
        led_saw_restore = False

        # Ensure clean starting state
        self.send_kbd_report(0, 0)
        time.sleep(delay)

        if toggle_capslock and not caps_before:
            self._led_event.clear()
            self.send_kbd_report(0, USAGE_CAPSLOCK)
            time.sleep(max(delay, 0.03))
            self.send_kbd_report(0, 0)
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline:
                if self.state.kbd_leds & LED_CAPS_LOCK:
                    led_saw_on = True
                    break
                self._led_event.wait(0.05)
                self._led_event.clear()
            caps_toggled_on = True
            time.sleep(max(delay, 0.05))

        caps_now = bool(self.state.kbd_leds & LED_CAPS_LOCK)
        cur_mod = 0
        typed_chars = 0

        for ch_str in text:
            ch = ord(ch_str)
            if ch < 0x20 or ch >= 0x7F:
                continue
            entry = ASCII_HID_MAP[ch - 0x20]
            mod = KEY_MOD_LSHIFT if (entry & SHIFT_BIT) else 0
            usage = entry & 0x7F
            if caps_now:
                if ord("a") <= ch <= ord("z"):
                    mod |= KEY_MOD_LSHIFT
                elif ord("A") <= ch <= ord("Z"):
                    mod &= ~KEY_MOD_LSHIFT
            if mod != cur_mod:
                cur_mod = mod
                self.send_kbd_report(cur_mod, 0)
                time.sleep(delay)
            self.send_kbd_report(cur_mod, usage)
            time.sleep(delay)
            self.send_kbd_report(cur_mod, 0)
            time.sleep(delay)
            typed_chars += 1

        if cur_mod:
            self.send_kbd_report(0, 0)
            time.sleep(delay)

        if caps_toggled_on and bool(self.state.kbd_leds & LED_CAPS_LOCK) != caps_before:
            self._led_event.clear()
            self.send_kbd_report(0, USAGE_CAPSLOCK)
            time.sleep(max(delay, 0.03))
            self.send_kbd_report(0, 0)
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline:
                if bool(self.state.kbd_leds & LED_CAPS_LOCK) == caps_before:
                    led_saw_restore = True
                    break
                self._led_event.wait(0.05)
                self._led_event.clear()

        self.send_kbd_report(0, 0)
        return {
            "ok": True,
            "typed_chars": typed_chars,
            "caps_before": caps_before,
            "caps_toggled_on": caps_toggled_on,
            "led_saw_on": led_saw_on,
            "led_saw_restore": led_saw_restore,
            "kbd_leds_after": self.state.kbd_leds,
            "kbd_led_events": list(self.state.kbd_led_events),
        }

    def status_dict(self) -> dict:
        with self._state_lock:
            return {
                "connected": self._conn is not None,
                "attached": self._attached,
                "configured": self.state.configured,
                "serial": self.state.serial,
                "product": self.state.product_text(),
                "reset_count": self.state.reset_count,
                "serial_desc_reads": self.state.serial_desc_reads,
                "product_desc_reads": self.state.product_desc_reads,
                "kbd_report_desc_reads": self.state.kbd_report_desc_reads,
                "vendor_report_desc_reads": self.state.vendor_report_desc_reads,
                "int_in_active": {f"0x{k:02X}": v for k, v in self._int_in_active.items()},
                "vendor_rx_count": self.state.vendor_rx_count,
                "vendor_tx_count": self.state.vendor_tx_count,
                "kbd_reports_sent": self.state.kbd_reports_sent,
                "kbd_leds": self.state.kbd_leds,
                "kbd_has_led": self.state.kbd_has_led,
                "kbd_led_events": list(self.state.kbd_led_events),
                "cfg_valid": self.state.cfg_valid,
                "cfg_len": self.state.cfg_len if self.state.cfg_valid else None,
                "cfg_max_uses": self.state.cfg_max_uses if self.state.cfg_valid else 0,
                "cfg_rem_uses": self.state.cfg_rem_uses if self.state.cfg_valid else None,
            }

    @staticmethod
    def _recv_exact(conn: socket.socket, n: int) -> Optional[bytes]:
        buf = bytearray()
        while len(buf) < n:
            chunk = conn.recv(n - len(buf))
            if not chunk:
                return None
            buf.extend(chunk)
        return bytes(buf)

    def _handle_packet(self, pkt_type: int, pkt_id: int, payload: bytes) -> None:
        if pkt_type == PKT_HELLO:
            ver = payload[:64].split(b"\x00", 1)[0].decode("ascii", "replace")
            peer_caps = struct.unpack_from("<I", payload, 64)[0] if len(payload) >= 68 else 0
            self._peer_caps = peer_caps
            # Both sides sent hello with 32-bit id header; switch to 64-bit ids if mutually supported.
            self._send_packet(PKT_HELLO, 0, self._build_hello_payload(), force_32bit_id=True)
            self._use_64bit_ids = self._has_cap(CAP_64BITS_IDS)
            self.log(f"hello from peer={ver!r} peer_caps=0x{peer_caps:08X} use_64bit_ids={self._use_64bit_ids}")
            self.attach_device()
            return

        if pkt_type == PKT_RESET:
            with self._state_lock:
                self.state.reset_count += 1
                self.state.configured = 0
                self.state.active_obj = 0
            self._int_in_active[0x81] = False
            self._int_in_active[0x82] = False
            self._pending_vendor_tx.clear()
            self.log("usb reset")
            return

        if pkt_type == PKT_SET_CONFIGURATION:
            cfg = payload[0] if payload else 0
            with self._state_lock:
                self.state.configured = 1 if cfg else 0
                self.state.alt_settings = {0: 0, 1: 0}
            self._send_packet(PKT_INTERFACE_INFO, 0, self._build_interface_info_payload())
            self._send_packet(PKT_EP_INFO, 0, self._build_ep_info_payload())
            self._send_packet(PKT_CONFIGURATION_STATUS, pkt_id, struct.pack("<BB", USB_REDIR_SUCCESS, self.state.configured))
            self.log(f"set_configuration -> {self.state.configured}")
            return

        if pkt_type == PKT_GET_CONFIGURATION:
            self._send_packet(PKT_CONFIGURATION_STATUS, pkt_id, struct.pack("<BB", USB_REDIR_SUCCESS, self.state.configured))
            return

        if pkt_type == PKT_SET_ALT_SETTING:
            iface, alt = struct.unpack_from("<BB", payload, 0)
            st = USB_REDIR_SUCCESS if (iface in (0, 1) and alt == 0) else USB_REDIR_INVAL
            if st == USB_REDIR_SUCCESS:
                self.state.alt_settings[iface] = alt
            self._send_packet(PKT_ALT_SETTING_STATUS, pkt_id, struct.pack("<BBB", st, iface, alt))
            return

        if pkt_type == PKT_GET_ALT_SETTING:
            iface = payload[0] if payload else 0
            alt = self.state.alt_settings.get(iface, 0)
            st = USB_REDIR_SUCCESS if iface in (0, 1) else USB_REDIR_INVAL
            self._send_packet(PKT_ALT_SETTING_STATUS, pkt_id, struct.pack("<BBB", st, iface, alt))
            return

        if pkt_type == PKT_START_INTERRUPT_RECEIVING:
            ep = payload[0] if payload else 0
            st = USB_REDIR_SUCCESS if ep in (0x81, 0x82) else USB_REDIR_INVAL
            if st == USB_REDIR_SUCCESS:
                self._int_in_active[ep] = True
            self._send_packet(PKT_INTERRUPT_RECEIVING_STATUS, pkt_id, struct.pack("<BB", st, ep))
            self.log(f"start_interrupt_receiving ep=0x{ep:02X} status={st}")
            if ep == 0x82 and self._pending_vendor_tx:
                queued = list(self._pending_vendor_tx)
                self._pending_vendor_tx.clear()
                for rep in queued:
                    self.send_interrupt_in(0x82, rep)
            return

        if pkt_type == PKT_STOP_INTERRUPT_RECEIVING:
            ep = payload[0] if payload else 0
            if ep in self._int_in_active:
                self._int_in_active[ep] = False
            self._send_packet(PKT_INTERRUPT_RECEIVING_STATUS, pkt_id, struct.pack("<BB", USB_REDIR_SUCCESS, ep))
            return

        if pkt_type == PKT_CONTROL_PACKET:
            ep, req, reqtype, _st, val, idx, length = struct.unpack_from("<BBBBHHH", payload, 0)
            out_data = payload[10:]
            with self._state_lock:
                leds_before = self.state.kbd_leds
                st, resp = self.state.handle_control(reqtype, req, val, idx, length, out_data)
                leds_changed = (self.state.kbd_leds != leds_before) or (
                    reqtype == 0x21 and req == 0x09 and idx == 0
                )
            if leds_changed:
                self._led_event.set()
                self.log(f"kbd LED SET_REPORT -> 0x{self.state.kbd_leds:02X}")
            resp_len = len(resp) if (reqtype & 0x80) else 0
            hdr = struct.pack("<BBBBHHH", ep, req, reqtype, st, val, idx, resp_len)
            self._send_packet(PKT_CONTROL_PACKET, pkt_id, hdr + (resp if (reqtype & 0x80) else b""))
            return

        if pkt_type == PKT_INTERRUPT_PACKET:
            ep, _st, length = struct.unpack_from("<BBH", payload, 0)
            data = payload[4:4 + length]
            if ep == 0x02:
                # ACK interrupt OUT transfer immediately, then push Protocol v3 response on EP 0x82 IN.
                self._send_packet(PKT_INTERRUPT_PACKET, pkt_id, struct.pack("<BBH", ep, USB_REDIR_SUCCESS, 0))
                with self._state_lock:
                    reply = self.state.handle_vendor_packet(data)
                if not self.send_interrupt_in(0x82, reply):
                    self._pending_vendor_tx.append(reply)
            else:
                self._send_packet(PKT_INTERRUPT_PACKET, pkt_id, struct.pack("<BBH", ep, USB_REDIR_STALL, 0))
            return

        if pkt_type == PKT_DEVICE_DISCONNECT_ACK:
            self._disconnect_ack.set()
            return
        if pkt_type == PKT_CANCEL_DATA_PACKET:
            return

        self.log(f"unhandled usbredir packet type={pkt_type} len={len(payload)}")

    def _serve_client(self, conn: socket.socket) -> None:
        self._conn = conn
        self._use_64bit_ids = False
        self._peer_caps = 0
        self._attached = False
        self._int_in_active = {0x81: False, 0x82: False}
        self._pending_vendor_tx.clear()
        self.log("QEMU usbredir client connected")
        try:
            while not self._stop.is_set():
                hdr_len = 16 if self._use_64bit_ids else 12
                hdr = self._recv_exact(conn, hdr_len)
                if hdr is None:
                    break
                if self._use_64bit_ids:
                    pkt_type, length, pkt_id = struct.unpack("<IIQ", hdr)
                else:
                    pkt_type, length, pkt_id = struct.unpack("<III", hdr)
                if length > 1024 * 1024:
                    self.log(f"invalid usbredir packet length={length}")
                    break
                payload = self._recv_exact(conn, length) if length else b""
                if payload is None:
                    break
                self._handle_packet(pkt_type, pkt_id, payload)
        except OSError as exc:
            self.log(f"client socket error: {exc}")
        finally:
            self.log("QEMU usbredir client disconnected")
            with self._tx_lock:
                self._conn = None
            self._attached = False
            try:
                conn.close()
            except OSError:
                pass

    def serve_forever(self) -> None:
        sock_file = Path(self.sock_path)
        sock_file.parent.mkdir(parents=True, exist_ok=True)
        if sock_file.exists():
            sock_file.unlink()
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(self.sock_path)
        os.chmod(self.sock_path, 0o666)
        srv.listen(4)
        srv.settimeout(0.5)
        self._srv_sock = srv
        self.ready.set()
        self.log(f"listening on {self.sock_path} (SN={self.state.serial})")
        try:
            while not self._stop.is_set():
                try:
                    conn, _ = srv.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                self._serve_client(conn)
        finally:
            try:
                srv.close()
            except OSError:
                pass
            if sock_file.exists():
                try:
                    sock_file.unlink()
                except OSError:
                    pass

    def stop(self) -> None:
        self._stop.set()
        with self._tx_lock:
            if self._conn is not None:
                try:
                    self._conn.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
                try:
                    self._conn.close()
                except OSError:
                    pass
                self._conn = None
        if self._srv_sock is not None:
            try:
                self._srv_sock.close()
            except OSError:
                pass


def make_control_server(emu: UsbRedirCh552Server, port: int) -> ThreadingHTTPServer:
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args) -> None:
            return

        def _reply(self, code: int, obj: dict) -> None:
            body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self) -> None:
            if self.path == "/status":
                self._reply(200, emu.status_dict())
            else:
                self._reply(404, {"error": "not found"})

        def do_POST(self) -> None:
            n = int(self.headers.get("Content-Length", "0") or "0")
            raw = self.rfile.read(n) if n > 0 else b"{}"
            try:
                body = json.loads(raw.decode("utf-8")) if raw else {}
            except Exception as exc:
                self._reply(400, {"error": f"bad json: {exc}"})
                return

            if self.path == "/type":
                text = str(body.get("text", ""))
                toggle_caps = bool(body.get("toggle_capslock", True))
                delay_ms = int(body.get("key_delay_ms", 25))
                try:
                    res = emu.type_ascii_text(text, toggle_capslock=toggle_caps, key_delay_ms=delay_ms)
                    self._reply(200, res)
                except Exception as exc:
                    self._reply(409, {"error": str(exc)})
            elif self.path == "/disconnect":
                ok = emu.disconnect_device()
                self._reply(200, {"ok": ok, "attached": emu._attached})
            elif self.path == "/connect":
                ok = emu.attach_device()
                self._reply(200 if ok else 409, {"ok": ok, "attached": emu._attached})
            elif self.path == "/shutdown":
                self._reply(200, {"ok": True})
                threading.Thread(target=emu.stop, daemon=True).start()
            else:
                self._reply(404, {"error": "not found"})

    return ThreadingHTTPServer(("127.0.0.1", port), Handler)


def main() -> int:
    ap = argparse.ArgumentParser(description="Virtual CH552 Composite USB HID device over QEMU usbredir")
    ap.add_argument("--socket", required=True, help="Unix socket path for QEMU chardev")
    ap.add_argument("--control-port", type=int, default=18552, help="Localhost HTTP control API port (0=disabled)")
    ap.add_argument("--serial", default="1A2B3C4D", help="8-hex CH552 chip unique ID")
    ap.add_argument("--product", default="ChaoXing-Plus-Tools", help="Initial USB product string")
    ap.add_argument("--log", default=None, help="Optional log file path")
    args = ap.parse_args()

    emu = UsbRedirCh552Server(args.socket, serial=args.serial, product=args.product, log_path=args.log)
    httpd: Optional[ThreadingHTTPServer] = None
    if args.control_port > 0:
        httpd = make_control_server(emu, args.control_port)
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        emu.log(f"control API listening on http://127.0.0.1:{args.control_port}")

    def on_sig(_sig, _frame) -> None:
        emu.stop()

    signal.signal(signal.SIGTERM, on_sig)
    signal.signal(signal.SIGINT, on_sig)

    try:
        emu.serve_forever()
    finally:
        if httpd is not None:
            httpd.shutdown()
            httpd.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
