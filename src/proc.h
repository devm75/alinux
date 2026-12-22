#ifndef ALINUX_PROC_H
#define ALINUX_PROC_H

#include <string>
#include <vector>

namespace alinux {
namespace proc {

// Result of running a child program.
struct Result {
  bool started = false;   // fork/exec succeeded
  bool timed_out = false; // child was killed after timeout
  int exit_code = -1;     // -1 when signalled or never started
  int signal = 0;         // terminating signal, 0 if exited normally
  std::string out;        // captured stdout
  std::string err;        // captured stderr

  bool ok() const { return started && !timed_out && exit_code == 0; }
  std::string Combined() const;  // stdout + stderr, trimmed
  std::string FirstLine() const;
};

// Execute argv[0] with the given argv vector. No shell is involved, so
// arguments are passed through literally. Streams that are not captured are
// inherited from the calling process (lets a child talk to the terminal).
Result Run(const std::vector<std::string>& argv,
           bool capture_out = true,
           bool capture_err = true,
           int timeout_ms = 120000);

// Start a program in its own session with stdio redirected (default:
// /dev/null). Used for daemons such as the Waydroid session. Returns the pid,
// or -1 on failure.
int SpawnDetached(const std::vector<std::string>& argv,
                  const std::string& log_path = "");

// Resolve an executable through PATH, or accept an existing path as-is.
bool Which(const std::string& exe, std::string* out_path = nullptr);

// True if a live process whose comm or argv[0] basename equals name exists.
bool IsProcessRunning(const std::string& name);

std::string Trim(const std::string& s);

}  // namespace proc
}  // namespace alinux

#endif  // ALINUX_PROC_H
