#!/usr/bin/env bash
# Export DEIM (D-FINE architecture, a real-time DETR) to Core ML for mlinfer.
#
#   tools/export_deim.sh [size=n] [precision=fp16|fp32]   # n s m l x (COCO)
#
# fp16 (default) goes through ONNX:
#   PyTorch -> ONNX -> onnxsim -> onnx2torch -> Core ML fp16
# Converted directly, the fp16 model loses the decoder's accuracy on the
# GPU (DEIM-N, M5: top score 0.95 -> 0.69, duplicate boxes). onnxsim folds
# the constant subgraphs (1595 -> 757 nodes), and the simplified graph is
# exact on the GPU in fp16: 416 frames/s for 8 streams vs 202 in fp32.
# fp32 is converted directly (exact everywhere, half the speed).
# The script compares the Core ML output with PyTorch's at the end.
#
# Produces models/deim-<size>.mlpackage and models/coco.txt (labels), used by
# configs/deim_n.ini:
#   input  "image" 640x640 RGB, stretched (no letterbox), 0..1
#   output [1, 300, 4 + 80]: cx cy w h (normalised), then the 80 class
#          scores (sigmoid applied here) -- the "raw" layout of mlinfer's
#          `rtdetr` parser; one query per object, no NMS.
# The repository's own post-processing (top-k, scaling to the image) is not
# exported: mlinfer does it.
#
# DEIM: https://github.com/ShihuaHuang95/DEIM (Apache-2.0). The repository
# and weights go to .venv-export/src (git-ignored); uses the same private
# venv as tools/export_yolo.sh.
set -euo pipefail

SIZE=${1:-n}
PRECISION=${2:-fp16}
. "$(dirname "$0")/export_common.sh"      # ROOT, VENV, OUT
SRC="$VENV/src"
# Google Drive ids of the COCO checkpoints (DEIM README)
case $SIZE in
  n) GDRIVE=1ZPEhiU9nhW4M5jLnYOFwTSLQC1Ugf62e ;;
  s) GDRIVE=1tB8gVJNrfb6dhFvoHJECKOF5VpkthhfC ;;
  m) GDRIVE=18Lj2a6UN6k_n_UzqnJyiaiLGpDzQQit8 ;;
  l) GDRIVE=1PIRf02XkrA2xAD3wEiKE2FaamZgSGTAr ;;
  x) GDRIVE=1dPtbgtGgq1Oa7k_LgH1GXPelg1IVeu0j ;;
  *) echo "size must be n, s, m, l or x" >&2; exit 1 ;;
esac
mkdir -p "$SRC/weights"

if [[ ! -d "$SRC/DEIM/engine" ]]; then   # the version that was tested
  git init -q "$SRC/DEIM"
  git -C "$SRC/DEIM" fetch -q --depth 1 \
    https://github.com/ShihuaHuang95/DEIM.git \
    09d35d53d39ee3145a1e61e3a989b28b9468d1dd
  git -C "$SRC/DEIM" checkout -q FETCH_HEAD
fi
packages gdown onnx onnxsim onnx2torch \
  -r "$SRC/DEIM/requirements.txt"
W="$SRC/weights/deim_hgnetv2_${SIZE}_coco.pth"
[[ -s "$W" ]] || "$VENV/bin/gdown" -q "$GDRIVE" -O "$W"

cd "$SRC/DEIM"
"$VENV/bin/python" - "$SIZE" "$W" "$OUT" "$OUT/coco.txt" \
  "$PRECISION" <<'PY'
import os, sys
import torch, torch.nn as nn
import coremltools as ct

size, weights, out_dir, labels, precision = sys.argv[1:6]
sys.path.insert(0, os.getcwd())
from engine.core import YAMLConfig
import torch.nn.functional as F
import engine.deim.dfine_decoder as dfine_decoder


# coremltools' linear wants a 2-D weight; D-FINE's Integral uses F.linear
# with a 1-D projection vector (a dot product): same maths as a matmul.
def _integral_forward(self, x, project):
    shape = x.shape
    x = F.softmax(x.reshape(-1, self.reg_max + 1), dim=1)
    x = torch.matmul(x, project.to(x.device).reshape(-1, 1)).reshape(-1, 4)
    return x.reshape(list(shape[:-1]) + [-1])


dfine_decoder.Integral.forward = _integral_forward

cfg = YAMLConfig(f"configs/deim_dfine/deim_hgnetv2_{size}_coco.yml",
                 resume=weights)
cfg.yaml_cfg["HGNetv2"]["pretrained"] = False
ck = torch.load(weights, map_location="cpu")
cfg.model.load_state_dict(ck["ema"]["module"] if "ema" in ck else ck["model"])


class Export(nn.Module):
    def __init__(self):
        super().__init__()
        self.model = cfg.model.deploy()

    def forward(self, x):
        o = self.model(x)
        return torch.cat([o["pred_boxes"], o["pred_logits"].sigmoid()], -1)


m = Export().eval()
x = torch.rand(1, 3, 640, 640)
with torch.no_grad():
    print("output", tuple(m(x).shape))


def onnx_simplified(model, x):
    """PyTorch -> ONNX -> onnxsim -> back to PyTorch (onnx2torch)."""
    import tempfile
    import onnx, onnxsim
    from onnx2torch import convert
    from onnx2torch.node_converters.registry import add_converter
    from onnx2torch.utils.common import (OperationConverterResult,
                                         onnx_mapping_from_node)

    class GridSample(nn.Module):        # not in onnx2torch
        def __init__(self, mode, padding_mode, align_corners):
            super().__init__()
            self.args = dict(mode=mode, padding_mode=padding_mode,
                             align_corners=align_corners)

        def forward(self, x, grid):
            return F.grid_sample(x, grid, **self.args)

    @add_converter(operation_type="GridSample", version=16)
    def _grid_sample(node, graph):
        a = node.attributes
        dec = lambda v: v.decode() if isinstance(v, bytes) else v
        return OperationConverterResult(
            torch_module=GridSample(dec(a.get("mode", "bilinear")),
                                    dec(a.get("padding_mode", "zeros")),
                                    bool(a.get("align_corners", 0))),
            onnx_mapping=onnx_mapping_from_node(node))

    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "m.onnx")
        torch.onnx.export(model, x, path, input_names=["image"],
                          output_names=["output"], opset_version=17,
                          dynamo=False)
        om = onnx.load(path)
    n0 = len(om.graph.node)
    om, ok = onnxsim.simplify(om)
    assert ok, "onnxsim check failed"
    # Clip(x, min, "") etc.: onnx2torch does not take empty optional inputs
    for node in om.graph.node:
        while len(node.input) and node.input[-1] == "":
            node.input.pop()
    print(f"onnxsim: {n0} -> {len(om.graph.node)} nodes")
    return convert(om).eval()


src = onnx_simplified(m, x) if precision == "fp16" else m
with torch.no_grad():
    ts = torch.jit.trace(src, x)
mlm = ct.convert(
    ts, convert_to="mlprogram",
    inputs=[ct.ImageType(name="image", shape=x.shape, scale=1 / 255.0,
                         bias=[0, 0, 0], color_layout=ct.colorlayout.RGB)],
    outputs=[ct.TensorType(name="output")],
    compute_precision=(ct.precision.FLOAT16 if precision == "fp16" else
                       ct.precision.FLOAT32),
    minimum_deployment_target=ct.target.macOS13)
if not os.path.exists(labels):          # the file that flows and configs read
    import ultralytics, yaml
    with open(os.path.join(os.path.dirname(ultralytics.__file__),
                           "cfg/datasets/coco.yaml")) as f:
        coco = yaml.safe_load(f)["names"]
    with open(labels, "w") as f:
        f.writelines(coco[i] + "\n" for i in range(80))
names = [l.strip() for l in open(labels)]
if len(names) == 80:
    mlm.user_defined_metadata["names"] = str(dict(enumerate(names)))
mlm.short_description = f"DEIM-D-FINE-{size.upper()} COCO (Apache-2.0)"
path = os.path.join(out_dir, f"deim-{size}.mlpackage")
mlm.save(path)
print("exported", path)

# check: Core ML (all compute units, as mlinfer runs it) vs PyTorch on a
# real image. DETR picks its queries by top-k, so fp16 can reorder them:
# match detections (same class, best IoU) rather than query indices.
import numpy as np
import ultralytics
from PIL import Image
img = Image.open(os.path.join(os.path.dirname(ultralytics.__file__),
                              "assets", "bus.jpg")).convert("RGB")
img = img.resize((640, 640), Image.BILINEAR)
t = torch.from_numpy(np.asarray(img, np.float32) / 255).permute(2, 0, 1)[None]
with torch.no_grad():
    ref = m(t)[0].numpy()
out = ct.models.MLModel(path).predict({"image": img})["output"][0]


def dets(o, thr=0.3):
    s, c = o[:, 4:].max(1), o[:, 4:].argmax(1)
    b = np.c_[o[:, :2] - o[:, 2:4] / 2, o[:, :2] + o[:, 2:4] / 2]
    k = s > thr
    return b[k], s[k], c[k]


def iou(a, b):
    lt, rb = np.maximum(a[:2], b[:, :2]), np.minimum(a[2:], b[:, 2:])
    inter = np.prod(np.clip(rb - lt, 0, None), 1)
    area = lambda r: np.prod(r[..., 2:] - r[..., :2], -1)
    return inter / (area(a) + area(b) - inter)


rb, rs, rc = dets(ref)
cb, cs, cc = dets(out, 0.05)
err = 0.0
for b, s, c in zip(rb, rs, rc):
    same = cc == c
    j = iou(b, cb[same]) if same.any() else np.zeros(0)
    err = max(err, s if j.size == 0 or j.max() < 0.8 else
              abs(s - cs[same][j.argmax()]))
print(f"check: {len(rb)} detections, max score difference vs PyTorch "
      f"{err:.3f}")
if err > 0.05:
    sys.exit("check FAILED: the Core ML model does not match PyTorch")
PY
