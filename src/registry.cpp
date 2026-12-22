#include "alinux/registry.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace alinux {
namespace registry {
namespace {

constexpr const char* kHeader = "# alinux registry v1";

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

// Tabs and newlines would break the record format.
std::string Clean(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    out.push_back((c == '\t' || c == '\n' || c == '\r') ? ' ' : c);
  }
  return out;
}

std::vector<std::string> Split(const std::string& line) {
  std::vector<std::string> fields;
  size_t start = 0;
  for (;;) {
    size_t tab = line.find('\t', start);
    if (tab == std::string::npos) {
      fields.push_back(line.substr(start));
      break;
    }
    fields.push_back(line.substr(start, tab - start));
    start = tab + 1;
  }
  return fields;
}

std::string Field(const std::vector<std::string>& fields, size_t index) {
  return index < fields.size() ? fields[index] : std::string();
}

uint64_t ToU64(const std::string& text) {
  if (text.empty()) return 0;
  errno = 0;
  unsigned long long value = strtoull(text.c_str(), nullptr, 10);
  return errno == 0 ? static_cast<uint64_t>(value) : 0;
}

bool WriteAll(const std::vector<Entry>& entries) {
  const std::string path = RegistryPath();
  const std::string temp = path + ".tmp";
  {
    std::ofstream out(temp, std::ios::trunc);
    if (!out) return false;
    out << kHeader << "\n";
    for (const auto& entry : entries) {
      out << Clean(entry.package_name) << '\t' << Clean(entry.version_name)
          << '\t' << Clean(entry.version_code) << '\t' << Clean(entry.label)
          << '\t' << Clean(entry.activity) << '\t' << Clean(entry.backend)
          << '\t' << Clean(entry.apk_path) << '\t' << entry.fingerprint << '\t'
          << entry.installed_at << '\t' << entry.last_launch << "\n";
    }
    if (!out.good()) return false;
  }
  // Atomic replace keeps the registry readable if we are interrupted.
  return rename(temp.c_str(), path.c_str()) == 0;
}

}  // namespace

std::string StateDir() {
  if (const char* override_dir = getenv("ALINUX_STATE_DIR")) {
    if (*override_dir) return override_dir;
  }
  if (const char* xdg = getenv("XDG_DATA_HOME")) {
    if (*xdg) return std::string(xdg) + "/alinux";
  }
  const char* home = getenv("HOME");
  if (home && *home) return std::string(home) + "/.local/share/alinux";
  return "/tmp/alinux-state";
}

std::string RegistryPath() { return StateDir() + "/packages.tsv"; }

bool Load(std::vector<Entry>* out) {
  out->clear();
  std::ifstream in(RegistryPath());
  if (!in) return true;  // No registry yet is not an error.
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const std::vector<std::string> fields = Split(line);
    if (fields.empty() || Field(fields, 0).empty()) continue;
    Entry entry;
    entry.package_name = Field(fields, 0);
    entry.version_name = Field(fields, 1);
    entry.version_code = Field(fields, 2);
    entry.label = Field(fields, 3);
    entry.activity = Field(fields, 4);
    entry.backend = Field(fields, 5);
    entry.apk_path = Field(fields, 6);
    entry.fingerprint = ToU64(Field(fields, 7));
    entry.installed_at = static_cast<int64_t>(ToU64(Field(fields, 8)));
    entry.last_launch = static_cast<int64_t>(ToU64(Field(fields, 9)));
    out->push_back(std::move(entry));
  }
  return true;
}

bool Find(const std::string& package_name, Entry* out) {
  std::vector<Entry> entries;
  Load(&entries);
  for (const auto& entry : entries) {
    if (entry.package_name == package_name) {
      if (out) *out = entry;
      return true;
    }
  }
  return false;
}

bool Upsert(const Entry& entry) {
  if (entry.package_name.empty()) return false;
  if (!MakeDirs(StateDir())) return false;

  std::vector<Entry> entries;
  Load(&entries);
  bool replaced = false;
  for (auto& existing : entries) {
    if (existing.package_name == entry.package_name) {
      const int64_t last_launch = existing.last_launch;
      const int64_t installed_at =
          entry.installed_at ? entry.installed_at : existing.installed_at;
      existing = entry;
      existing.installed_at = installed_at ? installed_at : std::time(nullptr);
      existing.last_launch = entry.last_launch ? entry.last_launch : last_launch;
      replaced = true;
      break;
    }
  }
  if (!replaced) {
    Entry copy = entry;
    if (copy.installed_at == 0) copy.installed_at = std::time(nullptr);
    entries.push_back(copy);
  }
  return WriteAll(entries);
}

bool Remove(const std::string& package_name) {
  std::vector<Entry> entries;
  Load(&entries);
  std::vector<Entry> kept;
  kept.reserve(entries.size());
  for (const auto& entry : entries) {
    if (entry.package_name != package_name) kept.push_back(entry);
  }
  if (kept.size() == entries.size()) return false;
  return WriteAll(kept);
}

bool RecordLaunch(const std::string& package_name) {
  Entry entry;
  if (!Find(package_name, &entry)) return false;
  entry.last_launch = std::time(nullptr);
  return Upsert(entry);
}

}  // namespace registry
}  // namespace alinux
