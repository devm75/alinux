#ifndef ALINUX_ASHMEM_H
#define ALINUX_ASHMEM_H

#include <cstdint>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Ashmem (purgeable shared memory) — kernel ashmem or memfd_create fallback
// ---------------------------------------------------------------------------

namespace alinux {
namespace ashmem {

enum class Backend {
  kKernelAshmem,   // /dev/ashmem kernel module
  kMemfd,          // memfd_create + F_ADD_SEALS userspace fallback
  kUnavailable,    // neither available
};

// Information about a created shared memory region.
struct RegionInfo {
  int   fd = -1;                // host-side fd (duplicated into container)
  size_t size = 0;
  bool  purgeable = true;
  Backend backend = Backend::kUnavailable;
  std::string name;
};

// Detect which backend is available.
Backend DetectBackend();

// Create a new ashmem region of size bytes with a name.
RegionInfo CreateRegion(const std::string& name, size_t size);

// Duplicate an existing region fd into another pid's fd table (for container).
int DupIntoPid(int target_pid, int host_fd);

// Set purgeable / non-purgeable.
int SetPurgeable(int fd, bool purgeable);

// Shrink (reclaim) a purgeable region.
int Shrink(int fd);

// Get region size.
int64_t GetSize(int fd);

}  // namespace ashmem
}  // namespace alinux

#endif  // ALINUX_ASHMEM_H