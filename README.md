# alinux — run Android APKs on Linux

`alinux` is a Linux app that installs and opens Android APKs on an Ubuntu
desktop. APKs are analysed by alinux itself, installed into a real Android
userspace that shares your kernel, and started in a window on your Wayland
session — no emulator, no CPU translation, no separate kernel.

```console
$ alinux run facebook-lite.apk
Lite (com.facebook.lite)
  version 67.0.0.10.134, minSdk 9
  backend Waydroid (Android container)
installed com.facebook.lite into Waydroid
started com.facebook.lite/com.facebook.lite.MainActivity
```

---

## How it works

alinux is deliberately split into two layers, because only one of them can
actually execute Android code:

| Layer | What it does | Status |
|-------|--------------|--------|
| **Front end** (`alinux`) | Parses APKs (binary `AndroidManifest.xml`, ZIP, signing block), keeps an install registry, selects and health-checks the runtime, provisions it, and drives install/launch/stop/uninstall | Working, unit tested |
| **Runtime back end** | The Android userspace that really runs the app | Waydroid (recommended), Android SDK emulator, Anbox |

The runtime back end is an Android userland that talks to the host kernel
directly: the same `/dev/binder` node, the same CPU, the same Wayland socket.
That is what makes apps start instantly and render natively.

> **Honest note about the in-tree container.** This repository also contains an
> experimental `native` backend (`src/container.cpp`, `src/binder.cpp`,
> `src/ashmem.cpp`, `src/runtime.cpp`): namespaces via `clone()`, a userspace
> Binder protocol emulator, memfd/ashmem shims. It is *not* an app runtime — it
> has no ART, no Zygote, no SurfaceFlinger. `alinux` reports it as experimental
> and refuses to pretend otherwise. Writing an ART-compatible runtime from
> scratch is a multi-year project; Waydroid and Anbox already did that work on
> top of the same kernel interfaces.

## Quick start

```bash
# 1. build (needs a C++17 compiler, CMake and zlib)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

# 2. provision the Android runtime (asks for sudo once)
./build/alinux setup            # show the plan
./build/alinux setup --yes      # apply it

# 3. install and open an app
./build/alinux run ~/Downloads/app.apk
```

`./scripts/alinux-setup` does the same provisioning from a plain shell script.

Everything after step 2 needs no root:

```console
$ alinux install app.apk     # install from a file (or .apks/.xapk bundle)
$ alinux install base.apk split.apk  # install split APKs
$ alinux launch com.foo      # open an installed app
$ alinux list                # what is installed
$ alinux shortcut sync       # create/refresh .desktop menu launchers
$ alinux ui                  # the Android home screen
$ alinux stop com.foo        # force-stop
$ alinux uninstall com.foo   # remove (and delete its .desktop shortcut)
$ alinux info app.apk        # inspect an APK or bundle without installing
$ alinux doctor              # diagnose the host
```

## What `alinux` reads out of an APK

`alinux info` works with no Android tooling installed, because the parser is
implemented here (`src/axml.cpp`, `src/apk.cpp`):

```console
$ alinux info /tmp/facebook_lite.apk
Package
  name              com.facebook.lite
  label             Lite
  version           67.0.0.10.134 (code 78943639)
  size              1.2 MiB
  sdk               min 9 / target 21
  signature         signed (v1)
Entry point
  activity          com.facebook.lite.MainActivity
Permissions (42)
  android.permission.ACCESS_COARSE_LOCATION
  ...
Components
  activities        22
  services          10
  receivers         15
  providers         3
```

Implemented details:

* ZIP central-directory reader with ZIP64 extra-field support, and inflate that
  loops correctly over multi-block deflate streams.
* AXML reader: UTF-8 and UTF-16 string pools, typed attribute values, resource
  map chunk skipping, namespace-aware element and attribute names.
* `MAIN`/`LAUNCHER` intent-filter detection to find the entry activity, so
  `alinux launch` does not need `--activity`.
* APK Signing Block parsing for scheme v2 (`0x7109871a`) and v3 (`0xf05368c0`),
  plus v1 `META-INF/*.SF|.RSA`.
* `resources.arsc` binary resource table decoding to resolve `@string/...` app
  labels (preferring default/English locale) and `@mipmap/...` / `@drawable/...`
  icons (preferring highest-density raster icons over XML adaptive icons).
* Split-APK and bundle (`.apks`, `.xapk`) unpacking and `install-multiple`
  support.
* Freedesktop `.desktop` launcher and icon generation in
  `$XDG_DATA_HOME/applications/` and `$XDG_DATA_HOME/icons/alinux/` (skip with
  `--no-desktop`, manage with `alinux shortcut sync|add|remove`).
* Cheap content fingerprint (size + FNV-1a over head/tail) stored in the
  registry to detect a replaced APK.

## Requirements

* Ubuntu 22.04 / 24.04 / newer (or another distro that packages Waydroid).
* A Wayland desktop session (GNOME, KDE Plasma Wayland, Sway, …).
* `binder_linux` kernel module — shipped by Ubuntu in
  `linux-modules-extra-$(uname -r)`; alinux loads it during `setup`.
* `sudo` for the one-time setup. Nothing else needs root.

`alinux doctor` prints exactly which of these is missing:

```console
$ alinux doctor
  kernel        Linux 7.3.0-23-generic x86_64
  session       wayland (WAYLAND_DISPLAY=wayland-0)
  binder        not loaded (try: sudo modprobe binder_linux)
  /dev/kvm      present
  ...
BACKEND     NAME                                      STATE
waydroid    Waydroid                                  not installed
  fix      sudo apt install waydroid && sudo waydroid init
```

## Install as a system command

```bash
sudo cmake --install build      # installs alinux, alinuxd, alinux-install
```

## Runtime selection

`alinux` probes every backend and uses the first ready one; force a specific one
with `--backend`:

| Backend | Detection | Install | Launch |
|---------|-----------|---------|--------|
| `waydroid` | `waydroid status` reports session and container running | `waydroid app install` | `am start -n pkg/activity`, falling back to `waydroid app launch` |
| `emulator` | `adb devices` shows a booted device (or a started AVD) | `adb install -r -g` | `am start`, falling back to `monkey -c LAUNCHER` |
| `anbox` | `anbox` on PATH and session-manager running | `anbox app install` | `anbox launch --package --component` |
| `native` | rootfs with `system/bin/app_process` | — | not implemented (experimental) |

The Android SDK is discovered through `ANDROID_SDK_ROOT`, `ANDROID_HOME`,
`~/Android/Sdk`, `/usr/lib/android-sdk`, `/opt/android-sdk`, or by locating
`adb` on `PATH`.

## Repository layout

```
include/alinux/       public headers (package, backends, registry, container, …)
src/axml.h/.cpp       Android binary XML reader
src/arsc.h/.cpp       Android compiled resources.arsc reader
src/apk.cpp           ZIP + APK + bundle (.apks/.xapk) parsing, extraction, signatures
src/desktop.cpp       freedesktop .desktop entry & icon integration
src/proc.h/.cpp       child process execution (argv, no shell, with timeouts)
src/backends.cpp      Waydroid / emulator / Anbox / native runtimes
src/registry.cpp      installed-app index (~/.local/share/alinux/packages.tsv)
src/cli.cpp           the `alinux` command
src/container.cpp     experimental container (namespaces, mounts)
src/binder.cpp        experimental userspace Binder IPC emulation
src/ashmem.cpp        ashmem/memfd shim
src/runtime.cpp       experimental ART/Zygote hooks (not functional)
tools/alinux-install  compatibility wrapper (== alinux install)
tests/                unit tests (synthetic AXML + registry + real APK)
scripts/alinux-setup  shell provisioning script
scripts/alinux-check  host prerequisite check
docs/                 kernel requirements and porting notes
```

## Tests

```bash
cmake --build build -j"$(nproc)"
./build/tests/alinux_tests                       # synthetic AXML + registry
./build/tests/alinux_tests /path/to/app.apk      # also parse a real APK
ctest --test-dir build --output-on-failure
```

The manifest test builds a binary `AndroidManifest.xml` byte-for-byte in memory
(string pool, element and attribute chunks), so the parser is verified without
shipping any APK in the repository.

## Troubleshooting

| Symptom | Fix |
|---------|-----|
| `no Android runtime is available` | `alinux setup --yes`, then `alinux session start` |
| `Waydroid did not become ready` | `sudo systemctl start waydroid-container`, then `alinux session start` |
| `binder not loaded` in doctor | `sudo modprobe binder_linux` (module from `linux-modules-extra`) |
| App installs but shows a black window | check `~/.local/share/alinux/logs/` and that you are on a Wayland session |
| APK with `arm64-v8a` only, on x86_64 | no ARM translation is implemented; use an ARM host or an x86 APK |
| Play Store wanted | `sudo waydroid init -s GAPPS` re-initialises with Google apps; Google device registration is required for the Play Store itself |

## Roadmap

1. ARM64 native-library translation for x86 hosts.
2. Continue the native runtime research: Zygote over the binder transport.

## License

MIT or Apache-2.0 (to be chosen before the first release). Google Mobile
Services (GMS / Play Store) are proprietary and are **not** distributed with
this project — the default Waydroid image is Android without GMS.
