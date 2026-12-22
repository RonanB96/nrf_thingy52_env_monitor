from __future__ import annotations

from pathlib import Path
import sys

_PYTEST_DIR = Path(__file__).resolve().parent / "pytest"
if str(_PYTEST_DIR) not in sys.path:
    sys.path.insert(0, str(_PYTEST_DIR))

import btsig_host  # noqa: E402


def test_host_decoder_self_test_uses_generated_btsig() -> None:
    output = btsig_host.decode("self-test")

    assert "name=temperature status=BTSIG_OK temperature=25.50" in output
    assert "name=humidity status=BTSIG_OK humidity=65.50" in output
    assert "name=pressure status=BTSIG_OK pressure=101581.8" in output
    assert "name=co2 status=BTSIG_OK co2_concentration=400" in output
    assert "name=co2 status=BTSIG_NOT_KNOWN" in output
    assert "name=voc status=BTSIG_OK voc_concentration=1000" in output
    assert "name=battery_level status=BTSIG_OK battery_level=85" in output
    assert "kind=cccd status=BTSIG_OK bits=0x0" in output
    assert "kind=cud status=BTSIG_OK text=Temperature" in output
    assert "name=ess_sd status=BTSIG_OK change_index=" in output
    assert "name=flags status=BTSIG_OK" in output
    assert "name=membership status=BTSIG_OK" in output


def test_valid_range_requires_attached_characteristic_context() -> None:
    temperature = btsig_host.parse_fields(
        btsig_host.decode("desc", "temperature", "valid_range", "4d95ff7f")
    )
    co2 = btsig_host.parse_fields(
        btsig_host.decode("desc", "co2", "valid_range", "0000fdff")
    )

    assert temperature["status"] == "BTSIG_OK"
    assert float(temperature["lower"]) == -273.15
    assert float(temperature["upper"]) == 327.67
    assert co2["status"] == "BTSIG_OK"
    assert co2["lower"] == "0"
    assert co2["upper"] == "65533"
