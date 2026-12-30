"""Tests for the Python bindings (bindings/python/mlstream).

Run by meson with PYTHONPATH=bindings/python; exits 77 (skip) when
PyGObject is not available to this interpreter.
"""
import os
import sys
import tempfile
import unittest
from pathlib import Path

try:
    import gi  # noqa: F401
except ImportError:
    print("PyGObject not available: skipping", file=sys.stderr)
    sys.exit(77)

import mlstream
from mlstream import Gst

ROOT = Path(os.environ.get("MLSTREAM_ROOT", Path(__file__).parents[1]))
CONFIG = ROOT / "configs" / "yolov8n.ini"
MODEL = ROOT / "models" / "yolov8n.mlpackage"
SAMPLE = ROOT / "samples" / "deepstream" / "sample_720p.mp4"


def make_clip(path, frames=30):
    p = Gst.parse_launch(
        f"videotestsrc num-buffers={frames} ! "
        "video/x-raw,width=320,height=240,framerate=30/1 ! "
        "vtenc_h264 realtime=false ! h264parse ! mp4mux ! "
        f"filesink location={path}")
    p.set_state(Gst.State.PLAYING)
    msg = p.get_bus().timed_pop_filtered(
        30 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
    p.set_state(Gst.State.NULL)
    assert msg and msg.type == Gst.MessageType.EOS


class Bindings(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.clip = os.path.join(cls.tmp.name, "clip.mp4")
        make_clip(cls.clip, 30)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_version_and_plugin(self):
        self.assertTrue(mlstream.__version__)
        self.assertIsNotNone(Gst.ElementFactory.find("mlinfer"))

    def test_pipeline_without_model(self):
        p = mlstream.Pipeline([self.clip, self.clip], width=320, height=240)
        seen = []
        p.on_frame(seen.append)
        p.run()
        # two copies, vtenc may drop one frame under load
        self.assertGreaterEqual(len(seen), 58)
        self.assertEqual({f["source_id"] for f in seen}, {0, 1})
        self.assertEqual(seen[0]["width"], 320)
        self.assertTrue(all(f["objects"] == [] for f in seen))

    def test_edit_metadata_from_python(self):
        p = mlstream.Pipeline([self.clip], width=320, height=240)
        frames = []

        @p.on_batch
        def add(batch, buf):
            self.assertIsInstance(batch, mlstream.BatchMeta)
            for f in batch.frames:
                o = f.add_object("thing", (10, 20, 30, 40), 0.75, class_id=3)
                self.assertEqual(o.label, "thing")
                tmp = f.add_object("gone", (0, 0, 1, 1))
                f.remove_object(tmp)

        p.on_frame(frames.append)
        p.run()
        self.assertTrue(frames)
        objs = frames[0]["objects"]
        self.assertEqual(len(objs), 1)
        self.assertEqual(objs[0]["label"], "thing")
        self.assertEqual(objs[0]["class_id"], 3)
        self.assertAlmostEqual(objs[0]["confidence"], 0.75, places=3)
        self.assertEqual(objs[0]["box"], [10.0, 20.0, 30.0, 40.0])
        self.assertIsNone(objs[0]["object_id"])

    def test_bad_source(self):
        with self.assertRaises(FileNotFoundError):
            mlstream.Pipeline(["/nonexistent.mp4"])

    @unittest.skipUnless(MODEL.exists() and SAMPLE.exists(),
                         "needs models/ and samples/ (see README)")
    def test_detections(self):
        p = mlstream.Pipeline([str(SAMPLE)], config=str(CONFIG))
        labels = {}

        @p.on_frame
        def count(f):
            for o in f["objects"]:
                labels[o["label"]] = labels.get(o["label"], 0) + 1
            if f["frame_num"] >= 59:
                p.stop()

        p.run()
        self.assertGreater(labels.get("car", 0), 60)
        self.assertGreater(labels.get("person", 0), 60)

    @unittest.skipUnless(MODEL.exists() and SAMPLE.exists(),
                         "needs models/ and samples/ (see README)")
    def test_tracker(self):
        self.assertIn("mltracker", mlstream.Pipeline(
            [str(SAMPLE)], config=str(CONFIG), tracker=True).describe())
        self.assertNotIn("mltracker", mlstream.Pipeline(
            [str(SAMPLE)], config=str(CONFIG)).describe())
        p = mlstream.Pipeline([str(SAMPLE)], config=str(CONFIG),
                              tracker={"max-age": 60})
        tracked = 0
        ids = set()

        @p.on_frame
        def count(f):
            nonlocal tracked
            for o in f["objects"]:
                if o["object_id"] is not None:
                    tracked += 1
                    ids.add(o["object_id"])
            if f["frame_num"] >= 59:
                p.stop()

        p.run()
        self.assertGreater(tracked, 100)
        # ids are per object, far fewer than tracked detections
        self.assertLess(len(ids), tracked / 5)

    def test_secondary_classifier(self):
        cls = CONFIG.parent / "yolov8n_cls.ini"
        if not (CONFIG.parent.parent / "models" / "yolov8n-cls.mlpackage").exists():
            self.skipTest("needs tools/export_yolo.sh yolov8n-cls")
        p = mlstream.Pipeline([str(SAMPLE)], config=str(CONFIG), tracker=True,
                              secondary=[str(cls)])
        self.assertIn("yolov8n_cls.ini", p.describe())
        classified = 0

        @p.on_frame
        def count(f):
            nonlocal classified
            for o in f["objects"]:
                for c in o["classifications"]:
                    self.assertEqual(c["component_id"], 2)
                    self.assertIn(o["label"], ("car", "motorcycle", "bus", "truck"))
                    self.assertTrue(c["label"])
                    classified += 1
            if f["frame_num"] >= 59:
                p.stop()

        p.run()
        self.assertGreater(classified, 0)

    def test_add_classification(self):
        p = mlstream.Pipeline([str(SAMPLE)])
        seen = []

        @p.on_batch
        def add(batch, buf):
            for f in batch.frames:
                o = f.add_object("thing", (1, 2, 30, 40))
                o.add_classification("red", 0.75, class_id=3, component_id=9)
                o.add_classification("é" * 100, 0.5)  # cut to the size
                seen.append(o.to_dict()["classifications"])
            p.stop()

        p.run()
        self.assertEqual(seen[0][0], {"component_id": 9, "class_id": 3,
                                      "label": "red", "confidence": 0.75})
        self.assertEqual(set(seen[0][1]["label"]), {"é"})


if __name__ == "__main__":
    unittest.main(verbosity=2)
