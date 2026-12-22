#ifndef ALINUX_CORE_H
#define ALINUX_CORE_H

#include <cstdint>
#include <string>
#include <vector>

namespace alinux {

// Version of the daemon / protocol, bumped with each release.
inline constexpr uint32_t kVersionMajor = 0;
inline constexpr uint32_t kVersionMinor = 1;
inline constexpr uint32_t kVersionPatch = 0;

// Error codes returned by the daemon and CLI tools.
enum class Error : int32_t {
  kOk = 0,
  kInvalidArgument = 1,
  kIoError = 2,
  kNotSupported = 3,
  kPermissionDenied = 4,
  kContainerCreationFailed = 5,
  kRuntimeStartFailed = 6,
  kApkParseFailed = 7,
  kApkInstallFailed = 8,
  kAppLaunchFailed = 9,
};

// Opaque handle to a running container instance.
struct ContainerHandle {
  int32_t fd = -1;  // eventfd / notification pipe to the daemon
  pid_t pid = 0;    // container init PID (visible in host pid namespace)
};

// Describes an Android application package to install or launch.
struct ApkRef {
  std::string path;          // host path to the .apk file
  std::string package_name;  // filled in after parsing AndroidManifest.xml
};

// Lifecycle ---------------------------------------------------------------

// Print the version string to stdout.
void PrintVersion();

// Return true if the host kernel exposes binder / ashmem (or userspace
// fallbacks are available) and the required namespaces are supported.
bool HostEnvironmentSuitable();

// Create a new Android container. Does not start ART yet.
Error CreateContainer(const std::string& rootfs_path,
                      ContainerHandle& out);

// Destroy a running container, killing all processes inside.
Error DestroyContainer(ContainerHandle& h);

// Start ART/Zygote inside the container. Returns once system_server is up.
Error StartRuntime(ContainerHandle& h);

// Install an APK into the container's /data/app.
Error InstallApk(ContainerHandle& h, const ApkRef& apk);

// Uninstall an application by package name.
Error UninstallApp(ContainerHandle& h, const std::string& package_name);

// Launch an application's main activity by package name.
Error LaunchApp(ContainerHandle& h, const std::string& package_name);

// Stop a running application by package name.
Error StopApp(ContainerHandle& h, const std::string& package_name);

// Execute a command line inside the container (debug shell).
Error ExecInContainer(ContainerHandle& h,
                      const std::vector<std::string>& argv,
                      int32_t& out_exit_code);

// ---------------------------------------------------------------------------
inline std::string VersionString() {
  return std::to_string(kVersionMajor) + "." +
         std::to_string(kVersionMinor) + "." +
         std::to_string(kVersionPatch);
}

}  // namespace alinux

#endif  // ALINUX_CORE_H
