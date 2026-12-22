#include "alinux/binder/binder.h"

#include <cstring>
#include <iostream>
#include <mutex>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace alinux {
namespace binder {

namespace {

constexpr uint32_t kBinderCurrentProtocolVersion = 8;
constexpr uint32_t kBC_TRANSACTION = 0;
constexpr uint32_t kBC_REPLY = 1;
constexpr uint32_t kBC_ACQUIRE = 2;
constexpr uint32_t kBC_RELEASE = 3;
constexpr uint32_t kBC_INCREFS = 4;
constexpr uint32_t kBC_DECREFS = 5;
constexpr uint32_t kBR_OK = 0x10000000;
constexpr uint32_t kBR_TRANSACTION = 0x10000001;
constexpr uint32_t kBR_REPLY = 0x10000002;
constexpr uint32_t kBR_DEAD_REPLY = 0x10000004;
constexpr uint32_t kFlagOneWay = 0x00000001;
constexpr char kServiceManagerName[] = "servicemanager";
constexpr uint32_t kServiceManagerHandle = 0;

struct PendingTxn {
  uint32_t target_handle = 0;
  Transaction txn;
  Reply reply;
  bool done = false;
};

}  // namespace

BinderObject::BinderObject(uint32_t handle_idx, TransactionHandler handler)
    : handle_idx_(handle_idx), handler_(std::move(handler)) {}

BinderObject::~BinderObject() = default;

struct BinderDevice::Impl {
  int socket_fd = -1;
  std::mutex mutex;
  std::map<uint32_t, std::unique_ptr<BinderObject>> objects;
  uint32_t next_handle = 1;
  std::map<std::string, uint32_t> service_names;
};

BinderDevice::BinderDevice() : impl_(std::make_unique<Impl>()) {
  impl_->socket_fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
  if (impl_->socket_fd < 0) {
    std::cerr << "[binder] socket failed: " << strerror(errno) << "\n";
    return;
  }

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "/tmp/alinux-binder.sock");

  unlink(addr.sun_path);
  if (bind(impl_->socket_fd, reinterpret_cast<sockaddr*>(&addr),
           sizeof(addr)) < 0) {
    std::cerr << "[binder] bind failed: " << strerror(errno) << "\n";
    close(impl_->socket_fd);
    impl_->socket_fd = -1;
    return;
  }

  if (listen(impl_->socket_fd, 16) < 0) {
    std::cerr << "[binder] listen failed: " << strerror(errno) << "\n";
    close(impl_->socket_fd);
    impl_->socket_fd = -1;
    return;
  }

  impl_->objects[kServiceManagerHandle] =
      std::make_unique<BinderObject>(kServiceManagerHandle, nullptr);
  impl_->service_names[kServiceManagerName] = kServiceManagerHandle;

  std::cerr << "[binder] listening on " << addr.sun_path << "\n";
}

BinderDevice::~BinderDevice() {
  if (impl_->socket_fd >= 0) close(impl_->socket_fd);
}

int BinderDevice::OpenContext(pid_t pid) {
  (void)pid;
  return impl_->socket_fd;
}

void BinderDevice::CloseContext(int ctx_fd) { (void)ctx_fd; }

int BinderDevice::WriteRead(int ctx_fd, const std::vector<uint8_t>& data,
                            std::vector<uint8_t>& out, int timeout_ms) {
  (void)ctx_fd;
  (void)timeout_ms;
  if (impl_->socket_fd < 0) return -1;

  size_t off = 0;
  while (off + sizeof(uint32_t) <= data.size()) {
    uint32_t cmd = 0;
    memcpy(&cmd, data.data() + off, sizeof(uint32_t));
    off += sizeof(uint32_t);

    if (cmd == kBC_TRANSACTION) {
      if (off + 3 * sizeof(uint32_t) > data.size()) break;
      uint32_t target = 0, code = 0, flags = 0;
      memcpy(&target, data.data() + off, sizeof(uint32_t));
      off += sizeof(uint32_t);
      memcpy(&code, data.data() + off, sizeof(uint32_t));
      off += sizeof(uint32_t);
      memcpy(&flags, data.data() + off, sizeof(uint32_t));
      off += sizeof(uint32_t);

      Transaction txn;
      txn.target_handle = target;
      txn.code = code;
      txn.flags = flags;
      txn.data.assign(data.data() + off, data.data() + data.size());

      Reply rep = DispatchTransaction(target, txn);

      uint32_t br_reply = kBR_REPLY;
      out.insert(out.end(),
                 reinterpret_cast<const uint8_t*>(&br_reply),
                 reinterpret_cast<const uint8_t*>(&br_reply) + sizeof(br_reply));
      uint32_t status = rep.status;
      out.insert(out.end(),
                 reinterpret_cast<const uint8_t*>(&status),
                 reinterpret_cast<const uint8_t*>(&status) + sizeof(status));
      out.insert(out.end(), rep.data.begin(), rep.data.end());
    } else if (cmd == kBC_REPLY || cmd == kBC_ACQUIRE ||
               cmd == kBC_RELEASE || cmd == kBC_INCREFS ||
               cmd == kBC_DECREFS) {
      uint32_t br_ok = kBR_OK;
      out.insert(out.end(),
                 reinterpret_cast<const uint8_t*>(&br_ok),
                 reinterpret_cast<const uint8_t*>(&br_ok) + sizeof(br_ok));
    } else {
      uint32_t br_dead = kBR_DEAD_REPLY;
      out.insert(out.end(),
                 reinterpret_cast<const uint8_t*>(&br_dead),
                 reinterpret_cast<const uint8_t*>(&br_dead) + sizeof(br_dead));
      break;
    }
  }

  return static_cast<int>(out.size());
}

int BinderDevice::RegisterService(const std::string& name,
                                  uint32_t handle_idx) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->service_names[name] = handle_idx;
  return 0;
}

uint32_t BinderDevice::ResolveService(const std::string& name) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  auto it = impl_->service_names.find(name);
  if (it == impl_->service_names.end()) return 0;
  return it->second;
}

Reply BinderDevice::DispatchTransaction(uint32_t target_handle,
                                        const Transaction& txn) {
  Reply rep;
  rep.code = txn.code;
  rep.status = 0;

  std::lock_guard<std::mutex> lock(impl_->mutex);

  auto it = impl_->objects.find(target_handle);
  if (it == impl_->objects.end()) {
    rep.status = -1;
    return rep;
  }

  const auto& obj = it->second;
  if (!obj->handler()) {
    rep.status = -2;
    return rep;
  }

  return obj->handler()(txn);
}

BinderDevice& GlobalBinder() {
  static BinderDevice device;
  return device;
}

}  // namespace binder
}  // namespace alinux
