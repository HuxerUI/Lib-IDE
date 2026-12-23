// swift-tools-version: 5.9

import PackageDescription

let package = Package(
    name: "IDE",
    platforms: [
        .iOS(.v15),
    ],
    products: [
        .library(
            name: "IDE",
            targets: ["IDE"]
        ),
    ],
    targets: [
        .target(name: "IDE"),
    ]
)
