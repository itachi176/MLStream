"""Locate and load the MLStream native libraries and plugin.

Works from the source tree (after `ninja -C build`) and from an installed
prefix (scripts/install.sh). Override with:

  MLSTREAM_LIB_DIR     directory containing libmlstreammeta.dylib
  GST_PLUGIN_PATH      standard GStreamer variable, honoured as is
"""

import ctypes
import os
from pathlib import Path

_HERE = Path(__file__).resolve()
# source tree: <repo>/bindings/python/mlstream/_lib.py
# installed:   <prefix>/lib/mlstream/python/mlstream/_lib.py
_UP3 = _HERE.parents[3]


def _lib_dirs():
    env = os.environ.get("MLSTREAM_LIB_DIR")
    if env:
        yield Path(env)
    yield _UP3 / "build" / "libs"          # source tree
    yield _UP3                             # installed: <prefix>/lib
    yield Path.home() / ".local" / "lib"
    yield Path("/usr/local/lib")
    yield Path("/opt/homebrew/lib")


def _plugin_dirs():
    yield _UP3 / "build" / "plugins" / "mlstream"          # source tree
    yield _UP3 / "gstreamer-1.0"                            # meson install
    yield _UP3.parent / "share" / "gstreamer-1.0" / "plugins"   # binary package
    yield Path("/opt/homebrew/opt/mlstream/lib/gstreamer-1.0")   # Homebrew
    # ~/.local/share/gstreamer-1.0/plugins is also scanned by GStreamer itself


def find_library(name="mlstreammeta"):
    for d in _lib_dirs():
        p = d / f"lib{name}.dylib"
        if p.exists():
            return p
    raise OSError(
        f"lib{name}.dylib not found; build MLStream (ninja -C build), "
        "install it (scripts/install.sh) or set MLSTREAM_LIB_DIR")


def setup_plugin_path():
    """Make the mlstream GStreamer plugin visible. Call before Gst.init()."""
    for d in _plugin_dirs():
        if (d / "libgstmlstream.dylib").exists():
            cur = os.environ.get("GST_PLUGIN_PATH", "")
            parts = [p for p in cur.split(os.pathsep) if p]
            if str(d) not in parts:
                os.environ["GST_PLUGIN_PATH"] = os.pathsep.join([str(d)] + parts)
            return d
    return None


_meta_lib = None


def meta_lib():
    global _meta_lib
    if _meta_lib is None:
        _meta_lib = ctypes.CDLL(str(find_library("mlstreammeta")))
    return _meta_lib
