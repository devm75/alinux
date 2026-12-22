#ifndef ALINUX_PACKAGE_H
#define ALINUX_PACKAGE_H

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// ---------------------------------------------------------------------------
// APK parser & installer
// ---------------------------------------------------------------------------

namespace alinux {
namespace package {

// Parsed information from an APK file.
struct ApkInfo {
  std::string package_name;
  std::string version_code;
  std::string version_name;
  std::vector<std::string> uses_permissions;
  std::vector<std::string> activities;
  std::vector<std::string> services;
  std::vector<std::string> receivers;
  std::vector<std::string> native_libs;   // paths to .so inside APK
  bool  is_signed = false;
  bool  signature_scheme_v2 = false;
  bool  signature_scheme_v3 = false;
};

// Parse an APK file without extracting it.
ApkInfo ParseApk(const std::string& apk_path);

// Verify APK signature (v1 jar, v2, v3). Returns true if valid.
bool VerifySignature(const std::string& apk_path);

// Extract APK into a destination directory (container /data/app/<pkg>/).
bool ExtractApk(const std::string& apk_path, const std::string& dest_dir);

// Install an APK into the container. Returns package name on success.
std::string InstallApk(const std::string& apk_path,
                       const std::string& container_rootfs,
                       std::string& out_error);

}  // namespace package
}  // namespace alinux

#endif  // ALINUX_PACKAGE_H