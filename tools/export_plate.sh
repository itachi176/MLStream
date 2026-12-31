#!/usr/bin/env bash
# Get a number plate detector and convert it to Core ML for mlinfer.
#
#   tools/export_plate.sh [size=384] [precision=fp16|fp32]   # 256 384 416 512 640
#
# Finds plates of cars and motorbikes of many countries. 384 is meant for the
# picture of one car (Crop before it in a flow, process-mode=secondary); take
# 640 to look for plates in the whole image, and expect to miss small ones.
#
# The model is YOLOv9-t from https://github.com/ankandrew/open-image-models,
# published there under the MIT license. It is downloaded, not part of this
# repository. Its training code and pictures are not published: look at that
# before you sell something with it.
#
#   ONNX (without its NMS at the end) -> onnxsim -> onnx2torch -> Core ML
#
# Produces models/plate-<size>.mlpackage, used by configs/plate.ini:
#   input  "image" RGB, letterbox, 0..1
#   output [1, 4 + 1, anchors]: cx cy w h in pixels, score -- mlinfer's
#          `yolo` parser, which runs the NMS
# and models/plate.txt (labels). The script compares the Core ML output with
# that of the ONNX file at the end.
#
# Uses the same private venv as tools/export_yolo.sh; MLSTREAM_EXPORT_CACHE is
# where the download goes (default: in the venv).
set -euo pipefail

SIZE=${1:-384}
PRECISION=${2:-fp16}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VENV="$ROOT/.venv-export"
CACHE=${MLSTREAM_EXPORT_CACHE:-$VENV/src/weights}
OUT="$ROOT/models"
URL=https://github.com/ankandrew/open-image-models/releases/download/assets
case $SIZE in
  384) SUM=888397b96d761c89db40bc9c305838e8652660f5e282c2cadebbe8d2951a77a8 ;;
  640) SUM=c3c1026ca7d0585dd88084d68182dd897113712fa734ae1557ca70174440c076 ;;
  256|416|512) SUM= ;;
  *) echo "size must be 256, 384, 416, 512 or 640" >&2; exit 1 ;;
esac

if [[ ! -x "$VENV/bin/python" ]]; then
  uv venv --python 3.12 "$VENV"
  uv pip install --python "$VENV/bin/python" ultralytics coremltools
fi
if ! "$VENV/bin/python" -c "import onnx, onnxsim, onnx2torch, onnxruntime" \
    2>/dev/null; then
  uv pip install --python "$VENV/bin/python" -q onnx onnxsim onnx2torch \
    onnxruntime
fi
mkdir -p "$OUT" "$CACHE"
W="$CACHE/yolo-v9-t-$SIZE-license-plates-end2end.onnx"
if [[ ! -s "$W" ]]; then
  curl -fL --progress-bar -o "$W.part" "$URL/$(basename "$W")"
  mv "$W.part" "$W"
fi
if [[ -n "$SUM" ]] && ! echo "$SUM  $W" | shasum -a 256 -c - > /dev/null; then
  echo "$W is not the file that this script was tested with" >&2; exit 1
fi

"$VENV/bin/python" -W ignore - "$SIZE" "$PRECISION" "$W" "$OUT" <<'PY'
import os, sys, tempfile
import numpy as np
import onnx, onnxruntime, onnxsim, torch
import coremltools as ct
from onnx2torch import convert

size, precision, weights, out_dir = (int(sys.argv[1]), *sys.argv[2:5])

# what goes into "/end2end/" is the raw output [1, 5, anchors]
g = onnx.load(weights).graph
made = {o for n in g.node if not n.name.startswith("/end2end/")
        for o in n.output}
raw = {i for n in g.node if n.name.startswith("/end2end/")
       and n.op_type == "Transpose" for i in n.input if i in made}
if len(raw) != 1:
    sys.exit(f"the end of the model looks different: {raw}")
with tempfile.TemporaryDirectory() as d:
    cut = os.path.join(d, "raw.onnx")
    onnx.utils.extract_model(weights, cut, [g.input[0].name], list(raw))
    om, ok = onnxsim.simplify(onnx.load(cut))
    assert ok, "onnxsim check failed"
    onnx.save(om, cut)
    ref = onnxruntime.InferenceSession(cut,
                                       providers=["CPUExecutionProvider"])

x = torch.rand(1, 3, size, size)
with torch.no_grad():
    ts = torch.jit.trace(convert(om).eval(), x)
mlm = ct.convert(
    ts, convert_to="mlprogram",
    inputs=[ct.ImageType(name="image", shape=x.shape, scale=1 / 255.0,
                         bias=[0, 0, 0], color_layout=ct.colorlayout.RGB)],
    outputs=[ct.TensorType(name="output")],
    compute_precision=(ct.precision.FLOAT16 if precision == "fp16" else
                       ct.precision.FLOAT32),
    minimum_deployment_target=ct.target.macOS13)
mlm.user_defined_metadata["names"] = "{0: 'plate'}"
mlm.short_description = (f"YOLOv9-t {size}, number plates "
                         "(ankandrew/open-image-models, MIT)")
path = os.path.join(out_dir, f"plate-{size}.mlpackage")
mlm.save(path)
with open(os.path.join(out_dir, "plate.txt"), "w") as f:
    f.write("plate\n")
print("exported", path)

# check on a drawn plate and noise: the same boxes and scores as the ONNX file
from PIL import Image, ImageDraw
rng = np.random.default_rng(1)
im = Image.fromarray(rng.integers(60, 100, (size, size, 3), np.uint8))
dr = ImageDraw.Draw(im)
w, h = 128, 32
x0, y0 = size // 3, size // 2
dr.rectangle([x0, y0, x0 + w, y0 + h], fill="white", outline="black", width=2)
dr.text((x0 + w // 8, y0), "30A-123.45", fill="black", font_size=h * 0.8)
a = np.asarray(im, np.float32).transpose(2, 0, 1)[None] / 255
r = ref.run(None, {ref.get_inputs()[0].name: a})[0][0]
c = ct.models.MLModel(path).predict({"image": im})["output"][0]
sure = r[4] > 0.25
print(f"check: best score {r[4].max():.3f}, Core ML {c[4].max():.3f}, max "
      f"difference: score {np.abs(r[4] - c[4]).max():.3f}, box "
      f"{np.abs(r[:4, sure] - c[:4, sure]).max() if sure.any() else 0:.2f} px")
if np.abs(r[4] - c[4]).max() > 0.05:
    sys.exit("check FAILED: the Core ML model does not match the ONNX file")
PY
