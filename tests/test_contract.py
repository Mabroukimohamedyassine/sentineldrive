"""Static drift checks: the firmware, the Python twin, the Wokwi sketch and the dashboard must agree on the
MQTT contract (docs/mqtt-contract.md). These catch the classic "changed one producer, forgot the others" bug."""
import re

import pytest

from common import CONFIG_LIMITS
from conftest import ROOT

NET_C = (ROOT / "firmware/main/net.c").read_text(encoding="utf-8")
SKETCH = (ROOT / "wokwi/sketch.ino").read_text(encoding="utf-8")
TWIN = (ROOT / "simulator/device_sim.py").read_text(encoding="utf-8")
APP_JS = (ROOT / "dashboard/app.js").read_text(encoding="utf-8")
CONTRACT = (ROOT / "docs/mqtt-contract.md").read_text(encoding="utf-8")
AI_CPP = (ROOT / "firmware/main/ai_cmd.cpp").read_text(encoding="utf-8")


def ranges(pattern, text):
    return {k: (float(lo), float(hi)) for k, lo, hi in re.findall(pattern, text)}


def test_firmware_config_ranges_match_shared_table():
    fw = ranges(r'CFG_NUM\("(\w+)",\s*\w+,\s*([\d.]+),\s*([\d.]+)\)', NET_C)
    assert fw == {k: (float(a), float(b)) for k, (a, b) in CONFIG_LIMITS.items()}


def test_wokwi_config_ranges_match_shared_table():
    wk = ranges(r'num\("(\w+)",\s*cfg\.\w+,\s*([\d.]+),\s*([\d.]+)\)', SKETCH)
    assert wk == {k: (float(a), float(b)) for k, (a, b) in CONFIG_LIMITS.items()}


@pytest.mark.parametrize("topic", ["cmd", "config/set", "config/get", "history/get", "ai/infer", "ai/list"])
def test_firmware_subscribes_to_every_inbound_topic(topic):
    assert f'"{topic}"' in NET_C
    assert f"`{topic}`" in CONTRACT


@pytest.mark.parametrize("topic", ["cmd", "config/set", "config/get", "history/get", "ai/list"])
def test_wokwi_handles_inbound_topics(topic):
    assert f'"{topic}"' in SKETCH


@pytest.mark.parametrize("topic", ["cmd", "config/set", "config/get", "history/get", "ai/infer", "ai/list"])
def test_twin_handles_inbound_topics(topic):
    assert f'"{topic}"' in TWIN


@pytest.mark.parametrize("action", ["buzzer", "led", "fan", "lights", "arm", "disarm", "locate", "snapshot"])
def test_actions_implemented_everywhere(action):
    for name, src in (("firmware", NET_C), ("twin", TWIN), ("wokwi", SKETCH)):
        assert f'"{action}"' in src, f"{action} missing in {name}"
    assert f"`{action}`" in CONTRACT


def test_ai_command_map_identical_on_pc_and_firmware():
    import command_ai
    fw = dict(re.findall(r'\{"([a-z ]+)",\s*"([A-Z_]+)"\}', AI_CPP))
    assert fw == command_ai.COMMAND_MAP
    fw_prio = re.search(r"PRIORITY\[\]\s*=\s*\{([^}]*)\}", AI_CPP).group(1)
    assert re.findall(r'"([A-Z_]+)"', fw_prio) == command_ai.PRIORITY


def test_dashboard_escapes_every_mqtt_value_in_innerhtml():
    """Any `${d.xxx}` (MQTT payload) interpolated into innerHTML must go through esc()/fmt()."""
    offenders = []
    for line in APP_JS.splitlines():
        if "innerHTML" not in line and "insertAdjacentHTML" not in line:
            continue
        for expr in re.findall(r"\$\{([^}]*)\}", line):
            uses_payload = re.search(r"\b(d|x|f|k|v)\b(\.|\s*\||$)", expr)
            if uses_payload and not re.match(r"\s*(esc|fmt|t2s)\(", expr) and "?" not in expr:
                offenders.append(expr)
    assert offenders == [], offenders


def test_no_unpinned_cdn_scripts_in_dashboard():
    html = (ROOT / "dashboard/index.html").read_text(encoding="utf-8")
    assert not re.search(r'<script[^>]+src="https?://', html), "vendor JS into dashboard/vendor (pinned)"
