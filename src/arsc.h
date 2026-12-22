#ifndef ALINUX_ARSC_H
#define ALINUX_ARSC_H

#include <cstdint>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Android compiled resource table (resources.arsc) reader.
//
// Resolves @string/... and @mipmap/... / @drawable/... resource IDs found in
// compiled AndroidManifest.xml files so alinux can display the real app label
// and extract the real launcher icon.
// ---------------------------------------------------------------------------

namespace alinux {
namespace package {
namespace arsc {

struct ResourceTable {
  // Opaque parsed entries indexed by resource id (0xPPTTEEEE).
  struct StringCandidate {
    std::string value;
    bool is_default_locale = false;
    bool is_english = false;
    bool is_string = false;  // true for TYPE_STRING (0x03)
    uint16_t density = 0;    // ResTable_config.density (0 = default)
  };

  struct Entry {
    uint32_t id = 0;
    std::vector<StringCandidate> candidates;
  };

  std::vector<Entry> entries;

  // Return the best resolved string for a resource ID (preferring default or
  // English locale for labels, or non-empty file path for icons).
  bool ResolveString(uint32_t res_id, std::string* out) const;

  // Return the best resolved file path (res/...) for an icon/drawable ID,
  // preferring higher raster densities (.png/.webp/.jpg over .xml).
  bool ResolveIconPath(uint32_t res_id, std::string* out) const;
};

// Parse a complete resources.arsc binary blob. Returns false and sets *error
// on malformed input.
bool Parse(const std::vector<uint8_t>& bytes, ResourceTable& out,
           std::string* error = nullptr);

}  // namespace arsc
}  // namespace package
}  // namespace alinux

#endif  // ALINUX_ARSC_H
