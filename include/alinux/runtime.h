#ifndef ALINUX_RUNTIME_H
#define ALINUX_RUNTIME_H

#include "alinux/core.h"

#include <string>

// ---------------------------------------------------------------------------
// Android Runtime (ART / Zygote) supervision
// ---------------------------------------------------------------------------

namespace alinux {
namespace runtime {

// Start Zygote inside the container. Does not return until Zygote is ready
// or fails. container_pid is the container init PID (for ns targeting).
Error StartZygote(int container_pid,
                  const std::string& system_server_classpath,
                  const std::string& zygote_classpath);

// Request Zygote to fork a new app process for the given package.
Error ForkAppProcess(int container_pid, const std::string& package_name,
                     int32_t& out_app_pid);

// Stop Zygote and all app processes.
Error StopZygote(int container_pid);

// Check if ART is present in the container rootfs.
bool ArtAvailable(const std::string& rootfs_path);

// Path to the zygote binary inside the container.
extern const char* kZygotePath;

}  // namespace runtime
}  // namespace alinux

#endif  // ALINUX_RUNTIME_H