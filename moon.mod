name = "xlz-star/moonbow_webview"

version = "0.1.0"

readme = "README.md"

repository = "https://github.com/xlz-star/moonbow_webview"

license = "Apache-2.0"

keywords = [ "moonbow", "webview", "ui" ]

description = "System WebView for Moonbow applications on iOS, Android, HarmonyOS NEXT, macOS and Windows."

preferred_target = "native"

import {
  "xlz-star/moonbow@0.13.0",
}

// Apple 平台的 C 文件按 Objective-C 编译，参数由 build.js 给出。

options(
  "--moonbit-unstable-prebuild": "build.js",
)
