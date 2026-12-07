"""Edge AI for a device that cannot run YOLO itself (the Wokwi simulation, or a plain ESP32).

Listens on `ai/infer`, runs the same YOLO11n + class→command map as firmware/main/ai_cmd.cpp
(vision/command_ai.py), then makes the DEVICE execute the command through ordinary `cmd` messages
(LED colour, buzzer, fan) and publishes `ai/result` + an `AI_COMMAND` event. Same contract as the real S3,
where the inference runs on-chip.

  python edge/ai_edge.py --broker broker.emqx.io --device sd-wokwi
"""
import sys, threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE)); sys.path.insert(0, str(HERE.parent / "vision"))
from common import Bus, base_args, now  # noqa: E402
import command_ai  # noqa: E402

IMG_DIR = HERE.parent / "vision" / "images"
# command → device actions; identical to execute_ai() in simulator/device_sim.py
ACTIONS = {"STOP": [("buzzer", 1500), ("led", "red")], "PEDESTRIAN_ALERT": [("buzzer", 1500), ("led", "red")],
           "SLOW": [("led", "yellow")], "VEHICLE_AHEAD": [("led", "yellow")], "PHONE_WARNING": [("led", "blue")],
           "PET_IN_CAR": [("fan", True), ("led", "blue")], "DRINK_WARNING": [("led", "red")], "NONE": [("led", "green")]}


def main():
    p = base_args("Edge YOLO for devices without on-chip AI")
    p.add_argument("--min-score", type=float, default=0.5)
    a = p.parse_args()
    bus = Bus(a.broker, a.port, a.device, "ai-edge", user=a.user, password=a.password)
    lock = threading.Lock()

    def on_infer(d, _):
        fname = Path(str(d.get("file", ""))).name
        def work():
            with lock:
                try:
                    res = command_ai.infer_request(d, IMG_DIR, a.min_score)   # stored file, or image uploaded from the dashboard
                except Exception as e:
                    res = {"file": fname, "detections": [], "command": "NONE", "error": repr(e)[:200], "latency_ms": 0}
            res["req_id"] = d.get("req_id")
            acts = [] if res.get("error") else ACTIONS.get(res["command"], [])
            for i, (action, value) in enumerate(acts):
                bus.pub("cmd", {"req_id": f"ai-{d.get('req_id')}-{i}", "action": action, "value": value}, qos=1)
            res["executed"] = bool(acts); res["where"] = "edge"
            bus.pub("ai/result", res, qos=1)
            bus.pub("event", {"ts": now(), "type": "AI_COMMAND", "severity": 1, "msg": f"{fname} -> {res['command']}",
                              "data": {"file": fname, "latency_ms": res.get("latency_ms")}, "source": "edge"}, qos=1)
            print(f"[ai] {fname}: {res['command']} {[(x['cls'], x['score']) for x in res['detections']][:4]} {res.get('latency_ms')} ms")
        threading.Thread(target=work, daemon=True).start()

    bus.on("ai/infer", on_infer)
    # the image list is answered here too, so the dashboard can analyse images even while the board is offline
    bus.on("ai/list", lambda d, _: bus.pub("ai/files", {"files": sorted(p.name for p in IMG_DIR.glob("*.jpg"))}, qos=1))
    print("[ai] warming up YOLO11n ...")
    command_ai.infer_file(IMG_DIR / "stop.jpg", a.min_score)
    print(f"[ai] ready: answering sentinel/{a.device}/ai/infer on {a.broker}")
    bus.forever()


if __name__ == "__main__":
    main()
