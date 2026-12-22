#ifndef ALINUX_PACKAGE_H
#define ALINUX_PACKAGE_H

#include <cstdint>
#include <string>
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
  std::string label;                // human readable name when resolvable
  std::string launchable_activity;  // MAIN/LAUNCHER activity, fully qualified
  int32_t min_sdk = 0;
  int32_t target_sdk = 0;

  std::vector<std::string> uses_permissions;
  std::vector<std::string> activities;
  std::vector<std::string> services;
  std::vector<std::string> receivers;
  std::vector<std::string> providers;
  std::vector<std::string> native_libs;  // lib/<abi>/<name>.so entries
  std::vector<std::string> abis;         // unique ABI names
  std::vector<std::string> warnings;     // non-fatal parser observations

  std::string icon_entry;   // best-effort icon path inside the archive
  uint32_t label_res_id = 0;
  uint32_t icon_res_id = 0;
  uint64_t apk_size = 0;
  uint64_t fingerprint = 0; // size + edge hashes, detects a changed file

  bool is_signed = false;
  bool signature_scheme_v1 = false;
  bool signature_scheme_v2 = false;
  bool signature_scheme_v3 = false;
};

// Result of unpacking a split-APK bundle (.apks or .xapk).
struct BundleInfo {
  std::string temp_dir;                // caller cleans up via CleanupBundle
  std::string base_apk;                // primary APK containing the manifest
  std::vector<std::string> apk_paths;  // all APKs (base first when known)
  std::string package_name;            // optional hint from manifest.json
};

// True if path ends with .apks or .xapk (case-insensitive).
bool IsBundleFile(const std::string& path);

// Extract a .apks or .xapk bundle into a temporary directory.
bool UnpackBundle(const std::string& bundle_path, BundleInfo& out,
                  std::string& error);

// Remove the temporary directory created by UnpackBundle.
void CleanupBundle(const BundleInfo& bundle);

// Parse an APK file without extracting it.
ApkInfo ParseApk(const std::string& apk_path);

// Parse a compiled (binary) AndroidManifest.xml from memory.
bool ParseManifestBytes(const std::vector<uint8_t>& xml, ApkInfo& out,
                        std::string& error);

// Parse only the AndroidManifest.xml entry of an APK.
bool ParseManifestEntry(const std::string& apk_path, ApkInfo& out,
                        std::string& error);

// Verify APK signature presence (v1 jar, v2, v3).
bool VerifySignature(const std::string& apk_path);

// Extract the whole APK into dest_dir.
bool ExtractApk(const std::string& apk_path, const std::string& dest_dir);

// Extract a single entry to dest_file (parent directories must exist).
bool ExtractEntry(const std::string& apk_path, const std::string& entry_name,
                  const std::string& dest_file);

// Install an APK into a plain rootfs directory (legacy native path).
std::string InstallApk(const std::string& apk_path,
                       const std::string& container_rootfs,
                       std::string& out_error);

// Multi-line human readable summary, used by `alinux info`.
std::string DescribeApk(const ApkInfo& info);

}  // namespace package
}  // namespace alinux

#endif  // ALINUX_PACKAGE_H