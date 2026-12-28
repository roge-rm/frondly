#!/bin/bash
set -euo pipefail
build=$(cd "${1:?build directory}" && pwd)
output="${2:?new output directory}"
mkdir "$output"
cmake --install "$build" --prefix "$output"
cd "$output"
macdeployqt frondly.app -always-overwrite
plutil -lint frondly.app/Contents/Info.plist
codesign --force --deep --sign - frondly.app
codesign --verify --deep --strict frondly.app
ditto -c -k --keepParent frondly.app Frondly-macOS-test.zip
