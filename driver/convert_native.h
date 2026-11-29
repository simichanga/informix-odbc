#pragma once

// Conversions to native C types: integers, doubles, and the DATE, TIMESTAMP
// and INTERVAL structs. Text conversion lives in convert.h.

#include "sqli/error.h"
#include "sqli/statement.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <sql.h>
#include <sqlext.h>

#include <cstddef>
#include <expected>
#include <span>

namespace ifxodbc {

enum class NativeConvertStatus {
    kOk,
    kNull,
    kOverflow,    // source value doesn't fit in the requested C type - maps to 22003
    kUnsupported, // this (source Informix type, target C type) pairing isn't implemented - maps to HYC00
};

struct NativeConvertResult {
    NativeConvertStatus status = NativeConvertStatus::kOk;
};

/// Whether this module handles `targetType`.
[[nodiscard]] bool isNativeTargetType(SQLSMALLINT targetType);

/// Decodes `raw` and writes it to the application buffer as `targetType`. The
/// outer error is a malformed wire value; `status` reports NULL, overflow or an
/// unsupported conversion for the caller to map to a SQLSTATE.
[[nodiscard]] std::expected<NativeConvertResult, ifxsqli::Error>
writeNativeCell(const ifxsqli::ColumnDesc& col, std::span<const std::byte> raw, SQLSMALLINT targetType,
                SQLPOINTER targetValuePtr, SQLLEN bufferLength, SQLLEN* strLenOrIndPtr);

} // namespace ifxodbc
