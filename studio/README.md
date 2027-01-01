# MLStream Studio

A Mac app to build and test flows with the mouse: nodes, wires, settings, a
repair next to each issue, and the input and output of each node. It opens and
saves the same JSON files that `mlstream-flow` runs.

Not ready yet: Preview (the button is grey). Until then run a saved flow to its
end with `build/tools/mlstream-flow flow.json`.

Passwords of cameras are kept in the file of the flow for now, as plain text. The
app says so next to the address.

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
| `Cmd R`, `Cmd .` | test the flow, stop |
| `Cmd` and left or right | the image before or after, in a test |
| `Cmd N`, `Cmd O`, `Cmd S`, `Cmd W` | new, open, save, close a flow |

## Settings

Click a node. Each kind of setting has its own field:

| Setting | How to change it |
|---|---|
| Videos | choose them or drop them from the Finder; shows a picture and the length |
| Cameras | type the address, `Try it` gets one picture |
| Model | one that the engine knows, with its license, or your own Core ML file |
| Look for | everything, or names from the list of the model |
| Line, area, box | drag the points on a picture of your video, for all videos or only one. The arrows at the top right open it large, with a slider for the time |
| Tests of Filter and If | a value, a comparison, and a number, a name or a text. Only what this node really gets is in the list |
| Names of values | when you change one, `Change there too` renames it in the nodes that use it |
| Code | with numbers of the lines |

`#` in "looks like" is any digit, `@` any letter.

## Test

`Test` runs 2 seconds of the video, or of the camera from now on. The arrow next
to it: which video, from where, and 1, 2, 5 or 10 seconds. Nothing is saved or
sent.

- The slider goes through the images; all nodes show the same one. On the wires:
  how many boxes came out. Dark wires: where this image went.
- Click a node for its Input and Output. `Image` draws boxes, lines, areas and
  the ways of things on the clean picture; after Crop it shows the pieces.
  `Table` has a row for each thing, and what this node has made is marked `new`.
  `JSON` is what the engine wrote.
- A click on a row or a box marks the same thing everywhere.
- When nothing comes out of a node, the app says why, with numbers: "281 boxes
  came in, 0 passed. width is at least 60: here it was 12 to 48."
- When a node has an error, the nodes before it are still tested.
- After a change the results are pale and say `Old result`.
- Python code that was not written in this app is asked about before it runs,
  and again when it has changed somewhere else.

A test keeps up to 400 MB of pictures (2 seconds of 1080p need about 190). Above
that every second picture goes, the rows stay. Only the flow that was tested last
keeps its pictures.

## Parts

```
MLStreamStudio -> StudioUI -> FlowEngine -> FlowModel
```

| Part | What it does |
|---|---|
| `FlowModel` | reads, writes and changes flows; undo. Keeps everything in a file that it does not know |
| `FlowEngine` | the only part that calls the C library: the catalog of nodes, issues and their repairs. Starts `mlstream-host`, another process, for pictures of videos and cameras and for tests |
| `StudioUI` | the window |
| `MLStreamStudio` | starts the app |

The app has no rules of its own about flows. Nodes, settings, texts and repairs
come from the catalog of the engine: a new node in the engine shows up in the
app without a change here. Fields for settings are in
`StudioUI/Settings/Editors`, one for each `editor` of the catalog; a setting with
an unknown `editor` is a line of text.

Do not name a folder `Models`, `Samples`, `Docs`, `Build` or `Dist`: the
`.gitignore` of the repository leaves these out.

## Tests

```sh
swift test --package-path studio
```

They open windows for some seconds and send clicks to them; your own mouse and
keyboard are not touched. `STUDIO_PICTURES=folder` keeps pictures of the windows.
