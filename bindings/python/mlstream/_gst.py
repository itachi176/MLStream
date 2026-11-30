"""GStreamer import + init, with the MLStream plugin made visible first."""

from ._lib import setup_plugin_path

setup_plugin_path()

import gi  # noqa: E402

gi.require_version("Gst", "1.0")
from gi.repository import GLib, Gst  # noqa: E402

Gst.init(None)

if Gst.ElementFactory.find("mlstreammux") is None:
    raise ImportError(
        "mlstream: GStreamer plugin not found; build MLStream "
        "(ninja -C build), install it (scripts/install.sh) or add its "
        "directory to GST_PLUGIN_PATH")

__all__ = ["Gst", "GLib"]
