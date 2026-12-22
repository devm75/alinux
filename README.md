# alinux — Run Android APKs on Linux

`alinux` is a userspace compatibility layer that lets you run unmodified Android
APKs on Ubuntu Linux — no virtual machine, no CPU emulation, near-native speed.

It works by running a complete Android user-space (ART runtime, Zygote, system
services, your apps) inside a Linux container that shares the host kernel.
Android-specific interfaces (Binder IPC, Ashmem, the native JNI bridge) are
provided by `alinux` itself, while graphics and audio are bridged to the host
desktop (Wayland, ALSA/PipeWire).

> **Status:** Phase 0 — architecture and repository skeleton. No working runtime
> yet. See `ARCHITECTURE.md` for the full design and `docs/kernel-requirements.md`
> for host kernel prerequisites.

## Why this exists

| Approach | CPU | GPU | Startup | Kernel needed |
|----------|-----|-----|---------|---------------|
| QEMU emulator | emulated | emulated | slow | none |
| Android-x86 VM | virtual | virtualized | slow | host + guest kernel |
| **alinux container** | **native** | **host driver** | **fast** | **host kernel only** |

## Prerequisites (host)

Ubuntu 22.04 / 24.04:

```bash
sudo apt-get install -y build-essential cmake git ninja-build \  # ninja optional; CMake uses Make by default
  libwayland-client0 libwayland-dev libegl1-mesa-dev libgbm-dev \
  libdrm-dev libinput-dev libudev-dev libpipewire-0.3-dev \
  libssl-dev zlib1g-dev libprotobuf-c-dev protobuf-c-compiler \
  python3 python3-yaml
```

Optional kernel modules (the check script will report whether they exist;
userspace fallbacks are provided if they are missing):

```
binder_linux, binderfs, ashmem
```

## Building (skeleton only)

```bash
cd /path/to/alinux
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

At this stage the build only compiles a daemon stub that prints the version
and exits. Real container/runtime code lands in Phase 1.

## Project layout

```
ARCHITECTURE.md   # full technical design
README.md         # this file
CMakeLists.txt    # build
include/alinux/   # public headers (core, binder, ashmem, graphics, …)
src/              # daemon source (main.cpp, container.cpp, …)
tools/            # alinux-install, alinux-launch, alinux-shell
scripts/          # alinux-check, build-rootfs.sh, kernel-config.sh
docs/             # kernel-requirements.md, security-model.md, porting-guide.md
tests/            # unit tests
```

## Roadmap (summary)

| Phase | Goal |
|-------|------|
| 0 | Architecture + repo skeleton (now) |
| 1 | Namespaces, headless Zygote/ART, Java-only APK install + launch |
| 2 | Wayland windows, software rendering, keyboard/mouse input |
| 3 | GPU dmabuf/gralloc, ALSA/PipeWire audio |
| 4 | Cross-ABI native bridge, sensors, camera stubs |
| 5 | OAT tuning, multi-window, .deb/Flatpak packaging |

## License

MIT or Apache-2.0 (to be chosen before first release). Google Mobile Services
(GMS / Play Store) are **not** included and are proprietary — do not redistribute
them with this project.
