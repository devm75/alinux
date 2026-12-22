#include "alinux/package.h"

#include "axml.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <zlib.h>

namespace alinux {
namespace package {
namespace {

constexpr uint32_t kEocdSig = 0x06054b50u;
constexpr uint32_t kCentralSig = 0x02014b50u;
constexpr uint32_t kLocalSig = 0x04034b50u;

uint16_t U16(const uint8_t* p) {
  return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                               (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t U32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t U64(const uint8_t* p) {
  return static_cast<uint64_t>(U32(p)) |
         (static_cast<uint64_t>(U32(p + 4)) << 32);
}

struct Entry {
  std::string name;
  uint32_t compressed_size = 0;
  uint32_t uncompressed_size = 0;
  uint32_t local_offset = 0;
  uint16_t method = 0;
  uint16_t flags = 0;
};

// Minimal, read-only ZIP reader sized for APK files.
class Archive {
 public:
  bool Open(const std::string& path, std::string* error) {
    path_ = path;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      *error = "cannot open " + path;
      return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff end = in.tellg();
    if (end < 22) {
      *error = "file is too small to be a ZIP archive";
      return false;
    }
    file_size_ = static_cast<uint64_t>(end);

    // The end-of-central-directory record sits in the last 64 KiB + 22 bytes.
    const size_t tail_len =
        static_cast<size_t>(std::min<uint64_t>(file_size_, 22 + 0xFFFF));
    std::vector<uint8_t> tail(tail_len);
    in.seekg(static_cast<std::streamoff>(file_size_ - tail_len));
    in.read(reinterpret_cast<char*>(tail.data()),
            static_cast<std::streamsize>(tail_len));
    if (!in) {
      *error = "cannot read archive tail";
      return false;
    }

    size_t eocd_rel = tail.size();
    for (size_t i = tail.size() - 21; i-- > 0;) {
      if (U32(&tail[i]) == kEocdSig) {
        eocd_rel = i;
        break;
      }
    }
    if (eocd_rel >= tail.size()) {
      *error = "no end-of-central-directory record";
      return false;
    }

    const uint8_t* e = &tail[eocd_rel];
    uint16_t entries_total = U16(e + 10);
    uint32_t cd_size = U32(e + 12);
    uint32_t cd_offset = U32(e + 16);
    cd_size_ = cd_size;
    cd_offset_ = cd_offset;

    if (cd_offset == 0xFFFFFFFFu || entries_total == 0xFFFFu) {
      // ZIP64: the locator sits immediately before the EOCD record.
      if (eocd_rel >= 20 && U32(&tail[eocd_rel - 20]) == 0x07064b50u) {
        const uint64_t z64_off = U64(&tail[eocd_rel - 20 + 8]);
        std::vector<uint8_t> z64(56);
        in.seekg(static_cast<std::streamoff>(z64_off));
        in.read(reinterpret_cast<char*>(z64.data()), 56);
        if (in && U32(z64.data()) == 0x06064b50u) {
          entries_total = static_cast<uint16_t>(
              std::min<uint64_t>(U64(&z64[32]), 0xFFFF));
          cd_size = static_cast<uint32_t>(U64(&z64[40]));
          cd_offset = static_cast<uint32_t>(U64(&z64[48]));
          cd_size_ = cd_size;
          cd_offset_ = cd_offset;
        }
      }
    }

    if (cd_offset_ > file_size_ || cd_size_ > file_size_ - cd_offset_) {
      *error = "central directory lies outside the file";
      return false;
    }

    std::vector<uint8_t> cd(cd_size_);
    in.clear();
    in.seekg(static_cast<std::streamoff>(cd_offset_));
    in.read(reinterpret_cast<char*>(cd.data()),
            static_cast<std::streamsize>(cd_size_));
    if (!in) {
      *error = "cannot read central directory";
      return false;
    }

    size_t pos = 0;
    while (pos + 46 <= cd.size() && U32(&cd[pos]) == kCentralSig) {
      Entry entry;
      entry.flags = U16(&cd[pos + 8]);
      entry.method = U16(&cd[pos + 10]);
      entry.compressed_size = U32(&cd[pos + 20]);
      entry.uncompressed_size = U32(&cd[pos + 24]);
      const uint16_t name_len = U16(&cd[pos + 28]);
      const uint16_t extra_len = U16(&cd[pos + 30]);
      const uint16_t comment_len = U16(&cd[pos + 32]);
      entry.local_offset = U32(&cd[pos + 42]);
      if (pos + 46 + name_len > cd.size()) break;
      entry.name.assign(reinterpret_cast<const char*>(&cd[pos + 46]), name_len);

      entries_.push_back(entry);
      pos += 46 + static_cast<size_t>(name_len) + extra_len + comment_len;
    }

    if (entries_.empty()) {
      *error = "archive has no entries";
      return false;
    }
    return true;
  }

  const std::string& path() const { return path_; }
  uint64_t file_size() const { return file_size_; }
  uint32_t central_dir_offset() const { return cd_offset_; }
  const std::vector<Entry>& entries() const { return entries_; }

  const Entry* Find(const std::string& name) const {
    for (const auto& entry : entries_) {
      if (entry.name == name) return &entry;
    }
    return nullptr;
  }

  bool Read(const Entry& entry, std::vector<uint8_t>* out,
            std::string* error) const {
    std::ifstream in(path_, std::ios::binary);
    if (!in) {
      *error = "cannot reopen archive";
      return false;
    }
    in.seekg(static_cast<std::streamoff>(entry.local_offset));
    uint8_t header[30];
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (in.gcount() != static_cast<std::streamsize>(sizeof(header)) ||
        U32(header) != kLocalSig) {
      *error = "corrupt local header for " + entry.name;
      return false;
    }
    const uint16_t name_len = U16(header + 26);
    const uint16_t extra_len = U16(header + 28);
    const uint64_t data_off =
        static_cast<uint64_t>(entry.local_offset) + 30 + name_len + extra_len;
    if (data_off > file_size_ ||
        entry.compressed_size > file_size_ - data_off) {
      *error = "entry data outside the file: " + entry.name;
      return false;
    }
    std::vector<uint8_t> raw(entry.compressed_size);
    in.seekg(static_cast<std::streamoff>(data_off));
    in.read(reinterpret_cast<char*>(raw.data()),
            static_cast<std::streamsize>(raw.size()));
    if (!in) {
      *error = "short read for " + entry.name;
      return false;
    }
    return Inflate(entry, raw, out, error);
  }

 private:
  static bool Inflate(const Entry& entry, const std::vector<uint8_t>& raw,
                      std::vector<uint8_t>* out, std::string* error) {
    if (entry.method == 0) {
      *out = raw;
      return true;
    }
    if (entry.method != 8) {
      *error = "unsupported compression method " +
               std::to_string(entry.method) + " for " + entry.name;
      return false;
    }
    z_stream zs;
    std::memset(&zs, 0, sizeof(zs));
    // ZIP stores raw deflate streams, without the zlib wrapper.
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
      *error = "zlib initialisation failed";
      return false;
    }
    zs.next_in = const_cast<Bytef*>(raw.data());
    zs.avail_in = static_cast<uInt>(raw.size());

    out->clear();
    out->resize(static_cast<size_t>(entry.uncompressed_size) + 4096);
    for (;;) {
      if (zs.total_out >= out->size()) {
        out->resize(out->size() * 2 + 4096);
      }
      zs.next_out = out->data() + zs.total_out;
      zs.avail_out = static_cast<uInt>(out->size() - zs.total_out);
      const int rc = inflate(&zs, Z_NO_FLUSH);
      if (rc == Z_STREAM_END) break;
      if (rc == Z_OK) continue;
      if (rc == Z_BUF_ERROR && zs.avail_in == 0) break;
      const std::string detail = zs.msg ? zs.msg : "truncated deflate stream";
      inflateEnd(&zs);
      *error = detail + " (" + entry.name + ")";
      return false;
    }
    const size_t produced = zs.total_out;
    inflateEnd(&zs);
    out->resize(produced);
    return true;
  }
  std::string path_;
  uint64_t file_size_ = 0;
  uint32_t cd_offset_ = 0;
  uint32_t cd_size_ = 0;
  std::vector<Entry> entries_;
};

// ---- APK Signing Block (signature schemes v2 / v3) ------------------------
bool DetectSigningBlockSchemes(const std::string& path, uint32_t cd_offset,
                               bool* v2, bool* v3) {
  *v2 = false;
  *v3 = false;
  if (cd_offset < 32) return false;
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;

  uint8_t footer[24];
  in.seekg(static_cast<std::streamoff>(cd_offset) - 24);
  in.read(reinterpret_cast<char*>(footer), sizeof(footer));
  if (in.gcount() != static_cast<std::streamsize>(sizeof(footer))) return false;

  static const char kMagic[16] = {'A', 'P', 'K', ' ', 'S', 'i', 'g',
                                  ' ', 'B', 'l', 'o', 'c', 'k', ' ', '4', '2'};
  if (std::memcmp(footer + 8, kMagic, 16) != 0) return false;
  const uint64_t block_size = U64(footer);
  if (block_size < 24 || block_size > static_cast<uint64_t>(cd_offset) - 8) {
    return false;
  }

  const uint64_t start = static_cast<uint64_t>(cd_offset) - block_size - 8;
  std::vector<uint8_t> block(static_cast<size_t>(block_size));
  in.clear();
  in.seekg(static_cast<std::streamoff>(start));
  in.read(reinterpret_cast<char*>(block.data()),
          static_cast<std::streamsize>(block.size()));
  if (!in) return false;

  // Layout: [leading size][pairs][footer size][16 byte magic]
  const size_t pairs_end = block.size() >= 24 ? block.size() - 24 : 0;
  size_t pos = 8;  // skip the leading size field
  while (pos + 12 <= pairs_end) {
    const uint64_t pair_len = U64(&block[pos]);
    if (pair_len < 4 || pos + 8 + pair_len > pairs_end) break;
    const uint32_t id = U32(&block[pos + 8]);
    if (id == 0x7109871au) *v2 = true;
    if (id == 0xf05368c0u) *v3 = true;
    pos += 8 + static_cast<size_t>(pair_len);
  }
  return true;
}

// Cheap content fingerprint: size plus FNV-1a over the head and tail.
uint64_t FingerprintFile(const std::string& path, uint64_t size) {
  constexpr uint64_t kOffsetBasis = 1469598103934665603ull;
  constexpr uint64_t kPrime = 1099511628211ull;
  uint64_t hash = kOffsetBasis;
  auto mix = [&hash](const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
      hash ^= data[i];
      hash *= kPrime;
    }
  };
  const uint8_t size_bytes[8] = {
      static_cast<uint8_t>(size),       static_cast<uint8_t>(size >> 8),
      static_cast<uint8_t>(size >> 16), static_cast<uint8_t>(size >> 24),
      static_cast<uint8_t>(size >> 32), static_cast<uint8_t>(size >> 40),
      static_cast<uint8_t>(size >> 48), static_cast<uint8_t>(size >> 56)};
  mix(size_bytes, sizeof(size_bytes));

  std::ifstream in(path, std::ios::binary);
  if (!in) return 0;
  std::vector<uint8_t> head(4096);
  in.read(reinterpret_cast<char*>(head.data()),
          static_cast<std::streamsize>(head.size()));
  head.resize(static_cast<size_t>(in.gcount() > 0 ? in.gcount() : 0));
  mix(head.data(), head.size());

  if (size > 4096) {
    std::vector<uint8_t> tail(4096);
    in.clear();
    in.seekg(static_cast<std::streamoff>(size - tail.size()));
    in.read(reinterpret_cast<char*>(tail.data()),
            static_cast<std::streamsize>(tail.size()));
    tail.resize(static_cast<size_t>(in.gcount() > 0 ? in.gcount() : 0));
    mix(tail.data(), tail.size());
  }
  return hash;
}

std::string DerivedLabel(const std::string& package_name) {
  size_t dot = package_name.find_last_of('.');
  std::string leaf =
      dot == std::string::npos ? package_name : package_name.substr(dot + 1);
  if (leaf.empty()) leaf = package_name;
  if (!leaf.empty() && leaf[0] >= 'a' && leaf[0] <= 'z') {
    leaf[0] = static_cast<char>(leaf[0] - 'a' + 'A');
  }
  return leaf;
}

// Walk <application> and record components plus the launcher activity.
void CollectComponents(const axml::Node& application, ApkInfo* info) {
  std::string fallback_activity;
  for (const auto& child : application.children) {
    const std::string& tag = child.name;
    const bool is_activity = tag == "activity" || tag == "activity-alias";
    if (!is_activity && tag != "service" && tag != "receiver" &&
        tag != "provider") {
      continue;
    }
    const std::string name = child.Str("name");
    if (name.empty()) continue;

    bool disabled = false;
    if (const axml::Attr* enabled = child.Find("enabled")) {
      if (enabled->type == axml::kTypeIntBoolean && enabled->data == 0) {
        disabled = true;
      }
    }

    bool has_launcher_filter = false;
    for (const auto& filter : child.children) {
      if (filter.name != "intent-filter") continue;
      bool has_main = false;
      bool has_launcher = false;
      for (const auto& item : filter.children) {
        if (item.name == "action") {
          const std::string action = item.Str("name");
          if (action == "android.intent.action.MAIN") has_main = true;
        } else if (item.name == "category") {
          const std::string category = item.Str("name");
          if (category == "android.intent.category.LAUNCHER" ||
              category == "android.intent.category.LEANBACK_LAUNCHER") {
            has_launcher = true;
          }
        }
      }
      if (has_main && has_launcher) has_launcher_filter = true;
    }

    if (is_activity) {
      info->activities.push_back(name);
      if (fallback_activity.empty()) fallback_activity = name;
      if (has_launcher_filter && !disabled &&
          info->launchable_activity.empty()) {
        info->launchable_activity = name;
      }
    } else if (tag == "service") {
      info->services.push_back(name);
    } else if (tag == "receiver") {
      info->receivers.push_back(name);
    } else {
      info->providers.push_back(name);
    }
  }
  if (info->launchable_activity.empty()) {
    info->launchable_activity = fallback_activity;
  }
  if (info->launchable_activity.empty() && !info->activities.empty()) {
    info->warnings.push_back("no MAIN/LAUNCHER activity declared");
  }
}

// Pick a plausible launcher icon entry without decoding resources.arsc.
void PickIconEntry(const std::vector<Entry>& entries, ApkInfo* info) {
  std::string best;
  int best_score = 0;
  for (const auto& entry : entries) {
    const std::string& name = entry.name;
    if (name.rfind("res/", 0) != 0) continue;
    const bool image = name.size() > 4 &&
                       (name.compare(name.size() - 4, 4, ".png") == 0 ||
                        name.compare(name.size() - 5, 5, ".webp") == 0 ||
                        name.compare(name.size() - 4, 4, ".jpg") == 0);
    if (!image) continue;
    int score = 0;
    if (name.find("ic_launcher") != std::string::npos) score = 100;
    else if (name.find("launcher") != std::string::npos) score = 90;
    else if (name.find("app_icon") != std::string::npos) score = 80;
    else if (name.find("icon") != std::string::npos) score = 60;
    else continue;
    if (name.find("mipmap-xxxhdpi") != std::string::npos) score += 15;
    else if (name.find("mipmap-xxhdpi") != std::string::npos) score += 12;
    else if (name.find("mipmap") != std::string::npos) score += 10;
    if (score > best_score) {
      best_score = score;
      best = name;
    }
  }
  info->icon_entry = best;
}

}  // namespace

bool ParseManifestBytes(const std::vector<uint8_t>& xml, ApkInfo& out,
                        std::string& error) {
  axml::Node document;
  if (!axml::Parse(xml, document, &error)) return false;

  const axml::Node* manifest = document.Child("manifest");
  if (!manifest) {
    error = "no <manifest> element";
    return false;
  }

  out.package_name = manifest->Str("package");
  if (out.package_name.empty()) {
    error = "manifest has no package attribute";
    return false;
  }

  out.version_name = manifest->Str("versionName");
  if (const axml::Attr* code = manifest->Find("versionCode")) {
    if (code->type == axml::kTypeIntDec || code->type == axml::kTypeIntHex) {
      out.version_code = std::to_string(code->data);
    } else if (!code->raw.empty()) {
      out.version_code = code->raw;
    }
  }

  if (const axml::Node* sdk = manifest->Child("uses-sdk")) {
    out.min_sdk = static_cast<int32_t>(sdk->UInt("minSdkVersion", 0));
    out.target_sdk = static_cast<int32_t>(sdk->UInt("targetSdkVersion", 0));
  }

  for (const auto& child : manifest->children) {
    if (child.name == "uses-permission" ||
        child.name == "uses-permission-sdk-23") {
      const std::string name = child.Str("name");
      if (!name.empty()) out.uses_permissions.push_back(name);
    }
  }

  if (const axml::Node* application = manifest->Child("application")) {
    const std::string label = application->Str("label");
    // A "@string/app_name" style reference cannot be resolved without
    // resources.arsc, so only literal labels are used here.
    if (!label.empty() && label[0] != '@') out.label = label;
    CollectComponents(*application, &out);
  }
  if (out.label.empty()) out.label = DerivedLabel(out.package_name);
  return true;
}

bool ParseManifestEntry(const std::string& apk_path, ApkInfo& out,
                        std::string& error) {
  Archive archive;
  std::string open_error;
  if (!archive.Open(apk_path, &open_error)) {
    error = open_error;
    return false;
  }
  const Entry* manifest = archive.Find("AndroidManifest.xml");
  if (!manifest) {
    error = "APK has no AndroidManifest.xml";
    return false;
  }
  std::vector<uint8_t> xml;
  if (!archive.Read(*manifest, &xml, &error)) return false;
  return ParseManifestBytes(xml, out, error);
}

ApkInfo ParseApk(const std::string& apk_path) {
  ApkInfo info;
  std::string error;
  if (!ParseManifestEntry(apk_path, info, error)) {
    std::cerr << "[package] " << apk_path << ": " << error << "\n";
    return info;
  }

  Archive archive;
  std::string open_error;
  if (!archive.Open(apk_path, &open_error)) {
    std::cerr << "[package] " << open_error << "\n";
    return info;
  }

  std::set<std::string> abis;
  for (const auto& entry : archive.entries()) {
    if (entry.name.rfind("lib/", 0) != 0) continue;
    const std::string rest = entry.name.substr(4);
    const size_t slash = rest.find('/');
    if (slash == std::string::npos) continue;
    const bool is_so =
        rest.size() > 3 && rest.compare(rest.size() - 3, 3, ".so") == 0;
    if (!is_so) continue;
    info.native_libs.push_back(entry.name);
    abis.insert(rest.substr(0, slash));
  }
  info.abis.assign(abis.begin(), abis.end());
  PickIconEntry(archive.entries(), &info);

  for (const auto& entry : archive.entries()) {
    if (entry.name.rfind("META-INF/", 0) != 0) continue;
    const std::string& name = entry.name;
    const bool sig_file =
        (name.size() > 4 && (name.compare(name.size() - 4, 4, ".RSA") == 0 ||
                             name.compare(name.size() - 4, 4, ".DSA") == 0 ||
                             name.compare(name.size() - 4, 4, ".EC") == 0)) ||
        (name.size() > 3 && name.compare(name.size() - 3, 3, ".SF") == 0);
    if (sig_file) info.signature_scheme_v1 = true;
  }

  bool v2 = false;
  bool v3 = false;
  if (DetectSigningBlockSchemes(apk_path, archive.central_dir_offset(), &v2,
                               &v3)) {
    info.signature_scheme_v2 = v2;
    info.signature_scheme_v3 = v3;
  }
  info.is_signed = info.signature_scheme_v1 || info.signature_scheme_v2 ||
                   info.signature_scheme_v3;

  info.apk_size = archive.file_size();
  info.fingerprint = FingerprintFile(apk_path, info.apk_size);
  return info;
}

bool VerifySignature(const std::string& apk_path) {
  return ParseApk(apk_path).is_signed;
}

namespace {

// Create every missing component of a directory path.
bool MakeDirs(const std::string& path) {
  if (path.empty()) return false;
  std::string current;
  current.reserve(path.size());
  for (size_t i = 0; i < path.size(); ++i) {
    current.push_back(path[i]);
    if (path[i] != '/' && i + 1 != path.size()) continue;
    if (current == "/" ) continue;
    if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) return false;
  }
  return true;
}

bool IsSafeEntryName(const std::string& name) {
  if (name.empty() || name[0] == '/') return false;
  size_t start = 0;
  while (start <= name.size()) {
    size_t end = name.find('/', start);
    std::string part = (end == std::string::npos)
                           ? name.substr(start)
                           : name.substr(start, end - start);
    if (part == "..") return false;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return true;
}

std::string HumanSize(uint64_t bytes) {
  char buffer[64];
  if (bytes < 1024) {
    std::snprintf(buffer, sizeof(buffer), "%llu B",
                  static_cast<unsigned long long>(bytes));
  } else if (bytes < 1024ull * 1024ull) {
    std::snprintf(buffer, sizeof(buffer), "%.1f KiB", bytes / 1024.0);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.1f MiB",
                  bytes / (1024.0 * 1024.0));
  }
  return buffer;
}

}  // namespace

bool ExtractEntry(const std::string& apk_path, const std::string& entry_name,
                  const std::string& dest_file) {
  Archive archive;
  std::string error;
  if (!archive.Open(apk_path, &error)) return false;
  const Entry* entry = archive.Find(entry_name);
  if (!entry) return false;
  std::vector<uint8_t> data;
  if (!archive.Read(*entry, &data, &error)) return false;

  const size_t slash = dest_file.find_last_of('/');
  if (slash != std::string::npos && !MakeDirs(dest_file.substr(0, slash))) {
    return false;
  }
  std::ofstream out(dest_file, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
  return out.good();
}

bool ExtractApk(const std::string& apk_path, const std::string& dest_dir) {
  Archive archive;
  std::string error;
  if (!archive.Open(apk_path, &error)) return false;
  if (!MakeDirs(dest_dir)) return false;

  for (const auto& entry : archive.entries()) {
    if (!IsSafeEntryName(entry.name)) continue;
    const std::string target = dest_dir + "/" + entry.name;
    if (entry.name.back() == '/') {
      MakeDirs(target);
      continue;
    }
    std::vector<uint8_t> data;
    if (!archive.Read(entry, &data, &error)) continue;
    const size_t slash = target.find_last_of('/');
    if (slash != std::string::npos) MakeDirs(target.substr(0, slash));
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) continue;
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }
  return true;
}

std::string InstallApk(const std::string& apk_path,
                       const std::string& container_rootfs,
                       std::string& out_error) {
  out_error.clear();
  const ApkInfo info = ParseApk(apk_path);
  if (info.package_name.empty()) {
    out_error = "cannot parse package name from APK";
    return "";
  }
  const std::string app_dir =
      container_rootfs + "/data/app/" + info.package_name;
  if (!MakeDirs(app_dir)) {
    out_error = "cannot create " + app_dir + ": " + std::strerror(errno);
    return "";
  }
  if (!ExtractApk(apk_path, app_dir)) {
    out_error = "extraction failed";
    return "";
  }
  return info.package_name;
}

std::string DescribeApk(const ApkInfo& info) {
  std::ostringstream out;
  auto field = [&out](const std::string& key, const std::string& value) {
    if (value.empty()) return;
    out << "  " << key;
    for (size_t i = key.size(); i < 18; ++i) out << ' ';
    out << value << "\n";
  };

  out << "Package\n";
  field("name", info.package_name);
  field("label", info.label);
  field("version", info.version_name.empty()
                       ? std::string()
                       : info.version_name + " (code " +
                             (info.version_code.empty() ? "?" :
                                                          info.version_code) +
                             ")");
  field("size", HumanSize(info.apk_size));
  field("sdk", "min " + std::to_string(info.min_sdk) + " / target " +
                   std::to_string(info.target_sdk));

  std::string schemes;
  if (info.signature_scheme_v1) schemes += "v1 ";
  if (info.signature_scheme_v2) schemes += "v2 ";
  if (info.signature_scheme_v3) schemes += "v3 ";
  if (!schemes.empty()) schemes.pop_back();
  field("signature", info.is_signed ? ("signed (" + schemes + ")")
                                   : "unsigned");

  out << "Entry point\n";
  field("activity", info.launchable_activity.empty()
                        ? "(none found)"
                        : info.launchable_activity);

  if (!info.abis.empty()) {
    std::string abis;
    for (const auto& abi : info.abis) {
      if (!abis.empty()) abis += ", ";
      abis += abi;
    }
    field("native ABIs", abis);
  }

  if (!info.uses_permissions.empty()) {
    out << "Permissions (" << info.uses_permissions.size() << ")\n";
    size_t shown = 0;
    for (const auto& permission : info.uses_permissions) {
      if (shown++ >= 12) {
        out << "  ... " << (info.uses_permissions.size() - 12) << " more\n";
        break;
      }
      out << "  " << permission << "\n";
    }
  }

  out << "Components\n";
  field("activities", std::to_string(info.activities.size()));
  field("services", std::to_string(info.services.size()));
  field("receivers", std::to_string(info.receivers.size()));
  field("providers", std::to_string(info.providers.size()));

  if (!info.warnings.empty()) {
    out << "Warnings\n";
    for (const auto& warning : info.warnings) out << "  " << warning << "\n";
  }
  return out.str();
}

}  // namespace package
}  // namespace alinux
