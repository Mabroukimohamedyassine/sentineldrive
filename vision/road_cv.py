"""Advanced road perception (dash-cam) → MQTT sentinel/<id>/vision/road

Pipeline per frame:
  1. YOLO11n detection + ByteTrack multi-object tracking (stable ids).
  2. Monocular distance: pinhole model d = f·H_real / h_px  (f from horizontal FOV).
  3. Per-track distance smoothing (EMA) + closing speed by least squares → Time-To-Collision.
  4. Ego-path test (inside detected lane polygon, else central corridor).
  5. Lane detection: HLS white/yellow mask ∪ Canny → ROI trapezoid → HoughLinesP →
     slope-split, temporal averaging → lane centre offset & departure.
  6. Forward Collision Warning if an in-path object has TTC < ttc_warn or is closer than min_dist.

  python vision/road_cv.py --source vision/media/road.mp4 --show
  python vision/road_cv.py --source 0              # webcam
  python vision/road_cv.py --make-demo             # synthesise an 'approaching vehicle' clip
"""
import base64, collections, math, sys, time
from pathlib import Path
import cv2
import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "edge"))
from common import Bus, base_args, now  # noqa: E402

REAL_H = {"person": 1.7, "bicycle": 1.2, "car": 1.5, "motorcycle": 1.3, "bus": 3.2, "truck": 3.0, "stop sign": 0.75,
          "dog": 0.6, "traffic light": 1.0}
CLASSES = [0, 1, 2, 3, 5, 7, 9, 11, 16]  # COCO ids for the keys above


class Track:
    def __init__(self):
        self.hist = collections.deque(maxlen=15)   # (t, dist)
        self.ema = None

    def update(self, t, d):
        self.ema = d if self.ema is None else 0.6 * self.ema + 0.4 * d
        self.hist.append((t, self.ema))

    def ttc(self):
        if len(self.hist) < 5:
            return None
        ts = np.array([h[0] for h in self.hist]); ds = np.array([h[1] for h in self.hist])
        slope = np.polyfit(ts - ts[0], ds, 1)[0]          # m/s (negative = approaching)
        return round(float(self.ema / -slope), 2) if slope < -0.3 else None


class Lanes:
    def __init__(self):
        self.left = collections.deque(maxlen=8); self.right = collections.deque(maxlen=8)

    def detect(self, frame):
        h, w = frame.shape[:2]
        hls = cv2.cvtColor(frame, cv2.COLOR_BGR2HLS)
        white = cv2.inRange(hls, (0, 190, 0), (180, 255, 255))
        yellow = cv2.inRange(hls, (15, 80, 90), (35, 220, 255))
        edges = cv2.Canny(cv2.GaussianBlur(cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY), (5, 5), 0), 60, 150)
        mask = cv2.bitwise_or(cv2.bitwise_and(edges, edges, mask=cv2.dilate(white | yellow, None, iterations=2)), white | yellow)
        roi = np.zeros_like(mask)
        poly = np.array([[(0, h), (int(.36 * w), int(.56 * h)), (int(.64 * w), int(.56 * h)), (w, h)]])
        cv2.fillPoly(roi, poly, 255)
        lines = cv2.HoughLinesP(mask & roi, 1, np.pi / 180, 40, minLineLength=int(.06 * h), maxLineGap=int(.08 * h))
        L, R = [], []
        for x1, y1, x2, y2 in (lines[:, 0] if lines is not None else []):
            if x2 == x1: continue
            s = (y2 - y1) / (x2 - x1)
            if abs(s) < 0.4: continue
            b = y1 - s * x1
            (L if s < 0 and x1 < w * .55 else R if s > 0 and x1 > w * .45 else []).append((s, b))
        if L: self.left.append(np.mean(L, axis=0))
        if R: self.right.append(np.mean(R, axis=0))
        if not self.left or not self.right:
            return None
        sl, bl = np.mean(self.left, axis=0); sr, br = np.mean(self.right, axis=0)
        y_bot, y_top = h, int(.62 * h)
        xl = lambda y: int((y - bl) / sl); xr = lambda y: int((y - br) / sr)
        pts = np.array([(xl(y_bot), y_bot), (xl(y_top), y_top), (xr(y_top), y_top), (xr(y_bot), y_bot)])
        lane_w = xr(y_bot) - xl(y_bot)
        if lane_w < w * .2:
            return None
        offset = ((xl(y_bot) + xr(y_bot)) / 2 - w / 2) / (lane_w / 2)   # -1..1, + = car is left of centre
        return pts, float(offset)


def make_demo(path, seconds=12, fps=25, w=960, h=540):
    """Synthetic dash-cam: perspective road + lane marks + a real bus image that approaches, plus drift."""
    import ultralytics, os
    bus = cv2.imread(str(Path(os.path.dirname(ultralytics.__file__)) / "assets" / "bus.jpg"))
    bus = bus[230:900, 20:810]  # crop the bus body
    vw = cv2.VideoWriter(str(path), cv2.VideoWriter_fourcc(*"mp4v"), fps, (w, h))
    n = seconds * fps
    for i in range(n):
        t = i / fps
        img = np.zeros((h, w, 3), np.uint8); img[: h // 2] = (200, 170, 120); img[h // 2:] = (75, 75, 75)
        drift = int(60 * math.sin(t / 2.2))                       # ego wanders in lane
        vx = w // 2 + drift
        for side in (-1, 1):
            pts = np.array([(vx + side * 40, h // 2 + 10), (vx + side * 400, h)])
            cv2.line(img, tuple(pts[0]), tuple(pts[1]), (240, 240, 240), 8)
        # bus approaches: far → near over the clip, then holds close (FCW). f≈686 px for 70° HFOV @960
        z = max(7.0, 60 - t * 6.0)                                 # metres
        f = (w / 2) / math.tan(math.radians(35))
        bh = int(3.2 * f / z)
        bw = int(bh * bus.shape[1] / bus.shape[0])
        y_bottom = int(h / 2 + f * 1.2 / z)                        # camera 1.2 m above road
        if 10 < bh:
            b = cv2.resize(bus, (bw, bh)); y0, x0 = y_bottom - bh, vx - bw // 2
            y0c, y1c, x0c, x1c = max(0, y0), min(h, y0 + bh), max(0, x0), min(w, x0 + bw)
            if x1c > x0c and y1c > y0c:
                img[y0c:y1c, x0c:x1c] = b[y0c - y0:y1c - y0, x0c - x0:x1c - x0]
        vw.write(img)
    vw.release()
    print("demo clip:", path)


def main():
    p = base_args("SentinelDrive road CV")
    p.add_argument("--source", default=str(HERE / "media" / "road.mp4"))
    p.add_argument("--hfov", type=float, default=70.0, help="camera horizontal field of view, degrees")
    p.add_argument("--ttc-warn", type=float, default=2.5)
    p.add_argument("--min-dist", type=float, default=6.0)
    p.add_argument("--imgsz", type=int, default=640)
    p.add_argument("--show", action="store_true")
    p.add_argument("--no-mqtt", action="store_true")
    p.add_argument("--frames-every", type=float, default=0.5, help="publish preview JPEG every N s (0=off)")
    p.add_argument("--max-frames", type=int, default=0)
    p.add_argument("--make-demo", action="store_true")
    a = p.parse_args()
    if a.make_demo:
        (HERE / "media").mkdir(exist_ok=True); make_demo(HERE / "media" / "road.mp4"); return

    from ultralytics import YOLO
    model = YOLO(str(HERE / "models" / "yolo11n.pt"))
    src = int(a.source) if a.source.isdigit() else a.source
    cap = cv2.VideoCapture(src)
    is_file = not isinstance(src, int)
    vid_fps = cap.get(cv2.CAP_PROP_FPS) or 25
    bus = None if a.no_mqtt else Bus(a.broker, a.port, a.device, "road-cv", user=a.user, password=a.password)
    if bus: bus.start()
    tracks, lanes = {}, Lanes()
    last_frame_pub, fps, nframe, t_prev = 0, 0, 0, time.time()
    while True:
        ok, frame = cap.read()
        if not ok:
            if is_file: cap.set(cv2.CAP_PROP_POS_FRAMES, 0); tracks.clear(); continue
            break
        nframe += 1
        h, w = frame.shape[:2]
        f_px = (w / 2) / math.tan(math.radians(a.hfov / 2))
        t = nframe / vid_fps if is_file else time.time()   # file: use media time so TTC is physical
        lane = lanes.detect(frame)
        r = model.track(frame, persist=True, classes=CLASSES, imgsz=a.imgsz, conf=0.35, verbose=False, tracker="bytetrack.yaml")[0]
        objs = []
        for b in r.boxes:
            cls = r.names[int(b.cls)]; x1, y1, x2, y2 = b.xyxy[0].tolist()
            tid = int(b.id) if b.id is not None else -1
            dist = f_px * REAL_H.get(cls, 1.5) / max(1, (y2 - y1))
            tr = tracks.setdefault(tid, Track()); tr.update(t, dist)
            cx = (x1 + x2) / 2
            if lane is not None:
                in_path = cv2.pointPolygonTest(lane[0].astype(np.int32), (float(cx), float(min(y2, h - 1))), False) >= 0
            else:
                in_path = abs(cx - w / 2) < w * 0.2
            ttc = tr.ttc()
            objs.append({"id": tid, "cls": cls, "dist_m": round(tr.ema, 1), "ttc_s": ttc, "in_path": bool(in_path),
                         "box": [int(x1), int(y1), int(x2), int(y2)], "score": round(float(b.conf), 2)})
        fcw = any(o["in_path"] and ((o["ttc_s"] and o["ttc_s"] < a.ttc_warn) or o["dist_m"] < a.min_dist) for o in objs)
        offset = lane[1] if lane is not None else None
        dep = offset is not None and abs(offset) > 0.35
        dt = time.time() - t_prev; t_prev = time.time(); fps = 0.9 * fps + 0.1 * (1 / dt if dt else 0)

        # ---- overlay
        vis = frame.copy()
        if lane is not None:
            ov = vis.copy(); cv2.fillPoly(ov, [lane[0].astype(np.int32)], (0, 180, 0) if not dep else (0, 140, 255))
            vis = cv2.addWeighted(ov, .3, vis, .7, 0)
        for o in objs:
            x1, y1, x2, y2 = o["box"]
            col = (0, 0, 255) if o["in_path"] and fcw else (0, 200, 255) if o["in_path"] else (200, 200, 200)
            cv2.rectangle(vis, (x1, y1), (x2, y2), col, 2)
            lbl = f"#{o['id']} {o['cls']} {o['dist_m']:.0f}m" + (f" TTC {o['ttc_s']:.1f}s" if o["ttc_s"] else "")
            cv2.putText(vis, lbl, (x1, max(15, y1 - 6)), cv2.FONT_HERSHEY_SIMPLEX, .55, col, 2)
        hud = f"FPS {fps:4.1f}  objs {len(objs)}  lane {offset:+.2f}" if offset is not None else f"FPS {fps:4.1f}  objs {len(objs)}  lane --"
        cv2.putText(vis, hud, (10, 25), cv2.FONT_HERSHEY_SIMPLEX, .7, (255, 255, 255), 2)
        if fcw: cv2.putText(vis, "FORWARD COLLISION WARNING", (w // 2 - 230, 60), cv2.FONT_HERSHEY_DUPLEX, 1, (0, 0, 255), 3)
        if dep: cv2.putText(vis, "LANE DEPARTURE", (w // 2 - 130, 95), cv2.FONT_HERSHEY_DUPLEX, .9, (0, 140, 255), 2)

        if bus:
            bus.pub("vision/road", {"ts": now(), "objects": [{k: v for k, v in o.items() if k != "box"} for o in objs],
                                    "fcw": fcw, "lane_offset": None if offset is None else round(offset, 3),
                                    "lane_departure": dep, "fps": round(fps, 1)})
            if a.frames_every and time.time() - last_frame_pub > a.frames_every:
                small = cv2.resize(vis, (480, int(h * 480 / w)))
                bus.pub("vision/frame", {"src": "road", "jpg_b64": base64.b64encode(cv2.imencode(".jpg", small, [cv2.IMWRITE_JPEG_QUALITY, 60])[1]).decode()})
                last_frame_pub = time.time()
        if nframe % 25 == 0:
            near = min((o for o in objs if o["in_path"]), key=lambda o: o["dist_m"], default=None)
            print(f"[road] f{nframe} fps={fps:.1f} objs={len(objs)} nearest={near and (near['cls'], near['dist_m'], near['ttc_s'])} fcw={fcw} lane={offset}")
        if a.show:
            cv2.imshow("SentinelDrive road", vis)
            if cv2.waitKey(1) & 0xFF == 27: break
        elif is_file:
            time.sleep(max(0, 1 / vid_fps - dt))
        if a.max_frames and nframe >= a.max_frames: break
    cap.release(); cv2.destroyAllWindows()


if __name__ == "__main__":
    main()
