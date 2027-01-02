// swift-tools-version: 6.2
import PackageDescription

// The engine is built by meson, into ../build (see README.md).
let libs = Context.packageDirectory + "/../build/libs"

let package = Package(
  name: "MLStreamStudio",
  platforms: [.macOS(.v26)],
  targets: [
    .systemLibrary(name: "CMLFlow", pkgConfig: "glib-2.0"),
    .target(name: "FlowModel"),
    .target(
      name: "FlowEngine", dependencies: ["FlowModel", "CMLFlow"],
      linkerSettings: [
        .unsafeFlags(["-L\(libs)", "-Xlinker", "-rpath", "-Xlinker", libs])
      ]),
    .target(name: "StudioUI", dependencies: ["FlowModel", "FlowEngine"]),
    .executableTarget(name: "MLStreamStudio", dependencies: ["StudioUI", "FlowEngine", "FlowModel"]),
    .executableTarget(name: "StudioStart"),
    .testTarget(name: "FlowModelTests", dependencies: ["FlowModel"]),
    .testTarget(name: "FlowEngineTests", dependencies: ["FlowEngine", "FlowModel"]),
    .testTarget(name: "StudioUITests", dependencies: ["StudioUI", "FlowEngine", "FlowModel"]),
  ])
