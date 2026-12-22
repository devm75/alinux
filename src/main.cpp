#include "alinux/ashmem/ashmem.h"
#include "alinux/binder/binder.h"
#include "alinux/container.h"
#include "alinux/core.h"
#include "alinux/package.h"
#include "alinux/runtime.h"

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using alinux::Error;
using alinux::PrintVersion;

namespace {

void PrintUsage(const char* prog) {
  std::cerr << "Usage: " << prog
            << " [--version | --check-env | --install <apk> | "
            << "--launch <pkg> | --shell | --rootfs <path> | --help]\n";
}

int CmdVersion() {
  PrintVersion();
  return 0;
}

int CmdCheckEnv() {
  std::cout << "alinuxd " << alinux::VersionString()
            << " environment check...\n";
  std::string missing;
  Error err = alinux::ProbeHostSupport(missing);
  if (err != Error::kOk) {
    std::cerr << "Missing host support: " << missing << "\n";
    return 1;
  }
  std::cout << "Host environment looks suitable.\n";

  auto backend = alinux::ashmem::DetectBackend();
  std::cout << "ashmem backend: ";
  switch (backend) {
    case alinux::ashmem::Backend::kKernelAshmem:
      std::cout << "kernel /dev/ashmem\n";
      break;
    case alinux::ashmem::Backend::kMemfd:
      std::cout << "memfd_create fallback\n";
      break;
    default:
      std::cout << "unavailable\n";
      break;
  }

  std::cout << "binder: userspace emulator (always available)\n";
  std::cout << "zlib: linked (APK deflate supported)\n";
  return 0;
}

int CmdInstall(const std::string& apk_path,
               const std::string& rootfs) {
  std::string error;
  std::string pkg =
      alinux::package::InstallApk(apk_path, rootfs, error);
  if (pkg.empty()) {
    std::cerr << "install failed: " << error << "\n";
    return 1;
  }
  std::cout << "installed " << pkg << "\n";
  return 0;
}

int CmdLaunch(const std::string& package_name,
              const std::string& rootfs) {
  if (!alinux::runtime::ArtAvailable(rootfs)) {
    std::cerr << "ART not found in rootfs " << rootfs
              << ". Build an Android rootfs first (scripts/build-rootfs.sh).\n";
    return 1;
  }

  alinux::ContainerConfig cfg;
  cfg.rootfs_path = rootfs;
  cfg.mapped_uid = geteuid();
  cfg.mapped_gid = getegid();

  alinux::ContainerInfo info;
  Error err = alinux::CreateContainer(cfg, info);
  if (err != Error::kOk) {
    std::cerr << "container creation failed: " << static_cast<int>(err)
              << "\n";
    return 1;
  }
  std::cout << "container started, init pid=" << info.init_pid << "\n";

  int32_t app_pid = -1;
  err = alinux::runtime::ForkAppProcess(info.init_pid, package_name, app_pid);
  if (err != Error::kOk) {
    std::cerr << "app launch not yet implemented (Phase 2): "
              << static_cast<int>(err) << "\n";
    alinux::DestroyContainer(info.init_pid);
    return 1;
  }
  std::cout << "launched " << package_name << " as app pid " << app_pid
            << "\n";

  alinux::DestroyContainer(info.init_pid);
  return 0;
}

int CmdShell(const std::string& rootfs) {
  alinux::ContainerConfig cfg;
  cfg.rootfs_path = rootfs;
  cfg.mapped_uid = geteuid();
  cfg.mapped_gid = getegid();

  alinux::ContainerInfo info;
  Error err = alinux::CreateContainer(cfg, info);
  if (err != Error::kOk) {
    std::cerr << "container creation failed: " << static_cast<int>(err)
              << "\n";
    return 1;
  }
  std::cout << "container shell (pid " << info.init_pid
            << "). Type 'exit' to leave.\n";

  // Wait briefly then teardown (MVP: no interactive tty yet).
  alinux::DestroyContainer(info.init_pid);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::string rootfs = "/var/lib/alinux/rootfs";
  std::string install_apk;
  std::string launch_pkg;
  bool do_shell = false;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--version" || arg == "-v") {
      return CmdVersion();
    }
    if (arg == "--check-env") {
      return CmdCheckEnv();
    }
    if (arg == "--help" || arg == "-h") {
      PrintUsage(argv[0]);
      return 0;
    }
    if (arg == "--rootfs" && i + 1 < argc) {
      rootfs = argv[++i];
      continue;
    }
    if (arg == "--install" && i + 1 < argc) {
      install_apk = argv[++i];
      continue;
    }
    if (arg == "--launch" && i + 1 < argc) {
      launch_pkg = argv[++i];
      continue;
    }
    if (arg == "--shell") {
      do_shell = true;
      continue;
    }
    PrintUsage(argv[0]);
    return 1;
  }

  if (!install_apk.empty()) {
    return CmdInstall(install_apk, rootfs);
  }
  if (!launch_pkg.empty()) {
    return CmdLaunch(launch_pkg, rootfs);
  }
  if (do_shell) {
    return CmdShell(rootfs);
  }

  PrintUsage(argv[0]);
  return 1;
}


