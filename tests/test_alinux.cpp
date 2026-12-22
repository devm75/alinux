// Unit tests for the alinux APK reader and install registry.
//
// The manifest test builds a real binary XML document in memory, so the parser
// is verified even when no APK is available on the machine.

#include "alinux/package.h"
#include "alinux/registry.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL: " << what << "\n";
  }
}

void CheckEqual(const std::string& actual, const std::string& expected,
                const std::string& what) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::cerr << "FAIL: " << what << "\n  expected: '" << expected
              << "'\n  actual:   '" << actual << "'\n";
  }
}

void Put16(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFF));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void Put32(std::vector<uint8_t>& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFF));
  }
}

void Patch32(std::vector<uint8_t>& out, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out[at + static_cast<size_t>(i)] =
        static_cast<uint8_t>((value >> (8 * i)) & 0xFF);
  }
}

// ResStringPool chunk with UTF-16 entries.
std::vector<uint8_t> BuildStringPool(const std::vector<std::string>& strings) {
  std::vector<uint8_t> pool;
  const uint32_t count = static_cast<uint32_t>(strings.size());
  const uint32_t header = 28;
  const uint32_t offsets_size = count * 4;
  uint32_t data_size = 0;
  for (const auto& text : strings) {
    data_size += 2 + static_cast<uint32_t>(text.size()) * 2 + 2;
  }
  const uint32_t strings_start = header + offsets_size;

  Put16(pool, 0x0001);  // RES_STRING_POOL_TYPE
  Put16(pool, 28);      // header size
  Put32(pool, strings_start + data_size);
  Put32(pool, count);
  Put32(pool, 0);  // style count
  Put32(pool, 0);  // flags: UTF-16
  Put32(pool, strings_start);
  Put32(pool, 0);  // styles start

  uint32_t offset = 0;
  for (const auto& text : strings) {
    Put32(pool, offset);
    offset += 2 + static_cast<uint32_t>(text.size()) * 2 + 2;
  }
  for (const auto& text : strings) {
    Put16(pool, static_cast<uint16_t>(text.size()));
    for (char c : text) Put16(pool, static_cast<uint8_t>(c));
    Put16(pool, 0);
  }
  return pool;
}

struct AttrSpec {
  uint32_t name;
  uint8_t type;
  uint32_t data;
};

std::vector<uint8_t> StartElement(uint32_t name,
                                  const std::vector<AttrSpec>& attrs) {
  std::vector<uint8_t> chunk;
  const uint32_t size = 16 + 20 + 20 * static_cast<uint32_t>(attrs.size());
  Put16(chunk, 0x0102);  // RES_XML_START_ELEMENT_TYPE
  Put16(chunk, 16);      // node header size
  Put32(chunk, size);
  Put32(chunk, 0);           // line number
  Put32(chunk, 0xFFFFFFFF);  // comment
  Put32(chunk, 0xFFFFFFFF);  // namespace
  Put32(chunk, name);
  Put16(chunk, 20);  // attributeStart
  Put16(chunk, 20);  // attributeSize
  Put16(chunk, static_cast<uint16_t>(attrs.size()));
  Put16(chunk, 0);  // idIndex
  Put16(chunk, 0);  // classIndex
  Put16(chunk, 0);  // styleIndex
  for (const auto& attr : attrs) {
    Put32(chunk, 0xFFFFFFFF);  // namespace
    Put32(chunk, attr.name);
    Put32(chunk, 0xFFFFFFFF);  // raw value index
    Put16(chunk, 8);           // value size
    chunk.push_back(0);        // res0
    chunk.push_back(attr.type);
    Put32(chunk, attr.data);
  }
  return chunk;
}

std::vector<uint8_t> EndElement(uint32_t name) {
  std::vector<uint8_t> chunk;
  Put16(chunk, 0x0103);  // RES_XML_END_ELEMENT_TYPE
  Put16(chunk, 16);
  Put32(chunk, 24);
  Put32(chunk, 0);
  Put32(chunk, 0xFFFFFFFF);
  Put32(chunk, 0xFFFFFFFF);
  Put32(chunk, name);
  return chunk;
}

std::vector<uint8_t> BuildManifest() {
  // String pool indices are used by the element/attribute records below.
  const std::vector<std::string> strings = {
      "manifest",                           // 0
      "package",                            // 1
      "com.example.demo",                   // 2
      "versionCode",                        // 3
      "versionName",                        // 4
      "1.2.3",                              // 5
      "uses-sdk",                           // 6
      "minSdkVersion",                      // 7
      "targetSdkVersion",                   // 8
      "application",                        // 9
      "label",                              // 10
      "Demo App",                           // 11
      "activity",                           // 12
      "name",                               // 13
      ".Main",                              // 14
      "intent-filter",                      // 15
      "action",                             // 16
      "android.intent.action.MAIN",         // 17
      "category",                           // 18
      "android.intent.category.LAUNCHER",   // 19
      "uses-permission",                    // 20
      "android.permission.INTERNET"};       // 21

  std::vector<uint8_t> document;
  Put16(document, 0x0003);  // RES_XML_TYPE
  Put16(document, 8);       // header size
  Put32(document, 0);       // total size, patched below

  const std::vector<uint8_t> pool = BuildStringPool(strings);
  document.insert(document.end(), pool.begin(), pool.end());

  auto append = [&document](const std::vector<uint8_t>& chunk) {
    document.insert(document.end(), chunk.begin(), chunk.end());
  };

  append(StartElement(0, {{1, 0x03, 2}, {3, 0x10, 42}, {4, 0x03, 5}}));
  append(StartElement(6, {{7, 0x10, 21}, {8, 0x10, 34}}));
  append(EndElement(6));
  append(StartElement(20, {{13, 0x03, 21}}));
  append(EndElement(20));
  append(StartElement(9, {{10, 0x03, 11}}));
  append(StartElement(12, {{13, 0x03, 14}}));
  append(StartElement(15, {}));
  append(StartElement(16, {{13, 0x03, 17}}));
  append(EndElement(16));
  append(StartElement(18, {{13, 0x03, 19}}));
  append(EndElement(18));
  append(EndElement(15));
  append(EndElement(12));
  append(EndElement(9));
  append(EndElement(0));

  Patch32(document, 4, static_cast<uint32_t>(document.size()));
  return document;
}

void TestManifestParsing() {
  const std::vector<uint8_t> document = BuildManifest();
  alinux::package::ApkInfo info;
  std::string error;
  const bool ok = alinux::package::ParseManifestBytes(document, info, error);
  Check(ok, "binary manifest parses (" + error + ")");
  if (!ok) return;

  CheckEqual(info.package_name, "com.example.demo", "package name");
  CheckEqual(info.version_code, "42", "version code");
  CheckEqual(info.version_name, "1.2.3", "version name");
  Check(info.min_sdk == 21, "minSdkVersion == 21");
  Check(info.target_sdk == 34, "targetSdkVersion == 34");
  CheckEqual(info.label, "Demo App", "application label");
  CheckEqual(info.launchable_activity, ".Main", "launcher activity");
  Check(info.activities.size() == 1, "one activity recorded");
  Check(info.uses_permissions.size() == 1, "one permission recorded");
  if (info.uses_permissions.size() == 1) {
    CheckEqual(info.uses_permissions[0], "android.permission.INTERNET",
               "permission name");
  }
  Check(alinux::package::DescribeApk(info).find("com.example.demo") !=
            std::string::npos,
        "describe mentions the package");
}

void TestMalformedInput() {
  std::vector<uint8_t> junk = {0x11, 0x22, 0x33, 0x44, 0x55,
                               0x66, 0x77, 0x88, 0x99, 0xAA};
  alinux::package::ApkInfo info;
  std::string error;
  Check(!alinux::package::ParseManifestBytes(junk, info, error),
        "junk bytes are rejected");
  Check(!error.empty(), "rejection carries a reason");

  std::vector<uint8_t> empty;
  Check(!alinux::package::ParseManifestBytes(empty, info, error),
        "empty document is rejected");
}

void TestRegistry() {
  const std::string dir = "/tmp/alinux-test-state-" + std::to_string(getpid());
  setenv("ALINUX_STATE_DIR", dir.c_str(), 1);

  alinux::registry::Entry entry;
  entry.package_name = "com.example.demo";
  entry.label = "Demo";
  entry.activity = ".Main";
  entry.backend = "waydroid";
  entry.version_name = "1.0";
  entry.fingerprint = 12345;

  Check(alinux::registry::Upsert(entry), "registry upsert");

  alinux::registry::Entry loaded;
  Check(alinux::registry::Find("com.example.demo", &loaded), "registry find");
  CheckEqual(loaded.label, "Demo", "registry label");
  CheckEqual(loaded.activity, ".Main", "registry activity");
  Check(loaded.fingerprint == 12345, "registry fingerprint");
  Check(loaded.installed_at > 0, "install time recorded");

  Check(alinux::registry::RecordLaunch("com.example.demo"), "record launch");
  Check(alinux::registry::Find("com.example.demo", &loaded), "reload entry");
  Check(loaded.last_launch > 0, "launch time recorded");

  // Values with tabs/newlines must not corrupt neighbouring rows.
  alinux::registry::Entry odd;
  odd.package_name = "com.example.odd";
  odd.label = "bad\tlabel\nwith newline";
  Check(alinux::registry::Upsert(odd), "upsert with odd label");
  Check(alinux::registry::Find("com.example.odd", &loaded),
        "odd entry survives a reload");
  CheckEqual(loaded.label, "bad label with newline", "label sanitised");

  Check(alinux::registry::Remove("com.example.demo"), "registry remove");
  Check(!alinux::registry::Find("com.example.demo", &loaded),
        "removed entry is gone");
}

void TestRealApk(const std::string& path) {
  const alinux::package::ApkInfo info = alinux::package::ParseApk(path);
  Check(!info.package_name.empty(), "package name parsed from " + path);
  if (info.package_name.empty()) return;
  Check(!info.launchable_activity.empty(),
        "launcher activity found in " + path);
  Check(info.apk_size > 0, "file size recorded");
  Check(info.fingerprint != 0, "fingerprint computed");
  std::cout << "  parsed " << info.package_name << " ("
            << info.launchable_activity << ", " << info.activities.size()
            << " activities)\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::cout << "alinux unit tests\n";

  TestManifestParsing();
  TestMalformedInput();
  TestRegistry();

  const char* apk = argc > 1 ? argv[1] : getenv("ALINUX_TEST_APK");
  if (apk && *apk) {
    TestRealApk(apk);
  }

  std::cout << g_checks << " checks, " << g_failures << " failure(s)\n";
  return g_failures == 0 ? 0 : 1;
}
