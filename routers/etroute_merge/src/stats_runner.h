#pragma once

#include <string>

bool RunStats(const std::string& device_path,
              const std::string& phys_path,
              int top_n,
              const std::string& argv0,
              int* exit_code,
              std::string* command,
              std::string* error);
