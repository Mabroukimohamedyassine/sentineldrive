"""SentinelDrive digital twin — behaves like the ESP32 firmware on the MQTT bus.

Same topics, same thresholds, same power-mode logic as firmware/main/*.c, so the dashboard,
fusion engine and Alexa bridge can be developed and demoed without hardware.

  python simulator/device_sim.py --scenario tour
Twin-only extra topic: sentinel/<id>/sim/scenario {"name":"crash"} to jump to a scenario live.
"""
import csv, json, math, os, random, sys, threading, time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "edge"))
from common import Bus, base_args, now  # noqa: E402

FW = "1.0.0-twin"
FLASH = Path(__file__).resolve().parent / "flash"       # emulated flash partitions
NVS = FLASH / "nvs.json"
HIST = FLASH / "hist.csv"
HIST_MAX = 2000
COLS = ["ts", "temp", "hum", "co_ppm", "g", "dist_cm", "lux", "lat", "lon", "speed_kmh",
        "occupancy", "batt_v", "power_mode"]
IMG_DIR = Path(__file__).resolve().parents[1] / "vision" / "images"

DEFAULT_CFG = {"telemetry_s": 2, "idle_telemetry_s": 30, "park_wake_s": 300, "crash_g": 3.0,
               "brake_g": 0.45, "co_ppm_max": 35, "heat_c": 35, "park_cm": 40, "auto_lights_lux": 80,
               "wifi_ssid": "SentinelNet", "mqtt_uri": "mqtt://localhost", "ai_min_score": 0.5,
               "deep_sleep_enabled": True}

# Route: a loop around central Tunis (lat, lon)
ROUTE = [(36.8065, 10.1815), (36.8100, 10.1870), (36.8160, 10.1840), (36.8190, 10.1760),
         (36.8140, 10.1700), (36.8080, 10.1730), (36.8065, 10.1815)]

SCENARIOS = {
    # name: (duration_s, description)
    "drive": (60, "normal city driving"),
    "harsh_brake": (12, "sudden braking"),
    "park": (25, "parking manoeuvre, obstacle getting closer"),
    "hot_car": (45, "engine off, child left inside, cabin heating up"),
    "co_leak": (30, "exhaust leak, CO rising in cabin"),
    "theft": (25, "car armed and parked, intrusion"),
    "crash": (15, "collision"),
}
TOUR = ["drive", "harsh_brake", "drive", "park", "hot_car", "drive", "co_leak", "drive", "theft", "drive", "crash"]


class Twin:
    def __init__(self, args):
        FLASH.mkdir(exist_ok=True)
        self.cfg = dict(DEFAULT_CFG)
        if NVS.exists():
            self.cfg.update(json.loads(NVS.read_text()))
        self.args = args
        self.boot = time.time()
        self.lock = threading.Lock()
        # physical state
        self.s = dict(temp=24.0, hum=45.0, co_ppm=2.0, ax=0.0, ay=0.0, az=1.0, g=1.0, gyro_dps=0.0,
                      dist_cm=400, lux=300, pir=False, occupancy=True, lat=ROUTE[0][0], lon=ROUTE[0][1],
                      speed_kmh=0.0, heading=0, batt_v=12.6, power_mode="ACTIVE", armed=False, engine=True,
                      fan=False, lights=False, buzzer=False, led="off")
        self.route_pos = 0.0
        self.last_event = {}
        self.scenario = None
        self.scn_t = 0
        self.queue = list(TOUR) if args.scenario == "tour" else [args.scenario]
        self.bus = Bus(args.broker, args.port, args.device, "twin",
                       will=("status", {"online": False}), user=args.user, password=args.password)
        for sfx, fn in {"cmd": self.on_cmd, "config/set": self.on_cfg_set, "config/get": self.on_cfg_get,
                        "history/get": self.on_hist, "ai/infer": self.on_ai, "ai/list": self.on_ai_list,
                        "sim/scenario": self.on_scenario}.items():
            self.bus.on(sfx, fn)
        self.bus.on_connected = self.announce

    # ---------------------------------------------------------------- MQTT handlers
    def announce(self):
        self.bus.pub("status", {"online": True, "fw": FW, "uptime_s": int(time.time() - self.boot),
                                "power_mode": self.s["power_mode"], "ip": "127.0.0.1", "rssi": -58},
                     qos=1, retain=True)
        self.on_cfg_get({}, "")

    def on_cfg_get(self, d, _):
        pub = {k: v for k, v in self.cfg.items() if k != "wifi_pass"}
        self.bus.pub("config/state", pub, qos=1, retain=True)

    def on_cfg_set(self, d, _):
        bad = []
        for k, v in d.items():
            if k == "req_id":
                continue
            if k == "wifi_pass" or k in DEFAULT_CFG:
                if k in DEFAULT_CFG and isinstance(DEFAULT_CFG[k], (int, float)) and not isinstance(DEFAULT_CFG[k], bool):
                    try:
                        v = type(DEFAULT_CFG[k])(v)
                    except (TypeError, ValueError):
                        bad.append(k); continue
                self.cfg[k] = v
            else:
                bad.append(k)
        NVS.write_text(json.dumps(self.cfg, indent=1))           # "nvs_commit"
        self.on_cfg_get({}, "")
        self.bus.pub("ack", {"req_id": d.get("req_id"), "ok": not bad, "msg": f"rejected: {bad}" if bad else "saved to NVS"}, qos=1)

    def on_cmd(self, d, _):
        a, v = d.get("action"), d.get("value")
        s, ok, msg = self.s, True, ""
        if a == "buzzer":
            s["buzzer"] = bool(v)
            if isinstance(v, (int, float)) and not isinstance(v, bool) and v > 1:
                threading.Timer(v / 1000, lambda: s.update(buzzer=False)).start()
        elif a == "led": s["led"] = v or "off"
        elif a == "fan": s["fan"] = bool(v)
        elif a == "lights": s["lights"] = bool(v)
        elif a == "arm": s["armed"] = True; s["power_mode"] = "ARMED"
        elif a == "disarm": s["armed"] = False; s["power_mode"] = "IDLE" if not s["engine"] else "ACTIVE"
        elif a == "engine": s["engine"] = bool(v)
        elif a == "locate":
            s["buzzer"] = True; s["lights"] = True
            threading.Timer(5, lambda: s.update(buzzer=False, lights=False)).start()
        elif a == "snapshot": self.publish_telemetry()
        elif a in ("sleep", "reboot"): msg = f"{a} acknowledged (twin keeps running)"
        else: ok, msg = False, f"unknown action {a}"
        self.bus.pub("ack", {"req_id": d.get("req_id"), "ok": ok, "msg": msg or f"{a} done"}, qos=1)
        print(f"[cmd] {a}={v} -> {ok}")

    def on_hist(self, d, _):
        frm, to, lim = d.get("from", 0), d.get("to", 1e12), int(d.get("limit", 500))
        rows = []
        for path in (FLASH / "hist.old", HIST):
            if path.exists():
                with path.open() as f:
                    for r in csv.reader(f):
                        if r and r[0] != "ts" and frm <= float(r[0]) <= to:
                            rows.append([float(x) if x.replace(".", "", 1).replace("-", "", 1).isdigit() else x for x in r])
        rows = rows[-lim:]
        chunks = [rows[i:i + 100] for i in range(0, len(rows), 100)] or [[]]
        for i, ch in enumerate(chunks):
            self.bus.pub("history/data", {"req_id": d.get("req_id"), "chunk": i, "last": i == len(chunks) - 1,
                                          "cols": COLS, "rows": ch}, qos=1)

    def on_ai_list(self, d, _):
        files = sorted(p.name for p in IMG_DIR.glob("*.jpg")) if IMG_DIR.exists() else []
        self.bus.pub("ai/files", {"files": files}, qos=1)

    def on_ai(self, d, _):
        fname = os.path.basename(d.get("file", ""))
        def work():
            try:
                sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "vision"))
                import command_ai
                res = command_ai.infer_file(IMG_DIR / fname, self.cfg["ai_min_score"])
            except Exception as e:
                res = {"file": fname, "detections": [], "command": "NONE", "error": repr(e), "latency_ms": 0}
            res["req_id"] = d.get("req_id")
            res["executed"] = self.execute_ai(res["command"])
            self.bus.pub("ai/result", res, qos=1)
            self.event("AI_COMMAND", 1, f"{fname} -> {res['command']}", {"file": fname}, force=True)
        threading.Thread(target=work, daemon=True).start()

    def execute_ai(self, cmd):
        s = self.s
        actions = {"STOP": dict(buzzer=True, led="red"), "SLOW": dict(led="yellow"),
                   "PEDESTRIAN_ALERT": dict(buzzer=True, led="red"), "PHONE_WARNING": dict(led="blue"),
                   "VEHICLE_AHEAD": dict(led="yellow"), "PET_IN_CAR": dict(fan=True, led="blue"),
                   "DRINK_WARNING": dict(led="red"), "NONE": dict(led="green")}
        if cmd not in actions:
            return False
        s.update(actions[cmd])
        if s["buzzer"]:
            threading.Timer(1.5, lambda: s.update(buzzer=False)).start()
        return True

    def on_scenario(self, d, _):
        name = d.get("name")
        if name in SCENARIOS:
            self.queue = [name] + [x for x in TOUR]
            self.scenario = None
            print(f"[sim] jump to {name}")

    # ---------------------------------------------------------------- physics
    def step(self, dt):
        s = self.s
        if self.scenario is None or self.scn_t >= SCENARIOS[self.scenario][0]:
            self.scenario = self.queue.pop(0) if self.queue else "drive"
            if not self.queue:
                self.queue = list(TOUR) if self.args.scenario == "tour" else [self.args.scenario]
            self.scn_t = 0
            print(f"[sim] scenario -> {self.scenario}: {SCENARIOS[self.scenario][1]}")
            self.enter(self.scenario)
        self.scn_t += dt
        n = lambda sd: random.gauss(0, sd)
        sc, t = self.scenario, self.scn_t
        target_speed = s["speed_kmh"]
        lon_g = 0.0
        if sc == "drive":
            target_speed = 45 + 15 * math.sin(t / 9)
        elif sc == "harsh_brake":
            target_speed = 50 if t < 4 else 0
        elif sc == "park":
            target_speed = 5 if t < 18 else 0
            s["dist_cm"] = max(15, 300 - t * 15) + n(2)
        elif sc == "crash":
            target_speed = 55 if t < 5 else 0
        elif sc in ("hot_car", "theft", "co_leak") :
            target_speed = 0 if sc != "co_leak" else 20
        # longitudinal dynamics
        dv = target_speed - s["speed_kmh"]
        max_dv = (40 if sc == "harsh_brake" and dv < 0 else 12) * dt
        dv = max(-max_dv, min(max_dv, dv))
        lon_g = (dv / 3.6) / dt / 9.81 if dt else 0
        s["speed_kmh"] = max(0.0, s["speed_kmh"] + dv)
        s["ax"], s["ay"], s["az"] = -lon_g + n(0.02), n(0.03), 1.0 + n(0.02)
        if sc == "crash" and 5 <= t < 5.6:
            s["ax"], s["ay"], s["az"] = -4.2 + n(0.5), 1.5 + n(0.3), 1.8
            s["speed_kmh"] = 0.0
        if sc == "theft" and 8 < t < 14:
            s["ax"] += n(0.25); s["ay"] += n(0.25); s["pir"] = True
        else:
            s["pir"] = False if sc != "hot_car" else (random.random() < 0.3)
        s["g"] = round(math.sqrt(s["ax"] ** 2 + s["ay"] ** 2 + s["az"] ** 2), 3)
        s["gyro_dps"] = abs(n(2)) + abs(lon_g) * 20
        # position along route
        self.route_pos = (self.route_pos + s["speed_kmh"] / 3.6 * dt / 700) % (len(ROUTE) - 1)
        i = int(self.route_pos); f = self.route_pos - i
        (la1, lo1), (la2, lo2) = ROUTE[i], ROUTE[i + 1]
        s["lat"], s["lon"] = la1 + (la2 - la1) * f, lo1 + (lo2 - lo1) * f
        s["heading"] = int((math.degrees(math.atan2(lo2 - lo1, la2 - la1)) + 360) % 360)
        # cabin climate
        if sc == "hot_car":
            s["temp"] += (50 - s["temp"]) * 0.04 * dt + n(0.05)
            s["hum"] = max(20, s["hum"] - 0.05 * dt)
        else:
            s["temp"] += (24 - s["temp"]) * 0.05 * dt + n(0.05)
            s["hum"] += (45 - s["hum"]) * 0.05 * dt + n(0.1)
        s["co_ppm"] = max(0.5, s["co_ppm"] + ((min(120, 2 + t * 4) if sc == "co_leak" else 2) - s["co_ppm"]) * 0.15 * dt + n(0.3))
        if sc not in ("park",):
            s["dist_cm"] = 400 + n(5)
        s["lux"] = max(0, 300 + 200 * math.sin(time.time() / 60) + n(10))
        s["lights"] = s["lights"] or s["lux"] < self.cfg["auto_lights_lux"]
        s["batt_v"] = 13.8 + n(0.05) if s["engine"] else max(11.0, s["batt_v"] - 0.0005 * dt)
        s["occupancy"] = sc not in ("theft",)
        # power mode (mirrors firmware/main/power.c)
        if s["armed"]:
            s["power_mode"] = "ARMED"
        elif s["engine"]:
            s["power_mode"] = "ACTIVE"
        else:
            s["power_mode"] = "IDLE" if s["occupancy"] else "PARKED"
        self.detect(lon_g)

    def enter(self, sc):
        s = self.s
        s["engine"] = sc not in ("hot_car", "theft")
        s["armed"] = sc == "theft"
        if sc != "theft":
            s["led"] = "off"

    def detect(self, lon_g):
        s, c = self.s, self.cfg
        if s["g"] > c["crash_g"]:
            self.event("CRASH", 3, f"impact {s['g']:.1f} g", {"g": s["g"], "lat": s["lat"], "lon": s["lon"]})
            s.update(buzzer=True, led="red")
        if lon_g < -c["brake_g"]:
            self.event("HARSH_BRAKE", 1, f"decel {abs(lon_g):.2f} g", {"g": round(lon_g, 2)})
        if s["co_ppm"] > c["co_ppm_max"]:
            self.event("CO_ALERT", 3, f"CO {s['co_ppm']:.0f} ppm", {"co_ppm": round(s["co_ppm"], 1)})
            s.update(fan=True, buzzer=True)
        if not s["engine"] and s["occupancy"] and s["temp"] > c["heat_c"]:
            self.event("HEATSTROKE_RISK", 3, f"occupant in parked car at {s['temp']:.1f} C", {"temp": round(s["temp"], 1)})
            s.update(fan=True, buzzer=True, led="red")
        if s["armed"] and (s["pir"] or abs(s["g"] - 1) > 0.15):
            self.event("THEFT", 2, "intrusion while armed", {"pir": s["pir"], "g": s["g"]})
            s.update(buzzer=True, lights=True)
        if s["speed_kmh"] < 8 and s["dist_cm"] < c["park_cm"]:
            self.event("PARK_PROXIMITY", 1, f"obstacle at {s['dist_cm']:.0f} cm", {"dist_cm": round(s["dist_cm"])})
        if s["batt_v"] < 11.6:
            self.event("LOW_BATTERY", 1, f"battery {s['batt_v']:.2f} V", {})

    def event(self, typ, sev, msg, data, force=False):
        t = time.time()
        if not force and t - self.last_event.get(typ, 0) < 10:      # debounce, like firmware
            return
        self.last_event[typ] = t
        self.bus.pub("event", {"ts": now(), "type": typ, "severity": sev, "msg": msg, "data": data, "source": "device"}, qos=1)
        print(f"[event] {typ}: {msg}")

    # ---------------------------------------------------------------- storage + telemetry
    def log_history(self):
        s = self.s
        row = [int(time.time()), round(s["temp"], 2), round(s["hum"], 1), round(s["co_ppm"], 1), s["g"],
               int(s["dist_cm"]), int(s["lux"]), round(s["lat"], 6), round(s["lon"], 6), round(s["speed_kmh"], 1),
               int(s["occupancy"]), round(s["batt_v"], 2), s["power_mode"]]
        new = not HIST.exists()
        with HIST.open("a", newline="") as f:
            w = csv.writer(f)
            if new:
                w.writerow(COLS)
            w.writerow(row)
        self.hist_rows = getattr(self, "hist_rows", sum(1 for _ in HIST.open()) - 1)
        self.hist_rows += 1
        if self.hist_rows >= HIST_MAX:                                # ring rotation
            HIST.replace(FLASH / "hist.old"); self.hist_rows = 0

    def publish_telemetry(self):
        s = self.s
        out = {k: (round(v, 3) if isinstance(v, float) else v) for k, v in s.items()}
        out.update(ts=now(), rssi=-58 + random.randint(-4, 4), heap=182000 + random.randint(-2000, 2000))
        self.bus.pub("telemetry", out)

    def run(self):
        self.bus.start()
        dt, last_tx, last_log, last_status = 0.5 / self.args.speed, 0, 0, 0
        while True:
            self.step(0.5)
            t = time.time()
            period = self.cfg["telemetry_s"] if self.s["power_mode"] == "ACTIVE" else min(self.cfg["idle_telemetry_s"], 5)
            if t - last_tx >= period:          # twin shortens idle period so demos stay lively
                self.publish_telemetry(); last_tx = t
            if t - last_log >= 5:
                self.log_history(); last_log = t
            if t - last_status >= 30:
                self.announce(); last_status = t
            time.sleep(dt)


if __name__ == "__main__":
    p = base_args("SentinelDrive digital twin")
    p.add_argument("--scenario", default="tour", choices=["tour"] + list(SCENARIOS))
    p.add_argument("--speed", type=float, default=1.0, help="time acceleration")
    Twin(p.parse_args()).run()
