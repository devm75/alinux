#ifndef ALINUX_BACKENDS_H
#define ALINUX_BACKENDS_H

#include "alinux/core.h"
#include "alinux/package.h"

#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Runtime backends
//
// alinux can hand an installed APK to any Android userspace available on the
// host. Each backend exposes the same small operation set (install / launch /
// stop / uninstall / list / session), so the CLI stays identical whichever
// runtime is in use.
// ---------------------------------------------------------------------------

namespace alinux {
namespace backends {

enum class Kind : int {
  kNone = 0,
  kWaydroid = 1,  // Waydroid: Android container on the host kernel (recommended)
  kAnbox = 2,     // AnBox: older Android container
  kEmulator = 3,  // Android SDK emulator driven through adb
  kNative = 4,    // in-tree alinux container (experimental, no ART yet)
};

struct Status {
  Kind kind = Kind::kNone;
  std::string id;            // stable identifier, e.g. "waydroid"
  std::string display_name;  // human label
  bool installed = false;    // tooling present on the host
  bool ready = false;        // can launch apps right now
  std::string version;
  std::string detail;        // one-line human summary
  std::string remediation;   // exact command(s) that would fix it
};

struct Outcome {
  bool ok = false;
  int exit_code = 0;
  std::string message;  // short, user facing
  std::string output;   // raw tool output for diagnostics
};

const char* Id(Kind kind);
const char* DisplayName(Kind kind);
Kind FromId(const std::string& id);  // kNone when unknown
std::vector<Kind> AllKinds();        // in preference order

std::vector<Status> DetectAll();
Status Detect(Kind kind);
Kind AutoSelect();  // best ready backend, kNone if nothing can run apps

// Ensure the container/session needed by `kind` is running.
Outcome EnsureSession(Kind kind);

Outcome Install(Kind kind, const std::string& apk_path,
                const package::ApkInfo& info);
Outcome InstallMultiple(Kind kind, const std::vector<std::string>& apk_paths,
                        const package::ApkInfo& info);
Outcome Launch(Kind kind, const std::string& package_name,
               const std::string& activity);
Outcome Stop(Kind kind, const std::string& package_name);
Outcome Uninstall(Kind kind, const std::string& package_name);
Outcome ListPackages(Kind kind, std::vector<std::string>& out);
Outcome SessionStart(Kind kind);
Outcome SessionStop(Kind kind);

// Launch the full Android home screen (the "phone" experience).
Outcome ShowUi(Kind kind);

// Provision `kind`. With execute == false only the plan is returned in
// Outcome::output. Steps needing root run through sudo so the user sees the
// password prompt on their terminal.
Outcome Setup(Kind kind, bool execute);

// Host tool discovery (empty string when not found).
std::string FindAndroidSdk();
std::string FindAdb();
std::string FindEmulator();
std::vector<std::string> ListAvds();

}  // namespace backends
}  // namespace alinux

#endif  // ALINUX_BACKENDS_H
