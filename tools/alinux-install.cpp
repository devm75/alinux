#include "alinux/core.h"

#include <iostream>
#include <string>

using alinux::ApkRef;
using alinux::Error;
using alinux::InstallApk;

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: alinux-install <path-to-apk>\n";
    return 1;
  }

  ApkRef apk;
  apk.path = argv[1];

  alinux::ContainerHandle h;  // not wired yet (Phase 1)
  Error err = InstallApk(h, apk);
  if (err != Error::kOk) {
    std::cerr << "install failed: " << static_cast<int>(err) << "\n";
    return 1;
  }
  std::cout << "installed " << apk.package_name << "\n";
  return 0;
}
