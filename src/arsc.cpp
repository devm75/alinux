#include "arsc.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <unordered_map>

namespace alinux {
namespace package {
namespace arsc {
namespace {

// Chunk types from frameworks/base/libs/androidfw/include/androidfw/ResourceTypes.h
constexpr uint16_t kResStringPoolType = 0x0001;
constexpr uint16_t kResTableType = 0x0002;
constexpr uint16_t kResTablePackageType = 0x0200;
constexpr uint16_t kResTableTypeType = 0x0201;
constexpr uint16_t kResTableTypeSpecType = 0x0202;

constexpr uint32_t kStringPoolUtf8Flag = 0x00000100u;
constexpr uint16_t kEntryFlagComplex = 0x0001;
constexpr uint32_t kNoEntry = 0xFFFFFFFFu;
constexpr uint8_t kValueTypeString = 0x03;
constexpr uint8_t kValueTypeReference = 0x01;

uint16_t U16(const uint8_t* p) {
  return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                               (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t U32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

void AppendUtf8(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

class StringPool {
 public:
  bool Parse(const uint8_t* chunk, size_t available, std::string* error) {
    if (available < 28) {
      if (error) *error = "string pool header truncated";
      return false;
    }
    if (U16(chunk) != kResStringPoolType) {
      if (error) *error = "expected string pool chunk";
      return false;
    }
    const uint16_t header_size = U16(chunk + 2);
    const uint32_t size = U32(chunk + 4);
    const uint32_t count = U32(chunk + 8);
    const uint32_t flags = U32(chunk + 16);
    const uint32_t strings_start = U32(chunk + 20);

    if (header_size < 28 || header_size > size || size > available) {
      if (error) *error = "invalid string pool size";
      return false;
    }
    if (count > (size - header_size) / 4) {
      if (error) *error = "string pool count exceeds available offsets";
      return false;
    }
    if (strings_start < header_size || strings_start > size) {
      if (error) *error = "string pool data offset out of range";
      return false;
    }

    data_ = chunk;
    size_ = size;
    count_ = count;
    strings_start_ = strings_start;
    utf8_ = (flags & kStringPoolUtf8Flag) != 0;

    offsets_.resize(count_);
    for (uint32_t i = 0; i < count_; ++i) {
      offsets_[i] = U32(chunk + header_size + static_cast<size_t>(i) * 4);
    }
    return true;
  }

  bool Get(uint32_t index, std::string* out) const {
    if (!data_ || index >= count_) return false;
    size_t pos = static_cast<size_t>(strings_start_) + offsets_[index];
    if (pos >= size_) return false;

    std::string value;
    if (utf8_) {
      size_t p = pos;
      if (p >= size_) return false;
      uint32_t utf16_len = data_[p++];
      if (utf16_len & 0x80) {
        if (p >= size_) return false;
        utf16_len = ((utf16_len & 0x7F) << 8) | data_[p++];
      }
      if (p >= size_) return false;
      uint32_t byte_len = data_[p++];
      if (byte_len & 0x80) {
        if (p >= size_) return false;
        byte_len = ((byte_len & 0x7F) << 8) | data_[p++];
      }
      if (byte_len > size_ - p) return false;
      value.assign(reinterpret_cast<const char*>(data_ + p), byte_len);
    } else {
      size_t p = pos;
      if (p + 2 > size_) return false;
      uint32_t units = U16(data_ + p);
      p += 2;
      if (units & 0x8000) {
        if (p + 2 > size_) return false;
        units = ((units & 0x7FFF) << 16) | U16(data_ + p);
        p += 2;
      }
      if (units > (size_ - p) / 2) return false;
      value.reserve(units);
      for (uint32_t i = 0; i < units; ++i) {
        uint32_t unit = U16(data_ + p + static_cast<size_t>(i) * 2);
        if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < units) {
          uint32_t low = U16(data_ + p + static_cast<size_t>(i + 1) * 2);
          if (low >= 0xDC00 && low <= 0xDFFF) {
            unit = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
            ++i;
          }
        }
        AppendUtf8(value, unit);
      }
    }
    *out = std::move(value);
    return true;
  }

 private:
  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
  uint32_t count_ = 0;
  uint32_t strings_start_ = 0;
  bool utf8_ = false;
  std::vector<uint32_t> offsets_;
};

bool IsRasterImage(const std::string& path) {
  auto ends_with = [&path](const char* suffix) {
    const size_t n = std::strlen(suffix);
    return path.size() >= n &&
           path.compare(path.size() - n, n, suffix) == 0;
  };
  return ends_with(".png") || ends_with(".webp") || ends_with(".jpg") ||
         ends_with(".jpeg");
}

int IconScore(const ResourceTable::StringCandidate& c) {
  if (c.value.empty()) return -1;
  int score = 0;
  if (IsRasterImage(c.value)) score += 1000;
  else if (c.value.rfind("res/", 0) == 0) score += 100;

  // Prefer higher standard densities up to xxxhdpi (640).
  // Special values: 0xFFFE (anydpi) and 0xFFFF (nodpi).
  if (c.density >= 120 && c.density <= 640) {
    score += static_cast<int>(c.density);
  } else if (c.density == 0xFFFF) {
    score += 200;
  }
  return score;
}

}  // namespace

bool ResourceTable::ResolveString(uint32_t res_id, std::string* out) const {
  if (!out || res_id == 0) return false;
  for (const auto& entry : entries) {
    if (entry.id != res_id) continue;
    const StringCandidate* best = nullptr;
    int best_score = -1;
    for (const auto& c : entry.candidates) {
      if (!c.is_string || c.value.empty()) continue;
      int score = 0;
      if (c.is_default_locale) score = 30;
      else if (c.is_english) score = 20;
      else score = 10;
      if (score > best_score) {
        best_score = score;
        best = &c;
      }
    }
    if (best) {
      *out = best->value;
      return true;
    }
    return false;
  }
  return false;
}

bool ResourceTable::ResolveIconPath(uint32_t res_id, std::string* out) const {
  if (!out || res_id == 0) return false;
  for (const auto& entry : entries) {
    if (entry.id != res_id) continue;
    const StringCandidate* best = nullptr;
    int best_score = -1;
    for (const auto& c : entry.candidates) {
      if (!c.is_string || c.value.empty()) continue;
      const int score = IconScore(c);
      if (score > best_score) {
        best_score = score;
        best = &c;
      }
    }
    if (best) {
      *out = best->value;
      return true;
    }
    return false;
  }
  return false;
}

bool Parse(const std::vector<uint8_t>& bytes, ResourceTable& out,
           std::string* error) {
  out.entries.clear();
  if (bytes.size() < 12) {
    if (error) *error = "resources.arsc is too short";
    return false;
  }
  if (U16(bytes.data()) != kResTableType) {
    if (error) *error = "not a binary resource table";
    return false;
  }
  const uint16_t table_header_size = U16(bytes.data() + 2);
  const uint32_t table_size = U32(bytes.data() + 4);
  if (table_header_size < 12 || table_header_size > bytes.size()) {
    if (error) *error = "invalid resource table header size";
    return false;
  }
  size_t limit = bytes.size();
  if (table_size >= 12 && table_size <= bytes.size()) limit = table_size;

  std::unordered_map<uint32_t, std::vector<ResourceTable::StringCandidate>>
      by_id;
  // Track simple reference indirections (e.g. @mipmap/ic_launcher -> another id).
  std::unordered_map<uint32_t, uint32_t> refs;

  StringPool global_strings;
  bool have_global_strings = false;

  size_t pos = table_header_size;
  while (pos + 8 <= limit) {
    const uint16_t type = U16(bytes.data() + pos);
    const uint16_t header_size = U16(bytes.data() + pos + 2);
    const uint32_t size = U32(bytes.data() + pos + 4);
    if (size < 8 || header_size < 8 || header_size > size ||
        pos + size > limit) {
      if (error) *error = "corrupt resource table chunk";
      return false;
    }

    const uint8_t* chunk = bytes.data() + pos;
    if (type == kResStringPoolType && !have_global_strings) {
      if (!global_strings.Parse(chunk, size, error)) return false;
      have_global_strings = true;
    } else if (type == kResTablePackageType) {
      if (size < 288 || header_size < 288) {
        if (error) *error = "truncated resource package header";
        return false;
      }
      const uint32_t pkg_id = U32(chunk + 8);
      size_t sub_pos = header_size;
      while (sub_pos + 8 <= size) {
        const uint16_t sub_type = U16(chunk + sub_pos);
        const uint16_t sub_header_size = U16(chunk + sub_pos + 2);
        const uint32_t sub_size = U32(chunk + sub_pos + 4);
        if (sub_size < 8 || sub_header_size < 8 || sub_header_size > sub_size ||
            sub_pos + sub_size > size) {
          break;
        }
        const uint8_t* sub = chunk + sub_pos;
        if (sub_type == kResTableTypeSpecType) {
          // Nothing needed from type specs for direct id lookup.
        } else if (sub_type == kResTableTypeType && have_global_strings) {
          if (sub_size < 20 || sub_header_size < 20) {
            sub_pos += sub_size;
            continue;
          }
          const uint8_t type_id = sub[8];
          const uint32_t entry_count = U32(sub + 12);
          const uint32_t entries_start = U32(sub + 16);

          // Parse ResTable_config (starts at offset 20 in ResTable_type).
          bool is_default_locale = true;
          bool is_english = false;
          uint16_t density = 0;
          if (sub_header_size >= 24) {
            const uint32_t cfg_size = U32(sub + 20);
            if (cfg_size >= 16 && 20 + cfg_size <= sub_header_size) {
              const uint8_t lang0 = sub[20 + 8];
              const uint8_t lang1 = sub[20 + 9];
              const uint8_t country0 = sub[20 + 10];
              const uint8_t country1 = sub[20 + 11];
              if (lang0 != 0 || lang1 != 0 || country0 != 0 || country1 != 0) {
                is_default_locale = false;
                if (lang0 == 'e' && lang1 == 'n') is_english = true;
              }
              // ResTable_config: size(0), imsi(4), lang(8), country(10),
              // orientation(12), touchscreen(13), density(14).
              density = U16(sub + 20 + 14);
            }
          }

          if (entries_start < sub_header_size || entries_start > sub_size) {
            sub_pos += sub_size;
            continue;
          }
          if (entry_count > (sub_size - sub_header_size) / 4) {
            sub_pos += sub_size;
            continue;
          }

          for (uint32_t idx = 0; idx < entry_count; ++idx) {
            const uint32_t entry_off =
                U32(sub + sub_header_size + static_cast<size_t>(idx) * 4);
            if (entry_off == kNoEntry) continue;
            const size_t epos =
                static_cast<size_t>(entries_start) + entry_off;
            if (epos + 8 > sub_size) continue;
            const uint16_t entry_size = U16(sub + epos);
            const uint16_t entry_flags = U16(sub + epos + 2);
            if (entry_flags & kEntryFlagComplex) continue;
            if (epos + entry_size + 8 > sub_size) continue;

            const uint8_t* val = sub + epos + entry_size;
            const uint16_t val_size = U16(val);
            if (val_size < 8) continue;
            const uint8_t val_type = val[3];
            const uint32_t val_data = U32(val + 4);
            const uint32_t res_id =
                ((pkg_id & 0xFFu) << 24) |
                ((static_cast<uint32_t>(type_id) & 0xFFu) << 16) |
                (idx & 0xFFFFu);

            if (val_type == kValueTypeString) {
              std::string resolved;
              if (global_strings.Get(val_data, &resolved)) {
                ResourceTable::StringCandidate cand;
                cand.value = std::move(resolved);
                cand.is_default_locale = is_default_locale;
                cand.is_english = is_english;
                cand.is_string = true;
                cand.density = density;
                by_id[res_id].push_back(std::move(cand));
              }
            } else if (val_type == kValueTypeReference && val_data != 0 &&
                       val_data != res_id) {
              if (refs.find(res_id) == refs.end()) refs[res_id] = val_data;
            }
          }
        }
        sub_pos += sub_size;
      }
    }
    pos += size;
  }

  // Follow simple resource ID aliases (up to 4 hops to avoid cycles).
  for (const auto& kv : refs) {
    if (by_id.find(kv.first) != by_id.end()) continue;
    uint32_t cur = kv.second;
    for (int hop = 0; hop < 4; ++hop) {
      auto it = by_id.find(cur);
      if (it != by_id.end()) {
        by_id[kv.first] = it->second;
        break;
      }
      auto next = refs.find(cur);
      if (next == refs.end()) break;
      cur = next->second;
    }
  }

  out.entries.reserve(by_id.size());
  for (auto& kv : by_id) {
    ResourceTable::Entry entry;
    entry.id = kv.first;
    entry.candidates = std::move(kv.second);
    out.entries.push_back(std::move(entry));
  }
  return true;
}

}  // namespace arsc
}  // namespace package
}  // namespace alinux
