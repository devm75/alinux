# Host requirements for alinux

`alinux` runs Android applications in an Android user-space that shares the host
kernel. This document lists what the host must provide, what `alinux setup`
does about it, and how to verify each item.

Check everything at once:

```bash
alinux doctor
```

## Required for the Waydroid backend

| Requirement | Why | How to verify | Fix |
|-------------|-----|---------------|-----|
| Wayland session | Waydroid presents each Android window as a Wayland surface | `echo $XDG_SESSION_TYPE` prints `wayland` | log in with the Wayland session (GNOME / Plasma Wayland / Sway) |
| `binder_linux` module | Android services and apps talk over Binder; Waydroid uses the kernel driver, not a proxy | `grep -w binder /proc/filesystems`, `ls /dev/binder` | `sudo modprobe binder_linux` |
| binderfs mount | Provides the `/dev/binder`, `/dev/hwbinder`, `/dev/vndbinder` nodes | `ls /dev/binder*` | started automatically by `waydroid-container.service` |
| `waydroid` package | The Android user-space container | `command -v waydroid` | `sudo apt install waydroid` |
| Android system image | The actual Android filesystem (~700 MiB) | `ls /var/lib/waydroid/images/system.img` | `sudo waydroid init` |
| container service | Runs the root side of the container | `systemctl status waydroid-container` | `sudo systemctl enable --now waydroid-container` |
| user session | Per-user session manager that owns the windows | `waydroid status` shows `Session: RUNNING` | `alinux session start` |

`alinux setup --yes` performs the last five steps in order, prompting for the
sudo password; the shell equivalent is `./scripts/alinux-setup`.

### Why `modprobe` is needed

Ubuntu kernels ship `binder_linux` as a module in `linux-modules-extra-$(uname -r)`
(`/lib/modules/$(uname -r)/kernel/drivers/android/binder_linux.ko*`). It is not
loaded by default because nothing else on a desktop needs it. Loading it
registers binderfs; the Waydroid container service then mounts binderfs and
creates the device nodes inside the container. To make it permanent:

```bash
echo binder_linux | sudo tee /etc/modules-load.d/waydroid.conf
```

`alinux setup` writes that file too.

## Required for the Android SDK emulator backend

| Requirement | Why | Verify | Fix |
|-------------|-----|--------|-----|
| Android SDK platform-tools (`adb`) | Transport for install/launch | `adb version` | install platform-tools, or set `ANDROID_SDK_ROOT` |
| Android SDK emulator | Runs the AVD | `emulator -list-avds` | install via Android Studio's SDK Manager |
| A bootable AVD with a system image | A real Android instance | the AVD's directory contains `system.img` | SDK Manager → system image; create a device |
| `/dev/kvm` (optional but strongly recommended) | Hardware acceleration | `ls -l /dev/kvm` | add your user to the `kvm` group, enable VT-x/AMD-V in firmware |

The emulator backend needs no root and no binder module, but it boots a separate
kernel and is considerably slower than Waydroid.

## Required for the native backend (experimental)

The in-tree container uses these kernel features. They are **not** used to run
apps today; the native runtime has no ART.

| Feature | Used by | Verify |
|---------|---------|--------|
| user namespaces (`CLONE_NEWUSER`) | `src/container.cpp` | `cat /proc/sys/kernel/unprivileged_userns_clone` (or kernel 5.12+ default) |
| mount/pid/net/ipc/uts/cgroup namespaces | `src/container.cpp` | `ls /proc/self/ns/` |
| seccomp-bpf | `src/container.cpp` | `grep Seccomp /proc/self/status` |
| ashmem or `memfd_create` | `src/ashmem.cpp` | `ls /dev/ashmem` (memfd is the fallback) |

## Optional

| Feature | Benefit |
|---------|---------|
| `libdrm` + `libgbm` | Hardware buffer sharing between the Android container and the compositor |
| PipeWire / ALSA | Audio from Android apps |
| `nftables` / `iptables` | Outbound networking for the container (Waydroid sets this up) |

## Verification script

`./scripts/alinux-check` performs a broader prerequisite sweep (compilers,
libraries, namespaces, binder, ashmem, seccomp, capabilities) and is useful when
building from source on an unfamiliar host.
