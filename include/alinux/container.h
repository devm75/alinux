#ifndef ALINUX_CONTAINER_H
#define ALINUX_CONTAINER_H

#include "alinux/core.h"

#include <string>
#include <vector>

namespace alinux {

// ---------------------------------------------------------------------------
// Container specification
// ---------------------------------------------------------------------------

struct ContainerConfig {
  std::string rootfs_path;      // Android rootfs directory on host
  std::string hostname = "android";
  std::string domainname = "android";
  std::string working_dir = "/";
  std::vector<std::string> mount_list;   // extra bind mounts "host:container"
  std::vector<std::string> env_vars;     // "KEY=VALUE"
  std::vector<std::string> cap_add;      // capabilities to keep
  bool seccomp = true;
  bool network_ns = true;
  bool user_ns = true;
  uid_t mapped_uid = 0;   // host uid mapped to container root
  gid_t mapped_gid = 0;
};

// Result of container creation.
struct ContainerInfo {
  int   init_pid = -1;    // PID of container init (visible from host)
  int   child_pid = -1;   // clone() child PID (may differ under user ns)
  int   pipe_fd = -1;     // notification pipe to monitor container state
};

// ---------------------------------------------------------------------------
// Container lifecycle
// ---------------------------------------------------------------------------

// Create and start an Android container. Returns container info or error.
Error CreateContainer(const ContainerConfig& cfg, ContainerInfo& out);

// Destroy a running container (kill all processes, tear down namespaces).
Error DestroyContainer(int init_pid);

// Check whether the host supports all required namespaces / features.
Error ProbeHostSupport(std::string& out_missing);

// Apply seccomp-bpf filter to the calling process (used inside clone child).
Error ApplySeccompFilter();

// Drop all capabilities except those listed in cap_add.
Error DropCapabilities(const std::vector<std::string>& keep);

// Set up bind mounts and overlayfs for /data inside the container mount ns.
Error SetupMounts(const ContainerConfig& cfg, int container_pid);

}  // namespace alinux

#endif  // ALINUX_CONTAINER_H