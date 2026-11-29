#pragma once


#include <map>
#include <string>
#include <string_view>

namespace ifxodbc {

/// Parses "KEY=value;..." with upper-cased keys. Braced values may contain ';'
/// and '=', with "}}" standing for '}'. The first occurrence of a key wins.
[[nodiscard]] std::map<std::string, std::string> parseConnectionString(std::string_view s);

/// The first of `names` present in `attrs`, or `fallback`.
[[nodiscard]] std::string lookupAny(const std::map<std::string, std::string>& attrs,
                                     std::initializer_list<const char*> names, std::string fallback = "");

} // namespace ifxodbc
