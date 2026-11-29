#pragma once

// ODBC handles. Each is a heap object whose address is the SQLHANDLE the
// Driver Manager hands back on every call, and each owns the diagnostic
// queue for calls made on it.

#include "sqli/connection.h"
#include "sqli/statement.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <sql.h>
#include <sqlext.h>

// Exported ODBC entry points. On Linux everything else is hidden, which also
// stops the Driver Manager's same-named symbols from interposing on the
// driver's internal calls. On Windows the export list lives in ifxodbc.def.
#ifdef _WIN32
#define IFXODBC_EXPORT
#else
#define IFXODBC_EXPORT __attribute__((visibility("default")))
#endif

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ifxodbc {

struct DiagRecord {
    std::string sqlstate;  // always exactly 5 characters, e.g. "08001"
    std::string message;
    SQLINTEGER nativeError = 0;
};

/// Diagnostics from a handle's most recent call: replaced by any call that
/// doesn't return SQL_SUCCESS, cleared by one that does.
class DiagQueue {
public:
    void clear() { records_.clear(); }
    void push(std::string sqlstate, std::string message, SQLINTEGER nativeError = 0) {
        records_.push_back(DiagRecord{std::move(sqlstate), std::move(message), nativeError});
    }
    [[nodiscard]] bool empty() const { return records_.empty(); }
    [[nodiscard]] std::size_t count() const { return records_.size(); }

    [[nodiscard]] SQLRETURN getDiagRec(SQLSMALLINT recNumber, SQLCHAR* sqlState, SQLINTEGER* nativeErrorPtr,
                                        SQLCHAR* messageText, SQLSMALLINT bufferLength,
                                        SQLSMALLINT* textLengthPtr) const;

private:
    std::vector<DiagRecord> records_;
};

struct OdbcEnv {
    DiagQueue diag;
    SQLINTEGER odbcVersion = SQL_OV_ODBC3;
};

struct OdbcConnection {
    explicit OdbcConnection(OdbcEnv* e) : env(e) {}

    OdbcEnv* env;
    DiagQueue diag;
    std::optional<ifxsqli::SqliConnection> sqli;
    bool connected = false;

    /// DATABASE= from the connection string; reported as TABLE_CAT by the
    /// catalog functions.
    std::string database;

    /// Accepted and reported back, but not acted on.
    SQLUINTEGER autoCommit = SQL_AUTOCOMMIT_ON;
    SQLUINTEGER loginTimeoutSec = 0;

    /// True from the SQ_BEGIN issued lazily on the first statement under manual
    /// commit until the matching commit or rollback.
    bool transactionOpen = false;
};

enum class StmtState { kUnprepared, kPrepared, kExecuted };

struct BoundColumn {
    SQLSMALLINT targetType = SQL_C_CHAR;
    SQLPOINTER targetValuePtr = nullptr;
    SQLLEN bufferLength = 0;
    SQLLEN* strLenOrIndPtr = nullptr;
};

struct ParamBinding {
    SQLSMALLINT valueType = SQL_C_DEFAULT;    // SQL_C_* - how to interpret ParameterValuePtr
    SQLSMALLINT parameterType = SQL_INTEGER;  // SQL_* - the target Informix wire type
    SQLPOINTER parameterValuePtr = nullptr;
    SQLLEN bufferLength = 0;
    SQLLEN* strLenOrIndPtr = nullptr;
    /// Only INTERVAL uses these: its leading-field width has no other source at
    /// bind time.
    SQLULEN columnSize = 0;
    SQLSMALLINT decimalDigits = 0;
};

/// A BYTE/TEXT column being read in pieces through repeated SQLGetData calls.
/// Reset on every SQLFetch.
struct LobFetchState {
    std::vector<std::byte> content;
    std::size_t offset = 0;
    bool loaded = false;
    /// Set once the last byte has been returned. Separate from the offset so
    /// an empty LOB still returns once before SQL_NO_DATA.
    bool exhausted = false;
};

struct OdbcStatement {
    explicit OdbcStatement(OdbcConnection* c) : conn(c) {}

    /// Releases the server-side statement. Best effort, since a destructor can't
    /// report failure.
    ~OdbcStatement() {
        if (stmt && conn && conn->connected) {
            (void)stmt->release();
        }
    }

    OdbcConnection* conn;
    DiagQueue diag;
    std::optional<ifxsqli::SqliStatement> stmt;

    StmtState state = StmtState::kUnprepared;
    std::map<SQLUSMALLINT, BoundColumn> boundColumns;
    std::map<SQLUSMALLINT, ParamBinding> paramBindings;

    /// Kept because a BLOB/CLOB parameter needs the target table, which DESCRIBE
    /// doesn't report.
    std::string preparedSql;
    /// Raw buffers of the current row, for SQLGetData on unbound columns.
    std::optional<std::vector<std::vector<std::byte>>> currentRow;

    std::map<SQLUSMALLINT, LobFetchState> lobFetchState;
};

} // namespace ifxodbc
