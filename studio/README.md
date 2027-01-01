# MLStream Studio

A Mac app to build, test and run flows with the mouse: nodes, wires, settings, a
repair next to each issue, the input and output of each node, and a live picture.
It opens and saves the same JSON files that `mlstream-flow` runs.

## Build and start

Needs macOS 26, Xcode 26 and the engine of this repository:

```sh
ninja -C build                       # the engine, see ../README.md
studio/Scripts/make_app.sh           # makes "build/MLStream Studio.app"
open "build/MLStream Studio.app"
```

The app uses the engine in `build/libs`, so it runs on this Mac only. With an
"Apple Development" certificate (Xcode, Settings, Accounts) the app is signed with
it; without one macOS may ask for the saved passwords again after each build. To work on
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
| `Cmd 1`, `Cmd 2` | Build, Preview |
| `Cmd Shift R`, `Cmd Shift .` | run the flow, stop |
| `Cmd N`, `Cmd O`, `Cmd S`, `Cmd W` | new, open, save, close a flow |

## Settings

Click a node. Each kind of setting has its own field:

| Setting | How to change it |
|---|---|
| Videos | choose them or drop them from the Finder; shows a picture and the length |
| Cameras | type the address, and the name and password if it has one. `Try it` gets one picture |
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

## Preview

`Run` runs the whole flow as it will be used: Save writes, and Send sends. It goes
on while you look at other flows or go back to Build; several flows can run at the
same time. Closing a flow stops it.

- The picture is the one of Show. Without Show the flow runs as fast as it can,
  and `Add Show` puts one in.
- `Speed`: images a second of each video or camera, and how old the pictures of
  cameras are.
- `Nodes`: the time of each node for an image, the slowest one marked. At the top,
  "14.7 of 33 ms": what all nodes need, and the time until the next image. Click a
  node for its settings.
- A setting is used at once if the engine can do that. If not, the app says
  `Restart to use this change` and goes on with the old one until you do.
- `Saved and sent`: how many results, the newest ones, and a button that shows the
  file in the Finder.
- A problem that comes again and again is one line with a number. It goes away
  when it is over, for example when the camera is back.

## Passwords of cameras

They are in the keychain of your Mac, never in the file of the flow. From a pasted
address such as `rtsp://me:secret@10.0.0.5/a` the password is taken out and put
there. When you open a file that has a password in it, the app says so, and `Move
to Keychain` takes it out. Somebody who gets the file from you enters their own.

On the command line the same file takes the password from `MLSTREAM_PASSWORD`
(see `../README.md`).

## Parts

```
MLStreamStudio -> StudioUI -> FlowEngine -> FlowModel
```

| Part | What it does |
|---|---|
| `FlowModel` | reads, writes and changes flows; undo. Keeps everything in a file that it does not know |
| `FlowEngine` | the only part that calls the C library: the catalog of nodes, issues and their repairs. Starts `mlstream-host`, another process, for pictures of videos and cameras, for tests, and one for each flow that runs. Passwords |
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
