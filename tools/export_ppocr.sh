#!/usr/bin/env bash
# Export PaddleOCR PP-OCRv5 (text detection + recognition) to Core ML for
# mlinfer.
#
#   tools/export_ppocr.sh [lang=en|ch] [det=960x544]
#
# lang: the recognition model. en (default): en_PP-OCRv5_mobile_rec,
# English letters, digits, symbols; ch: PP-OCRv5_mobile_rec, Chinese +
# English + Japanese (18383 characters). Detection is language independent.
#
# Produces, used by configs/ppocrv5_det.ini and configs/ppocrv5_rec_en.ini:
#   models/ppocrv5_det.mlpackage
#       PP-OCRv5_mobile_det (DBNet): input "image" WxH BGR 0..255 (ImageNet
#       normalisation inside), output [1, 1, H, W] text probability map ->
#       mlinfer parser `db`
#   models/ppocrv5_rec_<lang>.mlpackage
#       SVTR + CTC: input "image" 320x48 BGR 0..255 ((x/255 - 0.5) / 0.5
#       inside), output [1, 40, C] character probabilities -> mlinfer task
#       `ctc`
#   models/ppocrv5_dict_<lang>.txt  the characters, one per line (CTC
#       class k is line k - 1; 0 is the blank, the class after the last line
#       the space)
#
# Path: Paddle inference model -> paddle2onnx -> onnxsim (fixed shapes) ->
# onnx2torch -> Core ML fp16 (coremltools has no ONNX frontend). The script
# checks Core ML against onnxruntime on a rendered text image.
#
# PaddleOCR models: Apache-2.0. Downloads go to .venv-export/src/ppocr,
# paddlepaddle + paddle2onnx to their own venv .venv-export/paddle (both
# git-ignored).
set -euo pipefail

LANG_=${1:-en}
DET=${2:-960x544}
DET_W=${DET%x*}
DET_H=${DET#*x}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VENV="$ROOT/.venv-export"
PVENV="$VENV/paddle"
SRC="$VENV/src/ppocr"
OUT="$ROOT/models"
URL=https://paddle-model-ecology.bj.bcebos.com/paddlex/official_inference_model/paddle3.0.0
mkdir -p "$SRC" "$OUT"
case $LANG_ in
  en) REC=en_PP-OCRv5_mobile_rec ;;
  ch) REC=PP-OCRv5_mobile_rec ;;
  *) echo "lang must be en or ch" >&2; exit 1 ;;
esac
DETM=PP-OCRv5_mobile_det
(( DET_W % 32 == 0 && DET_H % 32 == 0 )) || {
  echo "det size must be multiples of 32" >&2; exit 1; }

if [[ ! -x "$VENV/bin/python" ]]; then
  uv venv --python 3.12 "$VENV"
  uv pip install --python "$VENV/bin/python" ultralytics coremltools
fi
uv pip install --python "$VENV/bin/python" -q onnx onnxsim onnx2torch \
  onnxruntime pyyaml
[[ -x "$PVENV/bin/python" ]] || uv venv -q --python 3.12 "$PVENV"
uv pip install --python "$PVENV/bin/python" -q paddlepaddle paddle2onnx \
  packaging

for m in "$DETM" "$REC"; do
  if [[ ! -d "$SRC/${m}_infer" ]]; then
    curl -sfL "$URL/${m}_infer.tar" | tar x -C "$SRC"
  fi
  [[ -s "$SRC/$m.onnx" ]] || "$PVENV/bin/paddle2onnx" \
    --model_dir "$SRC/${m}_infer" --model_filename inference.json \
    --params_filename inference.pdiparams --save_file "$SRC/$m.onnx" \
    --opset_version 17 > /dev/null
done

"$VENV/bin/python" - "$SRC" "$OUT" "$LANG_" "$DETM" "$REC" "$DET_W" "$DET_H" \
  <<'PY'
import os, sys
import numpy as np, yaml, onnx, onnxsim, onnxruntime as ort
import torch, torch.nn as nn
import coremltools as ct
from onnx2torch import convert
from PIL import Image, ImageDraw, ImageFont

src, out, lang, detm, recm = sys.argv[1:6]
det_w, det_h = int(sys.argv[6]), int(sys.argv[7])

# dictionary (CTC classes 1..N; 0 = blank, N + 1 = space)
cfg = yaml.safe_load(open(f"{src}/{recm}_infer/inference.yml"))
chars = [str(c) for c in cfg["PostProcess"]["character_dict"]]
with open(f"{out}/ppocrv5_dict_{lang}.txt", "w") as f:
    f.write("\n".join(chars) + "\n")
print(f"dictionary: {len(chars)} characters")


class Normalised(nn.Module):
    """BGR 0..255 image -> the model's normalisation -> the model."""
    def __init__(self, net, mean, std):
        super().__init__()
        self.net = net
        self.register_buffer("mean", torch.tensor(mean).view(1, 3, 1, 1) * 255)
        self.register_buffer("std", torch.tensor(std).view(1, 3, 1, 1) * 255)

    def forward(self, x):
        return self.net((x - self.mean) / self.std)


def constants_to_initializers(g):
    """paddle2onnx stores many weights as Constant nodes (sometimes behind
    an Identity); onnx2torch wants them as graph initializers."""
    from onnx import numpy_helper
    inits = {i.name for i in g.initializer}
    keep = []
    for n in g.node:
        if n.op_type == "Constant" and len(n.attribute) == 1 and \
                n.attribute[0].name == "value":
            t = numpy_helper.to_array(n.attribute[0].t)
            g.initializer.append(numpy_helper.from_array(t, n.output[0]))
            inits.add(n.output[0])
            continue
        if n.op_type == "Identity" and n.input[0] in inits:
            src_t = next(i for i in g.initializer if i.name == n.input[0])
            t = numpy_helper.to_array(src_t)
            g.initializer.append(numpy_helper.from_array(t, n.output[0]))
            inits.add(n.output[0])
            continue
        keep.append(n)
    del g.node[:]
    g.node.extend(keep)


def export(name, dst, w, h, mean, std, labels=None):
    om = onnx.load(f"{src}/{name}.onnx")
    om, ok = onnxsim.simplify(om, overwrite_input_shapes={"x": [1, 3, h, w]})
    assert ok
    constants_to_initializers(om.graph)
    for node in om.graph.node:          # onnx2torch: no empty optional inputs
        while len(node.input) and node.input[-1] == "":
            node.input.pop()
    m = Normalised(convert(om).eval(), mean, std).eval()
    x = torch.rand(1, 3, h, w) * 255
    with torch.no_grad():
        ts = torch.jit.trace(m, x)
    ml = ct.convert(
        ts, convert_to="mlprogram",
        inputs=[ct.ImageType(name="image", shape=x.shape,
                             color_layout=ct.colorlayout.BGR)],
        outputs=[ct.TensorType(name="output")],
        compute_precision=ct.precision.FLOAT16,
        minimum_deployment_target=ct.target.macOS13)
    ml.short_description = f"{name} (PaddleOCR, Apache-2.0)"
    if labels:
        ml.user_defined_metadata["names"] = str(dict(enumerate(labels)))
    path = f"{out}/{dst}.mlpackage"
    ml.save(path)
    print("exported", path)
    return path, (mean, std)


det, _ = export(detm, "ppocrv5_det", det_w, det_h, [0.485, 0.456, 0.406],
                [0.229, 0.224, 0.225], labels=["text"])
rec, _ = export(recm, f"ppocrv5_rec_{lang}", 320, 48, [0.5] * 3, [0.5] * 3)

# ---- check against onnxruntime (the original graph) ----------------------
font = None
for f in ["/System/Library/Fonts/Hiragino Sans GB.ttc",
          "/System/Library/Fonts/STHeiti Medium.ttc",
          "/System/Library/Fonts/Supplemental/Arial Unicode.ttf"]:
    if os.path.exists(f):
        font = ImageFont.truetype(f, 30)
        break
text = "MLStream OCR 2026"
img = Image.new("RGB", (320, 48), "white")
ImageDraw.Draw(img).text((8, 6), text, fill="black", font=font)
bgr = np.asarray(img, np.float32)[:, :, ::-1]


def onnx_rec(a):
    x = ((a / 255 - 0.5) / 0.5).transpose(2, 0, 1)[None].astype(np.float32)
    s = ort.InferenceSession(f"{src}/{recm}.onnx")
    return s.run(None, {"x": x})[0][0]


def ctc(p):
    ids = p.argmax(-1)
    s, prev = [], 0
    for i in ids:
        if i != prev and i != 0:
            s.append(chars[i - 1] if i <= len(chars) else " ")
        prev = i
    return "".join(s)


ref = ctc(onnx_rec(bgr))
got = ctc(ct.models.MLModel(rec).predict({"image": img})["output"][0])
print(f"check rec: onnxruntime {ref!r}, Core ML {got!r}")
if got != ref:
    sys.exit("check FAILED: Core ML recognition differs from onnxruntime")
PY
