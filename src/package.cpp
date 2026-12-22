#include "alinux/package.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <vector>
#include <zlib.h>

namespace alinux {
namespace package {

// ---------------------------------------------------------------------------
// ZIP helpers
// ---------------------------------------------------------------------------

namespace {

#pragma pack(push, 1)
struct ZipLocalHeader {
  uint32_t signature;   // 0x04034b50
  uint16_t version;
  uint16_t flags;
  uint16_t method;
  uint16_t mod_time;
  uint16_t mod_date;
  uint32_t crc32;
  uint32_t compressed_size;
  uint32_t uncompressed_size;
  uint16_t name_length;
  uint16_t extra_length;
};

struct ZipCentralDirHeader {
  uint32_t signature;   // 0x02014b50
  uint16_t version_made;
  uint16_t version_needed;
  uint16_t flags;
  uint16_t method;
  uint16_t mod_time;
  uint16_t mod_date;
  uint32_t crc32;
  uint32_t compressed_size;
  uint32_t uncompressed_size;
  uint16_t name_length;
  uint16_t extra_length;
  uint16_t comment_length;
  uint16_t disk_start;
  uint16_t internal_attr;
  uint32_t external_attr;
  uint32_t local_header_offset;
};

struct ZipEndOfCentralDir {
  uint32_t signature;   // 0x06054b50
  uint16_t disk;
  uint16_t cd_start_disk;
  uint16_t num_entries_disk;
  uint16_t num_entries_total;
  uint32_t cd_size;
  uint32_t cd_offset;
  uint16_t comment_length;
};
#pragma pack(pop)

// Fix typo-friendly field names with macros to avoid packed struct issues.
// (kept explicit below for clarity)

// Read little-endian uint16/uint32 from buffer.
uint16_t ReadU16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
uint32_t ReadU32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

}  // namespace

struct ZipEntry {
  std::string name;
  uint32_t local_header_offset = 0;
  uint32_t compressed_size = 0;
  uint32_t uncompressed_size = 0;
  uint16_t method = 0;
  uint32_t crc32 = 0;
};

static bool FindEocd(const std::string& path, ZipEndOfCentralDir& eocd) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return false;
  ifs.seekg(0, std::ios::end);
  std::streampos file_size = ifs.tellg();
  if (file_size < 22) return false;

  std::streampos scan_start =
      std::max<std::streampos>(0, file_size - 65536);
  ifs.seekg(scan_start);
  std::vector<uint8_t> buf(file_size - scan_start);
  ifs.read(reinterpret_cast<char*>(buf.data()), buf.size());

  for (size_t i = buf.size(); i >= 22; --i) {
    if (ReadU32(&buf[i - 22]) == 0x06054b50) {
      const uint8_t* p = &buf[i - 22];
      eocd.signature = ReadU32(p);
      eocd.disk = ReadU16(p + 4);
      eocd.cd_start_disk = ReadU16(p + 6);
      eocd.num_entries_disk = ReadU16(p + 8);
      eocd.num_entries_total = ReadU16(p + 10);
      eocd.cd_size = ReadU32(p + 12);
      eocd.cd_offset = ReadU32(p + 16);
      eocd.comment_length = ReadU16(p + 20);
      return true;
    }
  }
  return false;
}

static bool ReadCentralDir(const std::string& path,
                           const ZipEndOfCentralDir& eocd,
                           std::vector<ZipEntry>& entries) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return false;
  ifs.seekg(eocd.cd_offset);
  std::vector<uint8_t> buf(eocd.cd_size);
  ifs.read(reinterpret_cast<char*>(buf.data()), eocd.cd_size);

  size_t off = 0;
  for (uint16_t i = 0; i < eocd.num_entries_total; ++i) {
    if (off + 46 > buf.size()) break;
    const uint8_t* p = &buf[off];
    if (ReadU32(p) != 0x02014b50) break;

    ZipEntry e;
    e.method = ReadU16(p + 10);
    e.crc32 = ReadU32(p + 16);
    e.compressed_size = ReadU32(p + 20);
    e.uncompressed_size = ReadU32(p + 24);
    uint16_t name_len = ReadU16(p + 28);
    uint16_t extra_len = ReadU16(p + 30);
    uint16_t comment_len = ReadU16(p + 32);
    e.local_header_offset = ReadU32(p + 42);

    off += 46;
    e.name.assign(reinterpret_cast<const char*>(&buf[off]), name_len);
    off += name_len + extra_len + comment_len;
    entries.push_back(e);
  }
  return true;
}

static const ZipEntry* FindEntry(const std::vector<ZipEntry>& entries,
                                 const std::string& name) {
  for (const auto& e : entries) {
    if (e.name == name) return &e;
  }
  return nullptr;
}

static bool InflateEntry(const std::string& path, const ZipEntry& e,
                         std::vector<uint8_t>& out) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return false;
  ifs.seekg(e.local_header_offset);
  ZipLocalHeader lh;
  ifs.read(reinterpret_cast<char*>(&lh), sizeof(lh));
  if (ReadU32(reinterpret_cast<const uint8_t*>(&lh)) != 0x04034b50) return false;

  uint16_t name_len = ReadU16(reinterpret_cast<const uint8_t*>(&lh.name_length));
  uint16_t extra_len = ReadU16(reinterpret_cast<const uint8_t*>(&lh.extra_length));
  ifs.seekg(e.local_header_offset + sizeof(lh) + name_len + extra_len);

  std::vector<uint8_t> compressed(e.compressed_size);
  ifs.read(reinterpret_cast<char*>(compressed.data()), e.compressed_size);

  if (e.method == 0) {
    out = compressed;
    return true;
  } else if (e.method == 8) {
    out.resize(e.uncompressed_size * 2 + 4096);
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    zs.next_in = compressed.data();
    zs.avail_in = compressed.size();
    zs.next_out = out.data();
    zs.avail_out = out.size();
    inflateInit(&zs);
    int ret = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    if (ret != Z_STREAM_END && ret != Z_OK) return false;
    out.resize(zs.total_out);
    return true;
  }
  return false;
}

namespace {

#pragma pack(push, 1)
struct ResChunkHeader {
  uint16_t type;
  uint16_t header_size;
  uint32_t size;
};

struct ResStringPoolHeader {
  ResChunkHeader chunk;
  uint32_t string_count;
  uint32_t style_count;
  uint32_t flags;
  uint32_t strings_start;
  uint32_t styles_start;
};
#pragma pack(pop)

constexpr uint16_t kChunkResXmlTree = 0x0003;
constexpr uint16_t kChunkXmlStartNamespace = 0x0100;
constexpr uint16_t kChunkXmlEndNamespace = 0x0101;
constexpr uint16_t kChunkXmlStartElement = 0x0102;
constexpr uint16_t kChunkXmlEndElement = 0x0103;
constexpr uint16_t kChunkXmlCData = 0x0104;

}  // namespace

struct ManifestParser {
  std::vector<uint32_t> string_offsets;
  std::string string_utf16;
  ApkInfo info;

  std::string ReadStr(uint32_t byte_offset) const {
    std::string result;
    const uint16_t* p =
        reinterpret_cast<const uint16_t*>(&string_utf16[byte_offset]);
    while (*p) {
      uint16_t c = *p++;
      result.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    }
    return result;
  }

  bool Parse(const std::vector<uint8_t>& xml) {
    size_t off = 0;
    if (off + 8 > xml.size()) return false;
    const ResChunkHeader* ch = reinterpret_cast<const ResChunkHeader*>(&xml[off]);
    if (ch->type != kChunkResXmlTree) return false;
    off += ch->header_size;

    if (off + sizeof(ResStringPoolHeader) > xml.size()) return false;
    const ResStringPoolHeader* sph =
        reinterpret_cast<const ResStringPoolHeader*>(&xml[off]);
    off += sph->chunk.header_size;

    string_offsets.resize(sph->string_count);
    for (uint32_t i = 0; i < sph->string_count; ++i) {
      string_offsets[i] = ReadU32(&xml[off]);
      off += 4;
    }
    off += sph->style_count * 4;
    string_utf16.assign(xml.begin() + off, xml.begin() + sph->strings_start);
    off = sph->strings_start;

    while (off + 8 <= xml.size()) {
      const ResChunkHeader* chunk =
          reinterpret_cast<const ResChunkHeader*>(&xml[off]);
      uint16_t type = chunk->type;
      uint32_t size = chunk->size;
      off += chunk->header_size;
      uint32_t chunk_end = off + (size - chunk->header_size);

      if (type == kChunkXmlStartNamespace ||
          type == kChunkXmlEndNamespace) {
        off = chunk_end;
        continue;
      }

      if (type == kChunkXmlStartElement) {
        if (off + 8 > chunk_end) break;
        off += 4;
        off += 4;
        uint16_t ns_idx = ReadU16(&xml[off]); off += 2;
        uint16_t name_idx = ReadU16(&xml[off]); off += 2;
        uint16_t attr_count = ReadU16(&xml[off]); off += 2;
        off += 2;
        std::string tag = ReadStr(name_idx * 2);

        if (tag == "manifest") {
          for (uint16_t i = 0; i < attr_count; ++i) {
            if (off + 20 > chunk_end) break;
            uint16_t aname_idx = ReadU16(&xml[off]); off += 2;
            off += 2;
            uint32_t raw_value = ReadU32(&xml[off]); off += 4;
            off += 4;
            uint32_t type_data = ReadU32(&xml[off]); off += 4;
            std::string aname = ReadStr(aname_idx * 2);
            if ((aname == "package" || aname == "android:package") &&
                ((type_data >> 24) & 0xFF) == 3) {
              info.package_name = ReadStr(raw_value * 2);
            } else if (aname == "android:versionCode") {
              info.version_code = std::to_string(raw_value);
            } else if (aname == "android:versionName" &&
                       ((type_data >> 24) & 0xFF) == 3) {
              info.version_name = ReadStr(raw_value * 2);
            }
          }
        }

        if (tag == "uses-permission") {
          for (uint16_t i = 0; i < attr_count; ++i) {
            if (off + 20 > chunk_end) break;
            uint16_t aname_idx = ReadU16(&xml[off]); off += 2;
            off += 2;
            uint32_t raw_value = ReadU32(&xml[off]); off += 4;
            off += 4;
            uint32_t type_data = ReadU32(&xml[off]); off += 4;
            std::string aname = ReadStr(aname_idx * 2);
            if (aname == "android:name" &&
                ((type_data >> 24) & 0xFF) == 3) {
              info.uses_permissions.push_back(ReadStr(raw_value * 2));
            }
          }
        }

        if (tag == "activity") {
          for (uint16_t i = 0; i < attr_count; ++i) {
            if (off + 20 > chunk_end) break;
            uint16_t aname_idx = ReadU16(&xml[off]); off += 2;
            off += 2;
            uint32_t raw_value = ReadU32(&xml[off]); off += 4;
            off += 4;
            uint32_t type_data = ReadU32(&xml[off]); off += 4;
            std::string aname = ReadStr(aname_idx * 2);
            if (aname == "android:name" &&
                ((type_data >> 24) & 0xFF) == 3) {
              info.activities.push_back(ReadStr(raw_value * 2));
            }
          }
        }

        if (tag == "service") {
          for (uint16_t i = 0; i < attr_count; ++i) {
            if (off + 20 > chunk_end) break;
            uint16_t aname_idx = ReadU16(&xml[off]); off += 2;
            off += 2;
            uint32_t raw_value = ReadU32(&xml[off]); off += 4;
            off += 4;
            uint32_t type_data = ReadU32(&xml[off]); off += 4;
            std::string aname = ReadStr(aname_idx * 2);
            if (aname == "android:name" &&
                ((type_data >> 24) & 0xFF) == 3) {
              info.services.push_back(ReadStr(raw_value * 2));
            }
          }
        }

        if (tag == "receiver") {
          for (uint16_t i = 0; i < attr_count; ++i) {
            if (off + 20 > chunk_end) break;
            uint16_t aname_idx = ReadU16(&xml[off]); off += 2;
            off += 2;
            uint32_t raw_value = ReadU32(&xml[off]); off += 4;
            off += 4;
            uint32_t type_data = ReadU32(&xml[off]); off += 4;
            std::string aname = ReadStr(aname_idx * 2);
            if (aname == "android:name" &&
                ((type_data >> 24) & 0xFF) == 3) {
              info.receivers.push_back(ReadStr(raw_value * 2));
            }
          }
        }

        off = chunk_end;
        continue;
      }

      if (type == kChunkXmlEndElement || type == kChunkXmlCData) {
        off = chunk_end;
        continue;
      }
      off = chunk_end;
    }
    return true;
  }

  ApkInfo GetInfo() const { return info; }
};

ApkInfo ParseApk(const std::string& apk_path) {
  ApkInfo info;
  ZipEndOfCentralDir eocd;
  if (!FindEocd(apk_path, eocd)) {
    std::cerr << "[package] no EOCD in " << apk_path << "\n";
    return info;
  }

  std::vector<ZipEntry> entries;
  if (!ReadCentralDir(apk_path, eocd, entries)) {
    std::cerr << "[package] cannot read central directory\n";
    return info;
  }

  const ZipEntry* manifest = FindEntry(entries, "AndroidManifest.xml");
  if (!manifest) {
    std::cerr << "[package] no AndroidManifest.xml\n";
    return info;
  }

  std::vector<uint8_t> xml;
  if (!InflateEntry(apk_path, *manifest, xml)) {
    std::cerr << "[package] cannot inflate manifest\n";
    return info;
  }

  ManifestParser parser;
  if (!parser.Parse(xml)) {
    std::cerr << "[package] manifest parse failed\n";
    return info;
  }

  info = parser.GetInfo();

  for (const auto& e : entries) {
    if (e.name.rfind("lib/", 0) == 0 && e.name.size() > 3 &&
        e.name.compare(e.name.size() - 3, 3, ".so") == 0) {
      info.native_libs.push_back(e.name);
    }
  }

  for (const auto& e : entries) {
    if (e.name.rfind("META-INF/", 0) == 0) {
      if (e.name.size() > 4 &&
          (e.name.compare(e.name.size() - 4, 4, ".RSA") == 0 ||
           e.name.compare(e.name.size() - 4, 4, ".DSA") == 0 ||
           e.name.compare(e.name.size() - 4, 4, ".EC") == 0)) {
        info.is_signed = true;
      }
      if (e.name.find("META-INF/2.") != std::string::npos)
        info.signature_scheme_v2 = true;
      if (e.name.find("META-INF/3.") != std::string::npos)
        info.signature_scheme_v3 = true;
    }
  }

  return info;
}

bool VerifySignature(const std::string& apk_path) {
  ApkInfo info = ParseApk(apk_path);
  return info.is_signed;
}

bool ExtractApk(const std::string& apk_path, const std::string& dest_dir) {
  ZipEndOfCentralDir eocd;
  if (!FindEocd(apk_path, eocd)) return false;
  std::vector<ZipEntry> entries;
  if (!ReadCentralDir(apk_path, eocd, entries)) return false;

  mkdir(dest_dir.c_str(), 0755);

  for (const auto& e : entries) {
    if (!e.name.empty() && e.name.back() == '/') {
      std::string d = dest_dir + "/" + e.name;
      mkdir(d.c_str(), 0755);
      continue;
    }

    std::vector<uint8_t> data;
    if (!InflateEntry(apk_path, e, data)) continue;

    std::string fpath = dest_dir + "/" + e.name;
    size_t slash = fpath.find_last_of('/');
    if (slash != std::string::npos) {
      std::string d = fpath.substr(0, slash);
      mkdir(d.c_str(), 0755);
    }

    std::ofstream ofs(fpath, std::ios::binary);
    if (!ofs) continue;
    ofs.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
  }
  return true;
}

std::string InstallApk(const std::string& apk_path,
                       const std::string& container_rootfs,
                       std::string& out_error) {
  out_error.clear();
  ApkInfo info = ParseApk(apk_path);
  if (info.package_name.empty()) {
    out_error = "cannot parse package name from APK";
    return "";
  }

  std::string app_dir = container_rootfs + "/data/app/" + info.package_name;
  if (mkdir(app_dir.c_str(), 0755) != 0 && errno != EEXIST) {
    out_error = "cannot create app dir: " + std::string(strerror(errno));
    return "";
  }

  if (!ExtractApk(apk_path, app_dir)) {
    out_error = "extraction failed";
    return "";
  }

  std::cerr << "[package] installed " << info.package_name
            << " to " << app_dir << "\n";
  return info.package_name;
}

}  // namespace package
}  // namespace alinux
