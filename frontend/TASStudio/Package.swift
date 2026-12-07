// swift-tools-version: 5.9
import PackageDescription

// The wire library and its fixtures can also be built in a Linux guest.
var products: [Product] = [.library(name: "TASWire", targets: ["TASWire"])]
var targets: [Target] = [
    .systemLibrary(name: "CZlib", pkgConfig: "zlib", providers: [.apt(["zlib1g-dev"])]),
    .target(name: "TASWire", dependencies: ["CZlib"]),
    .target(name: "TASRuntime", dependencies: ["TASWire"]),
    .testTarget(name: "TASWireTests", dependencies: ["TASWire", "TASRuntime"])
]
#if os(macOS)
products.append(.executable(name: "TASStudio", targets: ["TASStudio"]))
targets.append(.executableTarget(name: "TASStudio", dependencies: ["TASWire", "TASRuntime"]))
targets.append(.testTarget(name: "TASStudioTests", dependencies: ["TASStudio", "TASWire"]))
#endif

let package = Package(
    name: "TASStudio",
    platforms: [.macOS(.v13)],
    products: products,
    targets: targets
)
