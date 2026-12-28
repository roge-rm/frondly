#!/bin/bash
# Cross-built Qt Base and Serial Port package for testing.
set -euo pipefail
build=$(realpath "${1:?build directory}")
qt=$(realpath "${2:?Qt root}")
output=$(realpath -m "${3:?new output directory}")
mkdir "$output"
cmake --install "$build" --prefix "$output/Frondly"
cd "$output/Frondly/bin"
cp "$build"/test-{host,migration,connection}.exe .
cp "$qt"/bin/Qt6{Core,Gui,Network,SerialPort,Widgets,Xml}.dll .
for dll in libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll; do
    cp "$(x86_64-w64-mingw32-g++-posix -print-file-name="$dll")" .
done
mkdir platforms tls
cp "$qt/plugins/platforms/qwindows.dll" platforms/
cp "$qt/plugins/tls/qschannelbackend.dll" tls/
test -s installer-shims/x86/PalmConduitHost.exe
test -s installer-shims/RunInstaller.exe
cd ../..
7z a -tzip Frondly-Windows-test.zip Frondly
sha256sum Frondly-Windows-test.zip
