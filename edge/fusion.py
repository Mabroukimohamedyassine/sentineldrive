"""SentinelDrive edge fusion engine.

Fuses device telemetry/events with edge-vision outputs into a 0–100 risk score,
publishes sentinel/<id>/risk every second and triggers protective actions on the device.

  python edge/fusion.py [--broker localhost] [--device sd-001]
"""
import time
from common import Bus, base_args, now

DECAY_S = 30          # how long a discrete event keeps contributing (linear decay)
EVENT_WEIGHT = {"CRASH": 100, "HARSH_BRAKE": 12, "CO_ALERT": 45, "HEATSTROKE_RISK": 60, "THEFT": 25,
                "PARK_PROXIMITY": 5, "LOW_BATTERY": 5, "DROWSY": 30, "DISTRACTED": 15, "FCW": 30, "LANE_DEPARTURE": 10}


class Fusion:
    def __init__(self, a):
        self.bus = Bus(a.broker, a.port, a.device, "fusion", user=a.user, password=a.password)
        self.tel, self.drv, self.road, self.cfg = {}, {}, {}, {}
        self.tdrv = self.troad = 0
        self.events = []                # (ts, type)
        self.cooldown = {}
        self.bus.on("telemetry", lambda d, _: self.tel.update(d))
        self.bus.on("config/state", lambda d, _: self.cfg.update(d))
        self.bus.on("event", self.on_event)
        self.bus.on("vision/driver", self.on_driver)
        self.bus.on("vision/road", self.on_road)

    # ---- inputs
    def on_event(self, d, _):
        self.events.append((time.time(), d.get("type")))
        if d.get("type") == "CRASH":
            self.act("crash", 60, ("led", "red"), ("buzzer", 3000))
            self.bus.pub("alert/notify", {"ts": now(), "to": "emergency_contacts", "msg":
                         f"CRASH detected at {self.tel.get('lat')},{self.tel.get('lon')} — {d.get('msg')}"}, qos=1)
            print("[fusion] CRASH → emergency notification published")

    def on_driver(self, d, _):
        self.drv, self.tdrv = d, time.time()
        if d.get("drowsy"):
            self.edge_event("DROWSY", 3, f"PERCLOS {d.get('perclos', 0):.0%}")
            self.act("drowsy", 8, ("buzzer", 1200), ("led", "yellow"))
        if d.get("distracted"):
            self.edge_event("DISTRACTED", 2, "phone use" if d.get("phone") else "eyes off road")
            self.act("distracted", 8, ("led", "blue"))

    def on_road(self, d, _):
        self.road, self.troad = d, time.time()
        if d.get("fcw"):
            near = min((o for o in d.get("objects", []) if o.get("in_path")), key=lambda o: o.get("dist_m", 99), default={})
            self.edge_event("FCW", 3, f"{near.get('cls', 'object')} {near.get('dist_m', 0):.1f} m, TTC {near.get('ttc_s') or 0:.1f} s")
            self.act("fcw", 3, ("buzzer", 600), ("led", "red"))
        if d.get("lane_departure"):
            self.edge_event("LANE_DEPARTURE", 2, f"offset {d.get('lane_offset', 0):+.2f}")

    def edge_event(self, typ, sev, msg):
        if time.time() - self.cooldown.get("ev_" + typ, 0) < 10:
            return
        self.cooldown["ev_" + typ] = time.time()
        self.bus.pub("event", {"ts": now(), "type": typ, "severity": sev, "msg": msg, "data": {}, "source": "edge"}, qos=1)

    def act(self, key, cooldown, *cmds):
        if time.time() - self.cooldown.get(key, 0) < cooldown:
            return
        self.cooldown[key] = time.time()
        for action, value in cmds:
            self.bus.pub("cmd", {"req_id": f"fusion-{key}", "action": action, "value": value}, qos=1)

    # ---- scoring
    def score(self):
        t, f = time.time(), {}
        tel, c = self.tel, self.cfg
        spd = tel.get("speed_kmh", 0) or 0
        f["speed"] = max(0, (spd - 50) * 0.5) if spd > 50 else 0
        if tel.get("lux", 999) < c.get("auto_lights_lux", 80) and spd > 20:
            f["night"] = 5
        if tel.get("co_ppm", 0) > c.get("co_ppm_max", 35):
            f["co"] = 45
        if not tel.get("engine", True) and tel.get("occupancy") and tel.get("temp", 0) > c.get("heat_c", 35) - 3:
            f["heat"] = 30 + 4 * max(0, tel["temp"] - c.get("heat_c", 35))
        if t - self.tdrv < 3:
            f["perclos"] = 40 * min(1, self.drv.get("perclos", 0) / 0.4)
            if self.drv.get("phone"): f["phone"] = 20
            if self.drv.get("looking_away"): f["gaze"] = 10
        if t - self.troad < 3:
            if self.road.get("fcw"): f["fcw"] = 30
            ttcs = [o["ttc_s"] for o in self.road.get("objects", []) if o.get("in_path") and o.get("ttc_s")]
            if ttcs: f["ttc"] = max(0, 15 * (4 - min(ttcs)) / 4)
            if self.road.get("lane_departure"): f["lane"] = 10
        self.events = [(ts, ty) for ts, ty in self.events if t - ts < DECAY_S]
        for ts, ty in self.events:
            w = EVENT_WEIGHT.get(ty, 0) * (1 - (t - ts) / DECAY_S)
            f["ev_" + ty.lower()] = max(f.get("ev_" + ty.lower(), 0), w)
        score = min(100, sum(f.values()))
        level = "HIGH" if score >= 70 else "MEDIUM" if score >= 40 else "LOW"
        top = max(f, key=f.get) if f else None
        advice = {None: "Conduite normale.", "speed": "Réduisez la vitesse.", "co": "Aérez immédiatement : CO élevé !",
                  "heat": "Occupant dans un véhicule chaud — intervenez !", "perclos": "Signes de fatigue : faites une pause.",
                  "phone": "Posez le téléphone.", "gaze": "Gardez les yeux sur la route.", "fcw": "Freinez : collision imminente !",
                  "ttc": "Augmentez la distance de sécurité.", "lane": "Restez dans votre voie.", "night": "Visibilité réduite."}
        adv = advice.get(top, "Événement récent : " + top[3:].upper() if top else "")
        return {"ts": now(), "score": round(score, 1), "level": level,
                "factors": {k: round(v, 1) for k, v in f.items()}, "advice": adv}

    def run(self):
        self.bus.start()
        print("[fusion] running")
        last_level = None
        while True:
            r = self.score()
            self.bus.pub("risk", r)
            if r["level"] != last_level:
                print(f"[fusion] risk {r['score']} {r['level']} {r['factors']}")
                last_level = r["level"]
            time.sleep(1)


if __name__ == "__main__":
    Fusion(base_args("SentinelDrive fusion engine").parse_args()).run()
