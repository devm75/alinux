#ifndef ALINUX_REGISTRY_H
#define ALINUX_REGISTRY_H

#include <cstdint>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Local install registry
//
// A small tab separated database in the user's state directory keeps track of
// what alinux installed, so listings and launches work even when the Android
// runtime is not running. The Android runtime remains the source of truth for
// what is actually installed; this is the user facing index.
// ---------------------------------------------------------------------------

namespace alinux {
namespace registry {

struct Entry {
  std::string package_name;
  std::string version_name;
  std::string version_code;
  std::string label;
  std::string activity;    // launchable activity at install time
  std::string backend;     // "waydroid", "anbox", "emulator", "native"
  std::string apk_path;    // where the APK was installed from
  uint64_t fingerprint = 0;
  int64_t installed_at = 0;  // unix seconds
  int64_t last_launch = 0;   // unix seconds, 0 when never launched
};

// Directory holding alinux state (created on demand).
std::string StateDir();
std::string RegistryPath();

bool Load(std::vector<Entry>* out);
bool Find(const std::string& package_name, Entry* out);
bool Upsert(const Entry& entry);   // insert or replace by package name
bool Remove(const std::string& package_name);
bool RecordLaunch(const std::string& package_name);

}  // namespace registry
}  // namespace alinux

#endif  // ALINUX_REGISTRY_H
