"""MLStream Python bindings.

    import mlstream
    p = mlstream.Pipeline(["video.mp4"], config="configs/yolov8n.ini")
    p.on_frame(print)
    p.run()

Submodules:
    mlstream.meta      read/write batch, frame and object metadata on buffers
    mlstream.pipeline  Pipeline: sources -> mux -> inference -> callbacks
Gst and GLib are re-exported, already initialised with the plugin loaded.
"""

from ._gst import GLib, Gst
from . import meta
from .meta import (BatchMeta, FrameMeta, ObjectMeta, batch_meta,
                   hide_passwords)
from .pipeline import Pipeline, PipelineError, run_in_thread

__version__ = "0.3.0"

__all__ = ["Gst", "GLib", "meta", "batch_meta", "BatchMeta", "FrameMeta",
           "ObjectMeta", "Pipeline", "PipelineError", "hide_passwords",
           "run_in_thread", "__version__"]
