#ifndef ALINUX_AXML_H
#define ALINUX_AXML_H

#include <cstdint>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Android binary XML (AXML) reader.
//
// Compiled AndroidManifest.xml files are not text: they are a chunked binary
// format with a string pool and typed attribute values. This reader turns them
// into a small DOM so callers can ask ordinary questions by element name.
// ---------------------------------------------------------------------------

namespace alinux {
namespace package {
namespace axml {

// Typed value data types (Res_value.dataType).
enum ValueType : uint8_t {
  kTypeNull = 0x00,
  kTypeReference = 0x01,
  kTypeAttribute = 0x02,
  kTypeString = 0x03,
  kTypeFloat = 0x04,
  kTypeIntDec = 0x10,
  kTypeIntHex = 0x11,
  kTypeIntBoolean = 0x12,
};

struct Attr {
  std::string ns;    // namespace URI ("http://schemas.android.com/apk/res/android")
  std::string name;  // attribute name without any namespace prefix
  std::string raw;   // raw string form when the compiler stored one
  uint8_t type = kTypeNull;
  uint32_t data = 0;  // type-specific payload (e.g. string pool index)
};

struct Node {
  std::string name;
  std::vector<Attr> attrs;
  std::vector<Node> children;

  const Attr* Find(const std::string& attr_name) const;
  bool Has(const std::string& attr_name) const;
  std::string Str(const std::string& attr_name) const;
  uint32_t UInt(const std::string& attr_name, uint32_t fallback = 0) const;
  const Node* Child(const std::string& child_name) const;
};

// Parse a complete binary XML document. On failure returns false and sets
// *error to a short reason.
bool Parse(const std::vector<uint8_t>& bytes, Node& out, std::string* error);

// Strip a namespace prefix ("android:name" -> "name") and lowercase nothing.
std::string NormalizeAttrName(const std::string& name);

}  // namespace axml
}  // namespace package
}  // namespace alinux

#endif  // ALINUX_AXML_H
