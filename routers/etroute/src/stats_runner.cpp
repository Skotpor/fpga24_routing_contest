#include "stats_runner.h"

#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>
#include <sys/wait.h>

namespace {

std::string ShellEscape(const std::string& value) {
  std::string escaped = "'";
  for (char c : value) {
    if (c == '\'') {
      escaped += "'\"'\"'";
    } else {
      escaped += c;
    }
  }
  escaped += "'";
  return escaped;
}

std::filesystem::path ResolveScriptPath(const std::string& argv0) {
  std::vector<std::filesystem::path> candidates;

  std::error_code ec;
  std::filesystem::path exe_path = std::filesystem::absolute(argv0, ec);
  if (!ec) {
    candidates.push_back(exe_path.parent_path().parent_path() / "tools" /
                         "etroute_stats.py");
  }

  candidates.push_back(std::filesystem::current_path() / "routers" / "etroute" /
                       "tools" / "etroute_stats.py");

  for (const auto& candidate : candidates) {
    if (std::filesystem::exists(candidate)) {
      return candidate;
    }
  }
  return {};
}

}  // namespace

bool RunStats(const std::string& device_path,
              const std::string& phys_path,
              int top_n,
              const std::string& argv0,
              int* exit_code,
              std::string* command_out,
              std::string* error) {
  if (exit_code) {
    *exit_code = 0;
  }
  std::filesystem::path script_path = ResolveScriptPath(argv0);
  std::string script_arg = script_path.empty() ? "<missing>" : script_path.string();
  std::ostringstream command;
  command << "python3 " << ShellEscape(script_arg)
          << " --device " << ShellEscape(device_path) << " --phys "
          << ShellEscape(phys_path) << " --top " << top_n;
  if (command_out) {
    *command_out = command.str();
  }

  if (script_path.empty()) {
    if (exit_code) {
      *exit_code = -1;
    }
    if (error) {
      *error = "Stats script not found (expected routers/etroute/tools/etroute_stats.py).";
    }
    return false;
  }

  int rc = std::system(command.str().c_str());
  if (rc == -1) {
    if (exit_code) {
      *exit_code = -1;
    }
    if (error) {
      *error = "Failed to launch stats script.";
    }
    return false;
  }
  if (WIFEXITED(rc) && WEXITSTATUS(rc) == 0) {
    if (exit_code) {
      *exit_code = 0;
    }
    return true;
  }
  if (error) {
    if (WIFEXITED(rc)) {
      *error = "Stats script failed with exit code " + std::to_string(WEXITSTATUS(rc));
    } else if (WIFSIGNALED(rc)) {
      *error = "Stats script terminated by signal " + std::to_string(WTERMSIG(rc));
    } else {
      *error = "Stats script failed with status " + std::to_string(rc);
    }
  }
  if (exit_code) {
    if (WIFEXITED(rc)) {
      *exit_code = WEXITSTATUS(rc);
    } else if (WIFSIGNALED(rc)) {
      *exit_code = 128 + WTERMSIG(rc);
    } else {
      *exit_code = rc;
    }
  }
  return false;
}
