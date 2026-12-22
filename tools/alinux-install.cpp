// alinux-install - compatibility wrapper around the alinux CLI.
//
// Historically this tool carried its own install path (including a python
// fallback). APK parsing now lives in the library, so this program simply does
// the same work as `alinux install`.

#include "alinux/backends.h"
#include "alinux/package.h"
#include "alinux/registry.h"

#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
  std::string apk_path;
  std::string backend_id;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--backend" && i + 1 < argc) {
      backend_id = argv[++i];
      continue;
    }
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: alinux-install <file.apk> [--backend <name>]\n"
                   "Equivalent to: alinux install <file.apk>\n";
      return 0;
    }
    if (apk_path.empty() && !arg.empty() && arg[0] != '-') {
      apk_path = arg;
      continue;
    }
    std::cerr << "error: unexpected argument '" << arg << "'\n";
    return 1;
  }
  if (apk_path.empty()) {
    std::cerr << "Usage: alinux-install <file.apk> [--backend <name>]\n";
    return 1;
  }

  const alinux::package::ApkInfo info = alinux::package::ParseApk(apk_path);
  if (info.package_name.empty()) {
    std::cerr << "error: cannot read " << apk_path
              << " as an Android APK\n";
    return 1;
  }

  alinux::backends::Kind kind = alinux::backends::Kind::kNone;
  if (!backend_id.empty()) {
    kind = alinux::backends::FromId(backend_id);
    if (kind == alinux::backends::Kind::kNone) {
      std::cerr << "error: unknown backend '" << backend_id << "'\n";
      return 1;
    }
  } else {
    kind = alinux::backends::AutoSelect();
    if (kind == alinux::backends::Kind::kNone) {
      const alinux::backends::Outcome session =
          alinux::backends::EnsureSession(alinux::backends::Kind::kWaydroid);
      if (session.ok) kind = alinux::backends::Kind::kWaydroid;
    }
  }
  if (kind == alinux::backends::Kind::kNone) {
    std::cerr << "error: no Android runtime is ready; run 'alinux doctor'\n";
    return 1;
  }

  const alinux::backends::Outcome outcome =
      alinux::backends::Install(kind, apk_path, info);
  if (!outcome.ok) {
    std::cerr << "error: " << outcome.message << "\n";
    if (!outcome.output.empty()) std::cerr << outcome.output << "\n";
    return 1;
  }

  alinux::registry::Entry entry;
  entry.package_name = info.package_name;
  entry.version_name = info.version_name;
  entry.version_code = info.version_code;
  entry.label = info.label;
  entry.activity = info.launchable_activity;
  entry.backend = alinux::backends::Id(kind);
  entry.apk_path = apk_path;
  entry.fingerprint = info.fingerprint;
  alinux::registry::Upsert(entry);

  std::cout << "installed " << info.package_name << " via "
            << alinux::backends::Id(kind) << "\n";
  return 0;
}
