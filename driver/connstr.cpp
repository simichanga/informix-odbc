#include "driver/connstr.h"

#include <cctype>

namespace ifxodbc {

namespace {

std::string toUpper(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

} // namespace

std::map<std::string, std::string> parseConnectionString(std::string_view s) {
    std::map<std::string, std::string> result;
    std::size_t pos = 0;
    while (pos < s.size()) {
        std::size_t eq = s.find('=', pos);
        if (eq == std::string_view::npos) break;
        if (std::size_t semi = s.find(';', pos); semi < eq) {
            pos = semi + 1;
            continue;
        }
        std::string key = toUpper(trim(s.substr(pos, eq - pos)));
        pos = eq + 1;
        while (pos < s.size() && s[pos] == ' ') ++pos;

        std::string value;
        if (pos < s.size() && s[pos] == '{') {
            // Braced value: may contain ';' and '='; "}}" stands for a literal '}'.
            ++pos;
            while (pos < s.size()) {
                if (s[pos] == '}') {
                    if (pos + 1 < s.size() && s[pos + 1] == '}') {
                        value += '}';
                        pos += 2;
                        continue;
                    }
                    ++pos;
                    break;
                }
                value += s[pos++];
            }
            std::size_t semi = s.find(';', pos);
            pos = semi == std::string_view::npos ? s.size() : semi + 1;
        } else {
            std::size_t semi = s.find(';', pos);
            std::size_t end = semi == std::string_view::npos ? s.size() : semi;
            value = std::string(trim(s.substr(pos, end - pos)));
            pos = semi == std::string_view::npos ? s.size() : semi + 1;
        }

        if (!key.empty()) result.try_emplace(std::move(key), std::move(value));
    }
    return result;
}

std::string lookupAny(const std::map<std::string, std::string>& attrs, std::initializer_list<const char*> names,
                       std::string fallback) {
    for (const char* name : names) {
        auto it = attrs.find(name);
        if (it != attrs.end()) return it->second;
    }
    return fallback;
}

} // namespace ifxodbc
