// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "media-view",
    platforms: [.macOS(.v13)],
    products: [.executable(name: "MediaView", targets: ["MediaView"])],
    targets: [
        .executableTarget(name: "MediaView", path: "apps/macos/Sources/MediaView"),
        .target(
            name: "MediaViewFixtures",
            path: "shared/test-support",
            sources: ["MediaViewFixtures.swift"],
            resources: [.copy("Fixtures")]
        ),
        .testTarget(
            name: "MediaViewTests",
            dependencies: ["MediaView", "MediaViewFixtures"],
            path: "apps/macos/Tests/MediaViewTests"
        ),
    ],
    swiftLanguageModes: [.v5]
)
