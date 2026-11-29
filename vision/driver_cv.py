"""Driver monitoring (cabin camera) → MQTT sentinel/<id>/vision/driver

Signals:
  • Head pose (yaw / pitch) from YOLO11n-pose facial keypoints (nose, eyes, ears).
    yaw   ≈ asymmetry of nose between the two eyes, scaled to degrees
    pitch ≈ vertical nose offset relative to eye line, normalised by inter-ocular distance
  • Eye state: Haar eye cascade inside the eye band of the face ROI (+ histogram equalisation).
    PERCLOS = fraction of closed-eye frames over a sliding 20 s window (NHTSA drowsiness metric).
    Microsleep = eyes closed continuously > 1.2 s.
  • Phone use: YOLO11n 'cell phone' box close to the head / hands.
  • drowsy  = PERCLOS > 0.25 or microsleep
    distracted = phone or |yaw| > 30° for > 2 s

  python vision/driver_cv.py --source 0 --show      # webcam
  python vision/driver_cv.py --source clip.mp4
"""
import base64, collections, sys, time
from pathlib import Path
import cv2
import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "edge"))
from common import Bus, base_args, now  # noqa: E402

NOSE, LEYE, REYE, LEAR, REAR = 0, 1, 2, 3, 4


def head_pose(k):
    """k: (17,3) keypoints [x,y,conf]. Returns yaw, pitch (deg) or None."""
    if k[NOSE, 2] < 0.4 or max(k[LEYE, 2], k[REYE, 2]) < 0.4:
        return None
    if min(k[LEYE, 2], k[REYE, 2]) < 0.3:               # one eye occluded → strong head turn
        e = LEYE if k[LEYE, 2] > k[REYE, 2] else REYE
        iod = max(8.0, 2 * abs(k[NOSE, 0] - k[e, 0]))
        return (60.0 if e == LEYE else -60.0), 0.0, iod, k[e, :2]
    nose, le, re = k[NOSE, :2], k[LEYE, :2], k[REYE, :2]
    iod = np.linalg.norm(le - re) + 1e-6
    mid = (le + re) / 2
    # nose horizontal position between eyes: 0 = centred, ±1 = over one eye
    rel = np.dot(nose - mid, (le - re) / iod) / (iod / 2)
    yaw = float(np.degrees(np.arcsin(np.clip(rel * 0.8, -1, 1))))
    u, v = le - re, nose - re
    drop = abs(u[0] * v[1] - u[1] * v[0]) / iod / iod   # nose distance below eye line / iod
    pitch = float((drop - 0.55) * -90)  # 0.55 ≈ neutral nose drop / iod
    return yaw, pitch, iod, mid


class Monitor:
    def __init__(self, fps_guess=20):
        self.closed = collections.deque()          # (t, closed_bool)
        self.closed_since = None
        self.away_since = None
        self.eye = cv2.CascadeClassifier(cv2.data.haarcascades + "haarcascade_eye_tree_eyeglasses.xml")

    def eyes_open(self, gray, mid, iod):
        x, y = int(mid[0]), int(mid[1])
        r = int(iod * 1.1)
        roi = gray[max(0, y - r // 2): y + r // 2, max(0, x - r): x + r]
        if roi.size == 0 or roi.shape[0] < 12:
            return None
        roi = cv2.equalizeHist(roi)
        eyes = self.eye.detectMultiScale(roi, 1.1, 3, minSize=(max(8, int(iod * .25)),) * 2)
        return len(eyes) > 0

    def update(self, t, closed, yaw, phone):
        self.closed.append((t, closed))
        while self.closed and t - self.closed[0][0] > 20:
            self.closed.popleft()
        perclos = sum(c for _, c in self.closed) / max(1, len(self.closed))
        self.closed_since = (self.closed_since or t) if closed else None
        micro = self.closed_since is not None and t - self.closed_since > 1.2
        away = yaw is not None and abs(yaw) > 30
        self.away_since = (self.away_since or t) if away else None
        looking_away = self.away_since is not None and t - self.away_since > 2
        return {"perclos": round(perclos, 3), "eyes_closed": bool(closed), "microsleep": micro,
                "looking_away": looking_away, "drowsy": perclos > 0.25 or micro, "distracted": bool(phone or looking_away)}


def main():
    p = base_args("SentinelDrive driver monitoring")
    p.add_argument("--source", default="0")
    p.add_argument("--show", action="store_true")
    p.add_argument("--no-mqtt", action="store_true")
    p.add_argument("--frames-every", type=float, default=0.5)
    p.add_argument("--max-frames", type=int, default=0)
    a = p.parse_args()

    from ultralytics import YOLO
    pose = YOLO(str(HERE / "models" / "yolo11n-pose.pt"))
    det = YOLO(str(HERE / "models" / "yolo11n.pt"))
    src = int(a.source) if a.source.isdigit() else a.source
    is_img = isinstance(src, str) and src.lower().endswith((".jpg", ".png", ".jpeg"))
    still = cv2.imread(src) if is_img else None
    cap = None if is_img else cv2.VideoCapture(src)
    bus = None if a.no_mqtt else Bus(a.broker, a.port, a.device, "driver-cv", user=a.user, password=a.password)
    if bus: bus.start()
    mon = Monitor()
    fps, t_prev, n, last_frame_pub = 0, time.time(), 0, 0
    while True:
        if is_img:
            frame = still.copy()
        else:
            ok, frame = cap.read()
            if not ok:
                if isinstance(src, str): cap.set(cv2.CAP_PROP_POS_FRAMES, 0); continue
                break
        n += 1
        t = time.time()
        gray = cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY)
        pr = pose.predict(frame, imgsz=480, conf=0.4, verbose=False)[0]
        # pick the largest person (the driver)
        state = {"face": False, "yaw": None, "pitch": None}
        closed, yaw, head_box = False, None, None
        if pr.keypoints is not None and len(pr.boxes):
            areas = [(b[2] - b[0]) * (b[3] - b[1]) for b in pr.boxes.xyxy.tolist()]
            i = int(np.argmax(areas))
            k = pr.keypoints.data[i].cpu().numpy()
            hp = head_pose(k)
            if hp:
                yaw, pitch, iod, mid = hp
                op = mon.eyes_open(gray, mid, iod)
                closed = op is False
                state.update(face=True, yaw=round(yaw, 1), pitch=round(pitch, 1))
                head_box = (int(mid[0] - 2.2 * iod), int(mid[1] - 2 * iod), int(mid[0] + 2.2 * iod), int(mid[1] + 3 * iod))
        phone = False
        dr = det.predict(frame, imgsz=480, conf=0.35, classes=[67], verbose=False)[0]   # 67 = cell phone
        for b in dr.boxes.xyxy.tolist():
            phone = True
            cv2.rectangle(frame, (int(b[0]), int(b[1])), (int(b[2]), int(b[3])), (255, 0, 255), 2)
        st = mon.update(t, closed if state["face"] else False, yaw, phone)
        state.update(st, phone=phone)
        dt = time.time() - t_prev; t_prev = time.time(); fps = 0.9 * fps + 0.1 * (1 / dt if dt else 0)
        state.update(ts=now(), fps=round(fps, 1))

        # overlay
        if head_box:
            col = (0, 0, 255) if state["drowsy"] else (0, 165, 255) if state["distracted"] else (0, 220, 0)
            cv2.rectangle(frame, head_box[:2], head_box[2:], col, 2)
        txt = f"PERCLOS {state['perclos']:.0%}  yaw {state['yaw'] if state['yaw'] is not None else '--'}  eyes {'CLOSED' if closed else 'open'}  FPS {fps:.0f}"
        cv2.putText(frame, txt, (10, 25), cv2.FONT_HERSHEY_SIMPLEX, .65, (255, 255, 255), 2)
        if state["drowsy"]: cv2.putText(frame, "DROWSINESS ALERT", (10, 60), cv2.FONT_HERSHEY_DUPLEX, 1, (0, 0, 255), 2)
        if state["distracted"]: cv2.putText(frame, "DISTRACTED" + (" - PHONE" if phone else ""), (10, 95), cv2.FONT_HERSHEY_DUPLEX, .9, (0, 165, 255), 2)

        if bus:
            bus.pub("vision/driver", state)
            if a.frames_every and time.time() - last_frame_pub > a.frames_every:
                h, w = frame.shape[:2]; small = cv2.resize(frame, (480, int(h * 480 / w)))
                bus.pub("vision/frame", {"src": "driver", "jpg_b64": base64.b64encode(cv2.imencode(".jpg", small, [cv2.IMWRITE_JPEG_QUALITY, 60])[1]).decode()})
                last_frame_pub = time.time()
        if n % 20 == 0:
            print(f"[driver] f{n} {state}")
        if a.show:
            cv2.imshow("SentinelDrive driver", frame)
            if cv2.waitKey(1) & 0xFF == 27: break
        if is_img: time.sleep(0.05)
        if a.max_frames and n >= a.max_frames: break


if __name__ == "__main__":
    main()
