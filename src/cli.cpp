#include "alinux/ashmem/ashmem.h"
#include "alinux/backends.h"
#include "alinux/core.h"
#include "alinux/package.h"
#include "alinux/registry.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <vector>

namespace {

using alinux::backends::Kind;
using alinux::backends::Outcome;

const char* kUsage =
    "alinux - run Android APKs on Linux\n"
    "\n"
    "Usage: alinux <command> [arguments]\n"
    "\n"
    "Apps\n"
    "  run <apk> [--activity A]   install and start an APK in one step\n"
    "  install <apk>              install an APK\n"
    "  launch <pkg> [--activity A] start an installed app\n"
    "  stop <pkg>                 force-stop a running app\n"
    "  uninstall <pkg>            remove an installed app\n"
    "  list                       list installed apps\n"
    "  info <apk>                 show details of an APK without installing\n"
    "  ui                         open the Android home screen\n"
    "\n"
    "Runtime\n"
    "  backends                   show available Android runtimes\n"
    "  doctor                     diagnose the host and print fixes\n"
    "  setup [--yes]              install and configure the runtime\n"
    "  session start|stop|status  control the Android session\n"
    "\n"
    "Options\n"
    "  --backend <name>           force a backend: waydroid|emulator|anbox\n"
    "  --activity <class>         explicit activity to start\n"
    "  --version                  print the version\n"
    "  --help                     show this help\n";

void PrintUsage() { std::cout << kUsage; }

void PrintOutcome(const Outcome& outcome) {
  if (!outcome.message.empty()) {
    std::cout << (outcome.ok ? "" : "error: ") << outcome.message << "\n";
  }
  if (outcome.output.empty()) return;
  std::istringstream stream(outcome.output);
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty()) std::cout << "  | " << line << "\n";
  }
}

std::string FormatTime(int64_t seconds) {
  if (seconds <= 0) return "-";
  const std::time_t when = static_cast<std::time_t>(seconds);
  std::tm tm_value{};
  localtime_r(&when, &tm_value);
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &tm_value);
  return buffer;
}

std::string Pad(const std::string& text, size_t width) {
  if (text.size() >= width) return text + " ";
  return text + std::string(width - text.size(), ' ');
}

std::string AbsolutePath(const std::string& path) {
  if (!path.empty() && path[0] == '/') return path;
  char buffer[4096];
  if (!getcwd(buffer, sizeof(buffer))) return path;
  return std::string(buffer) + "/" + path;
}

bool FileReadable(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// Resolve the backend to use: explicit choice, else the best ready one.
Kind ResolveBackend(const std::string& requested, bool allow_start,
                    std::string* error) {
  if (!requested.empty()) {
    const Kind kind = alinux::backends::FromId(requested);
    if (kind == Kind::kNone) {
      *error = "unknown backend '" + requested +
               "' (use waydroid, emulator or anbox)";
      return Kind::kNone;
    }
    const alinux::backends::Status status = alinux::backends::Detect(kind);
    if (!status.installed) {
      *error = status.display_name + " is not installed: " + status.detail +
               "\n  fix: " + status.remediation;
      return Kind::kNone;
    }
    if (status.ready) return kind;
    if (allow_start) {
      const Outcome session = alinux::backends::EnsureSession(kind);
      if (session.ok) return kind;
      *error = session.message;
      if (!session.output.empty()) *error += "\n  " + session.output;
      return Kind::kNone;
    }
    *error = status.display_name + " is not running: " + status.detail +
             "\n  fix: " + status.remediation;
    return Kind::kNone;
  }

  const Kind automatic = alinux::backends::AutoSelect();
  if (automatic != Kind::kNone) return automatic;

  if (allow_start) {
    // Nothing is ready yet: start Waydroid when it is at least installed.
    const alinux::backends::Status waydroid =
        alinux::backends::Detect(Kind::kWaydroid);
    if (waydroid.installed) {
      const Outcome session = alinux::backends::EnsureSession(Kind::kWaydroid);
      if (session.ok) return Kind::kWaydroid;
      *error = session.message;
      if (!session.output.empty()) *error += "\n  " + session.output;
      return Kind::kNone;
    }
  }

  *error =
      "no Android runtime is available.\n"
      "  Run 'alinux doctor' for a diagnosis, or 'alinux setup' to install "
      "one.";
  return Kind::kNone;
}

std::string BackendName(Kind kind) { return alinux::backends::Id(kind); }

struct InstallOptions {
  std::string backend;
  std::string activity;
};

struct LaunchOptions {
  std::string backend;
  std::string activity;
};

int CmdInfo(const std::string& apk_path) {
  if (!FileReadable(apk_path)) {
    std::cerr << "error: cannot read " << apk_path << "\n";
    return 1;
  }
  const alinux::package::ApkInfo info =
      alinux::package::ParseApk(AbsolutePath(apk_path));
  if (info.package_name.empty()) {
    std::cerr << "error: " << apk_path
              << " is not an APK (no readable AndroidManifest.xml)\n";
    return 1;
  }
  std::cout << alinux::package::DescribeApk(info);
  return 0;
}

// Installs one APK. Returns the process exit code and fills |out|.
int InstallOne(const std::string& apk_path, const InstallOptions& options,
               alinux::package::ApkInfo* out_info, Kind* out_kind) {
  if (!FileReadable(apk_path)) {
    std::cerr << "error: cannot read " << apk_path << "\n";
    return 1;
  }
  const std::string absolute = AbsolutePath(apk_path);
  const alinux::package::ApkInfo info = alinux::package::ParseApk(absolute);
  if (info.package_name.empty()) {
    std::cerr << "error: " << apk_path
              << " is not an APK (no readable AndroidManifest.xml)\n";
    return 1;
  }

  std::cout << info.label << " (" << info.package_name << ")\n";
  std::cout << "  version " 
            << (info.version_name.empty() ? "?" : info.version_name)
            << ", minSdk " << info.min_sdk;
  if (!info.abis.empty()) {
    std::cout << ", native " << info.abis.size() << " ABI(s)";
  }
  std::cout << "\n";

  std::string error;
  const Kind kind = ResolveBackend(options.backend, true, &error);
  if (kind == Kind::kNone) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  std::cout << "  backend " << alinux::backends::DisplayName(kind) << "\n";

  const Outcome outcome = alinux::backends::Install(kind, absolute, info);
  PrintOutcome(outcome);
  if (!outcome.ok) return 1;

  alinux::registry::Entry entry;
  entry.package_name = info.package_name;
  entry.version_name = info.version_name;
  entry.version_code = info.version_code;
  entry.label = info.label;
  entry.activity = info.launchable_activity;
  entry.backend = BackendName(kind);
  entry.apk_path = absolute;
  entry.fingerprint = info.fingerprint;
  if (!alinux::registry::Upsert(entry)) {
    std::cerr << "warning: could not update the alinux registry\n";
  }

  if (out_info) *out_info = info;
  if (out_kind) *out_kind = kind;
  return 0;
}

int CmdInstall(const std::string& apk_path, const InstallOptions& options) {
  const int rc = InstallOne(apk_path, options, nullptr, nullptr);
  if (rc == 0) std::cout << "done\n";
  return rc;
}

int CmdRun(const std::string& apk_path, const InstallOptions& options) {
  alinux::package::ApkInfo info;
  Kind kind = Kind::kNone;
  const int rc = InstallOne(apk_path, options, &info, &kind);
  if (rc != 0) return rc;

  const std::string activity =
      options.activity.empty() ? info.launchable_activity : options.activity;
  const Outcome outcome =
      alinux::backends::Launch(kind, info.package_name, activity);
  PrintOutcome(outcome);
  if (!outcome.ok) return 1;
  alinux::registry::RecordLaunch(info.package_name);
  return 0;
}

int CmdLaunch(const std::string& package_name, const LaunchOptions& options) {
  std::string error;
  const Kind kind = ResolveBackend(options.backend, true, &error);
  if (kind == Kind::kNone) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }

  std::string activity = options.activity;
  alinux::registry::Entry entry;
  if (activity.empty() && alinux::registry::Find(package_name, &entry)) {
    activity = entry.activity;
  }

  const Outcome outcome =
      alinux::backends::Launch(kind, package_name, activity);
  PrintOutcome(outcome);
  if (!outcome.ok) return 1;
  alinux::registry::RecordLaunch(package_name);
  return 0;
}

int CmdStop(const std::string& package_name, const std::string& backend) {
  std::string error;
  const Kind kind = ResolveBackend(backend, true, &error);
  if (kind == Kind::kNone) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  const Outcome outcome = alinux::backends::Stop(kind, package_name);
  PrintOutcome(outcome);
  return outcome.ok ? 0 : 1;
}

int CmdUninstall(const std::string& package_name, const std::string& backend) {
  std::string error;
  const Kind kind = ResolveBackend(backend, true, &error);
  if (kind == Kind::kNone) {
    if (alinux::registry::Remove(package_name)) {
      std::cout << "removed " << package_name
                << " from the alinux index (runtime unavailable)\n";
      return 0;
    }
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  const Outcome outcome = alinux::backends::Uninstall(kind, package_name);
  PrintOutcome(outcome);
  const bool index_removed = alinux::registry::Remove(package_name);
  if (!outcome.ok && !index_removed) return 1;
  if (!outcome.ok && index_removed) {
    std::cout << "removed " << package_name
              << " from the alinux index only\n";
  }
  return 0;
}

int CmdList(const std::string& backend) {
  std::vector<alinux::registry::Entry> entries;
  alinux::registry::Load(&entries);

  std::vector<std::string> runtime_packages;
  std::string error;
  const Kind kind = ResolveBackend(backend, false, &error);
  bool runtime_ok = false;
  if (kind != Kind::kNone) {
    const Outcome outcome =
        alinux::backends::ListPackages(kind, runtime_packages);
    runtime_ok = outcome.ok;
    if (!runtime_ok) runtime_packages.clear();
  }

  if (entries.empty() && runtime_packages.empty()) {
    std::cout << "no apps installed";
    if (!runtime_ok) std::cout << " (runtime not running)";
    std::cout << "\ninstall one with: alinux install <file.apk>\n";
    return 0;
  }

  std::cout << Pad("PACKAGE", 34) << Pad("LABEL", 20) << Pad("VERSION", 16)
            << Pad("BACKEND", 10) << "INSTALLED\n";

  auto in_runtime = [&runtime_packages](const std::string& package_name) {
    for (const auto& candidate : runtime_packages) {
      if (candidate == package_name) return true;
    }
    return false;
  };

  for (const auto& entry : entries) {
    const bool live = in_runtime(entry.package_name);
    std::cout << Pad(entry.package_name, 34) << Pad(entry.label, 20)
              << Pad(entry.version_name.empty() ? "-" : entry.version_name, 16)
              << Pad(entry.backend.empty() ? "-" : entry.backend, 10)
              << FormatTime(entry.installed_at);
    if (runtime_ok && !live) std::cout << "  [missing from runtime]";
    std::cout << "\n";
  }

  // Packages the runtime knows about but alinux did not install.
  for (const auto& package_name : runtime_packages) {
    bool known = false;
    for (const auto& entry : entries) {
      if (entry.package_name == package_name) {
        known = true;
        break;
      }
    }
    if (known) continue;
    std::cout << Pad(package_name, 34) << Pad("(unmanaged)", 20)
              << Pad("-", 16) << Pad(BackendName(kind), 10) << "-\n";
  }
  return 0;
}

int CmdUi(const std::string& backend) {
  std::string error;
  const Kind kind = ResolveBackend(backend, true, &error);
  if (kind == Kind::kNone) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  const Outcome outcome = alinux::backends::ShowUi(kind);
  PrintOutcome(outcome);
  return outcome.ok ? 0 : 1;
}

int CmdBackends() {
  const std::vector<alinux::backends::Status> statuses =
      alinux::backends::DetectAll();
  std::cout << Pad("BACKEND", 12) << Pad("NAME", 42) << "STATE\n";
  for (const auto& status : statuses) {
    std::string state = "not installed";
    if (status.ready) {
      state = "ready";
    } else if (status.installed) {
      state = "installed, not running";
    }
    std::cout << Pad(status.id, 12) << Pad(status.display_name, 42) << state
              << "\n";
    if (!status.version.empty()) std::cout << "  version  " << status.version << "\n";
    if (!status.detail.empty()) std::cout << "  status   " << status.detail << "\n";
    if (!status.ready && !status.remediation.empty()) {
      std::cout << "  fix      " << status.remediation << "\n";
    }
  }
  return 0;
}

bool PathExists(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0;
}

int CmdDoctor() {
  std::cout << "alinux " << alinux::VersionString() << " - host diagnosis\n\n";

  struct utsname uts {};
  if (uname(&uts) == 0) {
    std::cout << "  kernel        " << uts.sysname << " " << uts.release << " "
              << uts.machine << "\n";
  }
  const char* session = getenv("XDG_SESSION_TYPE");
  std::cout << "  session       " << (session ? session : "unknown");
  const char* wayland = getenv("WAYLAND_DISPLAY");
  if (wayland && *wayland) std::cout << " (WAYLAND_DISPLAY=" << wayland << ")";
  std::cout << "\n";

  const bool binder_node = PathExists("/dev/binder");
  bool binder_fs = false;
  {
    const std::string filesystems = [] {
      std::string text;
      const char* path = "/proc/filesystems";
      if (FILE* file = fopen(path, "r")) {
        char buffer[4096];
        size_t n = fread(buffer, 1, sizeof(buffer) - 1, file);
        buffer[n] = '\0';
        text = buffer;
        fclose(file);
      }
      return text;
    }();
    binder_fs = filesystems.find("binder") != std::string::npos;
  }
  std::cout << "  binder        "
            << (binder_node ? "/dev/binder present"
                            : (binder_fs ? "binderfs registered, node missing"
                                         : "not loaded (try: sudo modprobe "
                                            "binder_linux)"))
            << "\n";
  std::cout << "  /dev/kvm      "
            << (PathExists("/dev/kvm") ? "present" : "missing") << "\n";
  std::cout << "  wayland sock  "
            << ((wayland && *wayland) ? "available" : "not set") << "\n";

  const std::string sdk = alinux::backends::FindAndroidSdk();
  std::cout << "  android sdk   " << (sdk.empty() ? "not found" : sdk) << "\n";
  const std::string adb = alinux::backends::FindAdb();
  std::cout << "  adb           " << (adb.empty() ? "not found" : adb) << "\n";

  std::vector<alinux::registry::Entry> entries;
  alinux::registry::Load(&entries);
  std::cout << "  registry      " << alinux::registry::RegistryPath() << " ("
            << entries.size() << " app(s))\n\n";

  CmdBackends();

  const Kind kind = alinux::backends::AutoSelect();
  std::cout << "\n";
  if (kind == Kind::kNone) {
    const alinux::backends::Status waydroid =
        alinux::backends::Detect(Kind::kWaydroid);
    if (!waydroid.installed) {
      std::cout << "Verdict: no Android runtime installed.\n"
                   "Next:    alinux setup        (installs Waydroid, needs "
                   "sudo)\n";
    } else {
      std::cout << "Verdict: Waydroid is installed but not running.\n"
                   "Next:    alinux session start\n";
    }
  } else {
    std::cout << "Verdict: ready - apps run on " << alinux::backends::Id(kind)
              << ".\nNext:    alinux install <file.apk>\n";
  }
  return kind == Kind::kNone ? 1 : 0;
}

int CmdSession(const std::string& action, const std::string& backend) {
  if (action == "status") {
    const std::vector<alinux::backends::Status> statuses =
        alinux::backends::DetectAll();
    for (const auto& status : statuses) {
      if (!status.installed) continue;
      std::cout << Pad(status.id, 12) << (status.ready ? "running" : "stopped")
                << "  " << status.detail << "\n";
    }
    return 0;
  }
  if (action != "start" && action != "stop") {
    std::cerr << "error: expected 'session start|stop|status'\n";
    return 1;
  }

  Kind kind = Kind::kNone;
  if (!backend.empty()) {
    kind = alinux::backends::FromId(backend);
    if (kind == Kind::kNone) {
      std::cerr << "error: unknown backend '" << backend << "'\n";
      return 1;
    }
  } else {
    kind = alinux::backends::AutoSelect();
    if (kind == Kind::kNone) kind = Kind::kWaydroid;
  }

  const Outcome outcome = (action == "start")
                              ? alinux::backends::SessionStart(kind)
                              : alinux::backends::SessionStop(kind);
  PrintOutcome(outcome);
  return outcome.ok ? 0 : 1;
}

int CmdSetup(const std::string& backend, bool execute) {
  Kind kind = Kind::kNone;
  if (!backend.empty()) {
    kind = alinux::backends::FromId(backend);
    if (kind == Kind::kNone) {
      std::cerr << "error: unknown backend '" << backend << "'\n";
      return 1;
    }
  } else {
    kind = Kind::kWaydroid;
  }

  if (!execute) std::cout << "dry run - showing the plan\n";
  const Outcome outcome = alinux::backends::Setup(kind, execute);
  PrintOutcome(outcome);
  if (!execute) {
    std::cout << "\nrun 'alinux setup --yes' to apply these steps\n";
  }
  return outcome.ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
  if (args.empty()) {
    PrintUsage();
    return 1;
  }

  const std::string command = args.front();

  // Single-dash interface kept for compatibility with the first skeleton.
  if (command == "--version" || command == "-v" || command == "version") {
    alinux::PrintVersion();
    return 0;
  }
  if (command == "--help" || command == "-h" || command == "help") {
    PrintUsage();
    return 0;
  }
  if (command == "--check-env") return CmdDoctor();
  if (command == "--install" && args.size() >= 2) {
    InstallOptions options;
    return CmdInstall(args[1], options);
  }
  if (command == "--launch" && args.size() >= 2) {
    LaunchOptions options;
    return CmdLaunch(args[1], options);
  }
  if (command == "--rootfs" || command == "--shell") {
    std::cerr
        << "error: the in-tree container interface is experimental and does "
           "not run apps.\n"
           "  It implements namespaces, binder IPC and APK handling only.\n"
           "  Use 'alinux setup' then 'alinux run <apk>' instead.\n";
    return 1;
  }

  std::string backend;
  std::string activity;
  bool assume_yes = false;
  std::vector<std::string> positional;
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--backend" && i + 1 < args.size()) {
      backend = args[++i];
      continue;
    }
    if ((arg == "--activity" || arg == "-a") && i + 1 < args.size()) {
      activity = args[++i];
      continue;
    }
    if (arg == "--yes" || arg == "-y") {
      assume_yes = true;
      continue;
    }
    if (arg == "--help" || arg == "-h") {
      PrintUsage();
      return 0;
    }
    if (arg == "--version") {
      alinux::PrintVersion();
      return 0;
    }
    positional.push_back(arg);
  }

  auto argument = [&positional](size_t index, const char* what) {
    if (index < positional.size()) return positional[index];
    std::cerr << "error: missing " << what << "\n";
    return std::string();
  };

  if (command == "info" || command == "show") {
    const std::string apk = argument(0, "<file.apk>");
    if (apk.empty()) return 1;
    return CmdInfo(apk);
  }
  if (command == "install") {
    const std::string apk = argument(0, "<file.apk>");
    if (apk.empty()) return 1;
    InstallOptions options;
    options.backend = backend;
    options.activity = activity;
    return CmdInstall(apk, options);
  }
  if (command == "run" || command == "open") {
    const std::string apk = argument(0, "<file.apk>");
    if (apk.empty()) return 1;
    InstallOptions options;
    options.backend = backend;
    options.activity = activity;
    return CmdRun(apk, options);
  }
  if (command == "launch" || command == "start") {
    const std::string package_name = argument(0, "<package>");
    if (package_name.empty()) return 1;
    LaunchOptions options;
    options.backend = backend;
    options.activity = activity;
    return CmdLaunch(package_name, options);
  }
  if (command == "stop" || command == "kill") {
    const std::string package_name = argument(0, "<package>");
    if (package_name.empty()) return 1;
    return CmdStop(package_name, backend);
  }
  if (command == "uninstall" || command == "remove" || command == "rm") {
    const std::string package_name = argument(0, "<package>");
    if (package_name.empty()) return 1;
    return CmdUninstall(package_name, backend);
  }
  if (command == "list" || command == "ls" || command == "apps") {
    return CmdList(backend);
  }
  if (command == "ui" || command == "home" || command == "desktop") {
    return CmdUi(backend);
  }
  if (command == "backends") return CmdBackends();
  if (command == "doctor" || command == "check") return CmdDoctor();
  if (command == "session") {
    const std::string action = positional.empty() ? "status" : positional[0];
    return CmdSession(action, backend);
  }
  if (command == "setup" || command == "init") {
    return CmdSetup(backend, assume_yes);
  }

  std::cerr << "error: unknown command '" << command << "'\n\n";
  PrintUsage();
  return 1;
}
