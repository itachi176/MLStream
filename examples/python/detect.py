"""Print detections per frame (DeepStream test1 style).

    /opt/homebrew/bin/python3 examples/python/detect.py SOURCE... [--display] [--track]

--track gives each object a persistent id (mltracker) and also prints how
many distinct objects of each class were seen.

SOURCE: video files or URIs (rtsp://...), up to 16.
Uses configs/yolov8n.ini of this repository (override: MLSTREAM_CONFIG).
"""
import os
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve()
# source tree: <repo>/examples/python/detect.py, configs in <repo>/configs
# installed:   <prefix>/share/mlstream/examples/detect.py, configs next to it
ROOT = next((p for p in HERE.parents if (p / "configs").is_dir()), HERE.parent)
# run from the source tree without installing
sys.path.insert(0, str(ROOT / "bindings" / "python"))

import mlstream  # noqa: E402

srcs = [a for a in sys.argv[1:] if not a.startswith("--")]
if not srcs:
    sys.exit(__doc__)
config = os.environ.get("MLSTREAM_CONFIG", ROOT / "configs" / "yolov8n.ini")
track = "--track" in sys.argv
p = mlstream.Pipeline(srcs, config=config, display="--display" in sys.argv,
                      tracker=track)
totals = Counter()
seen = {}                       # (source, object id) -> label


@p.on_frame
def on_frame(f):
    c = Counter(o["label"] for o in f["objects"])
    totals.update(c)
    for o in f["objects"]:
        if o["object_id"] is not None:
            seen[(f["source_id"], o["object_id"])] = o["label"]
    if f["frame_num"] % 30 == 0:
        print(f"src {f['source_id']} frame {f['frame_num']}: {dict(c)}")


p.run()
print(f"{p.frames} frames, detections: {dict(totals.most_common(5))}")
if track:
    print(f"distinct objects: {dict(Counter(seen.values()).most_common(5))}")
