#pragma once

#include <optional>
#include <string>
#include <tuple>

namespace titanpkg {

std::tuple<std::string, std::string, std::optional<std::string>> parse_evr(const std::string& evr);
int vercmp(const std::string& a, const std::string& b);

}  // namespace titanpkg
