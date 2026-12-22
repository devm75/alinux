// Unit tests for the alinux APK reader and install registry.
//
// The manifest test builds a real binary XML document in memory, so the parser
// is verified even when no APK is available on the machine.

#include "alinux/desktop.h"
#include "alinux/package.h"
#include "alinux/registry.h"
#include "arsc.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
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

  ::unlink((dir + "/packages.tsv").c_str());
  ::rmdir(dir.c_str());
}

// Build a UTF-8 ResStringPool chunk.
std::vector<uint8_t> BuildUtf8StringPool(
    const std::vector<std::string>& strings) {
  std::vector<uint8_t> pool;
  const uint32_t count = static_cast<uint32_t>(strings.size());
  const uint32_t header = 28;
  const uint32_t offsets_size = count * 4;
  uint32_t data_size = 0;
  for (const auto& text : strings) {
    data_size += 2 + static_cast<uint32_t>(text.size()) + 1;
  }
  const uint32_t strings_start = header + offsets_size;

  Put16(pool, 0x0001);      // RES_STRING_POOL_TYPE
  Put16(pool, 28);          // header size
  Put32(pool, strings_start + data_size);
  Put32(pool, count);
  Put32(pool, 0);           // style count
  Put32(pool, 0x00000100u); // UTF-8 flag
  Put32(pool, strings_start);
  Put32(pool, 0);

  uint32_t offset = 0;
  for (const auto& text : strings) {
    Put32(pool, offset);
    offset += 2 + static_cast<uint32_t>(text.size()) + 1;
  }
  for (const auto& text : strings) {
    pool.push_back(static_cast<uint8_t>(text.size()));
    pool.push_back(static_cast<uint8_t>(text.size()));
    for (char c : text) pool.push_back(static_cast<uint8_t>(c));
    pool.push_back(0);
  }
  return pool;
}

std::vector<uint8_t> BuildResTypeChunk(uint8_t type_id, uint16_t density,
                                       const char lang[2],
                                       const std::vector<uint32_t>& str_idxs) {
  std::vector<uint8_t> chunk;
  const uint16_t header_size = 20 + 20;  // ResTable_type base + 20-byte config
  const uint32_t offsets_size = static_cast<uint32_t>(str_idxs.size()) * 4;
  const uint32_t entries_start = header_size + offsets_size;
  const uint32_t entries_size = static_cast<uint32_t>(str_idxs.size()) * 16;

  Put16(chunk, 0x0201);  // RES_TABLE_TYPE_TYPE
  Put16(chunk, header_size);
  Put32(chunk, entries_start + entries_size);
  chunk.push_back(type_id);
  chunk.push_back(0);  // flags
  Put16(chunk, 0);     // reserved
  Put32(chunk, static_cast<uint32_t>(str_idxs.size()));
  Put32(chunk, entries_start);

  // ResTable_config (20 bytes)
  Put32(chunk, 20);  // cfg size
  Put32(chunk, 0);   // imsi (mcc/mnc)
  chunk.push_back(static_cast<uint8_t>(lang[0]));
  chunk.push_back(static_cast<uint8_t>(lang[1]));
  chunk.push_back(0);  // country[0]
  chunk.push_back(0);  // country[1]
  chunk.push_back(0);  // orientation (offset 12)
  chunk.push_back(0);  // touchscreen (offset 13)
  Put16(chunk, density);  // density (offset 14)
  Put32(chunk, 0);     // input (offset 16)

  for (size_t i = 0; i < str_idxs.size(); ++i) {
    Put32(chunk, static_cast<uint32_t>(i * 16));
  }
  for (uint32_t idx : str_idxs) {
    // ResTable_entry (8 bytes)
    Put16(chunk, 8);  // size
    Put16(chunk, 0);  // flags
    Put32(chunk, 0);  // key
    // Res_value (8 bytes)
    Put16(chunk, 8);  // size
    chunk.push_back(0);
    chunk.push_back(0x03);  // TYPE_STRING
    Put32(chunk, idx);
  }
  return chunk;
}

void TestArscParsing() {
  const std::vector<std::string> strings = {
      "Real App Name",                          // 0: default locale label
      "Nom Reel",                               // 1: fr locale label
      "res/mipmap-mdpi/ic_launcher.png",        // 2: mdpi icon
      "res/mipmap-xxxhdpi/ic_launcher.png",     // 3: xxxhdpi icon
      "res/mipmap-anydpi/ic_launcher.xml",      // 4: xml adaptive icon
  };

  std::vector<uint8_t> table;
  Put16(table, 0x0002);  // RES_TABLE_TYPE
  Put16(table, 12);      // header size
  Put32(table, 0);       // total size (patched below)
  Put32(table, 1);       // packageCount

  const auto pool = BuildUtf8StringPool(strings);
  table.insert(table.end(), pool.begin(), pool.end());

  // Package chunk (288-byte header)
  std::vector<uint8_t> pkg(288, 0);
  // Write package header directly into first 12 bytes
  pkg[0] = 0x00; pkg[1] = 0x02;  // RES_TABLE_PACKAGE_TYPE
  pkg[2] = 0x20; pkg[3] = 0x01;  // header_size = 288
  pkg[8] = 0x7f; pkg[9] = 0x00; pkg[10] = 0x00; pkg[11] = 0x00;  // pkg id 0x7f

  const char default_lang[2] = {0, 0};
  const char fr_lang[2] = {'f', 'r'};
  const auto str_default = BuildResTypeChunk(0x01, 0, default_lang, {0});
  const auto str_fr = BuildResTypeChunk(0x01, 0, fr_lang, {1});
  const auto icon_mdpi = BuildResTypeChunk(0x02, 160, default_lang, {2});
  const auto icon_xxxhdpi = BuildResTypeChunk(0x02, 640, default_lang, {3});
  const auto icon_xml = BuildResTypeChunk(0x02, 0xFFFE, default_lang, {4});

  pkg.insert(pkg.end(), str_default.begin(), str_default.end());
  pkg.insert(pkg.end(), str_fr.begin(), str_fr.end());
  pkg.insert(pkg.end(), icon_mdpi.begin(), icon_mdpi.end());
  pkg.insert(pkg.end(), icon_xxxhdpi.begin(), icon_xxxhdpi.end());
  pkg.insert(pkg.end(), icon_xml.begin(), icon_xml.end());
  Patch32(pkg, 4, static_cast<uint32_t>(pkg.size()));

  table.insert(table.end(), pkg.begin(), pkg.end());
  Patch32(table, 4, static_cast<uint32_t>(table.size()));

  alinux::package::arsc::ResourceTable parsed;
  std::string error;
  const bool ok = alinux::package::arsc::Parse(table, parsed, &error);
  Check(ok, "resources.arsc parses (" + error + ")");
  if (!ok) return;

  std::string label;
  Check(parsed.ResolveString(0x7f010000u, &label), "resolve label id");
  CheckEqual(label, "Real App Name", "default locale preferred over fr");

  std::string icon;
  Check(parsed.ResolveIconPath(0x7f020000u, &icon), "resolve icon id");
  CheckEqual(icon, "res/mipmap-xxxhdpi/ic_launcher.png",
             "highest-density raster icon preferred over mdpi and xml");

  std::vector<uint8_t> junk = {0x01, 0x02, 0x03};
  Check(!alinux::package::arsc::Parse(junk, parsed, &error),
        "malformed resources.arsc rejected");
}

void TestManifestResourceRefs() {
  const std::vector<std::string> strings = {
      "manifest",          // 0
      "package",           // 1
      "com.example.refs",  // 2
      "application",       // 3
      "label",             // 4
      "icon",              // 5
  };
  std::vector<uint8_t> doc;
  Put16(doc, 0x0003);
  Put16(doc, 8);
  Put32(doc, 0);
  const auto pool = BuildStringPool(strings);
  doc.insert(doc.end(), pool.begin(), pool.end());
  auto append = [&doc](const std::vector<uint8_t>& c) {
    doc.insert(doc.end(), c.begin(), c.end());
  };
  append(StartElement(0, {{1, 0x03, 2}}));
  append(StartElement(3, {{4, 0x01, 0x7f010001u}, {5, 0x01, 0x7f020002u}}));
  append(EndElement(3));
  append(EndElement(0));
  Patch32(doc, 4, static_cast<uint32_t>(doc.size()));

  alinux::package::ApkInfo info;
  std::string error;
  Check(alinux::package::ParseManifestBytes(doc, info, error),
        "manifest with resource refs parses");
  Check(info.label_res_id == 0x7f010001u, "label_res_id extracted");
  Check(info.icon_res_id == 0x7f020002u, "icon_res_id extracted");
}

void TestDesktopShortcuts() {
  const std::string data_dir =
      "/tmp/alinux-test-xdg-" + std::to_string(getpid());
  setenv("XDG_DATA_HOME", data_dir.c_str(), 1);

  alinux::package::ApkInfo info;
  info.package_name = "com.example.shortcut";
  info.label = "Shortcut\nApp";

  std::string path;
  std::string error;
  Check(alinux::desktop::InstallShortcut(info, "", &path, &error),
        "desktop shortcut created (" + error + ")");

  std::ifstream in(path);
  std::ostringstream contents;
  contents << in.rdbuf();
  const std::string text = contents.str();
  Check(text.find("Name=Shortcut App\n") != std::string::npos,
        "desktop entry Name sanitized");
  Check(text.find("Exec=alinux launch com.example.shortcut\n") !=
            std::string::npos,
        "desktop entry Exec matches package");

  Check(alinux::desktop::RemoveShortcut("com.example.shortcut"),
        "desktop shortcut removed");
  Check(!alinux::desktop::RemoveShortcut("com.example.shortcut"),
        "removing missing shortcut returns false");

  ::rmdir((data_dir + "/applications").c_str());
  ::rmdir(data_dir.c_str());
}

void TestBundleDetection() {
  Check(alinux::package::IsBundleFile("app.apks"), ".apks detected");
  Check(alinux::package::IsBundleFile("App.XAPK"), ".XAPK detected");
  Check(!alinux::package::IsBundleFile("app.apk"), ".apk is not a bundle");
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
  TestArscParsing();
  TestManifestResourceRefs();
  TestDesktopShortcuts();
  TestBundleDetection();

  const char* apk = argc > 1 ? argv[1] : getenv("ALINUX_TEST_APK");
  if (apk && *apk) {
    TestRealApk(apk);
  }

  std::cout << g_checks << " checks, " << g_failures << " failure(s)\n";
  return g_failures == 0 ? 0 : 1;
}
