#!/usr/bin/env bash
# Export an Ultralytics YOLO detector or classifier to Core ML for mlinfer.
#
#   tools/export_yolo.sh [model=yolov8n] [imgsz] [precision=fp16|fp32]
#   tools/export_yolo.sh yolov8n-cls      # ImageNet classifier (224), for
#                                         # configs/yolov8n_cls.ini
#   tools/export_yolo.sh rtdetr-l         # RT-DETR (COCO, no NMS), for
#                                         # configs/rtdetr_l.ini
#
# imgsz defaults to 640 (detectors) or 224 (-cls classifiers).
#
# fp16 (default) is what the Neural Engine runs: an fp32 model silently
# falls back to CPU/GPU (YOLOv8n, 8 streams on M5: fp32 ~171 fps vs fp16 on
# ANE ~277 fps).
#
# Detectors: models/<model>.mlpackage with the RAW head output
# ([1, 4 + classes, anchors], no NMS) -- mlinfer's `yolo` parser decodes it
# and runs NMS itself -- plus models/coco.txt (labels).
# Classifiers: a Core ML classifier (class -> probability); the labels are
# inside the model.
#
# Uses a private venv (.venv-export, git-ignored) with Python 3.12.
# Note: Ultralytics models/code are AGPL-3.0.
set -euo pipefail

MODEL=${1:-yolov8n}
case $MODEL in *-cls) DEF_IMGSZ=224 ;; *) DEF_IMGSZ=640 ;; esac
IMGSZ=${2:-$DEF_IMGSZ}
PRECISION=${3:-fp16}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VENV="$ROOT/.venv-export"
OUT="$ROOT/models"
mkdir -p "$OUT"

if [[ ! -x "$VENV/bin/python" ]]; then
  uv venv --python 3.12 "$VENV"
  uv pip install --python "$VENV/bin/python" ultralytics coremltools
fi

cd "$OUT"
"$VENV/bin/python" - "$MODEL" "$IMGSZ" "$PRECISION" <<'PY'
import sys
from ultralytics import RTDETR, YOLO

name, imgsz, precision = sys.argv[1], int(sys.argv[2]), sys.argv[3]
cls = RTDETR if name.startswith("rtdetr") else YOLO
m = cls(f"{name}.pt")                        # downloads weights if missing
path = m.export(format="coreml", imgsz=imgsz, nms=False,
                half=(precision == "fp16"))
print("exported", path)
if m.task == "detect":
    with open("coco.txt", "w") as f:
        for i in range(len(m.names)):
            f.write(m.names[i] + "\n")
PY
rm -f "$OUT/$MODEL.pt"
ls -d "$OUT/$MODEL.mlpackage"
