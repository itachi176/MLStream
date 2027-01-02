"""Read and write MLStream metadata on Gst.Buffer objects.

The Python counterpart of DeepStream's pyds: inside a pad probe, get the
batch of a buffer and walk frames and objects.

    from mlstream import meta

    def probe(pad, info):
        batch = meta.batch_meta(info.get_buffer())
        for frame in batch.frames:
            for obj in frame.objects:
                print(frame.source_id, obj.label, obj.confidence, obj.box)
                for c in obj.classifications:      # secondary classifiers
                    print("   ", c["label"], c["confidence"])
        return Gst.PadProbeReturn.OK

Views (BatchMeta, FrameMeta, ObjectMeta) point into the buffer's metadata
and are only valid inside the probe/callback that received the buffer.
Use `FrameMeta.to_dict()` / `ObjectMeta.to_dict()` to keep data longer.
"""

import ctypes as C

from ._lib import meta_lib

MAX_LABEL_SIZE = 128
UNTRACKED_OBJECT_ID = 0xFFFFFFFFFFFFFFFF


class Rect(C.Structure):
    _fields_ = [("left", C.c_float), ("top", C.c_float),
                ("width", C.c_float), ("height", C.c_float)]

    def as_tuple(self):
        return (self.left, self.top, self.width, self.height)


class _ObjectMeta(C.Structure):
    _fields_ = [
        ("frame", C.c_void_p),
        ("parent", C.c_void_p),
        ("unique_component_id", C.c_int),
        ("class_id", C.c_int),
        ("object_id", C.c_uint64),
        ("confidence", C.c_float),
        ("tracker_confidence", C.c_float),
        ("rect", Rect),
        ("detector_rect", Rect),
        ("label", C.c_char * MAX_LABEL_SIZE),
        ("_reserved", C.c_void_p * 8),
    ]


class _FrameMeta(C.Structure):
    _fields_ = [
        ("batch", C.c_void_p),
        ("batch_id", C.c_uint),
        ("pad_index", C.c_uint),
        ("source_id", C.c_uint),
        ("frame_num", C.c_int64),
        ("pts", C.c_uint64),
        ("source_width", C.c_uint),
        ("source_height", C.c_uint),
        ("pipeline_width", C.c_uint),
        ("pipeline_height", C.c_uint),
        ("infer_done", C.c_int),
        ("surface_rect", Rect),
        ("_objects", C.c_void_p),
        ("_reserved", C.c_void_p * 8),
    ]


class _GstMeta(C.Structure):
    _fields_ = [("flags", C.c_uint), ("info", C.c_void_p)]


class _BatchMeta(C.Structure):
    _fields_ = [("meta", _GstMeta), ("max_frames", C.c_uint),
                ("_frames", C.c_void_p)]


class _Value(C.Structure):
    _fields_ = [("name", C.c_uint32), ("type", C.c_int), ("node", C.c_uint),
                ("score", C.c_float), ("number", C.c_double),
                ("text", C.c_char_p), ("image", C.c_void_p)]


_NUMBER, _TEXT, _IMAGE = 1, 2, 3


class _Classification(C.Structure):
    _fields_ = [
        ("unique_component_id", C.c_int),
        ("class_id", C.c_int),
        ("confidence", C.c_float),
        ("label", C.c_char * MAX_LABEL_SIZE),
    ]

    def to_dict(self):
        return {"component_id": self.unique_component_id,
                "class_id": self.class_id,
                "label": self.label.decode("utf-8", "replace"),
                "confidence": round(self.confidence, 4)}


_lib = meta_lib()


def _fn(name, restype, *argtypes):
    f = getattr(_lib, name)
    f.restype = restype
    f.argtypes = list(argtypes)
    return f


_get_batch = _fn("ml_buffer_get_batch_meta", C.POINTER(_BatchMeta), C.c_void_p)
_num_frames = _fn("ml_batch_meta_get_num_frames", C.c_uint, C.POINTER(_BatchMeta))
_get_frame = _fn("ml_batch_meta_get_frame", C.POINTER(_FrameMeta),
                 C.POINTER(_BatchMeta), C.c_uint)
_num_objects = _fn("ml_frame_meta_get_num_objects", C.c_uint, C.POINTER(_FrameMeta))
_get_object = _fn("ml_frame_meta_get_object", C.POINTER(_ObjectMeta),
                  C.POINTER(_FrameMeta), C.c_uint)
_acquire_object = _fn("ml_batch_meta_acquire_object", C.POINTER(_ObjectMeta),
                      C.POINTER(_BatchMeta))
_add_object = _fn("ml_frame_meta_add_object", None, C.POINTER(_FrameMeta),
                  C.POINTER(_ObjectMeta))
_remove_object = _fn("ml_frame_meta_remove_object", None, C.POINTER(_FrameMeta),
                     C.POINTER(_ObjectMeta))
_set_label = _fn("ml_object_meta_set_label", None, C.POINTER(_ObjectMeta),
                 C.c_char_p)
_obj_num_cls = _fn("ml_object_meta_get_num_classifications", C.c_uint,
                   C.POINTER(_ObjectMeta))
_obj_get_cls = _fn("ml_object_meta_get_classification",
                   C.POINTER(_Classification), C.POINTER(_ObjectMeta), C.c_uint)
_obj_add_cls = _fn("ml_object_meta_add_classification", None,
                   C.POINTER(_ObjectMeta), C.POINTER(_Classification))
_frame_num_cls = _fn("ml_frame_meta_get_num_classifications", C.c_uint,
                     C.POINTER(_FrameMeta))
_frame_get_cls = _fn("ml_frame_meta_get_classification",
                     C.POINTER(_Classification), C.POINTER(_FrameMeta),
                     C.c_uint)
_abi_sizes = _fn("ml_meta_abi_sizes", None, C.POINTER(C.c_size_t),
                 C.POINTER(C.c_size_t), C.POINTER(C.c_size_t))
_hide_passwords = _fn("ml_hide_passwords", C.c_void_p, C.c_char_p)
_g_free = _fn("g_free", None, C.c_void_p)
_quark = _fn("g_quark_from_string", C.c_uint32, C.c_char_p)
_quark_name = _fn("g_quark_to_string", C.c_char_p, C.c_uint32)


class _ValueFns:
    """The functions for named values and marks of objects or of frames."""

    def __init__(self, kind, struct):
        p = C.POINTER(struct)
        self.count = _fn(f"ml_{kind}_meta_get_num_values", C.c_uint, p)
        self.nth = _fn(f"ml_{kind}_meta_get_nth_value", C.c_int, p, C.c_uint,
                       C.POINTER(_Value))
        self.set_number = _fn(f"ml_{kind}_meta_set_number", None, p,
                              C.c_uint32, C.c_uint, C.c_double)
        self.set_text = _fn(f"ml_{kind}_meta_set_text", None, p, C.c_uint32,
                            C.c_uint, C.c_char_p, C.c_float)
        self.get_marks = _fn(f"ml_{kind}_meta_get_marks", C.c_uint64, p)

    def read(self, ptr):
        values, v = {}, _Value()
        for i in range(self.count(ptr)):
            self.nth(ptr, i, C.byref(v))
            name = _quark_name(v.name).decode("utf-8", "replace")
            if v.type == _NUMBER:
                values[name] = v.number
            elif v.type == _TEXT:
                values[name] = v.text.decode("utf-8", "replace")
        return values

    def write(self, ptr, name, value, node, score):
        if not 0 <= node < 64:
            raise ValueError("node: expected 0 to 63")
        q = _quark(name.encode("utf-8"))
        if isinstance(value, str):
            self.set_text(ptr, q, node, value.encode("utf-8"), score)
        else:
            self.set_number(ptr, q, node, float(value))


_obj_values = _ValueFns("object", _ObjectMeta)
_frame_values = _ValueFns("frame", _FrameMeta)


def hide_passwords(text):
    """Copy of a URI, or of a text with URIs, to show or log: each password
    becomes ***.

    >>> hide_passwords("rtsp://admin:secret@10.0.0.5/ch1")
    'rtsp://admin:***@10.0.0.5/ch1'
    """
    p = _hide_passwords(text.encode("utf-8", "surrogateescape"))
    try:
        return C.string_at(p).decode("utf-8", "surrogateescape")
    finally:
        _g_free(p)


def _check_abi():
    b, f, o = C.c_size_t(), C.c_size_t(), C.c_size_t()
    _abi_sizes(C.byref(b), C.byref(f), C.byref(o))
    want = (C.sizeof(_BatchMeta), C.sizeof(_FrameMeta), C.sizeof(_ObjectMeta))
    if (b.value, f.value, o.value) != want:
        raise ImportError(
            f"mlstream: metadata ABI mismatch (library {b.value}/{f.value}/"
            f"{o.value}, Python {want}); rebuild or reinstall MLStream")


_check_abi()


class ObjectMeta:
    """One detected/tracked object."""

    __slots__ = ("_p",)

    def __init__(self, ptr):
        self._p = ptr

    def __eq__(self, other):
        return isinstance(other, ObjectMeta) and \
            C.addressof(self._p.contents) == C.addressof(other._p.contents)

    def __hash__(self):
        return hash(C.addressof(self._p.contents))

    @property
    def parent(self):
        """The object this one was found in (a plate in a car), or None."""
        p = self._p.contents.parent
        return ObjectMeta(C.cast(p, C.POINTER(_ObjectMeta))) if p else None

    @property
    def values(self):
        """Named values that the nodes of a flow left on the object, e.g.
        {"text": "30A12345", "speed": 3.5}. A copy; without images."""
        return _obj_values.read(self._p)

    def set_value(self, name, value, node=63, score=1.0):
        """Leave a text or a number on the object. `node`: whose value it is,
        an output port of the flow."""
        _obj_values.write(self._p, name, value, node, score)

    @property
    def marks(self):
        """Bit N: went out at output port N of a flow."""
        return _obj_values.get_marks(self._p)

    @property
    def class_id(self):
        return self._p.contents.class_id

    @class_id.setter
    def class_id(self, v):
        self._p.contents.class_id = v

    @property
    def label(self):
        return self._p.contents.label.decode("utf-8", "replace")

    @label.setter
    def label(self, v):
        _set_label(self._p, v.encode("utf-8"))

    @property
    def confidence(self):
        return self._p.contents.confidence

    @confidence.setter
    def confidence(self, v):
        self._p.contents.confidence = v

    @property
    def object_id(self):
        """Track id, or None if not tracked."""
        v = self._p.contents.object_id
        return None if v == UNTRACKED_OBJECT_ID else v

    @property
    def component_id(self):
        """unique-id of the mlinfer that produced the object."""
        return self._p.contents.unique_component_id

    @property
    def box(self):
        """(left, top, width, height) in pipeline pixels."""
        return self._p.contents.rect.as_tuple()

    @box.setter
    def box(self, v):
        r = self._p.contents
        r.rect = Rect(*v)
        r.detector_rect = Rect(*v)

    @property
    def classifications(self):
        """Secondary classifier results: [{"label", "confidence",
        "class_id", "component_id"}]."""
        return [_obj_get_cls(self._p, i).contents.to_dict()
                for i in range(_obj_num_cls(self._p))]

    def add_classification(self, label, confidence=1.0, class_id=-1,
                           component_id=-1):
        """Attach a classifier result (e.g. from a model run in Python)."""
        c = _Classification(component_id, class_id, confidence,
                            label.encode("utf-8")[:MAX_LABEL_SIZE - 1]
                            .decode("utf-8", "ignore").encode("utf-8"))
        _obj_add_cls(self._p, C.byref(c))

    def to_dict(self):
        d = {"class_id": self.class_id, "label": self.label,
             "confidence": round(self.confidence, 4),
             "object_id": self.object_id,
             "box": [round(x, 1) for x in self.box],
             "classifications": self.classifications}
        values = self.values
        if values:
            d["values"] = values
        return d

    def __repr__(self):
        l, t, w, h = self.box
        return (f"<ObjectMeta {self.label or self.class_id} "
                f"{self.confidence:.2f} [{l:.0f},{t:.0f},{w:.0f},{h:.0f}]>")


class FrameMeta:
    """One frame of a batch (one source)."""

    __slots__ = ("_p", "_batch")

    def __init__(self, ptr, batch):
        self._p = ptr
        self._batch = batch

    source_id = property(lambda s: s._p.contents.source_id)
    batch_id = property(lambda s: s._p.contents.batch_id)
    frame_num = property(lambda s: s._p.contents.frame_num)
    pts = property(lambda s: s._p.contents.pts, doc="source PTS, ns")
    infer_done = property(lambda s: bool(s._p.contents.infer_done))
    width = property(lambda s: s._p.contents.pipeline_width)
    height = property(lambda s: s._p.contents.pipeline_height)
    source_size = property(lambda s: (s._p.contents.source_width,
                                      s._p.contents.source_height))

    @property
    def objects(self):
        n = _num_objects(self._p)
        return [ObjectMeta(_get_object(self._p, i)) for i in range(n)]

    def add_object(self, label, box, confidence=1.0, class_id=-1,
                   component_id=-1):
        """Attach a new object (e.g. from a model run in Python)."""
        o = _acquire_object(self._batch)
        oc = o.contents
        oc.class_id = class_id
        oc.confidence = confidence
        oc.unique_component_id = component_id
        oc.rect = Rect(*box)
        oc.detector_rect = Rect(*box)
        _set_label(o, label.encode("utf-8"))
        _add_object(self._p, o)
        return ObjectMeta(o)

    @property
    def values(self):
        """Named values about the whole frame, see ObjectMeta.values."""
        return _frame_values.read(self._p)

    def set_value(self, name, value, node=63, score=1.0):
        """See ObjectMeta.set_value()."""
        _frame_values.write(self._p, name, value, node, score)

    @property
    def marks(self):
        """Bit N: went out at output port N of a flow."""
        return _frame_values.get_marks(self._p)

    def remove_object(self, obj):
        _remove_object(self._p, obj._p)

    @property
    def classifications(self):
        """Primary classifier results on the whole frame."""
        return [_frame_get_cls(self._p, i).contents.to_dict()
                for i in range(_frame_num_cls(self._p))]

    def to_dict(self):
        d = {"source_id": self.source_id, "frame_num": self.frame_num,
             "pts": self.pts, "width": self.width, "height": self.height,
             "infer_done": self.infer_done,
             "objects": [o.to_dict() for o in self.objects],
             "classifications": self.classifications}
        values = self.values
        if values:
            d["values"] = values
        return d

    def __repr__(self):
        return (f"<FrameMeta src={self.source_id} #{self.frame_num} "
                f"{len(self.objects)} objects>")


class BatchMeta:
    """The batch attached to a buffer by mlstreammux."""

    __slots__ = ("_p",)

    def __init__(self, ptr):
        self._p = ptr

    @property
    def max_frames(self):
        return self._p.contents.max_frames

    @property
    def frames(self):
        n = _num_frames(self._p)
        return [FrameMeta(_get_frame(self._p, i), self._p) for i in range(n)]

    def __len__(self):
        return _num_frames(self._p)

    def __repr__(self):
        return f"<BatchMeta {len(self)}/{self.max_frames} frames>"


def batch_meta(buffer):
    """BatchMeta of a Gst.Buffer, or None if it carries none."""
    # PyGObject: hash() of a boxed wrapper is the C pointer (as in pyds).
    p = _get_batch(C.c_void_p(hash(buffer)))
    return BatchMeta(p) if p else None
