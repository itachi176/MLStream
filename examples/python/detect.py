"""Print detections per frame (DeepStream test1 style).

    PYTHONPATH=bindings/python /opt/homebrew/bin/python3 \
        examples/python/detect.py samples/deepstream/sample_720p.mp4 [--display]
"""
import sys
from collections import Counter

import mlstream

srcs = [a for a in sys.argv[1:] if not a.startswith("--")]
p = mlstream.Pipeline(srcs, config="configs/yolov8n.ini",
                      display="--display" in sys.argv)
totals = Counter()


@p.on_frame
def on_frame(f):
    c = Counter(o["label"] for o in f["objects"])
    totals.update(c)
    if f["frame_num"] % 30 == 0:
        print(f"src {f['source_id']} frame {f['frame_num']}: {dict(c)}")


p.run()
print(f"{p.frames} frames, totals: {dict(totals.most_common(5))}")
