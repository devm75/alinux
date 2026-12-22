#include "alinux/backends.h"
#include "alinux/registry.h"

#include "proc.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace alinux {
namespace backends {
namespace {

bool FileExists(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0;
}

std::string HomeDir() {
  const char* home = getenv("HOME");
  return home && *home ? std::string(home) : std::string("/tmp");
}

bool MakeDirs(const std::string& path) {
  std::string current;
  for (size_t i = 0; i < path.size(); ++i) {
    current.push_back(path[i]);
    if (path[i] != '/' && i + 1 != path.size()) continue;
    if (current == "/") continue;
    if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) return false;
  }
  return true;
}

std::string LogFile(const std::string& name) {
  const std::string dir = registry::StateDir() + "/logs";
  MakeDirs(dir);
  return dir + "/" + name;
}

std::string ReadFile(const std::string& path) {
  std::ifstream in(path);
  if (!in) return std::string();
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

std::string Trim(const std::string& text) { return proc::Trim(text); }

std::string LastLines(const std::string& text, size_t max_lines) {
  std::vector<std::string> lines;
  std::istringstream stream(text);
  std::string line;
  while (std::getline(stream, line)) {
    if (Trim(line).empty()) continue;
    lines.push_back(line);
  }
  if (lines.size() > max_lines) {
    lines.erase(lines.begin(), lines.end() - static_cast<long>(max_lines));
  }
  std::string joined;
  for (const auto& entry : lines) {
    if (!joined.empty()) joined += "\n";
    joined += entry;
  }
  return joined;
}

Outcome Failure(const std::string& message, const std::string& detail = "") {
  Outcome outcome;
  outcome.ok = false;
  outcome.message = message;
  outcome.output = detail;
  return outcome;
}

Outcome Success(const std::string& message, const std::string& detail = "") {
  Outcome outcome;
  outcome.ok = true;
  outcome.message = message;
  outcome.output = detail;
  return outcome;
}

Outcome FromResult(const proc::Result& result, const std::string& on_success,
                   const std::string& on_failure) {
  Outcome outcome;
  outcome.exit_code = result.exit_code;
  outcome.output = LastLines(result.Combined(), 12);
  if (!result.started) {
    outcome.ok = false;
    outcome.message = on_failure + " (command could not be executed)";
    return outcome;
  }
  if (result.timed_out) {
    outcome.ok = false;
    outcome.message = on_failure + " (timed out)";
    return outcome;
  }
  outcome.ok = result.exit_code == 0;
  outcome.message = outcome.ok ? on_success : on_failure;
  if (!outcome.ok && outcome.output.empty()) {
    outcome.output = "exit code " + std::to_string(result.exit_code);
  }
  return outcome;
}

// --------------------------------------------------------------------------
// Waydroid
// --------------------------------------------------------------------------

struct ContainerStatus {
  bool session_running = false;
  bool container_running = false;
  std::string raw;
};

bool ParseStatusLine(const std::string& raw, const std::string& key,
                     bool allow_frozen = false) {
  std::istringstream stream(raw);
  std::string line;
  while (std::getline(stream, line)) {
    const size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    if (Trim(line.substr(0, colon)) != key) continue;
    const std::string value = Trim(line.substr(colon + 1));
    return value.rfind("RUNNING", 0) == 0 || value.rfind("STARTED", 0) == 0 ||
           (allow_frozen && value.rfind("FROZEN", 0) == 0);
  }
  return false;
}

ContainerStatus QueryWaydroidStatus() {
  ContainerStatus status;
  const proc::Result result = proc::Run({"waydroid", "status"}, true, true, 20000);
  status.raw = result.Combined();
  status.session_running = ParseStatusLine(status.raw, "Session");
  status.container_running = ParseStatusLine(status.raw, "Container", true);
  return status;
}

bool WaitForWaydroid(std::string* detail, int timeout_ms) {
  const int step_ms = 700;
  for (int waited = 0; waited <= timeout_ms; waited += step_ms) {
    const ContainerStatus status = QueryWaydroidStatus();
    if (status.session_running && status.container_running) return true;
    usleep(step_ms * 1000);
  }
  if (detail) *detail = QueryWaydroidStatus().raw;
  return false;
}

Outcome WaydroidEnsureSession() {
  const ContainerStatus status = QueryWaydroidStatus();
  if (status.session_running && status.container_running) {
    return Success("waydroid session already running");
  }

  std::string started;
  if (!status.container_running) {
    // The container is normally started by waydroid-container.service; the
    // direct start needs root, so try it and fall back with a clear message.
    const proc::Result container =
        proc::Run({"waydroid", "container", "start"}, true, true, 60000);
    started = container.Combined();
  }

  if (!status.session_running) {
    const std::string log = LogFile("waydroid-session.log");
    if (proc::SpawnDetached({"waydroid", "session", "start"}, log) < 0) {
      return Failure(
          "could not start the Waydroid session",
          "run 'waydroid session start' manually; log: " + log);
    }
  }

  std::string detail;
  if (WaitForWaydroid(&detail, 45000)) {
    return Success("waydroid session started");
  }
  return Failure(
      "Waydroid did not become ready",
      (started.empty() ? std::string() : started + "\n") +
          "Start it with: sudo systemctl start waydroid-container && "
          "waydroid session start");
}

Outcome WaydroidInstall(const std::string& apk_path,
                        const std::string& package_name) {
  const Outcome session = WaydroidEnsureSession();
  if (!session.ok) return session;
  const proc::Result result =
      proc::Run({"waydroid", "app", "install", apk_path}, true, true, 300000);
  return FromResult(result,
                    "installed " + package_name + " into Waydroid",
                    "Waydroid rejected the APK");
}

Outcome WaydroidList(std::vector<std::string>* out);

Outcome WaydroidLaunch(const std::string& package_name,
                       const std::string& activity) {
  const Outcome session = WaydroidEnsureSession();
  if (!session.ok) return session;

  // Verify the package is actually installed in Waydroid before launching,
  // because `waydroid app launch` exits 0 even when a package is missing.
  std::vector<std::string> installed;
  if (WaydroidList(&installed).ok && !installed.empty()) {
    bool found = false;
    for (const auto& pkg : installed) {
      if (pkg == package_name) {
        found = true;
        break;
      }
    }
    if (!found) {
      return Failure(package_name + " is not installed in Waydroid",
                     "install it first: alinux install <file.apk>");
    }
  }

  if (!activity.empty()) {
    const std::string component = package_name + "/" + activity;
    const proc::Result direct = proc::Run(
        {"waydroid", "shell", "am", "start", "-n", component}, true, true,
        60000);
    const std::string combined = direct.Combined();
    if (direct.exit_code == 0 &&
        combined.find("Error:") == std::string::npos) {
      return Success("started " + component);
    }
  }

  const proc::Result result =
      proc::Run({"waydroid", "app", "launch", package_name}, true, true, 60000);
  return FromResult(result, "started " + package_name,
                    "could not start " + package_name);
}

Outcome WaydroidStop(const std::string& package_name) {
  const proc::Result result =
      proc::Run({"waydroid", "shell", "am", "force-stop", package_name}, true,
                true, 60000);
  return FromResult(result, "stopped " + package_name,
                    "could not stop " + package_name);
}

Outcome WaydroidUninstall(const std::string& package_name) {
  const proc::Result result = proc::Run(
      {"waydroid", "app", "remove", package_name}, true, true, 120000);
  return FromResult(result, "removed " + package_name,
                    "could not remove " + package_name);
}

Outcome WaydroidList(std::vector<std::string>* out) {
  // `waydroid app list` does not require root (unlike `waydroid shell`).
  const proc::Result result =
      proc::Run({"waydroid", "app", "list"}, true, true, 60000);
  if (!result.started || result.exit_code != 0) {
    return FromResult(result, std::string(), "could not list Waydroid packages");
  }
  std::istringstream stream(result.out);
  std::string line;
  while (std::getline(stream, line)) {
    const std::string entry = Trim(line);
    if (entry.rfind("packageName:", 0) == 0) {
      const std::string pkg = Trim(entry.substr(12));
      if (!pkg.empty()) out->push_back(pkg);
    }
  }
  return Success("listed " + std::to_string(out->size()) + " package(s)");
}

std::vector<std::string> AdbDevicesImpl();
std::vector<std::string> EmulatorCommand(const std::string& serial);

Outcome WaydroidInstallMultiple(const std::vector<std::string>& apk_paths,
                                const std::string& package_name) {
  if (apk_paths.empty()) return Failure("no APK files provided");
  if (apk_paths.size() == 1) {
    return WaydroidInstall(apk_paths.front(), package_name);
  }
  const Outcome session = WaydroidEnsureSession();
  if (!session.ok) return session;

  // Prefer `adb install-multiple` when adb can reach the Waydroid device.
  std::vector<std::string> devices = AdbDevicesImpl();
  if (!devices.empty()) {
    std::vector<std::string> command = EmulatorCommand(devices.front());
    command.insert(command.end(), {"install-multiple", "-r", "-g"});
    command.insert(command.end(), apk_paths.begin(), apk_paths.end());
    const proc::Result result = proc::Run(command, true, true, 300000);
    if (result.exit_code == 0 &&
        result.Combined().find("Success") != std::string::npos) {
      return Success("installed split APK " + package_name + " into Waydroid",
                     result.Combined());
    }
    return Failure("Waydroid rejected the split APK bundle",
                   result.Combined());
  }

  return Failure(
      "split APK bundles require adb connected to Waydroid",
      "connect Waydroid to adb (adb connect <waydroid-ip>:5555) or use a "
      "single universal APK");
}

std::string SdkRootImpl() {
  const char* env_vars[] = {"ANDROID_SDK_ROOT", "ANDROID_HOME"};
  for (const char* name : env_vars) {
    const char* value = getenv(name);
    if (value && *value && FileExists(std::string(value) + "/platform-tools")) {
      return value;
    }
  }
  const std::string home = HomeDir();
  const std::string candidates[] = {home + "/Android/Sdk", home + "/android-sdk",
                                    "/usr/lib/android-sdk", "/opt/android-sdk"};
  for (const auto& candidate : candidates) {
    if (FileExists(candidate + "/platform-tools")) return candidate;
  }
  std::string adb_path;
  if (proc::Which("adb", &adb_path)) {
    const size_t slash = adb_path.find_last_of('/');
    if (slash != std::string::npos) {
      const std::string dir = adb_path.substr(0, slash);
      const size_t parent = dir.find_last_of('/');
      if (parent != std::string::npos) return dir.substr(0, parent);
    }
  }
  return std::string();
}

std::string AdbImpl() {
  const std::string root = SdkRootImpl();
  if (!root.empty()) {
    const std::string candidate = root + "/platform-tools/adb";
    if (FileExists(candidate)) return candidate;
  }
  std::string found;
  return proc::Which("adb", &found) ? found : std::string();
}

std::string EmulatorImpl() {
  const std::string root = SdkRootImpl();
  if (!root.empty()) {
    const std::string candidate = root + "/emulator/emulator";
    if (FileExists(candidate)) return candidate;
  }
  std::string found;
  return proc::Which("emulator", &found) ? found : std::string();
}

std::vector<std::string> AdbDevicesImpl() {
  std::vector<std::string> serials;
  const std::string adb = AdbImpl();
  if (adb.empty()) return serials;
  const proc::Result result = proc::Run({adb, "devices"}, true, true, 30000);
  std::istringstream stream(result.out);
  std::string line;
  while (std::getline(stream, line)) {
    const std::string entry = Trim(line);
    if (entry.empty() || entry.rfind("List of devices", 0) == 0) continue;
    const size_t tab = entry.find('\t');
    if (tab == std::string::npos) continue;
    if (Trim(entry.substr(tab + 1)) == "device") {
      serials.push_back(Trim(entry.substr(0, tab)));
    }
  }
  return serials;
}

bool DeviceBooted(const std::string& serial) {
  const std::string adb = AdbImpl();
  if (adb.empty()) return false;
  const proc::Result result =
      proc::Run({adb, "-s", serial, "shell", "getprop", "sys.boot_completed"},
                true, true, 20000);
  return result.exit_code == 0 && Trim(result.out) == "1";
}

std::vector<std::string> EmulatorCommand(const std::string& serial) {
  std::vector<std::string> command = {AdbImpl()};
  if (!serial.empty()) {
    command.push_back("-s");
    command.push_back(serial);
  }
  return command;
}

Outcome EmulatorEnsureDevice() {
  if (AdbImpl().empty()) {
    return Failure("adb not found",
                   "install the Android SDK platform tools or set "
                   "ANDROID_SDK_ROOT");
  }

  std::vector<std::string> serials = AdbDevicesImpl();
  if (serials.empty()) {
    const std::vector<std::string> avds = ListAvds();
    if (avds.empty()) {
      return Failure(
          "no Android emulator device or AVD available",
          "create one in Android Studio (Device Manager), or install "
          "system-images + system image and run avdmanager");
    }
    const std::string emulator = EmulatorImpl();
    if (emulator.empty()) {
      return Failure("emulator binary not found",
                     "set ANDROID_SDK_ROOT to your SDK installation");
    }
    const std::string log = LogFile("emulator.log");
    if (proc::SpawnDetached({emulator, "-avd", avds.front(), "-no-boot-anim",
                             "-no-snapshot-save"},
                            log) < 0) {
      return Failure("could not start the emulator", "log: " + log);
    }
    for (int waited = 0; waited < 240000 && serials.empty(); waited += 1000) {
      usleep(1000 * 1000);
      serials = AdbDevicesImpl();
    }
    if (serials.empty()) {
      return Failure("emulator did not come online",
                     "see " + log + " for details");
    }
  }

  const std::string serial = serials.front();
  for (int waited = 0; waited < 240000; waited += 1000) {
    if (DeviceBooted(serial)) return Success("emulator " + serial + " ready");
    usleep(1000 * 1000);
  }
  return Failure("emulator " + serial + " did not finish booting");
}

Outcome EmulatorInstall(const std::string& apk_path,
                        const std::string& package_name) {
  const Outcome ready = EmulatorEnsureDevice();
  if (!ready.ok) return ready;
  std::vector<std::string> command = EmulatorCommand(AdbDevicesImpl().front());
  command.insert(command.end(), {"install", "-r", "-g", apk_path});
  const proc::Result result = proc::Run(command, true, true, 300000);
  const std::string combined = result.Combined();
  if (combined.find("INSTALL_FAILED_CPU_ABI_INCOMPATIBLE") !=
      std::string::npos) {
    return Failure("APK contains native libraries for another CPU architecture",
                   combined);
  }
  if (result.exit_code == 0 &&
      combined.find("Success") != std::string::npos) {
    return Success("installed " + package_name + " on the emulator", combined);
  }
  return Failure("the emulator rejected the APK", combined);
}

Outcome EmulatorInstallMultiple(const std::vector<std::string>& apk_paths,
                                const std::string& package_name) {
  if (apk_paths.empty()) return Failure("no APK files provided");
  if (apk_paths.size() == 1) {
    return EmulatorInstall(apk_paths.front(), package_name);
  }
  const Outcome ready = EmulatorEnsureDevice();
  if (!ready.ok) return ready;
  std::vector<std::string> command = EmulatorCommand(AdbDevicesImpl().front());
  command.insert(command.end(), {"install-multiple", "-r", "-g"});
  command.insert(command.end(), apk_paths.begin(), apk_paths.end());
  const proc::Result result = proc::Run(command, true, true, 300000);
  const std::string combined = result.Combined();
  if (combined.find("INSTALL_FAILED_CPU_ABI_INCOMPATIBLE") !=
      std::string::npos) {
    return Failure("APK contains native libraries for another CPU architecture",
                   combined);
  }
  if (result.exit_code == 0 &&
      combined.find("Success") != std::string::npos) {
    return Success("installed split APK " + package_name + " on the emulator",
                   combined);
  }
  return Failure("the emulator rejected the split APK bundle", combined);
}

Outcome EmulatorLaunch(const std::string& package_name,
                       const std::string& activity) {
  const Outcome ready = EmulatorEnsureDevice();
  if (!ready.ok) return ready;
  const std::string serial = AdbDevicesImpl().front();

  if (!activity.empty()) {
    std::vector<std::string> command = EmulatorCommand(serial);
    command.insert(command.end(),
                   {"shell", "am", "start", "-n",
                    package_name + "/" + activity});
    const proc::Result result = proc::Run(command, true, true, 60000);
    const std::string combined = result.Combined();
    if (result.exit_code == 0 && combined.find("Error") == std::string::npos) {
      return Success("started " + package_name);
    }
  }

  std::vector<std::string> monkey = EmulatorCommand(serial);
  monkey.insert(monkey.end(), {"shell", "monkey", "-p", package_name, "-c",
                               "android.intent.category.LAUNCHER", "1"});
  return FromResult(proc::Run(monkey, true, true, 60000),
                    "started " + package_name,
                    "could not start " + package_name);
}

Outcome EmulatorStop(const std::string& package_name) {
  const std::vector<std::string> devices = AdbDevicesImpl();
  std::vector<std::string> command =
      EmulatorCommand(devices.empty() ? std::string() : devices.front());
  command.insert(command.end(), {"shell", "am", "force-stop", package_name});
  return FromResult(proc::Run(command, true, true, 60000),
                    "stopped " + package_name,
                    "could not stop " + package_name);
}

Outcome EmulatorUninstall(const std::string& package_name) {
  const std::vector<std::string> devices = AdbDevicesImpl();
  std::vector<std::string> command =
      EmulatorCommand(devices.empty() ? std::string() : devices.front());
  command.insert(command.end(), {"uninstall", package_name});
  return FromResult(proc::Run(command, true, true, 120000),
                    "removed " + package_name,
                    "could not remove " + package_name);
}

Outcome EmulatorList(std::vector<std::string>* out) {
  const std::vector<std::string> devices = AdbDevicesImpl();
  std::vector<std::string> command =
      EmulatorCommand(devices.empty() ? std::string() : devices.front());
  command.insert(command.end(), {"shell", "pm", "list", "packages", "-3"});
  const proc::Result result = proc::Run(command, true, true, 60000);
  if (result.exit_code != 0) {
    return FromResult(result, std::string(), "could not list emulator packages");
  }
  std::istringstream stream(result.out);
  std::string line;
  while (std::getline(stream, line)) {
    const std::string entry = Trim(line);
    if (entry.rfind("package:", 0) == 0) out->push_back(entry.substr(8));
  }
  return Success("listed " + std::to_string(out->size()) + " package(s)");
}

// --------------------------------------------------------------------------
// Anbox (legacy container) — best effort, the CLI surface is narrow.
// --------------------------------------------------------------------------
Outcome AnboxInstall(const std::string& apk_path,
                     const std::string& package_name) {
  return FromResult(
      proc::Run({"anbox", "app", "install", apk_path}, true, true, 300000),
      "installed " + package_name + " into Anbox",
      "Anbox rejected the APK");
}

Outcome AnboxLaunch(const std::string& package_name,
                    const std::string& activity) {
  if (activity.empty()) {
    return Failure(
        "Anbox needs an explicit activity",
        "run: alinux launch " + package_name + " --activity <Class>");
  }
  return FromResult(proc::Run({"anbox", "launch", "--package=" + package_name,
                               "--component=" + package_name + "/" + activity},
                              true, true, 60000),
                    "started " + package_name,
                    "could not start " + package_name);
}

Outcome AnboxStop(const std::string& package_name) {
  return FromResult(proc::Run({"anbox", "shell", "am", "force-stop",
                               package_name}, true, true, 60000),
                    "stopped " + package_name,
                    "could not stop " + package_name);
}

Outcome AnboxUninstall(const std::string& package_name) {
  return FromResult(
      proc::Run({"anbox", "app", "remove", package_name}, true, true, 120000),
      "removed " + package_name, "could not remove " + package_name);
}

Outcome AnboxList(std::vector<std::string>* out) {
  const proc::Result result = proc::Run(
      {"anbox", "shell", "pm", "list", "packages", "-3"}, true, true, 60000);
  if (result.exit_code != 0) {
    return FromResult(result, std::string(), "could not list Anbox packages");
  }
  std::istringstream stream(result.out);
  std::string line;
  while (std::getline(stream, line)) {
    const std::string entry = Trim(line);
    if (entry.rfind("package:", 0) == 0) out->push_back(entry.substr(8));
  }
  return Success("listed " + std::to_string(out->size()) + " package(s)");
}

// --------------------------------------------------------------------------
// Native in-tree container (experimental; no ART yet)
// --------------------------------------------------------------------------

std::string NativeRootfs() {
  if (const char* env = getenv("ALINUX_ROOTFS")) {
    if (*env) return env;
  }
  return "/var/lib/alinux/rootfs";
}

bool NativeRuntimePresent() {
  return FileExists(NativeRootfs() + "/system/bin/app_process");
}

Outcome NativeUnavailable() {
  return Failure(
      "the in-tree native runtime cannot execute apps yet",
      "It provides namespaces, binder and APK handling only; there is no "
      "Android application runtime in this repository. Use the Waydroid "
      "backend for running apps.");
}


Status BuildWaydroidStatus() {
  Status status;
  status.kind = Kind::kWaydroid;
  status.id = "waydroid";
  status.display_name = "Waydroid";
  std::string path;
  status.installed = proc::Which("waydroid", &path);
  if (!status.installed) {
    status.detail = "not installed";
    status.remediation = "sudo apt install waydroid && sudo waydroid init";
    return status;
  }
  const proc::Result version =
      proc::Run({"waydroid", "--version"}, true, true, 15000);
  std::string version_text = Trim(version.out);
  if (version_text.empty()) version_text = Trim(version.err);
  status.version = LastLines(version_text, 1);

  const ContainerStatus live = QueryWaydroidStatus();
  status.ready = live.session_running && live.container_running;
  if (status.ready) {
    status.detail = "Android container running";
  } else if (live.container_running) {
    status.detail = "container running, session stopped";
    status.remediation = "alinux session start";
  } else {
    status.detail = "installed but stopped";
    status.remediation = "alinux setup";
  }
  return status;
}

Status BuildEmulatorStatus() {
  Status status;
  status.kind = Kind::kEmulator;
  status.id = "emulator";
  status.display_name = "Android SDK emulator";
  const std::string adb = AdbImpl();
  status.installed = !adb.empty();
  if (!status.installed) {
    status.detail = "adb not found";
    status.remediation =
        "install Android SDK platform-tools or set ANDROID_SDK_ROOT";
    return status;
  }
  const std::vector<std::string> devices = AdbDevicesImpl();
  const std::vector<std::string> avds = ListAvds();
  status.ready = !devices.empty() && DeviceBooted(devices.front());
  if (status.ready) {
    status.detail = "device " + devices.front() + " booted";
  } else if (!devices.empty()) {
    status.detail = "device " + devices.front() + " still booting";
    status.remediation = "wait a moment, then retry";
  } else if (!avds.empty()) {
    status.detail = "AVD '" + avds.front() + "' available, not started";
    status.remediation = "alinux session start --backend emulator";
  } else {
    status.detail = "adb present, but no device or AVD";
    status.remediation =
        "create an AVD in Android Studio (Device Manager)";
  }
  return status;
}

Status BuildAnboxStatus() {
  Status status;
  status.kind = Kind::kAnbox;
  status.id = "anbox";
  status.display_name = "Anbox";
  std::string path;
  status.installed = proc::Which("anbox", &path);
  if (!status.installed) {
    status.detail = "not installed";
    status.remediation = "Anbox is deprecated; prefer Waydroid";
  } else {
    status.detail = "installed";
    status.ready = proc::IsProcessRunning("anbox");
    if (!status.ready) status.remediation = "alinux session start --backend anbox";
  }
  return status;
}

Status BuildNativeStatus() {
  Status status;
  status.kind = Kind::kNative;
  status.id = "native";
  status.display_name = "alinux native container (experimental)";
  status.installed = NativeRuntimePresent();
  status.ready = false;
  status.detail = status.installed
                      ? "rootfs present, no Android runtime inside it"
                      : "no Android rootfs at " + NativeRootfs();
  status.remediation =
      "not usable for apps yet; namespaces + binder + APK handling only";
  return status;
}

}  // namespace

const char* Id(Kind kind) {
  switch (kind) {
    case Kind::kWaydroid: return "waydroid";
    case Kind::kAnbox: return "anbox";
    case Kind::kEmulator: return "emulator";
    case Kind::kNative: return "native";
    default: return "none";
  }
}

const char* DisplayName(Kind kind) {
  switch (kind) {
    case Kind::kWaydroid: return "Waydroid (Android container)";
    case Kind::kAnbox: return "Anbox (legacy container)";
    case Kind::kEmulator: return "Android SDK emulator";
    case Kind::kNative: return "alinux native container (experimental)";
    default: return "none";
  }
}

Kind FromId(const std::string& id) {
  if (id == "waydroid") return Kind::kWaydroid;
  if (id == "anbox") return Kind::kAnbox;
  if (id == "emulator" || id == "adb") return Kind::kEmulator;
  if (id == "native") return Kind::kNative;
  return Kind::kNone;
}

std::vector<Kind> AllKinds() {
  return {Kind::kWaydroid, Kind::kEmulator, Kind::kAnbox, Kind::kNative};
}

std::vector<Status> DetectAll() {
  return {BuildWaydroidStatus(), BuildEmulatorStatus(), BuildAnboxStatus(),
          BuildNativeStatus()};
}

Status Detect(Kind kind) {
  switch (kind) {
    case Kind::kWaydroid: return BuildWaydroidStatus();
    case Kind::kEmulator: return BuildEmulatorStatus();
    case Kind::kAnbox: return BuildAnboxStatus();
    case Kind::kNative: return BuildNativeStatus();
    default: {
      Status status;
      status.detail = "unknown backend";
      return status;
    }
  }
}

Kind AutoSelect() {
  for (const auto& status : DetectAll()) {
    if (status.ready) return status.kind;
  }
  return Kind::kNone;
}

Outcome EnsureSession(Kind kind) {
  switch (kind) {
    case Kind::kWaydroid:
      return WaydroidEnsureSession();
    case Kind::kEmulator:
      return EmulatorEnsureDevice();
    case Kind::kAnbox:
      return proc::IsProcessRunning("anbox")
                 ? Success("anbox session running")
                 : Failure("anbox session is not running",
                           "run: anbox session-manager");
    case Kind::kNative:
      return NativeUnavailable();
    default:
      return Failure("no Android runtime available",
                     "run 'alinux doctor' to see what is missing");
  }
}

Outcome Install(Kind kind, const std::string& apk_path,
                const package::ApkInfo& info) {
  switch (kind) {
    case Kind::kWaydroid: return WaydroidInstall(apk_path, info.package_name);
    case Kind::kEmulator: return EmulatorInstall(apk_path, info.package_name);
    case Kind::kAnbox: return AnboxInstall(apk_path, info.package_name);
    case Kind::kNative: return NativeUnavailable();
    default:
      return Failure("no Android runtime available",
                     "run 'alinux doctor' to see what is missing");
  }
}

Outcome InstallMultiple(Kind kind, const std::vector<std::string>& apk_paths,
                        const package::ApkInfo& info) {
  if (apk_paths.size() == 1) {
    return Install(kind, apk_paths.front(), info);
  }
  switch (kind) {
    case Kind::kWaydroid:
      return WaydroidInstallMultiple(apk_paths, info.package_name);
    case Kind::kEmulator:
      return EmulatorInstallMultiple(apk_paths, info.package_name);
    case Kind::kAnbox:
      return Failure("Anbox does not support split APK installs");
    case Kind::kNative:
      return NativeUnavailable();
    default:
      return Failure("no Android runtime available",
                     "run 'alinux doctor' to see what is missing");
  }
}

Outcome Launch(Kind kind, const std::string& package_name,
               const std::string& activity) {
  switch (kind) {
    case Kind::kWaydroid: return WaydroidLaunch(package_name, activity);
    case Kind::kEmulator: return EmulatorLaunch(package_name, activity);
    case Kind::kAnbox: return AnboxLaunch(package_name, activity);
    case Kind::kNative: return NativeUnavailable();
    default:
      return Failure("no Android runtime available",
                     "run 'alinux doctor' to see what is missing");
  }
}

Outcome Stop(Kind kind, const std::string& package_name) {
  switch (kind) {
    case Kind::kWaydroid: return WaydroidStop(package_name);
    case Kind::kEmulator: return EmulatorStop(package_name);
    case Kind::kAnbox: return AnboxStop(package_name);
    default: return NativeUnavailable();
  }
}

Outcome Uninstall(Kind kind, const std::string& package_name) {
  switch (kind) {
    case Kind::kWaydroid: return WaydroidUninstall(package_name);
    case Kind::kEmulator: return EmulatorUninstall(package_name);
    case Kind::kAnbox: return AnboxUninstall(package_name);
    default: return NativeUnavailable();
  }
}

Outcome ListPackages(Kind kind, std::vector<std::string>& out) {
  out.clear();
  switch (kind) {
    case Kind::kWaydroid: return WaydroidList(&out);
    case Kind::kEmulator: return EmulatorList(&out);
    case Kind::kAnbox: return AnboxList(&out);
    default:
      return Failure("no Android runtime available",
                     "run 'alinux doctor' to see what is missing");
  }
}

Outcome SessionStart(Kind kind) {
  if (kind == Kind::kNone) kind = AutoSelect();
  switch (kind) {
    case Kind::kWaydroid: {
      const Outcome outcome = WaydroidEnsureSession();
      if (outcome.ok) {
        return Success(
            "Waydroid session ready (the Android UI appears on first launch)");
      }
      return outcome;
    }
    case Kind::kEmulator:
      return EmulatorEnsureDevice();
    case Kind::kAnbox: {
      const std::string log = LogFile("anbox-session.log");
      if (proc::SpawnDetached({"anbox", "session-manager"}, log) < 0) {
        return Failure("could not start the Anbox session manager",
                       "log: " + log);
      }
      return Success("Anbox session manager started");
    }
    case Kind::kNative:
      return NativeUnavailable();
    default:
      return Failure("no Android runtime available",
                     "run 'alinux setup' to install one");
  }
}

Outcome SessionStop(Kind kind) {
  if (kind == Kind::kNone) kind = AutoSelect();
  switch (kind) {
    case Kind::kWaydroid:
      return FromResult(
          proc::Run({"waydroid", "session", "stop"}, true, true, 60000),
          "Waydroid session stopped", "could not stop the Waydroid session");
    case Kind::kEmulator: {
      const std::vector<std::string> devices = AdbDevicesImpl();
      if (devices.empty()) return Success("no emulator device running");
      std::vector<std::string> command = EmulatorCommand(devices.front());
      command.insert(command.end(), {"emu", "kill"});
      return FromResult(proc::Run(command, true, true, 30000),
                        "emulator shut down", "could not stop the emulator");
    }
    case Kind::kAnbox:
      return FromResult(
          proc::Run({"pkill", "-f", "anbox session-manager"}, true, true, 15000),
          "Anbox session manager stopped",
          "could not stop the Anbox session manager");
    default:
      return Success("nothing to stop");
  }
}

Outcome ShowUi(Kind kind) {
  if (kind == Kind::kNone) kind = AutoSelect();
  if (kind == Kind::kWaydroid) {
    const Outcome session = WaydroidEnsureSession();
    if (!session.ok) return session;
    const std::string log = LogFile("waydroid-ui.log");
    if (proc::SpawnDetached({"waydroid", "show-full-ui"}, log) < 0) {
      return Failure("could not open the Android home screen", "log: " + log);
    }
    return Success("opened the Android home screen in a window");
  }
  if (kind == Kind::kEmulator) {
    const Outcome ready = EmulatorEnsureDevice();
    if (!ready.ok) return ready;
    return Success("the emulator window is already showing Android");
  }
  if (kind == Kind::kAnbox) return SessionStart(Kind::kAnbox);
  return Failure("no Android runtime available",
                 "run 'alinux setup' to install one");
}

namespace {

struct SetupStep {
  std::string title;
  std::vector<std::string> argv;
  bool needed = false;
  bool optional = false;
};

bool HasBinder() {
  const std::string filesystems = ReadFile("/proc/filesystems");
  if (filesystems.find("binder") != std::string::npos) return true;
  return FileExists("/dev/binder") || FileExists("/dev/binderfs");
}

std::vector<SetupStep> WaydroidSetupPlan() {
  std::vector<SetupStep> steps;
  std::string waydroid_path;
  const bool has_waydroid = proc::Which("waydroid", &waydroid_path);

  steps.push_back({"load the binder kernel module",
                   {"sudo", "modprobe", "binder_linux"}, !HasBinder(), true});
  steps.push_back({"install the waydroid package",
                   {"sudo", "apt-get", "install", "-y", "waydroid"},
                   !has_waydroid, false});
  steps.push_back(
      {"download the Android system image (~700 MiB)",
       {"sudo", "waydroid", "init"},
       !FileExists("/var/lib/waydroid/images/system.img"), false});
  steps.push_back({"enable the Waydroid container service",
                   {"sudo", "systemctl", "enable", "--now",
                    "waydroid-container"},
                   true, true});
  return steps;
}

}  // namespace

Outcome Setup(Kind kind, bool execute) {
  if (kind == Kind::kNone) kind = Kind::kWaydroid;

  if (kind == Kind::kEmulator) {
    const Status status = BuildEmulatorStatus();
    return Failure("the emulator backend needs no provisioning",
                   status.detail + "\n" + status.remediation);
  }
  if (kind != Kind::kWaydroid) {
    return Failure("no automatic setup for this backend",
                   std::string("backend: ") + DisplayName(kind));
  }

  const std::vector<SetupStep> steps = WaydroidSetupPlan();
  std::string report;

  for (const auto& step : steps) {
    if (!step.needed) {
      report += "[skip] " + step.title + " (already done)\n";
      continue;
    }
    std::string command_line;
    for (const auto& part : step.argv) {
      if (!command_line.empty()) command_line += " ";
      command_line += part;
    }
    std::cout << "[alinux] " << step.title << "\n  $ " << command_line
              << std::endl;
    if (!execute) {
      report += "[plan] " + command_line + "\n";
      continue;
    }
    // Streamed to the terminal so sudo can prompt for a password.
    const proc::Result result = proc::Run(step.argv, false, false, 0);
    if (result.exit_code != 0) {
      if (step.optional) {
        std::cout << "[alinux] warning: step failed, continuing" << std::endl;
        report += "[warn] " + command_line + "\n";
        continue;
      }
      report += "[fail] " + command_line + "\n";
      return Failure("setup step failed: " + step.title, report);
    }
    report += "[ok]   " + command_line + "\n";
  }

  if (!execute) {
    return Success("plan only; run 'alinux setup --yes' to apply", report);
  }

  const Outcome session = WaydroidEnsureSession();
  report += session.ok ? "[ok]   waydroid session start\n"
                       : "[warn] waydroid session start\n";
  if (!session.ok) {
    return Failure("Waydroid installed but the session did not start",
                   report + session.message + "\n" + session.output +
                       "\nTry logging out and back in, then: alinux session "
                       "start");
  }
  return Success("Waydroid is ready; install apps with 'alinux install'",
                 report);
}

std::string FindAndroidSdk() { return SdkRootImpl(); }
std::string FindAdb() { return AdbImpl(); }
std::string FindEmulator() { return EmulatorImpl(); }

std::vector<std::string> ListAvds() {
  std::vector<std::string> avds;
  const std::string emulator = EmulatorImpl();
  if (emulator.empty()) return avds;
  const proc::Result result =
      proc::Run({emulator, "-list-avds"}, true, true, 60000);
  std::istringstream stream(result.out);
  std::string line;
  while (std::getline(stream, line)) {
    const std::string entry = Trim(line);
    if (!entry.empty() && entry[0] != '#') avds.push_back(entry);
  }
  return avds;
}
}  // namespace backends
}  // namespace alinux
