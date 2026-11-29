#pragma once

#include <optional>
#include <string>

namespace ifxodbc {

/// The target of a leading "insert into <name>", with <name> taken up to
/// whitespace or '(' (so owner.table and db@server:owner.table work), or
/// nullopt. Needed for BLOB/CLOB binds, since DESCRIBE names the column but
/// not the table.
[[nodiscard]] std::optional<std::string> parseInsertTableName(const std::string& sql);

} // namespace ifxodbc
