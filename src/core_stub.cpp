#include "alinux/core.h"

#include <iostream>
#include <string>

namespace alinux {

void PrintVersion() {
  std::cout << "alinuxd " << VersionString() << "\n";
}

bool HostEnvironmentSuitable() {
  // Phase 1 will actually probe /proc, /dev/binder, namespaces, etc.
  return true;
}

Error CreateContainer(const std::string&, ContainerHandle&) {
  return Error::kNotSupported;
}
Error DestroyContainer(ContainerHandle&) {
  return Error::kNotSupported;
}
Error StartRuntime(ContainerHandle&) {
  return Error::kNotSupported;
}
Error InstallApk(ContainerHandle&, const ApkRef&) {
  return Error::kNotSupported;
}
Error UninstallApp(ContainerHandle&, const std::string&) {
  return Error::kNotSupported;
}
Error LaunchApp(ContainerHandle&, const std::string&) {
  return Error::kNotSupported;
}
Error StopApp(ContainerHandle&, const std::string&) {
  return Error::kNotSupported;
}
Error ExecInContainer(ContainerHandle&,
                      const std::vector<std::string>&,
                      int32_t&) {
  return Error::kNotSupported;
}

}  // namespace alinux
