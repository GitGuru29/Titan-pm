#pragma once

#include <optional>
#include <string>
#include <vector>

#include "titanpkg/config.hpp"

namespace titanpkg {

int run_tui(
    const Config& config,
    const std::vector<RepoConfig>& repos,
    const std::string& self_exe,
    const std::optional<std::string>& root_arg,
    const std::optional<std::string>& config_arg,
    bool offline);

}  // namespace titanpkg
