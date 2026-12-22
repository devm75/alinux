#include "alinux/desktop.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace alinux {
namespace desktop {
namespace {

bool MakeDirs(const std::string& path) {
  if (path.empty()) return false;
  std::string current;
  for (size_t i = 0; i < path.size(); ++i) {
    current.push_back(path[i]);
    if (path[i] != '/' && i + 1 != path.size()) continue;
    if (current == "/") continue;
    if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) return false;
  }
  return true;
}

std::string DataHome() {
  if (const char* xdg = getenv("XDG_DATA_HOME")) {
    if (*xdg) return xdg;
  }
  const char* home = getenv("HOME");
  if (home && *home) return std::string(home) + "/.local/share";
  return "/tmp/alinux-data";
}

// Keep desktop filenames strictly safe.
std::string SafeFileStem(const std::string& package_name) {
  std::string out;
  out.reserve(package_name.size());
  for (char c : package_name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    out.push_back(ok ? c : '_');
  }
  return out;
}

// Escape desktop entry string values (strip control characters).
std::string CleanDesktopValue(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    if (c == '\n' || c == '\r' || c == '\t') {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string FileExtension(const std::string& path) {
  const size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return ".png";
  std::string ext = path.substr(dot);
  for (char& c : ext) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  if (ext == ".png" || ext == ".webp" || ext == ".jpg" || ext == ".jpeg") {
    return ext;
  }
  return ".png";
}

std::string FindExistingIcon(const std::string& package_name) {
  const std::string stem = IconsDir() + "/" + SafeFileStem(package_name);
  const char* exts[] = {".png", ".webp", ".jpg", ".jpeg"};
  for (const char* ext : exts) {
    const std::string candidate = stem + ext;
    struct stat st;
    if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      return candidate;
    }
  }
  return std::string();
}

std::string ExtractIcon(const package::ApkInfo& info,
                        const std::string& apk_path) {
  if (apk_path.empty() || info.icon_entry.empty()) return std::string();
  const std::string dir = IconsDir();
  if (!MakeDirs(dir)) return std::string();
  const std::string dest =
      dir + "/" + SafeFileStem(info.package_name) +
      FileExtension(info.icon_entry);
  if (package::ExtractEntry(apk_path, info.icon_entry, dest)) {
    return dest;
  }
  return std::string();
}

bool WriteDesktopFile(const std::string& package_name,
                      const std::string& label, const std::string& icon_path,
                      std::string* out_desktop_path, std::string* out_error) {
  const std::string dir = ApplicationsDir();
  if (!MakeDirs(dir)) {
    if (out_error) *out_error = "cannot create " + dir + ": " + strerror(errno);
    return false;
  }

  const std::string path = DesktopFilePath(package_name);
  const std::string temp = path + ".tmp";
  {
    std::ofstream out(temp, std::ios::trunc);
    if (!out) {
      if (out_error) *out_error = "cannot write " + temp;
      return false;
    }
    const std::string display_name =
        CleanDesktopValue(label.empty() ? package_name : label);
    const std::string safe_pkg = SafeFileStem(package_name);
    out << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Version=1.0\n"
        << "Name=" << display_name << "\n"
        << "Comment=Android app (" << CleanDesktopValue(package_name)
        << ") managed by alinux\n"
        << "Exec=alinux launch " << safe_pkg << "\n"
        << "TryExec=alinux\n"
        << "Icon=" << (icon_path.empty() ? "application-x-executable" : icon_path)
        << "\n"
        << "Terminal=false\n"
        << "Categories=Utility;\n"
        << "StartupNotify=true\n"
        << "StartupWMClass=waydroid." << safe_pkg << "\n"
        << "X-Alinux-Package=" << CleanDesktopValue(package_name) << "\n";
    if (!out.good()) {
      if (out_error) *out_error = "write failed for " + temp;
      return false;
    }
  }
  if (rename(temp.c_str(), path.c_str()) != 0) {
    ::unlink(temp.c_str());
    if (out_error) *out_error = "cannot move desktop entry into place";
    return false;
  }
  if (out_desktop_path) *out_desktop_path = path;
  return true;
}

}  // namespace

std::string ApplicationsDir() { return DataHome() + "/applications"; }

std::string IconsDir() { return DataHome() + "/icons/alinux"; }

std::string DesktopFilePath(const std::string& package_name) {
  return ApplicationsDir() + "/alinux-" + SafeFileStem(package_name) +
         ".desktop";
}

bool InstallShortcut(const package::ApkInfo& info, const std::string& apk_path,
                     std::string* out_desktop_path, std::string* out_error) {
  if (info.package_name.empty()) {
    if (out_error) *out_error = "empty package name";
    return false;
  }
  std::string icon = ExtractIcon(info, apk_path);
  if (icon.empty()) icon = FindExistingIcon(info.package_name);
  return WriteDesktopFile(info.package_name, info.label, icon, out_desktop_path,
                          out_error);
}

bool InstallShortcutFromEntry(const registry::Entry& entry,
                              std::string* out_desktop_path,
                              std::string* out_error) {
  if (entry.package_name.empty()) {
    if (out_error) *out_error = "empty package name";
    return false;
  }
  std::string icon = FindExistingIcon(entry.package_name);
  if (icon.empty() && !entry.apk_path.empty()) {
    struct stat st;
    if (stat(entry.apk_path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      const package::ApkInfo info = package::ParseApk(entry.apk_path);
      if (!info.package_name.empty()) {
        icon = ExtractIcon(info, entry.apk_path);
      }
    }
  }
  return WriteDesktopFile(entry.package_name, entry.label, icon,
                          out_desktop_path, out_error);
}

bool RemoveShortcut(const std::string& package_name) {
  if (package_name.empty()) return false;
  bool removed = false;
  const std::string desktop_path = DesktopFilePath(package_name);
  if (::unlink(desktop_path.c_str()) == 0) removed = true;

  const std::string stem = IconsDir() + "/" + SafeFileStem(package_name);
  const char* exts[] = {".png", ".webp", ".jpg", ".jpeg"};
  for (const char* ext : exts) {
    if (::unlink((stem + ext).c_str()) == 0) removed = true;
  }
  return removed;
}

}  // namespace desktop
}  // namespace alinux
