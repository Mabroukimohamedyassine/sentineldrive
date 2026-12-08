"""YOLO-nano "command from image" — PC twin of firmware/main/ai_cmd.cpp.

Same model family (YOLO11n, COCO), same class→command map and priority as the firmware,
so results can be validated on PC before flashing. Also used by the digital twin for ai/infer.

  python vision/command_ai.py --file stop.jpg                 # local inference
  python vision/command_ai.py --file stop.jpg --remote        # ask the device over MQTT (ai/infer)
  python vision/command_ai.py --make-images                   # (re)build test images + flash copies
"""
import json, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
IMG_DIR = HERE / "images"
FLASH_IMG = HERE.parent / "firmware" / "spiffs_image" / "img"

# class (COCO name) -> command. Keep identical to COMMAND_MAP in firmware/main/ai_cmd.cpp
COMMAND_MAP = {
    "stop sign": "STOP",
    "person": "PEDESTRIAN_ALERT",
    "dog": "PET_IN_CAR", "cat": "PET_IN_CAR",
    "cell phone": "PHONE_WARNING",
    "car": "VEHICLE_AHEAD", "truck": "VEHICLE_AHEAD", "bus": "VEHICLE_AHEAD", "motorcycle": "VEHICLE_AHEAD",
    "traffic light": "SLOW",
    "bottle": "DRINK_WARNING", "wine glass": "DRINK_WARNING",
}
PRIORITY = ["STOP", "PEDESTRIAN_ALERT", "PET_IN_CAR", "PHONE_WARNING", "VEHICLE_AHEAD", "SLOW", "DRINK_WARNING"]

_model = None


def model():
    global _model
    if _model is None:
        from ultralytics import YOLO
        _model = YOLO(str(HERE / "models" / "yolo11n.pt") if (HERE / "models" / "yolo11n.pt").exists() else "yolo11n.pt")
    return _model


def decide(dets):
    """Pick the highest-priority command among detections (ties → higher score)."""
    best = None
    for d in dets:
        cmd = COMMAND_MAP.get(d["cls"])
        if not cmd:
            continue
        key = (PRIORITY.index(cmd), -d["score"])
        if best is None or key < best[0]:
            best = (key, cmd)
    return best[1] if best else "NONE"


def _backend():
    """'onnx' (onnxruntime + OpenCV, bundled vision/models/yolo11n.onnx: works offline, no torch) when available,
    else 'ultralytics' (torch; downloads yolo11n.pt on first use). Force with SD_AI_BACKEND=onnx|ultralytics."""
    import os
    forced = os.environ.get("SD_AI_BACKEND")
    if forced:
        return forced
    try:
        import onnxruntime  # noqa: F401
        if (HERE / "models" / "yolo11n.onnx").exists():
            return "onnx"
    except ImportError:
        pass
    return "ultralytics"


_onnx = None


def _infer_onnx(im, min_score, imgsz=320):
    """YOLO11n exported with `yolo export format=onnx imgsz=320`: output (1, 84, N) = 4 box + 80 class scores.
    `im` is a BGR image (numpy array, as OpenCV loads it)."""
    import ast, cv2, numpy as np, onnxruntime as ort
    global _onnx
    if _onnx is None:
        sess = ort.InferenceSession(str(HERE / "models" / "yolo11n.onnx"), providers=["CPUExecutionProvider"])
        names = ast.literal_eval(sess.get_modelmeta().custom_metadata_map["names"])
        _onnx = (sess, names)
    sess, names = _onnx
    h, w = im.shape[:2]
    r = min(imgsz / w, imgsz / h); nw, nh = int(round(w * r)), int(round(h * r))
    canvas = np.full((imgsz, imgsz, 3), 114, np.uint8)                       # letterbox
    px, py = (imgsz - nw) // 2, (imgsz - nh) // 2
    canvas[py:py + nh, px:px + nw] = cv2.resize(im, (nw, nh))
    x = canvas[:, :, ::-1].transpose(2, 0, 1)[None].astype(np.float32) / 255.0
    out = sess.run(None, {sess.get_inputs()[0].name: x})[0][0].T            # (N, 84)
    scores = out[:, 4:].max(1); cls = out[:, 4:].argmax(1); keep = scores >= min_score
    boxes, scores, cls = out[keep, :4], scores[keep], cls[keep]
    xywh = [[(cx - bw / 2 - px) / r, (cy - bh / 2 - py) / r, bw / r, bh / r] for cx, cy, bw, bh in boxes]
    idx = cv2.dnn.NMSBoxes(xywh, scores.tolist(), min_score, 0.45) if len(xywh) else []
    return [{"cls": names[int(cls[i])], "score": round(float(scores[i]), 3), "box": [int(v) for v in xywh[i]]}
            for i in np.array(idx).flatten()]


def infer_image(im, name="image.jpg", min_score=0.5, imgsz=320):
    """Run YOLO on a BGR image (numpy array). Boxes are [x, y, w, h] in the image's own pixels."""
    t0 = time.perf_counter()
    if _backend() == "onnx":
        dets = _infer_onnx(im, min_score, imgsz)
    else:
        r = model().predict(im, imgsz=imgsz, conf=min_score, verbose=False)[0]
        dets = []
        for b in r.boxes:
            x1, y1, x2, y2 = (int(v) for v in b.xyxy[0].tolist())
            dets.append({"cls": r.names[int(b.cls)], "score": round(float(b.conf), 3), "box": [x1, y1, x2 - x1, y2 - y1]})
    dets.sort(key=lambda d: -d["score"])
    for d in dets:
        d["command"] = COMMAND_MAP.get(d["cls"], "")             # what this one detection would trigger on its own
    return {"file": name, "detections": dets, "command": decide(dets),
            "latency_ms": int((time.perf_counter() - t0) * 1000), "img_w": int(im.shape[1]), "img_h": int(im.shape[0])}


def infer_file(path, min_score=0.5, imgsz=320):
    import cv2
    path = Path(path)
    im = cv2.imread(str(path)) if path.exists() else None
    if im is None:
        return {"file": path.name, "detections": [], "command": "NONE", "error": "file not found", "latency_ms": 0}
    return infer_image(im, path.name, min_score, imgsz)


MAX_UPLOAD_B64 = 2_000_000   # ~1.5 MB JPEG; the dashboard shrinks photos to 960 px before sending


def infer_request(d, img_dir=IMG_DIR, min_score=0.5, preview=True):
    """Handle an `ai/infer` payload: {"file": "stop.jpg"} (image stored on the device / in vision/images) or
    {"file": "photo.jpg", "image_b64": "..."} (image uploaded from the dashboard). Adds a JPEG preview so the
    dashboard can draw the boxes on the very image that was analysed."""
    import base64, cv2, numpy as np
    name = Path(str(d.get("file") or "upload.jpg")).name
    b64 = d.get("image_b64")
    if b64:
        if not isinstance(b64, str) or len(b64) > MAX_UPLOAD_B64:
            return {"file": name, "detections": [], "command": "NONE", "error": "image too large", "latency_ms": 0}
        try:
            im = cv2.imdecode(np.frombuffer(base64.b64decode(b64.split(",")[-1]), np.uint8), cv2.IMREAD_COLOR)
        except Exception:
            im = None
        if im is None:
            return {"file": name, "detections": [], "command": "NONE", "error": "not an image", "latency_ms": 0}
        res = infer_image(im, name, min_score); res["source"] = "upload"
    else:
        path = Path(img_dir) / name
        im = cv2.imread(str(path)) if path.exists() else None
        if im is None:
            return {"file": name, "detections": [], "command": "NONE", "error": "file not found", "latency_ms": 0}
        res = infer_image(im, name, min_score); res["source"] = "flash"
    if preview:
        h, w = im.shape[:2]; k = min(1.0, 640 / w)
        small = cv2.resize(im, (int(w * k), int(h * k))) if k < 1 else im
        res["preview_b64"] = base64.b64encode(cv2.imencode(".jpg", small, [cv2.IMWRITE_JPEG_QUALITY, 80])[1]).decode()
    return res


def make_images():
    """Build the demo image set: Ultralytics samples + synthetic stop sign / phone-free scenes."""
    import cv2, numpy as np, os, shutil, ultralytics
    IMG_DIR.mkdir(exist_ok=True)
    assets = Path(os.path.dirname(ultralytics.__file__)) / "assets"
    shutil.copy(assets / "bus.jpg", IMG_DIR / "bus.jpg")
    shutil.copy(assets / "zidane.jpg", IMG_DIR / "pedestrians.jpg")
    # synthetic stop sign on a road-ish background
    img = np.full((480, 640, 3), (150, 170, 175), np.uint8)
    img[300:] = (70, 70, 70)
    cv2.rectangle(img, (395, 260), (405, 470), (90, 90, 90), -1)
    c, r = (400, 180), 95
    pts = np.array([[c[0] + r * np.cos(np.pi / 8 + k * np.pi / 4), c[1] + r * np.sin(np.pi / 8 + k * np.pi / 4)] for k in range(8)], np.int32)
    cv2.fillPoly(img, [pts], (255, 255, 255))
    pts2 = np.array([[c[0] + (r - 8) * np.cos(np.pi / 8 + k * np.pi / 4), c[1] + (r - 8) * np.sin(np.pi / 8 + k * np.pi / 4)] for k in range(8)], np.int32)
    cv2.fillPoly(img, [pts2], (30, 30, 200))
    cv2.putText(img, "STOP", (c[0] - 68, c[1] + 20), cv2.FONT_HERSHEY_DUPLEX, 1.9, (255, 255, 255), 5, cv2.LINE_AA)
    cv2.imwrite(str(IMG_DIR / "stop.jpg"), img)
    # empty road → NONE
    empty = np.full((480, 640, 3), (160, 175, 185), np.uint8); empty[300:] = (65, 65, 65)
    cv2.line(empty, (320, 300), (320, 480), (230, 230, 230), 6)
    cv2.imwrite(str(IMG_DIR / "empty_road.jpg"), empty)
    # flash copies: 320 px wide, quality 80 (≈10–25 kB each) for SPIFFS
    FLASH_IMG.mkdir(parents=True, exist_ok=True)
    for p in IMG_DIR.glob("*.jpg"):
        im = cv2.imread(str(p)); h, w = im.shape[:2]
        im = cv2.resize(im, (320, int(h * 320 / w)))
        cv2.imwrite(str(FLASH_IMG / p.name), im, [cv2.IMWRITE_JPEG_QUALITY, 80])
    print("images:", sorted(x.name for x in IMG_DIR.glob("*.jpg")))


if __name__ == "__main__":
    sys.path.insert(0, str(HERE.parent / "edge"))
    from common import base_args
    p = base_args("YOLO command-from-image")
    p.add_argument("--file", help="image name in vision/images (or a path)")
    p.add_argument("--remote", action="store_true", help="send ai/infer to the device and print ai/result")
    p.add_argument("--make-images", action="store_true")
    p.add_argument("--min-score", type=float, default=0.5)
    a = p.parse_args()
    if a.make_images:
        make_images()
    if a.file and not a.remote:
        f = Path(a.file); f = f if f.exists() else IMG_DIR / a.file
        print(json.dumps(infer_file(f, a.min_score), indent=1))
    elif a.file and a.remote:
        from common import Bus
        import threading
        done = threading.Event()
        bus = Bus(a.broker, a.port, a.device, "ai-cli", user=a.user, password=a.password)
        bus.on("ai/result", lambda d, _: (print(json.dumps(d, indent=1)), done.set()))
        bus.on_connected = lambda: bus.pub("ai/infer", {"req_id": "cli", "file": a.file}, qos=1)
        bus.start(); done.wait(30)
