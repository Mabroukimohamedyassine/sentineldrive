"""End-to-end over a real MQTT broker (localhost:1883): the digital twin + fusion run as subprocesses and are driven
exactly like the dashboard drives the real board. Skipped when no broker is running (CI starts Mosquitto)."""
import json
import os
import subprocess
import sys
import threading
import time
import uuid

import paho.mqtt.client as mqtt
import pytest

from conftest import ROOT, needs_broker

pytestmark = needs_broker
DEV = f"test-{uuid.uuid4().hex[:6]}"
R = f"sentinel/{DEV}/"


class Probe:
    def __init__(self):
        self.msgs, self.cv = [], threading.Condition()
        self.c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        self.c.on_message = self._on
        self.c.connect("localhost", 1883)
        self.c.subscribe(R + "#", qos=1)
        self.c.loop_start()

    def _on(self, c, u, m):
        with self.cv:
            self.msgs.append((m.topic[len(R):], json.loads(m.payload or b"{}")))
            self.cv.notify_all()

    def send(self, sfx, obj):
        self.c.publish(R + sfx, json.dumps(obj), qos=1)

    def wait(self, pred, timeout=10):
        end = time.time() + timeout
        with self.cv:
            while True:
                hit = next((m for m in self.msgs if pred(*m)), None)
                if hit or time.time() > end:
                    return hit
                self.cv.wait(0.2)

    def ack(self, rid, timeout=10):
        hit = self.wait(lambda t, d: t == "ack" and d.get("req_id") == rid, timeout)
        assert hit, f"no ack for {rid}"
        return hit[1]


@pytest.fixture(scope="module")
def system(tmp_path_factory):
    env = dict(os.environ, SENTINEL_FLASH_DIR=str(tmp_path_factory.mktemp("flash")), PYTHONUNBUFFERED="1")
    procs = [subprocess.Popen([sys.executable, str(ROOT / "simulator/device_sim.py"), "--device", DEV, "--scenario", "drive"], env=env),
             subprocess.Popen([sys.executable, str(ROOT / "edge/fusion.py"), "--device", DEV], env=env)]
    probe = Probe()
    assert probe.wait(lambda t, d: t == "status" and d.get("online"), 15), "twin never came online"
    yield probe
    for p in procs:
        p.terminate()
        p.wait(5)


def test_telemetry_and_risk_flow(system):
    tel = system.wait(lambda t, d: t == "telemetry", 10)
    assert tel and {"temp", "g", "lat", "lon", "speed_kmh", "power_mode"} <= tel[1].keys()
    risk = system.wait(lambda t, d: t == "risk", 10)
    assert risk and 0 <= risk[1]["score"] <= 100 and risk[1]["level"] in ("LOW", "MEDIUM", "HIGH")


def test_commands_are_acknowledged(system):
    for action, value in [("arm", None), ("led", "red"), ("locate", None), ("disarm", None)]:
        rid = uuid.uuid4().hex[:8]
        system.send("cmd", {"req_id": rid, "action": action, "value": value})
        assert system.ack(rid)["ok"], action
    rid = uuid.uuid4().hex[:8]
    system.send("cmd", {"req_id": rid, "action": "self_destruct"})
    assert system.ack(rid)["ok"] is False


def test_config_set_validates_persists_and_republishes(system):
    rid = uuid.uuid4().hex[:8]
    system.send("config/set", {"req_id": rid, "heat_c": 33})
    assert system.ack(rid)["ok"]
    assert system.wait(lambda t, d: t == "config/state" and d.get("heat_c") == 33)
    rid = uuid.uuid4().hex[:8]
    system.send("config/set", {"req_id": rid, "telemetry_s": 0, "heat_c": 34})
    a = system.ack(rid)
    assert a["ok"] is False and "telemetry_s" in a["msg"]          # bad key rejected …
    assert system.wait(lambda t, d: t == "config/state" and d.get("heat_c") == 34)   # … valid one still applied
    assert all("wifi_pass" not in d for t, d in system.msgs if t == "config/state")


def test_history_returns_rows_in_chunks(system):
    time.sleep(6)                                                     # twin logs a history row every 5 s
    rid = uuid.uuid4().hex[:8]
    system.send("history/get", {"req_id": rid, "from": 0, "to": 4e9, "limit": 0})
    hit = system.wait(lambda t, d: t == "history/data" and d.get("req_id") == rid and d.get("last"))
    assert hit and len(hit[1]["cols"]) == 13 and 1 <= len(hit[1]["rows"]) <= 100


def test_ai_infer_from_flash_image(system):
    pytest.importorskip("onnxruntime")
    rid = uuid.uuid4().hex[:8]
    system.send("ai/infer", {"req_id": rid, "file": "stop.jpg"})
    hit = system.wait(lambda t, d: t == "ai/result" and d.get("req_id") == rid, 30)
    assert hit and hit[1]["command"] == "STOP" and hit[1]["executed"]


def test_ai_infer_rejects_path_traversal(system):
    rid = uuid.uuid4().hex[:8]
    system.send("ai/infer", {"req_id": rid, "file": "../../edge/common.py"})
    hit = system.wait(lambda t, d: t == "ai/result" and d.get("req_id") == rid, 15)
    assert hit and hit[1]["command"] == "NONE"
