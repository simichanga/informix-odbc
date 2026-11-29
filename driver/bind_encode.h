#pragma once

// Turns a SQLBindParameter binding into a sqli::BindParam.
//
// Most types need nothing beyond the value itself. SQL_TYPE_TIMESTAMP is bound
// as YEAR TO SECOND. INTERVAL parameters take their qualifier from ColumnSize
// (leading precision) and DecimalDigits (fractional seconds) and their value
// from SQL_INTERVAL_STRUCT.

#include "sqli/statement.h"

#include <cstdint>
#include <optional>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <sql.h>
#include <sqlext.h>

namespace ifxodbc {

enum class BindEncodeStatus {
    kOk,
    kUnsupported,  // this (ValueType, ParameterType) pairing isn't implemented yet - maps to HY004/HYC00
};

struct BindEncodeResult {
    BindEncodeStatus status = BindEncodeStatus::kOk;
    ifxsqli::BindParam param;
};

/// Encodes one non-NULL value; the caller handles SQL_NULL_DATA. `strLenOrInd`
/// is a byte count or SQL_NTS for SQL_C_CHAR and is ignored for fixed-width
/// types. `columnSize` and `decimalDigits` matter only for INTERVAL.
[[nodiscard]] BindEncodeResult encodeBindParam(SQLSMALLINT valueType, SQLSMALLINT parameterType,
                                                SQLPOINTER parameterValuePtr, SQLLEN strLenOrInd,
                                                SQLULEN columnSize, SQLSMALLINT decimalDigits);

/// The packed INTERVAL qualifier for an SQL_INTERVAL_* parameter type, its
/// leading precision (1-9) and its fractional-seconds precision. Returns nullopt
/// for an invalid combination.
[[nodiscard]] std::optional<std::uint32_t> intervalEncodedLengthFor(SQLSMALLINT parameterType, SQLULEN columnSize,
                                                                     SQLSMALLINT decimalDigits);

/// Wire type for a ParameterType. NULL binds still advertise the real type.
[[nodiscard]] std::optional<int> ifxTypeForParameterType(SQLSMALLINT parameterType);

} // namespace ifxodbc
