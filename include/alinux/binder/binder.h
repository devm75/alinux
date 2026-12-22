#ifndef ALINUX_BINDER_H
#define ALINUX_BINDER_H

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Userspace Binder IPC (works on kernels without binder_linux)
// ---------------------------------------------------------------------------

namespace alinux {
namespace binder {

// A Binder transaction target.
struct Handle {
  uint32_t idx = 0;   // handle index (0 = service manager)
  uint32_t cookie = 0;
};

// Incoming transaction request.
struct Transaction {
  uint32_t code = 0;
  uint32_t flags = 0;
  uint32_t target_handle = 0;
  std::vector<uint8_t> data;
  std::vector<uint8_t> offsets;
  Handle src_handle;
  pid_t src_pid = 0;
};

// Outgoing reply / response.
struct Reply {
  uint32_t code = 0;
  std::vector<uint8_t> data;
  std::vector<uint8_t> offsets;
  uint32_t status = 0;   // 0 = success
};

// Callback for handling incoming transactions on a binder object.
using TransactionHandler =
    std::function<Reply(const Transaction& txn)>;

// A binder object (service, service manager, etc.) registered in the daemon.
class BinderObject {
 public:
  BinderObject(uint32_t handle_idx, TransactionHandler handler);
  ~BinderObject();

  uint32_t handle_idx() const { return handle_idx_; }
  const TransactionHandler& handler() const { return handler_; }

 private:
  uint32_t handle_idx_;
  TransactionHandler handler_;
};

// ---------------------------------------------------------------------------
// BinderDevice — userspace /dev/binder emulation
// ---------------------------------------------------------------------------

class BinderDevice {
 public:
  BinderDevice();
  ~BinderDevice();

  // Open a binder context for a process. Returns a context handle.
  int OpenContext(pid_t pid);

  // Close a binder context.
  void CloseContext(int ctx_fd);

  // Write / read transactions (mirrors BINDER_WRITE_READ).
  // data: bytes to write (BC_* commands), out: bytes read (BR_* replies).
  int WriteRead(int ctx_fd, const std::vector<uint8_t>& data,
                std::vector<uint8_t>& out, int timeout_ms = -1);

  // Register a service with the internal service manager.
  int RegisterService(const std::string& name, uint32_t handle_idx);

  // Look up a service by name, returns binder handle.
  uint32_t ResolveService(const std::string& name);

  // Deliver a transaction to a target object (called internally).
  Reply DispatchTransaction(uint32_t target_handle, const Transaction& txn);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// Global binder device instance (owned by alinuxd)
// ---------------------------------------------------------------------------

BinderDevice& GlobalBinder();

}  // namespace binder
}  // namespace alinux

#endif  // ALINUX_BINDER_H