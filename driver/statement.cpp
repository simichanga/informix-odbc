
#include "driver/bind_encode.h"
#include "driver/convert.h"
#include "driver/convert_native.h"
#include "driver/error_map.h"
#include "driver/handles.h"
#include "driver/insert_table_name.h"
#include "sqli/types.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <span>
#include <string_view>

using namespace ifxodbc;

namespace {

std::string toStdString(SQLCHAR* text, SQLINTEGER length) {
    if (!text) return {};
    if (length == SQL_NTS) return reinterpret_cast<const char*>(text);
    return std::string(reinterpret_cast<const char*>(text), static_cast<std::size_t>(length));
}

// SQLGetData/SQLBindCol character contract: copy up to BufferLength-1 bytes
// plus a NUL and report the full length. Returns true if truncated (01004).
bool writeCharResult(const CellText& cell, SQLPOINTER targetValuePtr, SQLLEN bufferLength, SQLLEN* strLenOrIndPtr) {
    if (cell.isNull) {
        if (strLenOrIndPtr) *strLenOrIndPtr = SQL_NULL_DATA;
        return false;
    }
    auto fullLen = static_cast<SQLLEN>(cell.text.size());
    if (strLenOrIndPtr) *strLenOrIndPtr = fullLen;
    if (!targetValuePtr || bufferLength <= 0) return false;

    auto toCopy = std::min<SQLLEN>(fullLen, bufferLength - 1);
    std::memcpy(targetValuePtr, cell.text.data(), static_cast<std::size_t>(toCopy));
    static_cast<char*>(targetValuePtr)[toCopy] = '\0';
    return toCopy < fullLen;
}

bool isSmartLobColumn(const ifxsqli::ColumnDesc& col) {
    return col.ifxType == ifxsqli::ifxtype::kBoolean &&
           (col.extendedTypeName == "blob" || col.extendedTypeName == "clob");
}

SQLSMALLINT sqlTypeFor(const ifxsqli::ColumnDesc& col) {
    using namespace ifxsqli::ifxtype;
    if (isSmartLobColumn(col)) {
        return col.extendedTypeName == "clob" ? SQL_LONGVARCHAR : SQL_LONGVARBINARY;
    }
    switch (col.ifxType) {
        case kSmallInt: return SQL_SMALLINT;
        case kInteger:
        case kSerial: return SQL_INTEGER;
        case kBigInt:
        case kBigSerial: return SQL_BIGINT;
        case kChar: return SQL_CHAR;
        case kVarchar:
        case kNVarchar: return SQL_VARCHAR;
        case kDecimal: return SQL_DECIMAL;
        case kDate: return SQL_TYPE_DATE;
        case kDatetime: return SQL_TYPE_TIMESTAMP;
        case kBoolean: return SQL_BIT;
        case kFloat: return SQL_DOUBLE;
        case kSmallFloat: return SQL_REAL;
        case kByte: return SQL_LONGVARBINARY;
        case kText: return SQL_LONGVARCHAR;
        default: return SQL_VARCHAR; // anything else is rendered as text
    }
}

SQLULEN columnSizeFor(const ifxsqli::ColumnDesc& col) {
    using namespace ifxsqli::ifxtype;
    if (isSmartLobColumn(col)) return 2147483647;
    switch (col.ifxType) {
        case kSmallInt: return 5;
        case kInteger:
        case kSerial: return 10;
        case kBigInt:
        case kBigSerial: return 19;
        case kChar:
        case kVarchar:
        case kNVarchar: return col.encodedLength;
        case kDecimal: return (col.encodedLength >> 8) & 0xFF;
        case kDate: return 10;     // "YYYY-MM-DD"
        case kDatetime: return 19; // "YYYY-MM-DD HH:MM:SS"
        case kBoolean: return 1;
        case kFloat: return 15; // SQL_DOUBLE's standard COLUMN_SIZE (ODBC spec)
        case kSmallFloat:
            return 7; // SQL_REAL's standard COLUMN_SIZE (ODBC spec)
        // Long types report the conventional "unbounded" size.
        case kByte:
        case kText: return 2147483647;
        default: return 0;
    }
}

SQLSMALLINT decimalDigitsFor(const ifxsqli::ColumnDesc& col) {
    return (col.ifxType == ifxsqli::ifxtype::kDecimal) ? static_cast<SQLSMALLINT>(col.encodedLength & 0xFF) : 0;
}

// Hands the next piece of a loaded LOB to the caller, reporting the remaining
// length.
SQLRETURN writeLobBytesFromState(DiagQueue& diag, LobFetchState& st, SQLSMALLINT effectiveType,
                                 SQLPOINTER targetValuePtr, SQLLEN bufferLength, SQLLEN* strLenOrIndPtr) {
    std::size_t available = st.content.size() - st.offset;
    std::size_t capacity = 0;
    if (bufferLength > 0) {
        capacity = effectiveType == SQL_C_CHAR ? static_cast<std::size_t>(bufferLength) - 1
                                               : static_cast<std::size_t>(bufferLength);
    }
    std::size_t toCopy = capacity < available ? capacity : available;
    if (targetValuePtr && toCopy > 0) {
        std::memcpy(targetValuePtr, st.content.data() + st.offset, toCopy);
    }
    if (effectiveType == SQL_C_CHAR && targetValuePtr && bufferLength > 0) {
        static_cast<char*>(targetValuePtr)[toCopy] = '\0';
    }
    if (strLenOrIndPtr) *strLenOrIndPtr = static_cast<SQLLEN>(available);
    st.offset += toCopy;
    bool truncated = toCopy < available;
    if (!truncated) st.exhausted = true;
    if (truncated) {
        postDriverError(diag, "01004", "string data, right-truncated");
        return SQL_SUCCESS_WITH_INFO;
    }
    return SQL_SUCCESS;
}

// BYTE/TEXT values need a second round trip, since the row only holds the
// descriptor. `state` is null for SQLBindCol (one-shot, truncating) and
// persistent for SQLGetData, so repeated calls continue where they left off.
SQLRETURN writeSimpleLobColumnValue(OdbcStatement* s, const ifxsqli::ColumnDesc& col, std::span<const std::byte> raw,
                                    SQLSMALLINT targetType, SQLPOINTER targetValuePtr, SQLLEN bufferLength,
                                    SQLLEN* strLenOrIndPtr, LobFetchState* state) {
    if (raw.size() != ifxsqli::kSimpleLobDescriptorSize) {
        postDriverError(s->diag, "HY000", "malformed simple LOB descriptor");
        return SQL_ERROR;
    }
    if (std::to_integer<unsigned>(raw[38]) == 0 && std::to_integer<unsigned>(raw[39]) == 1) {
        if (strLenOrIndPtr) *strLenOrIndPtr = SQL_NULL_DATA;
        return SQL_SUCCESS;
    }

    SQLSMALLINT effectiveType = targetType;
    if (effectiveType == SQL_C_DEFAULT) {
        effectiveType = (col.ifxType == ifxsqli::ifxtype::kText) ? SQL_C_CHAR : SQL_C_BINARY;
    }
    if (effectiveType != SQL_C_CHAR && effectiveType != SQL_C_BINARY) {
        postDriverError(s->diag, "07006", "restricted data type attribute violation");
        return SQL_ERROR;
    }

    LobFetchState localState;
    LobFetchState& st = state ? *state : localState;
    if (st.exhausted) return SQL_NO_DATA;
    if (!st.loaded) {
        auto content = s->conn->sqli->fetchSimpleLob(raw);
        if (!content) {
            postSqliError(s->diag, content.error());
            return SQL_ERROR;
        }
        st.content = std::move(*content);
        st.loaded = true;
    }
    return writeLobBytesFromState(s->diag, st, effectiveType, targetValuePtr, bufferLength, strLenOrIndPtr);
}

// BLOB/CLOB counterpart. `raw` is null flag, length and locator.
SQLRETURN writeSmartLobColumnValue(OdbcStatement* s, const ifxsqli::ColumnDesc& col, std::span<const std::byte> raw,
                                   SQLSMALLINT targetType, SQLPOINTER targetValuePtr, SQLLEN bufferLength,
                                   SQLLEN* strLenOrIndPtr, LobFetchState* state) {
    if (raw.empty()) {
        postDriverError(s->diag, "HY000", "malformed smart LOB column");
        return SQL_ERROR;
    }
    if (raw[0] == std::byte{1}) {
        if (strLenOrIndPtr) *strLenOrIndPtr = SQL_NULL_DATA;
        return SQL_SUCCESS;
    }

    SQLSMALLINT effectiveType = targetType;
    if (effectiveType == SQL_C_DEFAULT) {
        effectiveType = (col.extendedTypeName == "clob") ? SQL_C_CHAR : SQL_C_BINARY;
    }
    if (effectiveType != SQL_C_CHAR && effectiveType != SQL_C_BINARY) {
        postDriverError(s->diag, "07006", "restricted data type attribute violation");
        return SQL_ERROR;
    }

    LobFetchState localState;
    LobFetchState& st = state ? *state : localState;
    if (st.exhausted) return SQL_NO_DATA;
    if (!st.loaded) {
        auto content = s->conn->sqli->fetchSmartLob(raw.subspan(1));
        if (!content) {
            postSqliError(s->diag, content.error());
            return SQL_ERROR;
        }
        st.content = std::move(*content);
        st.loaded = true;
    }
    return writeLobBytesFromState(s->diag, st, effectiveType, targetValuePtr, bufferLength, strLenOrIndPtr);
}

const char* typeNameFor(const ifxsqli::ColumnDesc& col) {
    using namespace ifxsqli::ifxtype;
    if (isSmartLobColumn(col)) return col.extendedTypeName == "clob" ? "clob" : "blob";
    switch (col.ifxType) {
        case kChar: return "char";
        case kSmallInt: return "smallint";
        case kInteger: return "integer";
        case kFloat: return "float";
        case kSmallFloat: return "smallfloat";
        case kDecimal: return "decimal";
        case kSerial: return "serial";
        case kDate: return "date";
        case kDatetime: return "datetime";
        case kByte: return "byte";
        case kText: return "text";
        case kVarchar: return "varchar";
        case kInterval: return "interval";
        case kNVarchar: return "nvarchar";
        case kBoolean: return "boolean";
        case kBigInt: return "bigint";
        case kBigSerial: return "bigserial";
        default: return col.extendedTypeName.empty() ? "unknown" : col.extendedTypeName.c_str();
    }
}

// Writes one cell to an application buffer as the requested C type and posts
// the matching diagnostic. `lobState` only matters for LOB columns.
SQLRETURN writeColumnValue(OdbcStatement* s, const ifxsqli::ColumnDesc& col, std::span<const std::byte> raw,
                           SQLSMALLINT targetType, SQLPOINTER targetValuePtr, SQLLEN bufferLength,
                           SQLLEN* strLenOrIndPtr, LobFetchState* lobState = nullptr) {
    if (col.ifxType == ifxsqli::ifxtype::kByte || col.ifxType == ifxsqli::ifxtype::kText) {
        return writeSimpleLobColumnValue(s, col, raw, targetType, targetValuePtr, bufferLength, strLenOrIndPtr,
                                         lobState);
    }
    if (isSmartLobColumn(col)) {
        return writeSmartLobColumnValue(s, col, raw, targetType, targetValuePtr, bufferLength, strLenOrIndPtr,
                                        lobState);
    }
    if (targetType == SQL_C_CHAR || targetType == SQL_C_DEFAULT) {
        auto cell = formatCellAsText(col, raw);
        if (!cell) {
            postSqliError(s->diag, cell.error());
            return SQL_ERROR;
        }
        if (writeCharResult(*cell, targetValuePtr, bufferLength, strLenOrIndPtr)) {
            postDriverError(s->diag, "01004", "string data, right-truncated");
            return SQL_SUCCESS_WITH_INFO;
        }
        return SQL_SUCCESS;
    }
    if (isNativeTargetType(targetType)) {
        auto r = writeNativeCell(col, raw, targetType, targetValuePtr, bufferLength, strLenOrIndPtr);
        if (!r) {
            postSqliError(s->diag, r.error());
            return SQL_ERROR;
        }
        switch (r->status) {
            case NativeConvertStatus::kOk:
            case NativeConvertStatus::kNull: return SQL_SUCCESS;
            case NativeConvertStatus::kOverflow:
                postDriverError(s->diag, "22003", "numeric value out of range");
                return SQL_ERROR;
            case NativeConvertStatus::kUnsupported:
                postDriverError(s->diag, "07006",
                                "restricted data type attribute violation: column " + col.name + " (" +
                                    typeNameFor(col) + ") can't be converted to C type " + std::to_string(targetType));
                return SQL_ERROR;
        }
    }
    postDriverError(s->diag, "HYC00", "unsupported SQLBindCol/SQLGetData C target type");
    return SQL_ERROR;
}

} // namespace

namespace {

// Internal implementations behind the exported entry points. Calling the
// exported SQLPrepare/SQLExecute by name from inside the driver can bind to the
// Driver Manager's same-named symbols on ELF platforms, so the driver never
// calls its own exports.
SQLRETURN doPrepare(OdbcStatement* s, const std::string& sql) {
    if (!s->conn->connected) {
        postDriverError(s->diag, "08003", "connection is not open");
        return SQL_ERROR;
    }
    auto result = ifxsqli::SqliStatement::prepare(*s->conn->sqli, sql);
    if (!result) {
        postSqliError(s->diag, result.error());
        return SQL_ERROR;
    }
    s->stmt.emplace(std::move(*result));
    s->preparedSql = sql;
    s->state = StmtState::kPrepared;
    s->currentRow.reset();
    return SQL_SUCCESS;
}

// The content of a BLOB/CLOB parameter: SQL_C_BINARY for LONGVARBINARY,
// SQL_C_CHAR for LONGVARCHAR (or SQL_C_DEFAULT for either).
std::optional<std::vector<std::byte>> smartLobBindContent(const ParamBinding& binding, SQLLEN strLenOrInd) {
    if (binding.parameterType == SQL_LONGVARBINARY &&
        (binding.valueType == SQL_C_BINARY || binding.valueType == SQL_C_DEFAULT)) {
        if (strLenOrInd < 0) return std::nullopt;
        const auto* bytes = static_cast<const std::byte*>(binding.parameterValuePtr);
        return std::vector<std::byte>(bytes, bytes + strLenOrInd);
    }
    if (binding.parameterType == SQL_LONGVARCHAR &&
        (binding.valueType == SQL_C_CHAR || binding.valueType == SQL_C_DEFAULT)) {
        const auto* text = static_cast<const char*>(binding.parameterValuePtr);
        std::string_view s = strLenOrInd == SQL_NTS ? std::string_view(text)
                                                    : std::string_view(text, static_cast<std::size_t>(strLenOrInd));
        std::vector<std::byte> content(s.size());
        std::memcpy(content.data(), s.data(), s.size());
        return content;
    }
    return std::nullopt;
}

// Bind for a freshly created locator: kUdt, owner "informix", the column's
// type name, then u32 length + 72 bytes.
ifxsqli::BindParam buildSmartLobBindParam(std::span<const std::byte> locator, const std::string& extendedTypeName) {
    ifxsqli::BindParam p;
    p.ifxType = ifxsqli::ifxtype::kUdt;
    p.isNull = false;
    p.extendedOwnerName = "informix";
    p.extendedTypeName = extendedTypeName;
    p.precisionField = static_cast<std::uint16_t>(locator.size());
    p.data.resize(4 + locator.size());
    auto len = static_cast<std::uint32_t>(locator.size());
    p.data[0] = static_cast<std::byte>((len >> 24) & 0xFF);
    p.data[1] = static_cast<std::byte>((len >> 16) & 0xFF);
    p.data[2] = static_cast<std::byte>((len >> 8) & 0xFF);
    p.data[3] = static_cast<std::byte>(len & 0xFF);
    std::copy(locator.begin(), locator.end(), p.data.begin() + 4);
    return p;
}

// Reads every bound parameter's current value and encodes it. Returns
// SQL_ERROR with a diagnostic on a count or type mismatch.
//
// ODBC can't tell a BLOB/CLOB target from BYTE/TEXT at bind time, so the
// DESCRIBE parameter types decide: smart-LOB targets are created with
// createSmartLob first and bound by locator.
std::optional<std::vector<ifxsqli::BindParam>> buildBindParams(OdbcStatement* s) {
    const std::size_t expected = s->stmt->paramCount();
    if (expected == 0) return std::vector<ifxsqli::BindParam>{};
    if (s->paramBindings.size() != expected) {
        postDriverError(s->diag, "07002",
                        "COUNT field incorrect: statement has " + std::to_string(expected) + " parameter marker(s), " +
                            std::to_string(s->paramBindings.size()) + " bound");
        return std::nullopt;
    }

    const auto& paramDescs = s->stmt->paramDescs();

    std::vector<ifxsqli::BindParam> params;
    params.reserve(expected);
    for (std::size_t i = 1; i <= expected; ++i) {
        auto it = s->paramBindings.find(static_cast<SQLUSMALLINT>(i));
        if (it == s->paramBindings.end()) {
            postDriverError(s->diag, "07002", "parameter #" + std::to_string(i) + " was never bound");
            return std::nullopt;
        }
        const auto& binding = it->second;
        bool isNull = binding.strLenOrIndPtr && *binding.strLenOrIndPtr == SQL_NULL_DATA;
        if (!isNull && !binding.parameterValuePtr) {
            postDriverError(s->diag, "HY009", "parameter #" + std::to_string(i) + " has no value buffer");
            return std::nullopt;
        }

        // Without a parameter description this falls back to a BYTE/TEXT bind,
        // which the server rejects for a smart-LOB column rather than accepting.
        const ifxsqli::ColumnDesc* paramDesc = (i - 1 < paramDescs.size()) ? &paramDescs[i - 1] : nullptr;
        bool isSmartLobTarget =
            paramDesc && isSmartLobColumn(*paramDesc) &&
            (binding.parameterType == SQL_LONGVARBINARY || binding.parameterType == SQL_LONGVARCHAR);

        if (isSmartLobTarget) {
            if (isNull) {
                // A NULL smart LOB still carries its real type and name.
                ifxsqli::BindParam p;
                p.ifxType = ifxsqli::ifxtype::kBoolean;
                p.isNull = true;
                p.extendedOwnerName = "informix";
                p.extendedTypeName = paramDesc->extendedTypeName;
                params.push_back(std::move(p));
                continue;
            }
            SQLLEN strLenOrInd = binding.strLenOrIndPtr ? *binding.strLenOrIndPtr : SQL_NTS;
            auto content = smartLobBindContent(binding, strLenOrInd);
            if (!content) {
                postDriverError(s->diag, "HYC00",
                                "SQLBindParameter: unsupported ValueType for smart LOB parameter #" +
                                    std::to_string(i));
                return std::nullopt;
            }
            auto table = parseInsertTableName(s->preparedSql);
            if (!table) {
                postDriverError(s->diag, "HYC00",
                                "cannot determine target table for smart LOB parameter #" + std::to_string(i) +
                                    " (only a leading INSERT INTO <table> is currently supported)");
                return std::nullopt;
            }
            auto locator = s->conn->sqli->createSmartLob(*table + "." + paramDesc->name, *content);
            if (!locator) {
                postSqliError(s->diag, locator.error());
                return std::nullopt;
            }
            params.push_back(buildSmartLobBindParam(*locator, paramDesc->extendedTypeName));
            continue;
        }

        if (isNull) {
            auto ifxType = ifxTypeForParameterType(binding.parameterType);
            if (!ifxType) {
                postDriverError(s->diag, "HYC00",
                                "SQLBindParameter: unsupported ParameterType for NULL parameter #" + std::to_string(i));
                return std::nullopt;
            }
            ifxsqli::BindParam p;
            p.ifxType = *ifxType;
            p.isNull = true;
            // Extended types need owner and name even when NULL.
            if (*ifxType == ifxsqli::ifxtype::kBooleanBindType) {
                p.extendedOwnerName = "informix";
                p.extendedTypeName = "boolean";
            }
            params.push_back(std::move(p));
            continue;
        }
        SQLLEN strLenOrInd = binding.strLenOrIndPtr ? *binding.strLenOrIndPtr : SQL_NTS;
        auto encoded = encodeBindParam(binding.valueType, binding.parameterType, binding.parameterValuePtr, strLenOrInd,
                                       binding.columnSize, binding.decimalDigits);
        if (encoded.status != BindEncodeStatus::kOk) {
            postDriverError(s->diag, "HYC00",
                            "SQLBindParameter: unsupported ValueType/ParameterType combination for parameter #" +
                                std::to_string(i));
            return std::nullopt;
        }
        params.push_back(std::move(encoded.param));
    }
    return params;
}

SQLRETURN doExecute(OdbcStatement* s) {
    if (s->state == StmtState::kUnprepared || !s->stmt) {
        postDriverError(s->diag, "HY010", "function sequence error: statement is not prepared");
        return SQL_ERROR;
    }
    // Under manual commit, the first statement after connect or SQLEndTran
    // starts the transaction.
    if (s->conn->autoCommit == SQL_AUTOCOMMIT_OFF && !s->conn->transactionOpen) {
        auto begin = s->conn->sqli->beginTransaction();
        if (!begin) {
            postSqliError(s->diag, begin.error());
            return SQL_ERROR;
        }
        s->conn->transactionOpen = true;
    }
    auto params = buildBindParams(s);
    if (!params) return SQL_ERROR;
    auto result = s->stmt->execute(*params);
    if (!result) {
        postSqliError(s->diag, result.error());
        return SQL_ERROR;
    }
    s->state = StmtState::kExecuted;
    s->currentRow.reset();
    return SQL_SUCCESS;
}

} // namespace

extern "C" {

IFXODBC_EXPORT SQLRETURN SQL_API SQLPrepare(SQLHSTMT StatementHandle, SQLCHAR* StatementText, SQLINTEGER TextLength) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    return doPrepare(s, toStdString(StatementText, TextLength));
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLExecute(SQLHSTMT StatementHandle) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    return doExecute(s);
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLExecDirect(SQLHSTMT StatementHandle, SQLCHAR* StatementText,
                                               SQLINTEGER TextLength) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    SQLRETURN rc = doPrepare(s, toStdString(StatementText, TextLength));
    if (rc != SQL_SUCCESS) return rc;
    return doExecute(s);
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLNumResultCols(SQLHSTMT StatementHandle, SQLSMALLINT* ColumnCountPtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    if (!s->stmt) {
        postDriverError(s->diag, "HY010", "function sequence error: statement is not prepared");
        return SQL_ERROR;
    }
    if (ColumnCountPtr) *ColumnCountPtr = static_cast<SQLSMALLINT>(s->stmt->columns().size());
    return SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLDescribeCol(SQLHSTMT StatementHandle, SQLUSMALLINT ColumnNumber,
                                                SQLCHAR* ColumnName, SQLSMALLINT BufferLength,
                                                SQLSMALLINT* NameLengthPtr, SQLSMALLINT* DataTypePtr,
                                                SQLULEN* ColumnSizePtr, SQLSMALLINT* DecimalDigitsPtr,
                                                SQLSMALLINT* NullablePtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    if (!s->stmt) {
        postDriverError(s->diag, "HY010", "function sequence error: statement is not prepared");
        return SQL_ERROR;
    }
    const auto& cols = s->stmt->columns();
    if (ColumnNumber < 1 || ColumnNumber > cols.size()) {
        postDriverError(s->diag, "07009", "invalid column number");
        return SQL_ERROR;
    }
    const auto& col = cols[ColumnNumber - 1];

    if (ColumnName) {
        auto len = static_cast<SQLSMALLINT>(col.name.size());
        auto toCopy = std::min<SQLSMALLINT>(len, static_cast<SQLSMALLINT>(BufferLength > 0 ? BufferLength - 1 : 0));
        std::memcpy(ColumnName, col.name.data(), static_cast<std::size_t>(toCopy));
        if (BufferLength > 0) ColumnName[toCopy] = '\0';
        if (NameLengthPtr) *NameLengthPtr = len;
    } else if (NameLengthPtr) {
        *NameLengthPtr = static_cast<SQLSMALLINT>(col.name.size());
    }

    if (DataTypePtr) *DataTypePtr = sqlTypeFor(col);
    if (ColumnSizePtr) *ColumnSizePtr = columnSizeFor(col);
    if (DecimalDigitsPtr) *DecimalDigitsPtr = decimalDigitsFor(col);
    if (NullablePtr) *NullablePtr = col.notNull ? SQL_NO_NULLS : SQL_NULLABLE;
    return SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLNumParams(SQLHSTMT StatementHandle, SQLSMALLINT* ParameterCountPtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    if (!s->stmt) {
        postDriverError(s->diag, "HY010", "function sequence error: statement is not prepared");
        return SQL_ERROR;
    }
    if (ParameterCountPtr) *ParameterCountPtr = static_cast<SQLSMALLINT>(s->stmt->paramCount());
    return SQL_SUCCESS;
}

// SQLDescribeParam, from DESCRIBE's parameter records.
IFXODBC_EXPORT SQLRETURN SQL_API SQLDescribeParam(SQLHSTMT StatementHandle, SQLUSMALLINT ParameterNumber,
                                                  SQLSMALLINT* DataTypePtr, SQLULEN* ParameterSizePtr,
                                                  SQLSMALLINT* DecimalDigitsPtr, SQLSMALLINT* NullablePtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    if (!s->stmt) {
        postDriverError(s->diag, "HY010", "function sequence error: statement is not prepared");
        return SQL_ERROR;
    }
    const auto& params = s->stmt->paramDescs();
    if (ParameterNumber < 1 || ParameterNumber > params.size()) {
        postDriverError(s->diag, "07009", "invalid parameter number");
        return SQL_ERROR;
    }
    const auto& col = params[ParameterNumber - 1];

    if (DataTypePtr) *DataTypePtr = sqlTypeFor(col);
    if (ParameterSizePtr) *ParameterSizePtr = columnSizeFor(col);
    if (DecimalDigitsPtr) *DecimalDigitsPtr = decimalDigitsFor(col);
    if (NullablePtr) *NullablePtr = col.notNull ? SQL_NO_NULLS : SQL_NULLABLE;
    return SQL_SUCCESS;
}

namespace {

// Shared by SQLColAttribute and its ODBC 2 name SQLColAttributes.

SQLRETURN writeStringAttribute(std::string_view value, SQLPOINTER out, SQLSMALLINT bufferLength, SQLSMALLINT* lengthPtr,
                               DiagQueue& diag) {
    auto len = static_cast<SQLSMALLINT>(value.size());
    if (lengthPtr) *lengthPtr = len;
    if (!out || bufferLength <= 0) return SQL_SUCCESS;
    auto toCopy = std::min<SQLSMALLINT>(len, static_cast<SQLSMALLINT>(bufferLength - 1));
    std::memcpy(out, value.data(), static_cast<std::size_t>(toCopy));
    static_cast<char*>(out)[toCopy] = '\0';
    if (toCopy < len) {
        diag.push("01004", "string data, right truncated");
        return SQL_SUCCESS_WITH_INFO;
    }
    return SQL_SUCCESS;
}

SQLRETURN doColAttribute(OdbcStatement* s, SQLUSMALLINT ColumnNumber, SQLUSMALLINT FieldIdentifier,
                         SQLPOINTER CharacterAttributePtr, SQLSMALLINT BufferLength, SQLSMALLINT* StringLengthPtr,
                         SQLLEN* NumericAttributePtr) {
    if (!s->stmt) {
        postDriverError(s->diag, "HY010", "function sequence error: statement is not prepared");
        return SQL_ERROR;
    }
    const auto& cols = s->stmt->columns();
    auto number = [&](SQLLEN v) {
        if (NumericAttributePtr) *NumericAttributePtr = v;
        return SQL_SUCCESS;
    };
    auto text = [&](std::string_view v) {
        return writeStringAttribute(v, CharacterAttributePtr, BufferLength, StringLengthPtr, s->diag);
    };
    if (FieldIdentifier == SQL_DESC_COUNT || FieldIdentifier == SQL_COLUMN_COUNT) {
        return number(static_cast<SQLLEN>(cols.size()));
    }
    if (ColumnNumber < 1 || ColumnNumber > cols.size()) {
        postDriverError(s->diag, "07009", "invalid column number");
        return SQL_ERROR;
    }
    const auto& col = cols[ColumnNumber - 1];
    const SQLSMALLINT concise = sqlTypeFor(col);
    const bool numeric = concise == SQL_SMALLINT || concise == SQL_INTEGER || concise == SQL_BIGINT ||
                         concise == SQL_DECIMAL || concise == SQL_REAL || concise == SQL_DOUBLE;
    const bool character = concise == SQL_CHAR || concise == SQL_VARCHAR || concise == SQL_LONGVARCHAR;

    switch (FieldIdentifier) {
        case SQL_DESC_NAME:
        case SQL_COLUMN_NAME:
        case SQL_DESC_LABEL:
        case SQL_DESC_BASE_COLUMN_NAME: return text(col.name);
        case SQL_DESC_TABLE_NAME:
        case SQL_DESC_BASE_TABLE_NAME:
        case SQL_DESC_SCHEMA_NAME:
        case SQL_DESC_CATALOG_NAME:
        case SQL_DESC_LITERAL_PREFIX:
        case SQL_DESC_LITERAL_SUFFIX: return text("");
        case SQL_DESC_TYPE_NAME:
        case SQL_DESC_LOCAL_TYPE_NAME: return text(typeNameFor(col));
        case SQL_DESC_CONCISE_TYPE: return number(concise);
        case SQL_DESC_TYPE:
            if (concise == SQL_TYPE_DATE || concise == SQL_TYPE_TIMESTAMP) return number(SQL_DATETIME);
            return number(concise);
        case SQL_DESC_DATETIME_INTERVAL_CODE:
            if (concise == SQL_TYPE_DATE) return number(SQL_CODE_DATE);
            if (concise == SQL_TYPE_TIMESTAMP) return number(SQL_CODE_TIMESTAMP);
            return number(0);
        case SQL_DESC_LENGTH:
        case SQL_COLUMN_LENGTH:
        case SQL_DESC_PRECISION:
        case SQL_COLUMN_PRECISION:
        case SQL_DESC_DISPLAY_SIZE: return number(static_cast<SQLLEN>(columnSizeFor(col)));
        case SQL_DESC_OCTET_LENGTH:
            switch (concise) {
                case SQL_SMALLINT: return number(2);
                case SQL_INTEGER:
                case SQL_REAL: return number(4);
                case SQL_BIGINT:
                case SQL_DOUBLE: return number(8);
                case SQL_BIT: return number(1);
                case SQL_TYPE_DATE: return number(sizeof(SQL_DATE_STRUCT));
                case SQL_TYPE_TIMESTAMP: return number(sizeof(SQL_TIMESTAMP_STRUCT));
                default: return number(static_cast<SQLLEN>(columnSizeFor(col)));
            }
        case SQL_DESC_SCALE:
        case SQL_COLUMN_SCALE: return number(decimalDigitsFor(col));
        case SQL_DESC_NUM_PREC_RADIX:
            if (concise == SQL_REAL || concise == SQL_DOUBLE) return number(2);
            return number(numeric ? 10 : 0);
        case SQL_DESC_NULLABLE:
        case SQL_COLUMN_NULLABLE: return number(col.notNull ? SQL_NO_NULLS : SQL_NULLABLE);
        case SQL_DESC_UNSIGNED: return number(numeric ? SQL_FALSE : SQL_TRUE);
        case SQL_DESC_FIXED_PREC_SCALE: return number(SQL_FALSE);
        case SQL_DESC_AUTO_UNIQUE_VALUE:
            return number(col.ifxType == ifxsqli::ifxtype::kSerial || col.ifxType == ifxsqli::ifxtype::kBigSerial
                              ? SQL_TRUE
                              : SQL_FALSE);
        case SQL_DESC_CASE_SENSITIVE: return number(character ? SQL_TRUE : SQL_FALSE);
        case SQL_DESC_SEARCHABLE:
            return number(concise == SQL_LONGVARBINARY || concise == SQL_LONGVARCHAR ? SQL_PRED_NONE
                                                                                     : SQL_PRED_SEARCHABLE);
        case SQL_DESC_UPDATABLE: return number(SQL_ATTR_READWRITE_UNKNOWN);
        case SQL_DESC_UNNAMED: return number(col.name.empty() ? SQL_UNNAMED : SQL_NAMED);
        default: postDriverError(s->diag, "HY091", "invalid descriptor field identifier"); return SQL_ERROR;
    }
}

} // namespace

IFXODBC_EXPORT SQLRETURN SQL_API SQLColAttribute(SQLHSTMT StatementHandle, SQLUSMALLINT ColumnNumber,
                                                 SQLUSMALLINT FieldIdentifier, SQLPOINTER CharacterAttributePtr,
                                                 SQLSMALLINT BufferLength, SQLSMALLINT* StringLengthPtr,
                                                 SQLLEN* NumericAttributePtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    return doColAttribute(s, ColumnNumber, FieldIdentifier, CharacterAttributePtr, BufferLength, StringLengthPtr,
                          NumericAttributePtr);
}

// ODBC 2 name, still used by isql.
IFXODBC_EXPORT SQLRETURN SQL_API SQLColAttributes(SQLHSTMT hstmt, SQLUSMALLINT icol, SQLUSMALLINT fDescType,
                                                  SQLPOINTER rgbDesc, SQLSMALLINT cbDescMax, SQLSMALLINT* pcbDesc,
                                                  SQLLEN* pfDesc) {
    auto* s = static_cast<OdbcStatement*>(hstmt);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    return doColAttribute(s, icol, fDescType, rgbDesc, cbDescMax, pcbDesc, pfDesc);
}

// Records where to read the value; it's read at execute time, as ODBC's
// deferred binding requires.
IFXODBC_EXPORT SQLRETURN SQL_API SQLBindParameter(SQLHSTMT StatementHandle, SQLUSMALLINT ParameterNumber,
                                                  SQLSMALLINT /*InputOutputType*/, SQLSMALLINT ValueType,
                                                  SQLSMALLINT ParameterType, SQLULEN ColumnSize,
                                                  SQLSMALLINT DecimalDigits, SQLPOINTER ParameterValuePtr,
                                                  SQLLEN /*BufferLength*/, SQLLEN* StrLen_or_IndPtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();

    if (ParameterNumber == 0) {
        postDriverError(s->diag, "07009", "parameter numbers start at 1");
        return SQL_ERROR;
    }
    // A null value pointer is legal: the indicator may say SQL_NULL_DATA.
    s->paramBindings[ParameterNumber] =
        ParamBinding{ValueType, ParameterType, ParameterValuePtr, 0, StrLen_or_IndPtr, ColumnSize, DecimalDigits};
    return SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLBindCol(SQLHSTMT StatementHandle, SQLUSMALLINT ColumnNumber, SQLSMALLINT TargetType,
                                            SQLPOINTER TargetValuePtr, SQLLEN BufferLength, SQLLEN* StrLen_or_IndPtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();

    if (!TargetValuePtr) {
        s->boundColumns.erase(ColumnNumber);
        return SQL_SUCCESS;
    }
    // SQL_C_BINARY is accepted here for BYTE columns; writeColumnValue rejects it
    // for anything else.
    if (TargetType != SQL_C_CHAR && TargetType != SQL_C_DEFAULT && TargetType != SQL_C_BINARY &&
        !isNativeTargetType(TargetType)) {
        postDriverError(s->diag, "HYC00", "SQLBindCol: unsupported C target type");
        return SQL_ERROR;
    }
    s->boundColumns[ColumnNumber] = BoundColumn{TargetType, TargetValuePtr, BufferLength, StrLen_or_IndPtr};
    return SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLFetch(SQLHSTMT StatementHandle) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    if (s->state != StmtState::kExecuted || !s->stmt) {
        postDriverError(s->diag, "HY010", "function sequence error: statement is not executed");
        return SQL_ERROR;
    }

    auto row = s->stmt->fetchRow();
    if (!row) {
        postSqliError(s->diag, row.error());
        return SQL_ERROR;
    }
    if (!*row) {
        s->currentRow.reset();
        s->lobFetchState.clear();
        return SQL_NO_DATA;
    }
    s->currentRow = std::move(*row);
    s->lobFetchState.clear();

    bool anyInfo = false;
    const auto& cols = s->stmt->columns();
    for (auto& [colNumber, binding] : s->boundColumns) {
        if (colNumber < 1 || colNumber > cols.size()) continue;
        SQLRETURN rc = writeColumnValue(s, cols[colNumber - 1], (*s->currentRow)[colNumber - 1], binding.targetType,
                                        binding.targetValuePtr, binding.bufferLength, binding.strLenOrIndPtr);
        if (rc == SQL_ERROR) return SQL_ERROR;
        if (rc == SQL_SUCCESS_WITH_INFO) anyInfo = true;
    }
    return anyInfo ? SQL_SUCCESS_WITH_INFO : SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLGetData(SQLHSTMT StatementHandle, SQLUSMALLINT ColumnNumber, SQLSMALLINT TargetType,
                                            SQLPOINTER TargetValuePtr, SQLLEN BufferLength, SQLLEN* StrLen_or_IndPtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    if (!s->currentRow) {
        postDriverError(s->diag, "HY010", "function sequence error: no current row (call SQLFetch first)");
        return SQL_ERROR;
    }
    if (TargetType != SQL_C_CHAR && TargetType != SQL_C_DEFAULT && TargetType != SQL_C_BINARY &&
        !isNativeTargetType(TargetType)) {
        postDriverError(s->diag, "HYC00", "SQLGetData: unsupported C target type");
        return SQL_ERROR;
    }
    const auto& cols = s->stmt->columns();
    if (ColumnNumber < 1 || ColumnNumber > cols.size()) {
        postDriverError(s->diag, "07009", "invalid column number");
        return SQL_ERROR;
    }

    // LOB columns keep per-column state so repeated SQLGetData calls continue.
    const auto& col = cols[ColumnNumber - 1];
    LobFetchState* lobState = nullptr;
    if (col.ifxType == ifxsqli::ifxtype::kByte || col.ifxType == ifxsqli::ifxtype::kText || isSmartLobColumn(col)) {
        lobState = &s->lobFetchState[ColumnNumber];
    }
    return writeColumnValue(s, col, (*s->currentRow)[ColumnNumber - 1], TargetType, TargetValuePtr, BufferLength,
                            StrLen_or_IndPtr, lobState);
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLFreeStmt(SQLHSTMT StatementHandle, SQLUSMALLINT Option) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();

    switch (Option) {
        case SQL_CLOSE:
            if (s->state == StmtState::kExecuted && s->stmt) {
                auto result = s->stmt->close();
                if (!result) {
                    postSqliError(s->diag, result.error());
                    return SQL_ERROR;
                }
                s->state = StmtState::kPrepared;
            }
            s->currentRow.reset();
            return SQL_SUCCESS;
        case SQL_UNBIND: s->boundColumns.clear(); return SQL_SUCCESS;
        case SQL_RESET_PARAMS: s->paramBindings.clear(); return SQL_SUCCESS;
        case SQL_DROP: delete s; return SQL_SUCCESS;
        default: postDriverError(s->diag, "HY092", "invalid SQLFreeStmt option"); return SQL_ERROR;
    }
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLRowCount(SQLHSTMT StatementHandle, SQLLEN* RowCountPtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    if (RowCountPtr) {
        // -1 for a SELECT, whose DONE count is just the cursor-open acknowledgement.
        *RowCountPtr = (s->stmt && s->stmt->columns().empty()) ? static_cast<SQLLEN>(s->stmt->rowCount()) : -1;
    }
    return SQL_SUCCESS;
}

} // extern "C"
