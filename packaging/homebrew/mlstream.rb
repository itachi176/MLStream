# Homebrew formula for MLStream.
#
# Not published yet. It belongs in a tap repository,
# github.com/itachi176/homebrew-mlstream, as Formula/mlstream.rb; users then run
#   brew install itachi176/mlstream/mlstream
# For each release: update `url` to the new tag and `sha256` to
#   curl -sL <url> | shasum -a 256
class Mlstream < Formula
  desc "DeepStream-style multi-stream video analytics for macOS"
  homepage "https://github.com/itachi176/MLStream"
  url "https://github.com/itachi176/MLStream/archive/refs/tags/v0.3.0.tar.gz"
  sha256 "REPLACE_WITH_SHA256_OF_THE_TAG_TARBALL"
  license "LGPL-2.1-or-later"
  head "https://github.com/itachi176/MLStream.git", branch: "main"

  depends_on "meson" => :build
  depends_on "ninja" => :build
  depends_on "pkgconf" => :build
  depends_on arch: :arm64
  depends_on "gstreamer"
  depends_on :macos

  def install
    system "meson", "setup", "build", "-Dtests=false", *std_meson_args
    system "meson", "compile", "-C", "build", "--verbose"
    system "meson", "install", "-C", "build"

    (lib/"mlstream/python").install "bindings/python/mlstream"
    # meson has installed the export scripts and the configs of the models
    (pkgshare/"configs").install Dir["configs/*"]
    (pkgshare/"examples").install "examples/python/detect.py"
  end

  def caveats
    <<~EOS
      Homebrew's GStreamer only scans its own plugin directory. For
      gst-launch-1.0 / gst-inspect-1.0 add MLStream's plugin:
        export GST_PLUGIN_PATH=#{opt_lib}/gstreamer-1.0

      Python bindings (needs: brew install pygobject3); the package finds the
      plugin by itself:
        export PYTHONPATH=#{opt_lib}/mlstream/python

      Export a detection model (needs: brew install uv):
        #{opt_pkgshare}/tools/export_yolo.sh yolov8n
    EOS
  end

  test do
    ENV["GST_PLUGIN_PATH"] = lib/"gstreamer-1.0"
    ENV["GST_REGISTRY"] = testpath/"registry.bin"
    output = shell_output("#{formula_opt_bin("gstreamer")}/gst-inspect-1.0 mlstream")
    assert_match "mlstreammux", output
    assert_match "mlinfer", output
  end
end
