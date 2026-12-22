# Host kernel requirements for alinux

`alinux` shares the host kernel with the Android container. Most of Android's
special requirements are implemented in userspace, but a few kernel interfaces
make the experience much better.

## Mandatory

| Feature | Why | Ubuntu status |
|---------|-----|---------------|
| User namespaces (`CLONE_NEWUSER`) | Run container without host root; map container uid 0 to your user | Enabled on Ubuntu desktop kernels |
| Mount namespaces (`CLONE_NEWNS`) | Private mount namespace for the Android rootfs | Standard |
| PID namespaces (`CLONE_NEWPID`) | Android sees its own init/PID 1 (Zygote) | Standard |
| Network namespaces (`CLONE_NEWNET`) | Isolated Android network stack | Standard |
| seccomp-bpf | Sandbox the daemon and app processes | Standard |
| cgroup v2 | Resource limits for the container | Ubuntu 22.04+ |

Check at runtime:

```bash
ls -l /proc/self/ns/{user,mount,pid,net,ipc,uts,cgroup}
```

## Strongly recommended

### Binder (`/dev/binder` + `binderfs`)

Android system services talk to each other over Binder IPC. `alinux` prefers
the kernel binder driver:

```bash
sudo modprobe binder_linux
mount -t binder binder /dev/binderfs   # or use alinux's setup helper
```

Ubuntu 5.15+ kernels ship `binder_linux`. If it is missing, `alinux` falls back
to a userspace Binder emulator (works, but slower).

Check:
```bash
ls /dev/binder
grep binder /proc/filesystems
lsmod | grep binder
```

### Ashmem (`/dev/ashmem`)

Ashmem provides purgeable shared memory used by the graphics stack and bitmap
decoding. If the kernel module is unavailable, `alinux` uses `memfd_create`
with seals as a drop-in replacement.

Check:
```bash
ls /dev/ashmem
lsmod | grep ashmem
```

## Optional

| Feature | Benefit |
|---------|---------|
| `libdrm` + `libgbm` | Direct buffer sharing with the host GPU (Wayland dmabuf) |
| `libinput` / `evdev` | Keyboard, mouse, touchpad, touchscreen input |
| PipeWire / ALSA | Audio output from Android apps |
| `iptables`/`nftables` + `ip_forward` | NATed container networking |

## If something is missing

Run the included check script:

```bash
./scripts/alinux-check
```

On a stock Ubuntu 22.04/24.04 desktop install, namespaces, seccomp and cgroups
are present by default; binder and ashmem are the only items that commonly need
`sudo modprobe` or the userspace fallbacks.
