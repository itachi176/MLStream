# MLStream Studio

A Mac app to build flows with the mouse: nodes, wires, settings, and a repair
next to each issue. It opens and saves the same JSON files that `mlstream-flow`
runs.

Not ready yet: Test and Preview (the buttons are grey), and special fields for
models, lines, areas and rules (they are text fields for now). Until then run a
saved flow with `build/tools/mlstream-flow flow.json`.

## Build and start

Needs macOS 26, Xcode 26 and the engine of this repository:

```sh
ninja -C build                       # the engine, see ../README.md
studio/Scripts/make_app.sh           # makes "build/MLStream Studio.app"
open "build/MLStream Studio.app"
```

The app uses the engine in `build/libs`, so it runs on this Mac only. To work on
it, open the folder `studio` in Xcode: there is no project file.

## Keys

| Key | What it does |
|---|---|
| `Tab`, arrows | choose the next node, or the one on that side |
| `Option` and arrows | move the chosen nodes |
| `Return` | open the settings |
| `+` | add a node after this one |
| `Delete`, `Cmd D`, `Cmd C`, `Cmd V` | delete, duplicate, copy, paste |
| `Cmd Z`, `Cmd Shift Z` | undo, redo: everything that changes the flow |
| `Cmd 0`, `Cmd +`, `Cmd -` | see all, zoom |
| `Cmd N`, `Cmd O`, `Cmd S`, `Cmd W` | new, open, save, close a flow |

## Parts

```
MLStreamStudio -> StudioUI -> FlowEngine -> FlowModel
```

| Part | What it does |
|---|---|
| `FlowModel` | reads, writes and changes flows; undo. Keeps everything in a file that it does not know |
| `FlowEngine` | the only part that calls the C library: the catalog of nodes, issues and their repairs |
| `StudioUI` | the window |
| `MLStreamStudio` | starts the app |

The app has no rules of its own about flows. Nodes, settings, texts and repairs
come from the catalog of the engine: a new node in the engine shows up in the
app without a change here.

Do not name a folder `Models`, `Samples`, `Docs`, `Build` or `Dist`: the
`.gitignore` of the repository leaves these out.

## Tests

```sh
swift test --package-path studio
```

They open windows for some seconds and send clicks to them; your own mouse and
keyboard are not touched. `STUDIO_PICTURES=folder` keeps pictures of the windows.
