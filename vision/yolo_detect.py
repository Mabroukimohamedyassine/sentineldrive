"""YOLO11n on one image, on the PC: what the edge AI node does for the Wokwi board, in 30 lines.

  python vision/yolo_detect.py vision/images/stop.jpg
  python vision/yolo_detect.py C:/photos/rue.jpg --show

Prints every detected object (class, confidence, box), the command SentinelDrive derives from them (same
class -> command table as the ESP32-S3 firmware, firmware/main/ai_cmd.cpp), and saves the image with its boxes
next to the original as <name>_yolo.jpg. Uses the bundled vision/models/yolo11n.onnx: no download, no GPU.
"""
import argparse, time
from pathlib import Path

from ultralytics import YOLO

from command_ai import COMMAND_MAP, decide   # the class -> command table shared with the firmware

MODEL = Path(__file__).resolve().parent / "models" / "yolo11n.onnx"

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("image")
ap.add_argument("--conf", type=float, default=0.5, help="minimum confidence (default 0.5, as on the board)")
ap.add_argument("--show", action="store_true", help="open the annotated image")
a = ap.parse_args()

model = YOLO(str(MODEL), task="detect")                  # YOLO11n, COCO's 80 classes, exported at 320x320
t0 = time.perf_counter()
r = model.predict(a.image, imgsz=320, conf=a.conf, verbose=False)[0]
ms = (time.perf_counter() - t0) * 1000

dets = []
for b in r.boxes:
    x1, y1, x2, y2 = (int(v) for v in b.xyxy[0].tolist())
    dets.append({"cls": r.names[int(b.cls)], "score": float(b.conf), "box": [x1, y1, x2 - x1, y2 - y1]})
print(f"{Path(a.image).name}: {len(dets)} object(s) in {ms:.0f} ms")
for d in sorted(dets, key=lambda d: -d["score"]):
    print(f"  {d['cls']:<14} {d['score']:.0%}  box x={d['box'][0]} y={d['box'][1]} w={d['box'][2]} h={d['box'][3]}"
          f"  -> {COMMAND_MAP.get(d['cls'], '-')}")
print("command for the car:", decide(dets))

out = Path(a.image).with_name(Path(a.image).stem + "_yolo.jpg")
r.save(filename=str(out))
print("annotated image:", out)
if a.show:
    import os
    os.startfile(out)
