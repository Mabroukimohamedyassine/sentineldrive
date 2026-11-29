# Light image for the twin + fusion: no torch — AI uses onnxruntime (vision/models/yolo11n.onnx)
FROM python:3.12-slim
RUN pip install --no-cache-dir paho-mqtt numpy onnxruntime opencv-python-headless
WORKDIR /app
COPY edge edge
COPY simulator/device_sim.py simulator/device_sim.py
COPY vision/command_ai.py vision/command_ai.py
COPY vision/images vision/images
COPY vision/models/yolo11n.onnx vision/models/yolo11n.onnx
ENV PYTHONUNBUFFERED=1
