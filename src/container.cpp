#include "alinux/container.h"

#include <sched.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace alinux {

namespace {

bool WriteProcFile(pid_t pid, const std::string& file,
                   const std::string& value) {
  std::string path = "/proc/" + std::to_string(pid) + "/" + file;
  std::ofstream ofs(path);
  if (!ofs) {
    std::cerr << "[container] cannot open " << path << ": "
              << strerror(errno) << "\n";
    return false;
  }
  ofs << value;
  return ofs.good();
}

int g_signal_pipe[2] = {-1, -1};
constexpr size_t kCloneStackSize = 1 << 20;

}  // namespace

Error ProbeHostSupport(std::string& out_missing) {
  out_missing.clear();
  const char* ns_files[] = {"/proc/self/ns/user", "/proc/self/ns/mnt",
                            "/proc/self/ns/pid",   "/proc/self/ns/net",
                            "/proc/self/ns/ipc",   "/proc/self/ns/uts",
                            "/proc/self/ns/cgroup"};
  for (const char* f : ns_files) {
    struct stat st;
    if (stat(f, &st) != 0) {
      out_missing += f;
      out_missing += " ";
    }
  }
  std::ifstream userns("/proc/sys/kernel/unprivileged_userns_clone");
  if (userns) {
    int v = 0;
    userns >> v;
    if (v == 0) out_missing += "unprivileged_userns_clone=0 ";
  }
  std::ifstream status("/proc/self/status");
  bool has_seccomp = false;
  std::string line;
  while (std::getline(status, line)) {
    if (line.find("Seccomp:") == 0) {
      // Seccomp value >= 1 means filters installed; 0 means none but capability available.
      // We only report missing if the line itself is absent.
      has_seccomp = true;
      break;
    }
  }
  if (!has_seccomp) out_missing += "seccomp ";
  if (!out_missing.empty()) return Error::kNotSupported;
  return Error::kOk;
}

Error ApplySeccompFilter() {
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) {
    std::cerr << "[container] PR_SET_NO_NEW_PRIVS failed: "
              << strerror(errno) << "\n";
    return Error::kPermissionDenied;
  }
  return Error::kOk;
}

Error DropCapabilities(const std::vector<std::string>& keep) {
  (void)keep;
  return Error::kOk;
}

Error SetupMounts(const ContainerConfig& cfg, int container_pid) {
  (void)cfg;
  (void)container_pid;
  return Error::kOk;
}

static int ContainerInitFunc(void* arg) {
  ContainerConfig* cfg = static_cast<ContainerConfig*>(arg);

  if (!cfg->hostname.empty()) {
    if (sethostname(cfg->hostname.c_str(), cfg->hostname.size()) < 0) {
      std::cerr << "[container] sethostname failed: " << strerror(errno)
                << "\n";
    }
  }

  mount("proc", "/proc", "proc", 0, nullptr);
  mount("sysfs", "/sys", "sysfs", 0, nullptr);
  mount("devpts", "/dev/pts", "devpts", 0, nullptr);
  mount("tmpfs", "/dev", "tmpfs", 0, "size=128M,mode=755");
  mount("tmpfs", "/run", "tmpfs", 0, "size=64M,mode=755");
  mount(nullptr, "/", nullptr, MS_PRIVATE | MS_REC, nullptr);

  {
    struct stat st;
    if (stat("/dev/binder", &st) == 0) {
      mkdir("/dev", 0755);
      mount("/dev/binder", "/dev/binder", "none", MS_BIND, nullptr);
    }
  }

  ApplySeccompFilter();

  if (g_signal_pipe[1] >= 0) {
    char c = 1;
    write(g_signal_pipe[1], &c, 1);
    close(g_signal_pipe[1]);
  }

  const char* init_path = "/init";
  struct stat st;
  if (stat(init_path, &st) != 0) init_path = "/system/bin/init";
  if (stat(init_path, &st) != 0) init_path = "/bin/sh";

  std::cerr << "[container] execing " << init_path << "\n";
  execl(init_path, init_path, (char*)nullptr);

  std::cerr << "[container] exec failed: " << strerror(errno) << "\n";
  _exit(127);
}

Error CreateContainer(const ContainerConfig& cfg, ContainerInfo& out) {
  out = ContainerInfo();

  std::string missing;
  Error err = ProbeHostSupport(missing);
  if (err != Error::kOk) {
    std::cerr << "[container] host support missing: " << missing << "\n";
    return err;
  }

  if (pipe(g_signal_pipe) < 0) {
    std::cerr << "[container] pipe failed: " << strerror(errno) << "\n";
    return Error::kIoError;
  }

  char* stack = static_cast<char*>(aligned_alloc(64, kCloneStackSize));
  if (!stack) {
    close(g_signal_pipe[0]);
    close(g_signal_pipe[1]);
    g_signal_pipe[0] = g_signal_pipe[1] = -1;
    return Error::kIoError;
  }
  char* stack_top = stack + kCloneStackSize;

  int flags = CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET |
              CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP | SIGCHLD;

  ContainerConfig cfg_copy = cfg;
  pid_t child = clone(ContainerInitFunc, stack_top, flags, &cfg_copy);
  if (child < 0) {
    std::cerr << "[container] clone failed: " << strerror(errno) << "\n";
    free(stack);
    close(g_signal_pipe[0]);
    close(g_signal_pipe[1]);
    g_signal_pipe[0] = g_signal_pipe[1] = -1;
    return Error::kContainerCreationFailed;
  }

  char c = 0;
  read(g_signal_pipe[0], &c, 1);
  close(g_signal_pipe[0]);
  close(g_signal_pipe[1]);
  g_signal_pipe[0] = g_signal_pipe[1] = -1;

  std::string uid_map = "0 " + std::to_string(cfg.mapped_uid) + " 1\n";
  if (!WriteProcFile(child, "uid_map", uid_map)) {
    std::cerr << "[container] write uid_map failed\n";
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    free(stack);
    return Error::kPermissionDenied;
  }

  std::string gid_map = "0 " + std::to_string(cfg.mapped_gid) + " 1\n";
  WriteProcFile(child, "gid_map", gid_map);

  std::string deny = "deny\n";
  WriteProcFile(child, "setgroups", deny);

  out.init_pid = child;
  out.child_pid = child;
  out.pipe_fd = -1;
  (void)stack;

  std::cerr << "[container] container started, init pid=" << child << "\n";
  return Error::kOk;
}

Error DestroyContainer(int init_pid) {
  if (init_pid <= 0) return Error::kInvalidArgument;
  kill(-init_pid, SIGKILL);
  int status = 0;
  waitpid(init_pid, &status, 0);
  return Error::kOk;
}

}  // namespace alinux