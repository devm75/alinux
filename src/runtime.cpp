#include "alinux/runtime.h"

#include <cerrno>
#include <cstring>
#include <iostream>
#include <sys/socket.h>
#include <sys/un.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace alinux {
namespace runtime {

const char* kZygotePath = "/system/bin/app_process";

namespace {

bool PathExists(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0;
}

}  // namespace

bool ArtAvailable(const std::string& rootfs_path) {
  std::string zygote = rootfs_path + kZygotePath;
  return PathExists(zygote);
}

Error StartZygote(int container_pid,
                  const std::string& system_server_classpath,
                  const std::string& zygote_classpath) {
  (void)container_pid;
  (void)system_server_classpath;
  (void)zygote_classpath;
  // Phase 2: exec app_process (zygote) inside the container via nsenter or
  // a pre-spawned init. For now report that ART integration is pending.
  std::cerr << "[runtime] StartZygote: ART integration pending Phase 2\n";
  return Error::kNotSupported;
}

Error ForkAppProcess(int container_pid, const std::string& package_name,
                     int32_t& out_app_pid) {
  (void)container_pid;
  (void)package_name;
  out_app_pid = -1;
  std::cerr << "[runtime] ForkAppProcess: pending Phase 2\n";
  return Error::kNotSupported;
}

Error StopZygote(int container_pid) {
  (void)container_pid;
  return Error::kOk;
}

}  // namespace runtime
}  // namespace alinux