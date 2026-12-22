#include "alinux/ashmem/ashmem.h"
#include "alinux/backends.h"
#include "alinux/core.h"
#include "alinux/desktop.h"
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
    "  run <apk|bundle> [--activity A]   install and start an APK or bundle\n"
    "  install <apk|bundle...>    install an APK, split APKs, .apks or .xapk\n"
    "  launch <pkg> [--activity A] start an installed app\n"
    "  stop <pkg>                 force-stop a running app\n"
    "  uninstall <pkg>            remove an installed app\n"
    "  list                       list installed apps\n"
    "  info <apk|bundle>          show details without installing\n"
    "  shortcut sync|add|remove   manage Linux desktop launcher entries\n"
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
    "  --no-desktop               skip creating a .desktop menu shortcut\n"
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
  bool create_desktop = true;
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
  const std::string absolute = AbsolutePath(apk_path);
  if (alinux::package::IsBundleFile(absolute)) {
    alinux::package::BundleInfo bundle;
    std::string error;
    if (!alinux::package::UnpackBundle(absolute, bundle, error)) {
      std::cerr << "error: " << apk_path << ": " << error << "\n";
      return 1;
    }
    const alinux::package::ApkInfo info =
        alinux::package::ParseApk(bundle.base_apk);
    const size_t split_count = bundle.apk_paths.size();
    alinux::package::CleanupBundle(bundle);
    if (info.package_name.empty()) {
      std::cerr << "error: bundle base APK has no readable AndroidManifest.xml\n";
      return 1;
    }
    std::cout << alinux::package::DescribeApk(info);
    std::cout << "Bundle\n  split APKs        " << split_count << "\n";
    return 0;
  }
  const alinux::package::ApkInfo info = alinux::package::ParseApk(absolute);
  if (info.package_name.empty()) {
    std::cerr << "error: " << apk_path
              << " is not an APK (no readable AndroidManifest.xml)\n";
    return 1;
  }
  std::cout << alinux::package::DescribeApk(info);
  return 0;
}

// Installs one APK, a bundle (.apks/.xapk), or split APKs.
int InstallOne(const std::vector<std::string>& input_paths,
               const InstallOptions& options,
               alinux::package::ApkInfo* out_info, Kind* out_kind) {
  if (input_paths.empty()) {
    std::cerr << "error: missing <file.apk>\n";
    return 1;
  }

  std::vector<std::string> apk_paths;
  alinux::package::BundleInfo bundle;
  bool is_bundle = false;
  std::string primary_source = AbsolutePath(input_paths.front());

  if (input_paths.size() == 1 &&
      alinux::package::IsBundleFile(primary_source)) {
    if (!FileReadable(primary_source)) {
      std::cerr << "error: cannot read " << input_paths.front() << "\n";
      return 1;
    }
    std::string error;
    if (!alinux::package::UnpackBundle(primary_source, bundle, error)) {
      std::cerr << "error: " << input_paths.front() << ": " << error << "\n";
      return 1;
    }
    is_bundle = true;
    apk_paths = bundle.apk_paths;
  } else {
    for (const auto& path : input_paths) {
      if (!FileReadable(path)) {
        std::cerr << "error: cannot read " << path << "\n";
        return 1;
      }
      apk_paths.push_back(AbsolutePath(path));
    }
  }

  const std::string base_apk = apk_paths.front();
  const alinux::package::ApkInfo info = alinux::package::ParseApk(base_apk);
  if (info.package_name.empty()) {
    if (is_bundle) alinux::package::CleanupBundle(bundle);
    std::cerr << "error: " << base_apk
              << " is not an APK (no readable AndroidManifest.xml)\n";
    return 1;
  }

  std::cout << info.label << " (" << info.package_name << ")\n";
  std::cout << "  version "
            << (info.version_name.empty() ? "?" : info.version_name)
            << ", minSdk " << info.min_sdk;
  if (apk_paths.size() > 1) {
    std::cout << ", " << apk_paths.size() << " split APKs";
  }
  if (!info.abis.empty()) {
    std::cout << ", native " << info.abis.size() << " ABI(s)";
  }
  std::cout << "\n";

  std::string error;
  const Kind kind = ResolveBackend(options.backend, true, &error);
  if (kind == Kind::kNone) {
    if (is_bundle) alinux::package::CleanupBundle(bundle);
    std::cerr << "error: " << error << "\n";
    return 1;
  }
  std::cout << "  backend " << alinux::backends::DisplayName(kind) << "\n";

  const Outcome outcome =
      apk_paths.size() == 1
          ? alinux::backends::Install(kind, base_apk, info)
          : alinux::backends::InstallMultiple(kind, apk_paths, info);
  PrintOutcome(outcome);
  if (!outcome.ok) {
    if (is_bundle) alinux::package::CleanupBundle(bundle);
    return 1;
  }

  alinux::registry::Entry entry;
  entry.package_name = info.package_name;
  entry.version_name = info.version_name;
  entry.version_code = info.version_code;
  entry.label = info.label;
  entry.activity = info.launchable_activity;
  entry.backend = BackendName(kind);
  entry.apk_path = primary_source;
  entry.fingerprint = info.fingerprint;
  if (!alinux::registry::Upsert(entry)) {
    std::cerr << "warning: could not update the alinux registry\n";
  }

  if (options.create_desktop) {
    std::string desktop_path;
    std::string desktop_err;
    if (alinux::desktop::InstallShortcut(info, base_apk, &desktop_path,
                                         &desktop_err)) {
      std::cout << "  shortcut " << desktop_path << "\n";
    } else if (!desktop_err.empty()) {
      std::cerr << "warning: could not create desktop shortcut: " << desktop_err
                << "\n";
    }
  }

  if (is_bundle) alinux::package::CleanupBundle(bundle);

  if (out_info) *out_info = info;
  if (out_kind) *out_kind = kind;
  return 0;
}

int CmdInstall(const std::vector<std::string>& apk_paths,
               const InstallOptions& options) {
  const int rc = InstallOne(apk_paths, options, nullptr, nullptr);
  if (rc == 0) std::cout << "done\n";
  return rc;
}

int CmdRun(const std::vector<std::string>& apk_paths,
           const InstallOptions& options) {
  alinux::package::ApkInfo info;
  Kind kind = Kind::kNone;
  const int rc = InstallOne(apk_paths, options, &info, &kind);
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
    alinux::desktop::RemoveShortcut(package_name);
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
  alinux::desktop::RemoveShortcut(package_name);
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

void PrintBackends(const std::vector<alinux::backends::Status>& statuses) {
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
}

int CmdBackends() {
  PrintBackends(alinux::backends::DetectAll());
  return 0;
}

int CmdShortcut(const std::vector<std::string>& args) {
  const std::string action = args.empty() ? "sync" : args[0];
  if (action == "sync") {
    std::vector<alinux::registry::Entry> entries;
    alinux::registry::Load(&entries);
    if (entries.empty()) {
      std::cout << "no apps in registry\n";
      return 0;
    }
    int created = 0;
    for (const auto& entry : entries) {
      std::string path;
      std::string err;
      if (alinux::desktop::InstallShortcutFromEntry(entry, &path, &err)) {
        std::cout << "  " << entry.package_name << " -> " << path << "\n";
        ++created;
      } else {
        std::cerr << "warning: " << entry.package_name << ": " << err << "\n";
      }
    }
    std::cout << "synced " << created << " desktop shortcut(s)\n";
    return 0;
  }
  if (action == "add") {
    if (args.size() < 2) {
      std::cerr << "error: missing <package>\n";
      return 1;
    }
    alinux::registry::Entry entry;
    if (!alinux::registry::Find(args[1], &entry)) {
      std::cerr << "error: package '" << args[1]
                << "' is not in the alinux registry\n";
      return 1;
    }
    std::string path;
    std::string err;
    if (!alinux::desktop::InstallShortcutFromEntry(entry, &path, &err)) {
      std::cerr << "error: " << err << "\n";
      return 1;
    }
    std::cout << "created " << path << "\n";
    return 0;
  }
  if (action == "remove" || action == "rm") {
    if (args.size() < 2) {
      std::cerr << "error: missing <package>\n";
      return 1;
    }
    if (alinux::desktop::RemoveShortcut(args[1])) {
      std::cout << "removed desktop shortcut for " << args[1] << "\n";
      return 0;
    }
    std::cout << "no desktop shortcut found for " << args[1] << "\n";
    return 0;
  }
  std::cerr << "error: expected 'shortcut sync|add <pkg>|remove <pkg>'\n";
  return 1;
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

  const std::vector<alinux::backends::Status> statuses =
      alinux::backends::DetectAll();
  PrintBackends(statuses);

  Kind kind = Kind::kNone;
  for (const auto& status : statuses) {
    if (status.ready) {
      kind = status.kind;
      break;
    }
  }
  std::cout << "\n";
  if (kind == Kind::kNone) {
    bool waydroid_installed = false;
    for (const auto& status : statuses) {
      if (status.kind == Kind::kWaydroid) {
        waydroid_installed = status.installed;
        break;
      }
    }
    if (!waydroid_installed) {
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
    return CmdInstall({args[1]}, options);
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
  bool create_desktop = true;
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
    if (arg == "--no-desktop") {
      create_desktop = false;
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
    if (positional.empty()) {
      std::cerr << "error: missing <file.apk>\n";
      return 1;
    }
    InstallOptions options;
    options.backend = backend;
    options.activity = activity;
    options.create_desktop = create_desktop;
    return CmdInstall(positional, options);
  }
  if (command == "run" || command == "open") {
    if (positional.empty()) {
      std::cerr << "error: missing <file.apk>\n";
      return 1;
    }
    InstallOptions options;
    options.backend = backend;
    options.activity = activity;
    options.create_desktop = create_desktop;
    return CmdRun(positional, options);
  }
  if (command == "shortcut" || command == "shortcuts") {
    return CmdShortcut(positional);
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
