"""Shared MQTT helper for SentinelDrive Python services."""
import argparse, json, os, sys, time, uuid
import paho.mqtt.client as mqtt

# Logs may go to a file or a Windows console in cp1252: a print with "→" must never kill the MQTT thread.
for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, ValueError):
        pass


# Valid ranges for numeric config keys — identical to CFG_NUM(...) in firmware/main/net.c
CONFIG_LIMITS = {
    "telemetry_s": (1, 3600), "idle_telemetry_s": (5, 3600), "park_wake_s": (30, 86400),
    "crash_g": (1.5, 16), "brake_g": (0.2, 2), "co_ppm_max": (5, 1000), "heat_c": (20, 60),
    "park_cm": (5, 300), "auto_lights_lux": (0, 2000), "ai_min_score": (0.05, 0.99),
}
CONFIG_STRINGS = {"wifi_ssid": 32, "wifi_pass": 64, "mqtt_uri": 128}   # max lengths (firmware char buffers)


def validate_config(update: dict, current: dict):
    """Return (accepted, rejected_keys). Unknown keys, wrong types, NaN and out-of-range values are rejected."""
    ok, bad = {}, []
    for k, v in update.items():
        if k == "req_id":
            continue
        if k in CONFIG_LIMITS:
            lo, hi = CONFIG_LIMITS[k]
            if isinstance(v, bool) or not isinstance(v, (int, float)) or v != v or not lo <= v <= hi:
                bad.append(k); continue
            ok[k] = type(current.get(k, v))(v)
        elif k in CONFIG_STRINGS:
            if not isinstance(v, str) or len(v) > CONFIG_STRINGS[k]:
                bad.append(k); continue
            ok[k] = v
        elif k == "deep_sleep_enabled":
            if not isinstance(v, bool):
                bad.append(k); continue
            ok[k] = v
        else:
            bad.append(k)
    return ok, bad


def base_args(desc: str) -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=desc)
    p.add_argument("--broker", default="localhost")
    p.add_argument("--port", type=int, default=1883)
    p.add_argument("--device", default="sd-001")
    p.add_argument("--user", default=os.environ.get("MQTT_USER"))
    p.add_argument("--password", default=os.environ.get("MQTT_PASS"))
    return p


class Bus:
    """Thin wrapper: topic helpers + JSON publish + per-suffix handlers."""

    def __init__(self, broker, port, device, client_id, will=None, user=None, password=None):
        self.root = f"sentinel/{device}/"
        self.handlers = {}
        self.c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                             client_id=f"{client_id}-{uuid.uuid4().hex[:6]}")
        if will:
            self.c.will_set(self.root + will[0], json.dumps(will[1]), qos=1, retain=True)
        self.c.on_connect = self._on_connect
        self.c.on_message = self._on_message
        self.c.reconnect_delay_set(1, 10)
        if user:
            self.c.username_pw_set(user, password)
        self.c.connect_async(broker, port, keepalive=30)   # retries in the network loop (flaky Wi-Fi / public broker)
        self.on_connected = None

    def t(self, suffix):
        return self.root + suffix

    def on(self, suffix, fn):
        self.handlers[suffix] = fn

    def _on_connect(self, c, u, flags, rc, props=None):
        for s in self.handlers:
            c.subscribe(self.root + s, qos=1)
        if self.on_connected:
            self.on_connected()

    def _on_message(self, c, u, msg):
        suffix = msg.topic[len(self.root):]
        fn = self.handlers.get(suffix)
        if not fn:
            for pat, f in self.handlers.items():
                if pat.endswith("#") and suffix.startswith(pat[:-1]):
                    fn = f
                    break
        if not fn:
            return
        try:
            data = json.loads(msg.payload or b"{}")
        except json.JSONDecodeError:
            data = {"raw": msg.payload.decode(errors="replace")}
        try:
            fn(data, suffix)
        except Exception as e:  # keep the loop alive
            print(f"[handler {suffix}] error: {e!r}")

    def pub(self, suffix, obj, qos=0, retain=False):
        self.c.publish(self.root + suffix, json.dumps(obj, separators=(",", ":")), qos=qos, retain=retain)

    def start(self):
        self.c.loop_start()

    def forever(self):
        self.c.loop_forever(retry_first_connection=True)


def now():
    return round(time.time(), 2)
