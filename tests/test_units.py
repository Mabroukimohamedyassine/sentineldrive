"""Pure unit tests: config validation, AI command decision, ONNX inference, fusion scoring."""
import time
import types

import pytest

import command_ai
from common import CONFIG_LIMITS, validate_config

CUR = {"telemetry_s": 2, "crash_g": 3.0, "heat_c": 35, "deep_sleep_enabled": True}


# ---------------------------------------------------------------- config validation
def test_config_accepts_valid_values_and_keeps_types():
    ok, bad = validate_config({"heat_c": 32, "crash_g": 4, "telemetry_s": 5.0, "req_id": "x"}, CUR)
    assert bad == []
    assert ok == {"heat_c": 32, "crash_g": 4.0, "telemetry_s": 5}
    assert isinstance(ok["telemetry_s"], int) and isinstance(ok["crash_g"], float)


@pytest.mark.parametrize("key,value", [
    ("telemetry_s", 0),            # would make the device publish in a tight loop
    ("telemetry_s", -1),
    ("heat_c", 999),
    ("crash_g", float("nan")),
    ("crash_g", "3"),              # wrong type
    ("heat_c", True),              # bool is not a number here
    ("deep_sleep_enabled", "yes"),
    ("wifi_ssid", "x" * 33),       # longer than the firmware buffer
    ("unknown_key", 1),
])
def test_config_rejects_bad_values(key, value):
    ok, bad = validate_config({key: value}, CUR)
    assert bad == [key] and ok == {}


def test_config_limits_bounds_are_inclusive():
    for k, (lo, hi) in CONFIG_LIMITS.items():
        assert validate_config({k: lo}, {})[1] == []
        assert validate_config({k: hi}, {})[1] == []


# ---------------------------------------------------------------- AI command decision
def det(cls, score):
    return {"cls": cls, "score": score, "box": [0, 0, 1, 1]}


def test_decide_priority_beats_score():
    assert command_ai.decide([det("bus", 0.99), det("person", 0.51)]) == "PEDESTRIAN_ALERT"
    assert command_ai.decide([det("person", 0.99), det("stop sign", 0.5)]) == "STOP"


def test_decide_none_when_no_mapped_class():
    assert command_ai.decide([]) == "NONE"
    assert command_ai.decide([det("banana", 0.9)]) == "NONE"


def test_priority_list_covers_every_mapped_command():
    assert set(command_ai.COMMAND_MAP.values()) == set(command_ai.PRIORITY)


onnx = pytest.importorskip("onnxruntime", reason="onnxruntime not installed")


@pytest.mark.parametrize("img,expected", [("stop.jpg", "STOP"), ("bus.jpg", "PEDESTRIAN_ALERT"),
                                          ("pedestrians.jpg", "PEDESTRIAN_ALERT"), ("empty_road.jpg", "NONE")])
def test_onnx_inference_on_flash_images(monkeypatch, img, expected):
    monkeypatch.setattr(command_ai, "_backend", lambda: "onnx")
    r = command_ai.infer_file(command_ai.IMG_DIR / img, 0.5)
    assert r["command"] == expected
    for d in r["detections"]:
        assert d["score"] >= 0.5 and len(d["box"]) == 4


def test_infer_missing_file():
    r = command_ai.infer_file(command_ai.IMG_DIR / "does_not_exist.jpg")
    assert r["command"] == "NONE" and r["error"] == "file not found"


# ---------------------------------------------------------------- fusion scoring
class FakeBus:
    def __init__(self, *a, **k):
        self.sent, self.handlers = [], {}

    def on(self, sfx, fn):
        self.handlers[sfx] = fn

    def pub(self, sfx, obj, qos=0, retain=False):
        self.sent.append((sfx, obj))


@pytest.fixture
def fusion(monkeypatch):
    import fusion as fmod
    monkeypatch.setattr(fmod, "Bus", FakeBus)
    f = fmod.Fusion(types.SimpleNamespace(broker="x", port=1, device="t", user=None, password=None))
    f.cfg.update(heat_c=35, co_ppm_max=35, auto_lights_lux=80)
    return f


def test_fusion_calm_drive_is_low(fusion):
    fusion.tel.update(speed_kmh=40, lux=300, co_ppm=1, engine=True, temp=24)
    r = fusion.score()
    assert r["level"] == "LOW" and r["score"] < 40


def test_fusion_drowsy_and_fast_is_high(fusion):
    fusion.tel.update(speed_kmh=110, lux=300, engine=True)
    fusion.on_driver({"perclos": 0.4, "drowsy": True}, "vision/driver")
    r = fusion.score()
    assert r["level"] == "HIGH" and r["factors"]["perclos"] == 40
    cmds = [o["action"] for s, o in fusion.bus.sent if s == "cmd"]
    assert "buzzer" in cmds                                   # protective action sent to the device


def test_fusion_crash_sends_emergency_notification(fusion):
    fusion.tel.update(lat=36.8, lon=10.18)
    fusion.on_event({"type": "CRASH", "msg": "impact 5 g"}, "event")
    assert any(s == "alert/notify" and "36.8" in o["msg"] for s, o in fusion.bus.sent)
    assert fusion.score()["score"] == 100


def test_fusion_score_is_capped_and_events_decay(fusion, monkeypatch):
    import fusion as fmod
    fusion.tel.update(co_ppm=500, engine=False, occupancy=True, temp=50)
    fusion.on_event({"type": "CRASH"}, "event")
    assert fusion.score()["score"] == 100
    t0 = time.time()
    monkeypatch.setattr(fmod.time, "time", lambda: t0 + fmod.DECAY_S + 1)
    assert "ev_crash" not in fusion.score()["factors"]


def test_fusion_actions_respect_cooldown(fusion):
    for _ in range(5):
        fusion.on_road({"fcw": True, "objects": [{"in_path": True, "cls": "car", "dist_m": 5, "ttc_s": 1.0}]}, "vision/road")
    assert sum(1 for s, o in fusion.bus.sent if s == "cmd" and o["action"] == "buzzer") == 1
