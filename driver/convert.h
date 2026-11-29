#pragma once

// Renders a fetched column as text, for SQL_C_CHAR and SQL_C_DEFAULT.

#include "sqli/error.h"
#include "sqli/statement.h"

#include <cstddef>
#include <expected>
#include <span>
#include <string>

namespace ifxodbc {

struct CellText {
    bool isNull = false;
    std::string text; // meaningless if isNull
};

[[nodiscard]] std::expected<CellText, ifxsqli::Error> formatCellAsText(const ifxsqli::ColumnDesc& col,
                                                                         std::span<const std::byte> raw);

} // namespace ifxodbc
