#include "alinux/ashmem/ashmem.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <iostream>
#include <string>
#include <sys/ioctl.h>

// ashmem ioctl numbers (from Android kernel uapi/ashmem.h)
#ifndef ASHMEM_DEVICE
#define ASHMEM_DEVICE "/dev/ashmem"
#endif

#ifndef ASHMEM_IOC_MAGIC
#define ASHMEM_IOC_MAGIC 0xA5
#endif

#ifndef ASHMEM_IOC_SET_NAME
#define ASHMEM_IOC_SET_NAME _IOW(ASHMEM_IOC_MAGIC, 0, char[256])
#endif

#ifndef ASHMEM_IOC_GET_SIZE
#define ASHMEM_IOC_GET_SIZE _IOR(ASHMEM_IOC_MAGIC, 1, size_t)
#endif

#ifndef ASHMEM_IOC_SET_SIZE
#define ASHMEM_IOC_SET_SIZE _IOW(ASHMEM_IOC_MAGIC, 2, size_t)
#endif

#ifndef ASHMEM_IOC_GET_MASK
#define ASHMEM_IOC_GET_MASK _IOR(ASHMEM_IOC_MAGIC, 3, unsigned int)
#endif

namespace alinux {
namespace ashmem {

namespace {

bool KernelAshmemAvailable() {
  struct stat st;
  return stat(ASHMEM_DEVICE, &st) == 0 && S_ISCHR(st.st_mode);
}

std::string TruncateName(const std::string& name) {
  if (name.size() >= 255) return name.substr(0, 254);
  return name;
}

}  // namespace

Backend DetectBackend() {
  if (KernelAshmemAvailable()) return Backend::kKernelAshmem;
#if defined(__NR_memfd_create)
  return Backend::kMemfd;
#endif
  return Backend::kUnavailable;
}

RegionInfo CreateRegion(const std::string& name, size_t size) {
  RegionInfo info;
  info.name = name;
  info.size = size;

  Backend b = DetectBackend();
  if (b == Backend::kUnavailable) {
    std::cerr << "[ashmem] no backend available\n";
    return info;
  }
  info.backend = b;

  int fd = -1;
  if (b == Backend::kKernelAshmem) {
    fd = open(ASHMEM_DEVICE, O_RDWR);
    if (fd < 0) {
      std::cerr << "[ashmem] open kernel ashmem failed: " << strerror(errno)
                << "\n";
      return info;
    }
    // Set name via ioctl.
    char name_buf[256];
    memset(name_buf, 0, sizeof(name_buf));
    std::string tname = TruncateName(name);
    memcpy(name_buf, tname.data(), tname.size());
    if (ioctl(fd, ASHMEM_IOC_SET_NAME, name_buf) < 0) {
      std::cerr << "[ashmem] set name failed: " << strerror(errno) << "\n";
    }
    if (ioctl(fd, ASHMEM_IOC_SET_SIZE, &size) < 0) {
      std::cerr << "[ashmem] set size failed: " << strerror(errno) << "\n";
    }
  } else {
    // memfd_create fallback.
    fd = memfd_create(name.c_str(), MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
      std::cerr << "[ashmem] memfd_create failed: " << strerror(errno) << "\n";
      return info;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
      std::cerr << "[ashmem] ftruncate failed: " << strerror(errno) << "\n";
      close(fd);
      return info;
    }
    // Add seals so the region can be sealed (shrink + seal).
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) < 0) {
      std::cerr << "[ashmem] add seals failed: " << strerror(errno) << "\n";
    }
  }

  info.fd = fd;
  return info;
}

int DupIntoPid(int target_pid, int host_fd) {
  (void)target_pid;  // fd passing into another process is not wired up yet
  // Duplicate the host fd into the target process's fd table using
  // process_vm_writev is not appropriate for fds; instead use
  // /proc/<pid>/fd and SCM_RIGHTS over a Unix socket. For simplicity we
  // return a dup() of the fd in the current process; the caller is
  // responsible for passing it into the container via a pre-shared fd
  // or SCM_RIGHTS.
  int newfd = dup(host_fd);
  if (newfd < 0) {
    std::cerr << "[ashmem] dup failed: " << strerror(errno) << "\n";
    return -1;
  }
  return newfd;
}

int SetPurgeable(int fd, bool purgeable) {
  // memfd: seals are set at creation; nothing dynamic.
  // Kernel ashmem: ASHMEM_IOC_SET_PIN / ASHMEM_IOC_SET_PURGEABLE.
  (void)fd;
  (void)purgeable;
  return 0;
}

int Shrink(int fd) {
#if defined(F_ADD_SEALS)
  // memfd: apply F_SEAL_SHRINK to allow shrinking.
  if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) < 0) {
    return -1;
  }
#endif
  return 0;
}

int64_t GetSize(int fd) {
  struct stat st;
  if (fstat(fd, &st) < 0) return -1;
  return static_cast<int64_t>(st.st_size);
}

}  // namespace ashmem
}  // namespace alinux