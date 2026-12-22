# alinux — Android Application Compatibility for Linux

**Status:** working APK toolchain + runtime back ends (Phase 2 of the roadmap
below)  
**Target:** Ubuntu 22.04 / 24.04 / newer (x86_64 and arm64 hosts)  
**Goal:** Run unmodified Android APKs on desktop Linux with near-native
performance, without a full machine emulator.

---

## 0. Implementation status (read this first)

The design in the sections below describes a from-scratch Android user-space.
That remains the long-term research goal; it is **not** what currently executes
apps, and this document does not pretend otherwise.

| Component | File(s) | State |
|-----------|---------|-------|
| Binary `AndroidManifest.xml` reader (UTF-8/UTF-16 pools, typed attributes) | `src/axml.cpp` | Implemented and unit tested |
| Compiled `resources.arsc` reader (labels, icons, locale/density fallback) | `src/arsc.cpp` | Implemented and unit tested |
| ZIP/APK/bundle (`.apks`/`.xapk`) reader, extraction, v1/v2/v3 signatures | `src/apk.cpp` | Implemented |
| `MAIN`/`LAUNCHER` activity resolution, permissions, ABIs, component counts | `src/apk.cpp` | Implemented |
| Freedesktop `.desktop` launcher & icon integration | `src/desktop.cpp` | Implemented and unit tested |
| Install registry (`~/.local/share/alinux/packages.tsv`) | `src/registry.cpp` | Implemented |
| Runtime back ends: Waydroid, Android SDK emulator, Anbox | `src/backends.cpp` | Implemented |
| Provisioning and diagnosis (`setup`, `doctor`) | `src/backends.cpp`, `src/cli.cpp` | Implemented |
| Container namespaces (`clone()` with user/mount/pid/net/ipc/uts/cgroup) | `src/container.cpp` | Implemented, not used for app execution |
| Userspace Binder protocol emulation, ashmem/memfd shim | `src/binder.cpp`, `src/ashmem.cpp` | Implemented, not used for app execution |
| ART / Zygote / system_server, SurfaceFlinger, HALs | — | **Not implemented** |

Consequence, stated plainly: `alinux` runs APKs today by driving an existing
Android user-space (Waydroid by default) that shares the host kernel. The
native path has no Java runtime and therefore cannot start an application. Any
claim to the contrary would be false.

The rest of this file documents the intended native architecture; it is useful
as a design reference for the native backend and for understanding what the
Waydroid back end does internally on our behalf.

---

## 1. Executive Summary

Android is, at the kernel level, Linux. Android applications run on the **Linux kernel** but depend on an entirely different **user-space**: the ART/Dalvik runtime, Binder IPC, Ashmem shared memory, a specific init process (zygote → system_server), a hardware abstraction layer (HAL) for graphics/input/audio/sensors, and a Java-native bridge for `.so` libraries.

`alinux` is a userspace compatibility layer — analogous to Wine for Windows binaries — that hosts an Android user-space inside a container on a regular Linux host. Unlike an emulator (QEMU) there is **no CPU emulation** for matching ABIs; Android code runs directly on the host CPU. Unlike a full Android-x86 install there is **no separate kernel** — the host kernel is shared via Linux namespaces.

Key design decisions, in order of importance:

| Decision | Rationale |
|----------|-----------|
| **Container, not VM** | Near-native CPU/memory performance; fast startup |
| **Host kernel shared** | Avoids maintaining a Linux kernel fork; binder/ashmem are the only kernel interfaces Android needs that a stock Ubuntu kernel may lack |
| **Userspace Binder + binderfs** | Works on kernels without the out-of-tree Android binder patch (Ubuntu ships `binder_linux` since 5.x but userspace binder is a safe fallback) |
| **Wayland-native graphics** | Android SurfaceFlinger renders into buffers that are exported to a host Wayland compositor via dmabuf/gralloc |
| **C++17 core + Python CLI** | C++ for kernel-adjacent code (namespace setup, seccomp, dmabuf), Python for APK tooling and daemon control |
| **Modular HAL adapters** | Graphics, audio, input, sensors are pluggable; stubs first, hardware passthrough later |

---

## 2. High-Level Architecture

```
┌─────────────────────────────────────────────────────────────┐
│                   Host Linux (Ubuntu)                        │
│  ┌─────────────┐  ┌─────────────┐  ┌───────────────────┐   │
│  │  Wayland/X11│  │ ALSA/PipeWire│ │  evdev / libinput │   │
│  │  compositor │  │   audio     │  │   input devices   │   │
│  └──────┬──────┘  └──────┬──────┘  └─────────┬─────────┘   │
│         │                │                   │              │
│         ▼                ▼                   ▼              │
│  ┌─────────────────────────────────────────────────────┐   │
│  │              alinux daemon (PID 1 in container)     │   │
│  │  ┌─────────┐ ┌─────────┐ ┌─────────┐ ┌─────────┐  │   │
│  │  │ Binder  │ │ Ashmem  │ │  Native │ │  HAL    │  │   │
│  │  │ emul.   │ │ emul.   │ │  bridge │ │ adapters│  │   │
│  │  └────┬────┘ └────┬────┘ └────┬────┘ └────┬────┘  │   │
│  └───────┼───────────┼───────────┼───────────┼─────────┘   │
│          │           │           │           │              │
│  ┌───────▼───────┐ ┌─▼─────────┐ ┌─▼─────────┐ ┌─▼────────┐│
│  │  Zygote       │ │ System    │ │ App proc  │ │ App proc ││
│  │  (ART host)   │ │ server    │ │ (Java)    │ │ (native) ││
│  └───────┬───────┘ └─────┬─────┘ └─────┬─────┘ └─────┬────┘│
│          │               │             │             │      │
│  ┌───────▼───────────────┴─────────────┴─────────────▼────┐│
│  │              Android userland (AOSP/LineageOS rootfs)   ││
│  │  /system, /vendor, /product, /data (bind-mounted layers)││
│  └─────────────────────────────────────────────────────────┘│
└─────────────────────────────────────────────────────────────┘
          ▲           ▲           ▲           ▲
          │           │           │           └─ seccomp filter
          │           │           └───────────── capabilities drop
          │           └───────────────────────── cgroup v2
          └───────────────────────────────────── user + mount ns
```

### Data flow — launching an APK

1. `alinux install foo.apk` → APK parsed (ZIP + binary XML + resources.arsc), signature verified, extracted into the container's `/data/app/foo/`.
2. `alinux launch com.example.foo` → daemon requests Zygote to fork a new app process.
3. Zygote loads the DEX/ODEAT image, links native `.so` via the Native Bridge, calls `ActivityThread.main()`.
4. The app issues Binder calls to system services (ActivityManager, WindowManager, …).
5. WindowManager asks SurfaceFlinger for a surface; SurfaceFlinger renders via EGL/GLES into a gralloc buffer; the buffer is exported as a dmabuf to the host Wayland compositor, which surfaces it as an ordinary desktop window.
6. Input events flow backwards: host libinput → alinux input adapter → Android InputDispatcher → app.

---

## 3. Component Specification

### 3.1 Container & Isolation Manager (`src/container/`)

Uses Linux namespaces to give Android its own view of the world:

| Namespace | Purpose |
|-----------|---------|
| `CLONE_NEWUSER` | Map container root (uid 0) to an unprivileged host uid; run without host root |
| `CLONE_NEWNS` | Private mount namespace: overlay Android rootfs on host directories |
| `CLONE_NEWPID` | Android init/PID 1 inside the container |
| `CLONE_NEWNET` | Private network stack (veth + NAT to host, or shared netns) |
| `CLONE_NEWIPC` | Isolate System V IPC |
| `CLONE_NEWUTS` | Android hostname |
| `CLONE_NEWCGROUP` | cgroup v2 resource limits |

Additional hardening:
- **seccomp-bpf**: block `mount`, `umount2`, `reboot`, `swapon`, `swapoff`, `init_module`, `finit_module`, `ptrace` on host processes, etc.
- **Capabilities**: drop all, add only `CAP_SYS_ADMIN` (inside user ns), `CAP_NET_ADMIN` (if managing veth), `CAP_MKNOD` (for binder/ashmem device nodes inside ns).
- **AppArmor/SELinux profile**: confine the daemon binary.

### 3.2 Android Rootfs & Partitions

A minimal AOSP/LineageOS rootfs is required. `alinux` does **not** redistribute Google apps (GMS/Play Store) — those are proprietary; users may add GMS via third-party packages at their own risk.

Partition layout (implemented as bind-mounted directories):

| Partition | Content | Writable? |
|-----------|---------|-----------|
| `/system` | AOSP system image (read-only squashfs/ext4 or bind mount) | No |
| `/vendor` | HAL implementations, device blobs | No |
| `/product` | Product-specific apps | No |
| `/data` | App data, dalvik cache, OAT files | Yes (overlayfs) |
| `/cache` | Recovery cache, temp files | Yes (tmpfs) |
| `/sdcard` | Shared storage | Yes (bind mount from host `~/Android/files`) |

Overlayfs is used for `/data` so the base rootfs stays pristine.

### 3.3 ART / Zygote Runtime Port

The Android Runtime (ART) is built from AOSP for the **host architecture** (x86_64 or arm64).

- **Zygote**: preloads core classes and resources; forks for each app (copy-on-write), like Android on a phone.
- **System Server**: runs system services (ActivityManager, PackageManager, WindowManager, PowerManager, …) inside the container.
- **App processes**: one per Android UID, forked from Zygote.
- **dex2oat**: ahead-of-time compilation of DEX → host ELF for faster startup.
- **JNI**: native methods in app `.so` libraries are resolved through the Native Bridge (see 3.4).

ART modifications needed (minimal):
- Replace Linux syscall intercepts that assume Android-specific kernel behaviors with alinux shims.
- Redirect `/dev/binder` and `/dev/ashmem` to alinux-provided devices.
- Disable hardware-specific features (telephony RIL, fingerprint HAL, etc.) with stub implementations.

### 3.4 Native Bridge (JNI ABI Translation)

Many APKs bundle native libraries (`.so`) compiled for arm64-v8a or armeabi-v7a. If the host is x86_64, those libraries cannot be loaded directly.

`alinux` includes a **Native Bridge** modeled on Android's `libnativebridge` / Intel's Houdini:

- **Same ABI (host == guest):** native `.so` loaded with `dlopen` directly into the ART process. Zero translation cost.
- **Mixed ABI:** JNI calls are marshaled between ART (host ABI) and the guest `.so`:
  - JNIEnv / JavaVM function pointer translation
  - `jobject`, `jclass`, `jstring`, `jarray` reference translation
  - Primitive and struct argument marshalling (endianness handled by host == little-endian on x86_64/arm64)
  - Return value conversion

Initial MVP targets **x86_64 host + x86_64 guest** (no bridge needed) and **arm64 host + arm64 guest**. Cross-ABI bridge is Phase 2.

### 3.5 Binder IPC

Android services communicate via Binder. Two implementations:

1. **Kernel binder (preferred):** `/dev/binder` + `binderfs`. Ubuntu 5.15+ kernels include `binder_linux`. Requires the `binder` module and `binderfs` mount.
2. **Userspace binder emulator (fallback):** A userspace `/dev/binder` character device implemented with FUSE/netlink that speaks the Binder protocol. Slower but works on any kernel.

The daemon exports:
- `servicemanager` / `AServiceManager` inside the container
- Service lookup (`checkService`, `addService`)
- Binder thread pools in each process

### 3.6 Ashmem / Shared Memory

Android uses Ashmem (`/dev/ashmem`) for purgeable shared memory between processes (graphics buffers, bitmaps).

- **Kernel ashmem:** if the `ashmem` module is available.
- **memfd fallback:** `memfd_create` + `F_ADD_SEALS` provides equivalent semantics; alinux presents an `/dev/ashmem` device that allocates memfd-backed pages.

### 3.7 Graphics Pipeline

Android graphics → Linux desktop:

```
App (Canvas/OpenGL/Vulkan)
    ▼
Hardware Composer / SurfaceFlinger (container)
    ▼
gralloc buffer (dmabuf)
    ▼
alinux gralloc exporter → host Wayland shared memory / dmabuf
    ▼
Wayland compositor (xdg-shell window)
    ▼
Host GPU driver (Mesa Vulkan/GL)
```

- **SurfaceFlinger** runs inside the container, compositing app windows into buffers.
- Buffers are exported to the host via `GBM`/`dmabuf` or copied via shared memory if dmabuf sharing across namespaces is not possible.
- The host compositor displays each Android window as a normal desktop window (XDG shell).
- **Fallback:** SwiftShader / llvmpipe software rendering if no GPU is available.
- **Rotation/scaling:** letterboxing or scaling for phone aspect ratios on desktop displays.

### 3.8 Input Pipeline

Host input → Android events:

```
evdev (keyboard, mouse, touchscreen, touchpad)
    ▼
alinux input adapter (libinput or direct evdev)
    ▼
Linux input event → android::input::Event (KeyEvent/MotionEvent)
    ▼
InputDispatcher (system server) → app View
```

- Mouse → touch emulation with configurable touch-surface size (many Android apps require touch).
- Multi-touch via touchpad gestures where the host kernel exposes them.
- Keyboard mapping: Android keycodes from Linux keycodes via `evdev` scan-code tables.

### 3.9 Audio Pipeline

```
App (OpenSL ES / AAudio / MediaPlayer)
    ▼
AudioFlinger (container, mixed in-process)
    ▼
ALSA PCM plugin or direct device passthrough → host ALSA/PipeWire
    ▼
Host sound card
```

- AudioFlinger runs in the container and mixes streams.
- Output is a single PCM stream to the host's default ALSA device or PipeWire node.
- Microphone input captured from the host and presented to Android as the mic device.

### 3.10 Sensor, Camera, Telephony HAL Stubs

MVP: stub implementations returning "not available" or empty data:
- Camera: V4L2 passthrough (optional Phase 2)
- Sensors: Linux IIO or fixed values (accelerometer at rest, etc.)
- Telephony/SMS: stubbed (no modem integration in MVP)
- Bluetooth/WiFi: host networking shown as Ethernet; Bluetooth disabled initially
- GPS: stubbed; optional gpsd bridge later

### 3.11 Storage & Package Manager

- APK installer parses the ZIP, reads `AndroidManifest.xml` (binary XML), verifies APK Signature Scheme v2/v3.
- Installs into container `/data/app/<pkg>/`.
- `pm` (package manager) service ported from AOSP; alinux provides `alinux install` / `alinux uninstall` host CLI that talks to the container's package manager over Binder or directly manipulates `/data/app`.
- OAT files stored in `/data/dalvik-cache`; regenerated on ART upgrades.

---

## 4. Build & Runtime Dependencies

Host (Ubuntu 22.04+):

```
build-essential cmake meson ninja git
libwayland-client0 libwayland-dev libegl1-mesa-dev libgbm-dev
libdrm-dev libinput-dev libudev-dev libpipewire-0.3-dev
libssl-dev zlib1g-dev libprotobuf-c-dev protobuf-c-compiler
libbpf-dev linux-libc-dev
python3 python3-yaml python3-jsonschema
android-sdk-platform-tools (adb, for optional device debugging)
```

Optional kernel modules (checked at startup, non-fatal with userspace fallbacks):
- `binder_linux`, `binderfs`
- `ashmem`

Guest (container rootfs):
- LineageOS / AOSP rootfs for target ABI (x86_64 or arm64), built separately or downloaded as a prebuilt rootfs tarball.

---

## 5. Security Model

1. **No host root required for operation** — user namespaces map container root to the invoking user. Only initial setup (installing kernel modules, creating /dev nodes) may need root.
2. **Least privilege** — seccomp whitelist; capabilities dropped to minimum.
3. **App sandbox** — each Android app runs as its own UID inside the container, matching Android's sandbox model.
4. **Network isolation** — container has its own network namespace; outbound traffic NATed through host. Optional: restrict to a VPN interface.
5. **No host filesystem access** — only explicitly bind-mounted paths (e.g. `~/Android/files`) are visible inside the container.
6. **No GMS by default** — avoids proprietary Google binaries in the base image; users opt-in.

---

## 6. Roadmap

| Phase | Milestone |
|-------|-----------|
| **0** | Architecture, repo skeleton, environment check script (this document) |
| **1** | Container runtime + namespace setup; headless ART/zygote start; APK install (Java-only apps); binder/ashmem |
| **2** | Wayland window integration; software rendering; mouse/keyboard input |
| **3** | GPU acceleration (dmabuf/gralloc); audio via ALSA/PipeWire |
| **4** | Native bridge for cross-ABI `.so` libraries; sensors; camera stubs |
| **5** | Performance tuning, OAT profiles, multi-window, packaging as `.deb`/Flatpak |

---

## 7. Project Structure

```
alinux/
├── ARCHITECTURE.md          # this document
├── README.md
├── LICENSE (MIT/Apache-2.0)
├── CMakeLists.txt
├── include/alinux/
│   ├── core.h               # daemon core API
│   ├── binder/              # Binder IPC interface
│   ├── ashmem/              # shared memory interface
│   ├── graphics/            # gralloc/Wayland exporter
│   ├── input/               # evdev → Android input
│   ├── audio/               # ALSA/PipeWire bridge
│   ├── sensor/              # sensor HAL adapter
│   ├── storage/             # overlayfs / partition manager
│   └── hal/                 # HAL adapter base classes
├── src/
│   ├── main.cpp             # alinux daemon entrypoint
│   ├── container.cpp        # namespace/seccomp/cgroup setup
│   ├── runtime.cpp          # ART/zygote supervisor
│   ├── package.cpp          # APK parser & installer
│   ├── binder.cpp           # binder emulator / kernel binder client
│   ├── graphics.cpp         # surface exporter
│   └── ...
├── tools/
│   ├── alinux-install       # install APK from host
│   ├── alinux-launch        # launch app by package name
│   └── alinux-shell         # adb-like shell into container
├── scripts/
│   ├── alinux-check         # verify host prerequisites
│   ├── build-rootfs.sh      # assemble Android rootfs
│   └── kernel-config.sh     # check kernel binder/ashmem support
├── tests/
│   └── ...
└── docs/
    ├── kernel-requirements.md
    ├── security-model.md
    └── porting-guide.md
```

---

## 8. Immediate Next Steps (Phase 0 → 1)

1. Verify Ubuntu kernel has binder/ashmem or decide on userspace fallbacks (`scripts/alinux-check`).
2. Implement `src/main.cpp`: daemon that parses args, sets up an empty mount namespace, and execs a minimal init.
3. Implement APK parser (`src/package.cpp`): ZIP walk, manifest parsing, signature check.
4. Obtain/build an x86_64 Android rootfs and test zygote startup inside the container.
5. Add Wayland window bridge for a "Hello World" Activity.
