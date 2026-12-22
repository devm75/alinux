#include "proc.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace alinux {
namespace proc {
namespace {

void CloseIfOpen(int fd) {
  if (fd >= 0) ::close(fd);
}

// Read whatever is currently available. Sets *eof when the writer hung up.
std::string Drain(int fd, bool* eof) {
  std::string data;
  char buf[8192];
  for (;;) {
    ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n > 0) {
      data.append(buf, static_cast<size_t>(n));
      continue;
    }
    if (n == 0) {
      *eof = true;
      return data;
    }
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return data;
    *eof = true;
    return data;
  }
}

std::vector<char*> BuildArgv(const std::vector<std::string>& argv) {
  std::vector<char*> args;
  args.reserve(argv.size() + 1);
  for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
  args.push_back(nullptr);
  return args;
}

}  // namespace

std::string Trim(const std::string& s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return std::string();
  size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

std::string Result::Combined() const {
  std::string s = out;
  if (!err.empty()) {
    if (!s.empty() && s.back() != '\n') s += '\n';
    s += err;
  }
  return Trim(s);
}

std::string Result::FirstLine() const {
  std::string s = Combined();
  size_t nl = s.find('\n');
  return nl == std::string::npos ? s : s.substr(0, nl);
}

Result Run(const std::vector<std::string>& argv, bool capture_out,
           bool capture_err, int timeout_ms) {
  Result r;
  if (argv.empty() || argv[0].empty()) return r;

  int out_pipe[2] = {-1, -1};
  int err_pipe[2] = {-1, -1};
  int status_pipe[2] = {-1, -1};  // reports exec() failure to the parent

  if (capture_out && pipe2(out_pipe, O_CLOEXEC) != 0) return r;
  if (capture_err && pipe2(err_pipe, O_CLOEXEC) != 0) {
    CloseIfOpen(out_pipe[0]);
    CloseIfOpen(out_pipe[1]);
    return r;
  }
  if (pipe2(status_pipe, O_CLOEXEC) != 0) {
    CloseIfOpen(out_pipe[0]);
    CloseIfOpen(out_pipe[1]);
    CloseIfOpen(err_pipe[0]);
    CloseIfOpen(err_pipe[1]);
    return r;
  }
  // The child must be able to write here before exec, so CLOEXEC is cleared
  // on the write end; a successful exec leaves it closed anyway.
  fcntl(status_pipe[1], F_SETFD, 0);

  std::vector<char*> args = BuildArgv(argv);
  pid_t pid = fork();
  if (pid < 0) {
    CloseIfOpen(out_pipe[0]);
    CloseIfOpen(out_pipe[1]);
    CloseIfOpen(err_pipe[0]);
    CloseIfOpen(err_pipe[1]);
    CloseIfOpen(status_pipe[0]);
    CloseIfOpen(status_pipe[1]);
    return r;
  }
  if (pid == 0) {
    if (capture_out) {
      dup2(out_pipe[1], STDOUT_FILENO);
      CloseIfOpen(out_pipe[0]);
      CloseIfOpen(out_pipe[1]);
    }
    if (capture_err) {
      dup2(err_pipe[1], STDERR_FILENO);
      CloseIfOpen(err_pipe[0]);
      CloseIfOpen(err_pipe[1]);
    }
    CloseIfOpen(status_pipe[0]);
    execvp(args[0], args.data());
    int exec_errno = errno;
    ssize_t ignored = write(status_pipe[1], &exec_errno, sizeof(exec_errno));
    (void)ignored;
    _exit(127);
  }

  CloseIfOpen(out_pipe[1]);
  CloseIfOpen(err_pipe[1]);
  CloseIfOpen(status_pipe[1]);

  if (capture_out) fcntl(out_pipe[0], F_SETFL, O_NONBLOCK);
  if (capture_err) fcntl(err_pipe[0], F_SETFL, O_NONBLOCK);

  const auto start = std::chrono::steady_clock::now();
  bool out_eof = !capture_out;
  bool err_eof = !capture_err;

  while (!out_eof || !err_eof) {
    struct pollfd fds[2];
    int nfds = 0;
    int out_idx = -1;
    int err_idx = -1;
    if (!out_eof) {
      out_idx = nfds;
      fds[nfds].fd = out_pipe[0];
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      ++nfds;
    }
    if (!err_eof) {
      err_idx = nfds;
      fds[nfds].fd = err_pipe[0];
      fds[nfds].events = POLLIN;
      fds[nfds].revents = 0;
      ++nfds;
    }
    int wait_ms = 200;
    if (timeout_ms > 0) {
      auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - start)
                         .count();
      long left = static_cast<long>(timeout_ms) - static_cast<long>(elapsed);
      if (left <= 0) {
        r.timed_out = true;
        break;
      }
      if (left < wait_ms) wait_ms = static_cast<int>(left);
    }
    int rc = poll(fds, static_cast<nfds_t>(nfds), wait_ms);
    if (rc < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (out_idx >= 0 && (fds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
      r.out += Drain(out_pipe[0], &out_eof);
    }
    if (err_idx >= 0 && (fds[err_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
      r.err += Drain(err_pipe[0], &err_eof);
    }
  }

  if (!out_eof) r.out += Drain(out_pipe[0], &out_eof);
  if (!err_eof) r.err += Drain(err_pipe[0], &err_eof);
  CloseIfOpen(out_pipe[0]);
  CloseIfOpen(err_pipe[0]);

  if (r.timed_out) kill(pid, SIGKILL);

  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) break;
  }
  if (WIFEXITED(status)) {
    r.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    r.signal = WTERMSIG(status);
    r.exit_code = -1;
  }

  int exec_errno = 0;
  ssize_t n = read(status_pipe[0], &exec_errno, sizeof(exec_errno));
  CloseIfOpen(status_pipe[0]);
  r.out = Trim(r.out);
  r.err = Trim(r.err);
  if (n == static_cast<ssize_t>(sizeof(exec_errno))) {
    // execvp failed: the child never became the requested program.
    r.started = false;
    if (r.err.empty()) r.err = std::string("cannot execute: ") + strerror(exec_errno);
    return r;
  }
  r.started = true;
  return r;
}

int SpawnDetached(const std::vector<std::string>& argv,
                  const std::string& log_path) {
  if (argv.empty() || argv[0].empty()) return -1;

  int pid_pipe[2] = {-1, -1};
  if (pipe(pid_pipe) != 0) return -1;

  std::vector<char*> args = BuildArgv(argv);
  pid_t child = fork();
  if (child < 0) {
    CloseIfOpen(pid_pipe[0]);
    CloseIfOpen(pid_pipe[1]);
    return -1;
  }
  if (child == 0) {
    CloseIfOpen(pid_pipe[0]);
    setsid();
    pid_t grandchild = fork();
    if (grandchild < 0) _exit(127);
    if (grandchild > 0) {
      ssize_t ignored = write(pid_pipe[1], &grandchild, sizeof(grandchild));
      (void)ignored;
      _exit(0);
    }
    // Grandchild: detached, reparented to init, owns the redirected stdio.
    int out_fd = -1;
    int devnull = open("/dev/null", O_RDWR);
    if (!log_path.empty()) {
      out_fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    }
    if (out_fd < 0) out_fd = devnull;
    if (devnull >= 0) dup2(devnull, STDIN_FILENO);
    if (out_fd >= 0) {
      dup2(out_fd, STDOUT_FILENO);
      dup2(out_fd, STDERR_FILENO);
    }
    if (devnull > STDERR_FILENO) CloseIfOpen(devnull);
    if (out_fd > STDERR_FILENO && out_fd != devnull) CloseIfOpen(out_fd);
    CloseIfOpen(pid_pipe[1]);
    execvp(args[0], args.data());
    _exit(127);
  }

  CloseIfOpen(pid_pipe[1]);
  pid_t spawned = -1;
  ssize_t n = read(pid_pipe[0], &spawned, sizeof(spawned));
  CloseIfOpen(pid_pipe[0]);
  int status = 0;
  while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }
  if (n != static_cast<ssize_t>(sizeof(spawned))) return -1;
  return static_cast<int>(spawned);
}

bool Which(const std::string& exe, std::string* out_path) {
  if (exe.empty()) return false;
  if (exe.find('/') != std::string::npos) {
    if (access(exe.c_str(), X_OK) == 0) {
      if (out_path) *out_path = exe;
      return true;
    }
    return false;
  }
  const char* path_env = getenv("PATH");
  std::string path = path_env ? path_env : "/usr/local/bin:/usr/bin:/bin";
  size_t start = 0;
  for (;;) {
    size_t end = path.find(':', start);
    std::string dir = (end == std::string::npos)
                          ? path.substr(start)
                          : path.substr(start, end - start);
    if (!dir.empty()) {
      std::string cand = dir + "/" + exe;
      struct stat st;
      if (stat(cand.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
          access(cand.c_str(), X_OK) == 0) {
        if (out_path) *out_path = cand;
        return true;
      }
    }
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return false;
}

bool IsProcessRunning(const std::string& name) {
  if (name.empty()) return false;
  DIR* dir = opendir("/proc");
  if (!dir) return false;
  bool found = false;
  struct dirent* ent = nullptr;
  while (!found && (ent = readdir(dir)) != nullptr) {
    if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
    std::string base = std::string("/proc/") + ent->d_name;

    std::ifstream comm(base + "/comm");
    std::string line;
    if (comm && std::getline(comm, line) && Trim(line) == name) {
      found = true;
      break;
    }
    std::ifstream cmdline(base + "/cmdline");
    if (cmdline) {
      std::string first;
      if (std::getline(cmdline, first, '\0') && !first.empty()) {
        size_t slash = first.find_last_of('/');
        std::string base_name =
            slash == std::string::npos ? first : first.substr(slash + 1);
        if (base_name == name) found = true;
      }
    }
  }
  closedir(dir);
  return found;
}

}  // namespace proc
}  // namespace alinux

