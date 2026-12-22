"""Local PC live scan, GATT, and generated btsig decode against the Thingy."""

from __future__ import annotations

import asyncio
import json
import os
import subprocess
import time
from pathlib import Path

import pytest

import btsig_host

REPO_ROOT = Path(__file__).resolve().parents[4]
LOG_DIR = REPO_ROOT / ".tmp"
TARGET_MAC = os.getenv("THINGY52_BLE_ADDRESS", "D9:D3:74:11:41:E2")
TARGET_NAME = os.getenv("THINGY52_BLE_NAME", "T52-D359E2B8")
ADAPTER = os.getenv("THINGY52_BLE_ADAPTER", "hci0")

ESS = "0000181a-0000-1000-8000-00805f9b34fb"
BAS = "0000180f-0000-1000-8000-00805f9b34fb"
VENDOR_AQ = "7e3faf03-93a1-4139-9910-b638b7027ae4"
TEMP = "00002a6e-0000-1000-8000-00805f9b34fb"
HUM = "00002a6f-0000-1000-8000-00805f9b34fb"
PRESS = "00002a6d-0000-1000-8000-00805f9b34fb"
CO2 = "00002b8c-0000-1000-8000-00805f9b34fb"
VOC = "00002be7-0000-1000-8000-00805f9b34fb"
BATTERY_LEVEL = "00002a19-0000-1000-8000-00805f9b34fb"
BATTERY_STATUS = "00002bed-0000-1000-8000-00805f9b34fb"
CCCD = "00002902-0000-1000-8000-00805f9b34fb"
CUD = "00002901-0000-1000-8000-00805f9b34fb"
VALID_RANGE = "00002906-0000-1000-8000-00805f9b34fb"
ES_MEASUREMENT = "0000290c-0000-1000-8000-00805f9b34fb"
ES_TRIGGER = "0000290d-0000-1000-8000-00805f9b34fb"
ES_CONFIGURATION = "0000290b-0000-1000-8000-00805f9b34fb"

CHAR_NAMES = {
    TEMP: "temperature",
    HUM: "humidity",
    PRESS: "pressure",
    CO2: "co2",
    VOC: "voc",
    BATTERY_LEVEL: "battery_level",
    BATTERY_STATUS: "battery_level_status",
}
DESC_KINDS = {
    CCCD: "cccd",
    CUD: "cud",
    VALID_RANGE: "valid_range",
    ES_MEASUREMENT: "es_measurement",
    ES_TRIGGER: "es_trigger",
}
ESS_CHARS = {TEMP, HUM, PRESS}
VENDOR_FORBIDDEN_DESCS = {ES_MEASUREMENT, ES_TRIGGER, ES_CONFIGURATION}


def _run(command: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(command, check=False, text=True, capture_output=True)


def _clear_bluez_cache() -> str:
    result = _run(["bluetoothctl", "remove", TARGET_MAC])
    return (result.stdout or "") + (result.stderr or "")


def _bluetoothctl_scan(timeout_seconds: int = 12) -> str:
    """Scan with an interactive bluetoothctl session.

    `bluetoothctl --timeout scan on` often misses the Thingy when stdin is not a TTY.
    """
    proc = subprocess.Popen(
        ["bluetoothctl"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if proc.stdin is None:
        raise RuntimeError("bluetoothctl stdin is unavailable")
    proc.stdin.write("menu scan\nduplicate-data on\ntransport le\nback\nscan on\n")
    proc.stdin.flush()
    time.sleep(timeout_seconds)
    proc.stdin.write(f"scan off\ninfo {TARGET_MAC}\nquit\n")
    proc.stdin.flush()
    try:
        output, _ = proc.communicate(timeout=8)
    except subprocess.TimeoutExpired:
        proc.kill()
        output, _ = proc.communicate()
    return output or ""


def _scan_found(scan_text: str, advertisement: dict[str, object]) -> bool:
    blob = scan_text.upper()
    address = str(advertisement.get("address", "")).upper()
    name = str(advertisement.get("name", ""))
    return (
        TARGET_MAC.upper() in blob
        or TARGET_NAME in scan_text
        or address == TARGET_MAC.upper()
        or name == TARGET_NAME
    )


def _ess_service_data_hex(service_data: dict[str, bytes]) -> str:
    for uuid, payload in service_data.items():
        if uuid.lower() == ESS:
            return bytes(payload).hex()
    raise AssertionError(f"ESS Service Data missing from scan: {sorted(service_data)}")


async def _scan_advertisement() -> dict[str, object]:
    from bleak import BleakScanner

    devices = await BleakScanner.discover(
        timeout=12.0,
        return_adv=True,
        bluez={"adapter": ADAPTER},
    )
    for address, (device, adv) in devices.items():
        name = device.name or adv.local_name or ""
        if address.upper() == TARGET_MAC.upper() or name == TARGET_NAME:
            return {
                "address": address,
                "name": name,
                "rssi": adv.rssi,
                "service_uuids": list(adv.service_uuids or []),
                "service_data": {
                    uuid: bytes(payload).hex() for uuid, payload in (adv.service_data or {}).items()
                },
            }
    raise AssertionError(f"scan did not find {TARGET_NAME} / {TARGET_MAC}")


def _descriptor_char_name(char_uuid: str) -> str:
    return CHAR_NAMES.get(char_uuid, "unattached")


async def _live_session() -> dict[str, object]:
    from bleak import BleakClient

    cache_clear = _clear_bluez_cache()
    scan_text = _bluetoothctl_scan()
    advertisement = await _scan_advertisement()
    if not _scan_found(scan_text, advertisement):
        raise AssertionError(f"scan did not find {TARGET_NAME}\n{scan_text}")
    ess_sd_hex = _ess_service_data_hex(
        {uuid: bytes.fromhex(payload) for uuid, payload in advertisement["service_data"].items()}
    )
    change_index_before = btsig_host.parse_fields(btsig_host.decode("ess-sd", ess_sd_hex))

    flags_note = "Flags octet was not captured live"
    btmon = _run(["timeout", "2", "btmon", "-T"])
    btmon_text = (btmon.stdout or "") + (btmon.stderr or "")
    if "Operation not permitted" in btmon_text or btmon.returncode != 0:
        flags_note = f"Flags capture unavailable: {btmon_text.strip() or 'btmon failed'}"

    record: dict[str, object] = {
        "cache_clear": cache_clear.strip(),
        "bluetoothctl_scan": scan_text,
        "advertisement": advertisement,
        "change_index_before": change_index_before,
        "flags_note": flags_note,
        "characteristics": {},
        "descriptors": [],
        "notifications": [],
    }

    notifications: list[dict[str, str]] = []

    def _on_notify(sender: object, data: bytearray) -> None:
        uuid = str(getattr(sender, "uuid", sender)).lower()
        notifications.append({"uuid": uuid, "hex": bytes(data).hex()})

    async with BleakClient(TARGET_MAC, timeout=20.0, bluez={"adapter": ADAPTER}) as client:
        services = {service.uuid.lower(): service for service in client.services}
        assert ESS in services, f"ESS missing: {sorted(services)}"
        assert BAS in services, f"Battery Service missing: {sorted(services)}"
        assert VENDOR_AQ in services, f"vendor AQ service missing: {sorted(services)}"

        ess_chars = {char.uuid.lower() for char in services[ESS].characteristics}
        assert ess_chars == ESS_CHARS, f"ESS membership mismatch: {sorted(ess_chars)}"
        vendor_chars = {char.uuid.lower() for char in services[VENDOR_AQ].characteristics}
        assert CO2 in vendor_chars and VOC in vendor_chars
        for char in services[VENDOR_AQ].characteristics:
            desc_uuids = {desc.uuid.lower() for desc in char.descriptors}
            forbidden = desc_uuids & VENDOR_FORBIDDEN_DESCS
            assert not forbidden, f"vendor service exposed ESS descriptors {sorted(forbidden)}"

        for service in client.services:
            for char in service.characteristics:
                char_uuid = char.uuid.lower()
                if char_uuid in CHAR_NAMES:
                    raw = bytes(await client.read_gatt_char(char))
                    decoded = btsig_host.decode("char", CHAR_NAMES[char_uuid], raw.hex())
                    record["characteristics"][CHAR_NAMES[char_uuid]] = {
                        "hex": raw.hex(),
                        "decode": decoded,
                    }
                for desc in char.descriptors:
                    desc_uuid = desc.uuid.lower()
                    if desc_uuid not in DESC_KINDS:
                        continue
                    raw = bytes(await client.read_gatt_descriptor(desc.handle))
                    attached = _descriptor_char_name(char_uuid)
                    decoded = btsig_host.decode(
                        "desc",
                        attached,
                        DESC_KINDS[desc_uuid],
                        raw.hex(),
                    )
                    record["descriptors"].append(
                        {
                            "characteristic": char_uuid,
                            "descriptor": desc_uuid,
                            "hex": raw.hex(),
                            "decode": decoded,
                        }
                    )

        await client.start_notify(PRESS, _on_notify)
        await client.start_notify(TEMP, _on_notify)
        pressure_before = bytes(await client.read_gatt_char(PRESS)).hex()
        deadline = time.monotonic() + 20.0
        while time.monotonic() < deadline and not notifications:
            await client.read_gatt_char(PRESS)
            await client.read_gatt_char(TEMP)
            await asyncio.sleep(1.0)
        pressure_after = bytes(await client.read_gatt_char(PRESS)).hex()
        record["pressure_before"] = pressure_before
        record["pressure_after"] = pressure_after
        record["notifications"] = list(notifications)
        await client.stop_notify(PRESS)
        await client.stop_notify(TEMP)

    _clear_bluez_cache()
    _bluetoothctl_scan()
    advertisement_after = await _scan_advertisement()
    ess_sd_after = _ess_service_data_hex(
        {uuid: bytes.fromhex(payload) for uuid, payload in advertisement_after["service_data"].items()}
    )
    change_index_after = btsig_host.parse_fields(btsig_host.decode("ess-sd", ess_sd_after))
    record["advertisement_after"] = advertisement_after
    record["change_index_after"] = change_index_after
    return record


@pytest.mark.skipif(
    os.getenv("THINGY52_LIVE_PC", "0") != "1",
    reason="Set THINGY52_LIVE_PC=1 to run the local PC Thingy check",
)
def test_pc_live_scan_gatt_and_btsig_decode() -> None:
    pytest.importorskip("bleak")
    btsig_host.ensure_decoder()
    btsig_host.decode("membership")

    record = asyncio.run(_live_session())
    LOG_DIR.mkdir(parents=True, exist_ok=True)
    log_path = LOG_DIR / "chunk16-pc-live-btsig.json"
    log_path.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    chars = record["characteristics"]
    for name in (
        "temperature",
        "humidity",
        "pressure",
        "co2",
        "voc",
        "battery_level",
        "battery_level_status",
    ):
        assert name in chars, f"missing live characteristic {name}"
        assert "status=BTSIG_OK" in chars[name]["decode"] or (
            name in {"co2", "voc"} and "status=BTSIG_NOT_KNOWN" in chars[name]["decode"]
        )

    decoded_kinds = {(item["characteristic"], item["descriptor"]) for item in record["descriptors"]}
    for char_uuid in ESS_CHARS:
        for desc_uuid in (CCCD, CUD, VALID_RANGE, ES_MEASUREMENT, ES_TRIGGER):
            assert (char_uuid, desc_uuid) in decoded_kinds
    for char_uuid in (CO2, VOC):
        for desc_uuid in (CCCD, CUD, VALID_RANGE):
            assert (char_uuid, desc_uuid) in decoded_kinds
    for char_uuid in (BATTERY_LEVEL, BATTERY_STATUS):
        assert (char_uuid, CCCD) in decoded_kinds

    before = record["change_index_before"]["change_index"]
    after = record["change_index_after"]["change_index"]
    assert before != after, (
        f"Change Index stayed {before} after notifications; "
        f"pressure {record['pressure_before']} -> {record['pressure_after']}; "
        f"notifications={record['notifications']}"
    )
