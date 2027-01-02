# Contributing to MLStream

Bug reports, ideas and pull requests are welcome. For a larger change please open an
issue first, so that we can agree on the way before you spend time on it.

## Build and test

You need a Mac with Apple Silicon and Homebrew. The app also needs macOS 26 and Xcode 26.

```sh
brew install gstreamer meson ninja pkgconf pygobject3 uv
meson setup build
ninja -C build
meson test -C build                    # the engine, about a minute
swift test --package-path studio       # the app, about 2 minutes, opens windows
```

No model and no video is needed to build. Tests that need a model are skipped when it is
not there. The [README](README.md#install) says how to get the models.

## Where things are

| Folder | What is in it |
|---|---|
| `libs/` | the C libraries: metadata, memory, models, flows |
| `plugins/mlstream/` | the GStreamer elements |
| `tools/` | the command line programs and the scripts that get models |
| `bindings/python/` | the Python package |
| `studio/` | MLStream Studio, the Mac app (Swift) |
| `tests/`, `studio/Tests/` | the tests |

[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) explains how the engine works and why,
[studio/README.md](studio/README.md#parts) the parts of the app.

Good places to start:

- **A new node for flows**: one file in `libs/mlstreamflow/nodes/`. It shows up in the app
  without a change there.
- **A new kind of model**: a parser in `libs/mlstreaminfer/parsers/`, see
  [Extending](docs/REFERENCE.md#extending-parsers-tasks-backends).
- **A new sample flow**: one file in `studio/App/Examples/`.

## Pull requests

1. Branch from `main`, and send the pull request to `main`.
2. Keep it to one thing, in the style of the code around it.
3. Add a test for what you change. For a bug: one that fails without your fix.
4. Add a line under `Unreleased` in [CHANGELOG.md](CHANGELOG.md) if users will notice it.
5. Run the tests on your Mac. GitHub runs them too, but its Macs are virtual machines: tests
   with video or the GPU only give a warning there, and of the app only a part is tested.

Please do not commit models, videos, passwords or addresses of cameras. `docs/` is in
`.gitignore`, so a new file there needs `git add -f`.

Your contribution is under the license of the project, [LGPL-2.1-or-later](LICENSE).

## Making a release

For maintainers:

1. Set the version in `meson.build` and `bindings/python/mlstream/__init__.py`. Everything
   else takes it from there.
2. In `CHANGELOG.md`, give the changes under `Unreleased` the version and the date.
3. Run all tests on a real Mac.
4. Merge into `main`, and wait for the CI to pass.
5. `scripts/package.sh` writes the packages and `SHA256SUMS` to `dist/`.
6. Tag the commit on `main` (`git tag -a v0.3.0 -m "MLStream 0.3.0"`), push the tag, and
   make a release from it on GitHub with the files in `dist/`.
