"""High-level pipeline: sources in, detections out.

    import mlstream

    p = mlstream.Pipeline(
        ["rtsp://camera/stream", "videos/street.mp4"],
        config="configs/yolov8n.ini",
        display=True)

    @p.on_frame
    def show(frame):                 # one call per frame, any thread
        print(frame["source_id"], [o["label"] for o in frame["objects"]])

    p.run()

Builds, with the MLStream elements:

    mlurisrcbin (per source) -> mlstreammux -> mlinfer -> [mltiler -> mlosd
      -> display] or fakesink

`pipeline.describe()` returns the gst-launch description, so the same graph
can be reproduced or extended by hand (with the passwords in the URIs, as in
`pipeline.uris`; callbacks and messages get the URIs without them).

An exception in a callback stops the pipeline, and run() raises it.
"""

import ctypes as C
import signal
import sys
import threading
import urllib.parse
from pathlib import Path

from ._gst import Gst, GLib
from . import meta


class PipelineError(RuntimeError):
    pass


# Python's own handler of a signal, which GLib does not put back
_getsig = C.pythonapi.PyOS_getsig
_getsig.restype, _getsig.argtypes = C.c_void_p, [C.c_int]
_setsig = C.pythonapi.PyOS_setsig
_setsig.restype, _setsig.argtypes = C.c_void_p, [C.c_int, C.c_void_p]


def _signal_add(signum, cb):
    """Ctrl+C handling via the GLib main loop (GLibUnix on newer PyGObject)."""
    try:
        import gi
        gi.require_version("GLibUnix", "2.0")
        from gi.repository import GLibUnix
        return GLibUnix.signal_add(GLib.PRIORITY_DEFAULT, signum, cb)
    except (ImportError, ValueError, AttributeError):
        return GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signum, cb)


def _to_uri(src):
    if "://" in src:
        return src
    p = Path(src).expanduser().resolve()
    if not p.exists():
        raise FileNotFoundError(src)
    return "file://" + urllib.parse.quote(str(p))


class Pipeline:
    """Multi-stream analytics pipeline.

    sources      list of URIs or file paths (max 16)
    config       mlinfer config file (None: no inference)
    width/height mux output size (every frame is scaled to it)
    display      show a grid with boxes and FPS in a window
    tiler        (rows, columns) for the display grid, None = automatic
    sink         display sink, e.g. "glimagesink" (resizable window)
    sync         play sources at their own speed (default: True with
                 display, False otherwise, i.e. as fast as possible)
    interval     run the model on 1 batch out of interval+1
    tracker      give objects a persistent id (object_id): True, or a dict
                 of mltracker properties, e.g. {"max-age": 60}
    secondary    model config files run after the tracker on the objects
                 (process-mode=secondary), e.g. ["configs/yolov8n_cls.ini"];
                 results in object["classifications"]
    reconnect    seconds between RTSP reconnects (0 = never)
    """

    def __init__(self, sources, config=None, *, width=1280, height=720,
                 display=False, tiler=None, display_size=(1280, 720),
                 sink="osxvideosink", sync=None, interval=None, reconnect=5,
                 tracker=False, secondary=()):
        if not sources:
            raise ValueError("no sources")
        if len(sources) > 16:
            raise ValueError("at most 16 sources per batch")
        self.uris = [_to_uri(s) for s in sources]
        self.config = str(Path(config).resolve()) if config else None
        if self.config and not Path(self.config).exists():
            raise FileNotFoundError(config)
        self.width, self.height = width, height
        self.display = display
        self.tiler = tiler
        self.display_size = display_size
        self.sink = sink
        self.sync = display if sync is None else sync
        self.interval = interval
        self.reconnect = reconnect
        # True -> default settings; a dict (even empty) -> these properties
        self.tracker = ({} if tracker is True else
                        dict(tracker) if tracker not in (None, False) else None)
        if isinstance(secondary, (str, Path)):
            secondary = [secondary]
        self.secondary = [str(Path(c).resolve()) for c in secondary or ()]
        for c in self.secondary:
            if not Path(c).exists():
                raise FileNotFoundError(c)

        self._frame_cbs = []
        self._batch_cbs = []
        self._reconnect_cbs = []
        self._pipe = None
        self._loop = None
        self._error = None              # what run() will raise
        self._shown_uris = []
        self.frames = 0
        self.batches = 0

    # ---- callbacks ---------------------------------------------------------

    def on_frame(self, fn):
        """fn(frame_dict) for every frame (decorator). Runs in a streaming
        thread: keep it short, or hand the data to another thread."""
        self._frame_cbs.append(fn)
        return fn

    def on_batch(self, fn):
        """fn(batch: meta.BatchMeta, buffer) with live metadata views:
        objects can be edited/added; valid only during the call."""
        self._batch_cbs.append(fn)
        return fn

    def on_reconnect(self, fn):
        """fn(uri, attempt) when an RTSP source reconnects."""
        self._reconnect_cbs.append(fn)
        return fn

    def _fail(self, e):
        """A callback raised e. GObject would print it and go on."""
        if self._error is None:
            self._error = e
        self.stop()

    # ---- graph ---------------------------------------------------------------

    def describe(self):
        n = len(self.uris)
        parts = [f"mlstreammux name=m batch-size={n} width={self.width} "
                 f"height={self.height} ! queue max-size-buffers=4"]
        if self.config:
            iv = f" interval={self.interval}" if self.interval is not None else ""
            infer = f"mlinfer config-file=\"{self.config}\"{iv}"
        else:
            infer = "identity"
        if self.tracker is not None:
            props = "".join(f" {k}={v}" for k, v in self.tracker.items())
            infer += f" ! mltracker{props}"
        for c in self.secondary:
            infer += f" ! mlinfer config-file=\"{c}\""
        # callbacks see the batch here: after inference and tracking
        parts.append(f"{infer} ! identity name=infer ! queue max-size-buffers=4")
        if self.display:
            rows, cols = self.tiler or (0, 0)
            w, h = self.display_size
            parts.append(f"mltiler rows={rows} columns={cols} width={w} "
                         f"height={h} ! mlosd display-fps=true ! mldownload ! "
                         f"videoconvert ! {self.sink} sync={str(self.sync).lower()}")
        else:
            parts.append(f"fakesink sync={str(self.sync).lower()}")
        desc = " ! ".join(parts)
        for i, uri in enumerate(self.uris):
            desc += (f" mlurisrcbin uri=\"{uri}\" reconnect-interval="
                     f"{self.reconnect} ! queue ! m.sink_{i}")
        return desc

    def _build(self):
        self._error = None
        self._shown_uris = [meta.hide_passwords(u) for u in self.uris]
        try:
            self._pipe = Gst.parse_launch(self.describe())
        except GLib.Error as e:
            raise PipelineError(f"cannot build pipeline: {e.message}") from e
        infer = self._pipe.get_by_name("infer")
        infer.get_static_pad("src").add_probe(Gst.PadProbeType.BUFFER,
                                              self._probe)
        bus = self._pipe.get_bus()
        bus.add_signal_watch()
        bus.connect("message", self._on_message)

    def _probe(self, pad, info):
        buf = info.get_buffer()
        batch = meta.batch_meta(buf)
        if batch is None or self._error is not None:
            return Gst.PadProbeReturn.OK
        self.batches += 1
        try:
            for cb in self._batch_cbs:
                cb(batch, buf)
            if self._frame_cbs:
                for f in batch.frames:
                    d = f.to_dict()
                    d["uri"] = (self._shown_uris[f.source_id]
                                if f.source_id < len(self._shown_uris) else None)
                    for cb in self._frame_cbs:
                        cb(d)
        except BaseException as e:      # sys.exit() too
            self._fail(e)
        self.frames += len(batch)
        return Gst.PadProbeReturn.OK

    def _on_message(self, bus, msg):
        t = msg.type
        if t == Gst.MessageType.EOS:
            self._loop.quit()
        elif t == Gst.MessageType.ERROR:
            err, dbg = msg.parse_error()
            if self._error is None:
                self._error = PipelineError(
                    f"{msg.src.get_name()}: {err.message}"
                    + (f" ({dbg})" if dbg else ""))
            self._loop.quit()
        elif t == Gst.MessageType.ELEMENT:
            s = msg.get_structure()
            if s and s.get_name() == "ml-source-reconnect":
                try:
                    for cb in self._reconnect_cbs:
                        cb(s.get_string("uri"), s.get_int("attempt")[1])
                except BaseException as e:
                    self._fail(e)

    # ---- run -----------------------------------------------------------------

    def run(self, duration=None):
        """Play until EOS, error, Ctrl+C or `duration` seconds. Raises
        PipelineError, or the exception of a callback.

        With display=True on macOS, video windows need the Cocoa event loop
        on the main thread (like gst-launch's gst_macos_main): run() then
        starts it and plays the pipeline on a secondary thread.
        """
        if (self.display and sys.platform == "darwin"
                and threading.current_thread() is threading.main_thread()):
            box = {}

            def main(*_):
                try:
                    self._run(duration)
                except BaseException as e:      # re-raised below
                    box["error"] = e
                return 0

            Gst.macos_main_simple(main, None)
            if "error" in box:
                raise box["error"]
            return self
        return self._run(duration)

    def _run(self, duration):
        self._build()
        self._loop = GLib.MainLoop()
        ctrl_c = _getsig(signal.SIGINT)
        sources = [_signal_add(signal.SIGINT, self._stop_cb)]
        if duration:
            sources.append(GLib.timeout_add(int(duration * 1000), self._stop_cb))
        try:
            if self._pipe.set_state(Gst.State.PLAYING) == Gst.StateChangeReturn.FAILURE:
                self._drain_error()
                raise self._error or PipelineError("cannot start the pipeline")
            self._loop.run()
        finally:
            # Nothing may stay for the next run, or take the program's Ctrl+C
            for s in sources:
                GLib.source_remove(s)
            self._pipe.set_state(Gst.State.NULL)
            self._pipe.get_bus().remove_signal_watch()
            _setsig(signal.SIGINT, ctrl_c)
        if self._error is not None:
            raise self._error
        return self

    def stop(self):
        """Stop from any thread."""
        if self._loop:
            GLib.idle_add(self._loop.quit)      # this run, never the next one

    def _stop_cb(self, *args):
        self._loop.quit()
        return True                     # _run() removes it

    def _drain_error(self):
        msg = self._pipe.get_bus().pop_filtered(Gst.MessageType.ERROR)
        if msg:
            err, dbg = msg.parse_error()
            self._error = PipelineError(err.message)


def run_in_thread(pipeline, **kw):
    """Run a Pipeline on a background thread; returns the thread."""
    t = threading.Thread(target=pipeline.run, kwargs=kw, daemon=True)
    t.start()
    return t
