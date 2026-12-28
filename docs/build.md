# Build from source

[Back to the README](../README.md)

[Build Frondly](#build-frondly) · [Optional parts](#optional-parts) · [Build on Windows](#build-on-windows) · [Update Frond](#update-frond) · [The OneNote helpers](#the-onenote-helpers)

## Build Frondly

Install CMake 3.20 or later, Git, a C++17 compiler and Qt 6.5 or later with Widgets, Network and XML. Then fetch Frond's source and build.

```sh
tools/fetch-frond.sh
cmake -S . -B build
cmake --build build
```

The program is `build/frondly`.

## Optional parts

CMake builds these if it finds what they need, and leaves them out if it doesn't.

| Part | Needs |
|---|---|
| Serial cradles and USB cables | Qt Serial Port |
| Windows Mobile and Pocket PC 2003 on a USB cable, on Linux | `pkg-config` and the libslirp development package, 4.7 or later |
| Windows installer helpers | GNU make and MinGW-w64. The 32-bit tools build the Palm conduit host and support older installers |
| Desktop sync, on Linux | `pkg-config` and the libical development package |
| Evolution, on Linux | The development packages for libebook, libecal and libedataserver, as well as the ones for desktop sync |
| OneNote, on Linux | Python 3, `i686-w64-mingw32-g++`, `clang-19`, `llvm-dlltool-19` and `lld-link-19` |

Use source and build folders without spaces in their paths for the installer helpers.

## Build on Windows

Use MinGW-w64 with Qt. Run `tools/fetch-frond.sh` in a POSIX shell such as Git Bash.

See [Windows and Mac test packages](desktop-hosts.md#building-a-test-package) for the cross-build and macOS instructions.

## Update Frond

`tools/fetch-frond.sh` downloads the Frond revision in `frond-revision`. If you have Frond checked out, pass its folder to use that copy of the revision.

To move to a newer sync engine and profile window, change `frond-revision`, fetch again and rebuild. CMake patches copies of Frond's files in the build folder.

## The OneNote helpers

OneNote sync uses two small Windows programs, one for the computer and one for the handheld. Their GPLv3 source is in `tools/onenote`.

This builds just the helpers.

```sh
cmake --build build --target frondly-onenote-helpers
```

Set `-DFRONDLY_ONENOTE=OFF` to leave them out.

The desktop helper uses the [OneNote Automation interface](https://learn.microsoft.com/en-us/office/client-developer/onenote/application-interface-onenote). The mobile helper uses Windows CE sync calls and the packet layout tested with OneNote Mobile 2007 and 2010. It builds with the ARM assembly converter from Frond's Windows CE autorun tool.
