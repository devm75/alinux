#include "axml.h"

#include <cstdlib>
#include <cstring>

namespace alinux {
namespace package {
namespace axml {
namespace {

// Chunk types from frameworks/base/libs/androidfw/include/androidfw/ResourceTypes.h
constexpr uint16_t kChunkXml = 0x0003;
constexpr uint16_t kChunkStringPool = 0x0001;
constexpr uint16_t kChunkResourceMap = 0x0180;
constexpr uint16_t kChunkStartNamespace = 0x0100;
constexpr uint16_t kChunkEndNamespace = 0x0101;
constexpr uint16_t kChunkStartElement = 0x0102;
constexpr uint16_t kChunkEndElement = 0x0103;
constexpr uint16_t kChunkCdata = 0x0104;

constexpr uint32_t kStringPoolUtf8Flag = 0x00000100u;

// ResXMLTree_attrExt is 20 bytes and usually sits at attributeStart == 20.
constexpr size_t kAttrExtSize = 20;
constexpr size_t kAttributeSize = 20;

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

// A ResStringPool chunk: length-prefixed UTF-8 or UTF-16 entries addressed by
// 32-bit offsets relative to stringsStart.
class StringPool {
 public:
  bool Parse(const uint8_t* chunk, size_t available, std::string* error) {
    if (available < 28) {
      *error = "string pool header truncated";
      return false;
    }
    if (U16(chunk) != kChunkStringPool) {
      *error = "expected string pool chunk";
      return false;
    }
    const uint16_t header_size = U16(chunk + 2);
    const uint32_t size = U32(chunk + 4);
    const uint32_t count = U32(chunk + 8);
    const uint32_t flags = U32(chunk + 16);
    const uint32_t strings_start = U32(chunk + 20);

    if (header_size < 28 || header_size > size) {
      *error = "invalid string pool header size";
      return false;
    }
    if (size > available) {
      *error = "string pool extends past end of document";
      return false;
    }
    if (count > (size - header_size) / 4) {
      *error = "string pool count exceeds available offsets";
      return false;
    }
    if (strings_start < header_size || strings_start > size) {
      *error = "string data offset outside string pool";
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

  uint32_t count() const { return count_; }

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
    *out = value;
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

}  // namespace

std::string NormalizeAttrName(const std::string& name) {
  size_t colon = name.find(':');
  return colon == std::string::npos ? name : name.substr(colon + 1);
}

const Attr* Node::Find(const std::string& attr_name) const {
  for (const auto& attr : attrs) {
    if (attr.name == attr_name) return &attr;
  }
  return nullptr;
}

bool Node::Has(const std::string& attr_name) const {
  return Find(attr_name) != nullptr;
}

std::string Node::Str(const std::string& attr_name) const {
  const Attr* attr = Find(attr_name);
  return attr ? attr->raw : std::string();
}

uint32_t Node::UInt(const std::string& attr_name, uint32_t fallback) const {
  const Attr* attr = Find(attr_name);
  if (!attr) return fallback;
  if (attr->type == kTypeIntDec || attr->type == kTypeIntHex ||
      attr->type == kTypeIntBoolean) {
    return attr->data;
  }
  if (!attr->raw.empty()) {
    // Some build tools store integers or API codenames as strings.
    char* end = nullptr;
    unsigned long parsed = strtoul(attr->raw.c_str(), &end, 0);
    if (end && *end == '\0') return static_cast<uint32_t>(parsed);
  }
  return fallback;
}

const Node* Node::Child(const std::string& child_name) const {
  for (const auto& child : children) {
    if (child.name == child_name) return &child;
  }
  return nullptr;
}

bool Parse(const std::vector<uint8_t>& bytes, Node& out, std::string* error) {
  std::string local_error;
  std::string* err = error ? error : &local_error;
  out = Node();

  if (bytes.size() < 8) {
    *err = "document is too short";
    return false;
  }
  if (U16(bytes.data()) != kChunkXml) {
    *err = "not a binary XML document";
    return false;
  }
  const uint16_t xml_header_size = U16(bytes.data() + 2);
  const uint32_t xml_size = U32(bytes.data() + 4);
  if (xml_header_size < 8 || xml_header_size > bytes.size()) {
    *err = "invalid document header size";
    return false;
  }
  size_t limit = bytes.size();
  if (xml_size >= 8 && xml_size <= bytes.size()) limit = xml_size;

  // The string pool always follows the document header.
  if (static_cast<size_t>(xml_header_size) + 8 > limit) {
    *err = "missing string pool";
    return false;
  }
  const uint8_t* pool_chunk = bytes.data() + xml_header_size;
  StringPool pool;
  if (!pool.Parse(pool_chunk, limit - xml_header_size, err)) return false;
  const uint32_t pool_size = U32(pool_chunk + 4);
  size_t pos = static_cast<size_t>(xml_header_size) + pool_size;

  // Skip the optional resource map chunk.
  while (pos + 8 <= limit) {
    const uint16_t type = U16(bytes.data() + pos);
    const uint16_t header_size = U16(bytes.data() + pos + 2);
    const uint32_t size = U32(bytes.data() + pos + 4);
    if (size < 8 || header_size < 8 || header_size > size ||
        pos + size > limit) {
      *err = "corrupt chunk header";
      return false;
    }
    if (type == kChunkResourceMap) {
      pos += size;
      continue;
    }
    break;
  }

  out.name = "#document";
  std::vector<Node*> stack;
  stack.push_back(&out);
  bool saw_element = false;

  while (pos + 8 <= limit) {
    const uint16_t type = U16(bytes.data() + pos);
    const uint16_t header_size = U16(bytes.data() + pos + 2);
    const uint32_t size = U32(bytes.data() + pos + 4);
    if (size < 8 || header_size < 8 || header_size > size ||
        pos + size > limit) {
      *err = "corrupt element chunk";
      return false;
    }
    const uint8_t* chunk = bytes.data() + pos;

    if (type == kChunkStartElement) {
      if (static_cast<size_t>(header_size) + kAttrExtSize > size) {
        *err = "truncated start element";
        return false;
      }
      const uint8_t* ext = chunk + header_size;
      const uint32_t name_index = U32(ext + 4);
      const uint16_t attribute_start = U16(ext + 8);
      const uint16_t attribute_size = U16(ext + 10);
      const uint16_t attribute_count = U16(ext + 12);

      Node node;
      if (!pool.Get(name_index, &node.name)) {
        *err = "element name outside string pool";
        return false;
      }

      if (attribute_count > 0) {
        if (attribute_size < kAttributeSize) {
          *err = "attribute record too small";
          return false;
        }
        const size_t attrs_off =
            static_cast<size_t>(header_size) + attribute_start;
        const size_t attrs_len =
            static_cast<size_t>(attribute_count) * attribute_size;
        if (attrs_off > size || attrs_len > size - attrs_off) {
          *err = "attribute array truncated";
          return false;
        }
        for (uint16_t i = 0; i < attribute_count; ++i) {
          const uint8_t* record =
              chunk + attrs_off + static_cast<size_t>(i) * attribute_size;
          Attr attr;
          const uint32_t ns_index = U32(record);
          const uint32_t attr_name_index = U32(record + 4);
          const uint32_t raw_index = U32(record + 8);
          attr.type = record[15];
          attr.data = U32(record + 16);
          if (ns_index != 0xFFFFFFFFu) pool.Get(ns_index, &attr.ns);
          if (!pool.Get(attr_name_index, &attr.name)) continue;
          attr.name = NormalizeAttrName(attr.name);
          if (raw_index != 0xFFFFFFFFu) pool.Get(raw_index, &attr.raw);
          if (attr.raw.empty() && attr.type == kTypeString) {
            pool.Get(attr.data, &attr.raw);
          }
          node.attrs.push_back(std::move(attr));
        }
      }

      stack.back()->children.push_back(std::move(node));
      stack.push_back(&stack.back()->children.back());
      saw_element = true;
    } else if (type == kChunkEndElement) {
      if (stack.size() > 1) stack.pop_back();
    }
    // Namespace and CDATA chunks carry nothing the manifest reader needs.
    pos += size;
  }

  if (!saw_element) {
    *err = "document contains no elements";
    return false;
  }
  return true;
}

}  // namespace axml
}  // namespace package
}  // namespace alinux
