
#include "driver/connstr.h"
#include "driver/error_map.h"
#include "driver/handles.h"

#include <charconv>
#include <cstdlib>
#include <cstring>

using namespace ifxodbc;

namespace {

// Connects using HOST, SERVICE, SERVER, DATABASE, UID and PWD.
SQLRETURN connectWithAttrs(OdbcConnection& conn, const std::map<std::string, std::string>& attrs) {
    if (conn.connected) {
        postDriverError(conn.diag, "08002", "connection already established");
        return SQL_ERROR;
    }

    std::string host = lookupAny(attrs, {"HOST"});
    std::string serviceStr = lookupAny(attrs, {"SERVICE", "PORT"});
    if (host.empty() || serviceStr.empty()) {
        postDriverError(conn.diag, "HY000", "connection string must specify HOST and SERVICE (port)");
        return SQL_ERROR;
    }
    int port = 0;
    auto [end, ec] = std::from_chars(serviceStr.data(), serviceStr.data() + serviceStr.size(), port);
    if (ec != std::errc{} || end != serviceStr.data() + serviceStr.size() || port <= 0 || port > 65535) {
        postDriverError(conn.diag, "HY000", "SERVICE must be a TCP port number, got \"" + serviceStr + "\"");
        return SQL_ERROR;
    }

    ifxsqli::ConnectParams params;
    params.serverName = lookupAny(attrs, {"SERVER"}, "informix");
    params.database = lookupAny(attrs, {"DATABASE", "DB"});
    params.username = lookupAny(attrs, {"UID", "USER", "USERNAME"});
    params.password = lookupAny(attrs, {"PWD", "PASSWORD"});

    auto result = ifxsqli::SqliConnection::connect(host, port, params);
    if (!result) {
        postSqliError(conn.diag, result.error());
        return SQL_ERROR;
    }
    conn.sqli.emplace(std::move(*result));
    conn.connected = true;
    conn.database = params.database;
    return SQL_SUCCESS;
}

} // namespace

extern "C" {

IFXODBC_EXPORT SQLRETURN SQL_API SQLSetEnvAttr(SQLHENV EnvironmentHandle, SQLINTEGER Attribute, SQLPOINTER ValuePtr,
                                               SQLINTEGER /*StringLength*/) {
    auto* env = static_cast<OdbcEnv*>(EnvironmentHandle);
    if (!env) return SQL_INVALID_HANDLE;
    env->diag.clear();

    if (Attribute == SQL_ATTR_ODBC_VERSION) {
        env->odbcVersion = static_cast<SQLINTEGER>(reinterpret_cast<std::intptr_t>(ValuePtr));
        return SQL_SUCCESS;
    }
    // Other environment attributes are accepted and ignored.
    return SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLGetEnvAttr(SQLHENV EnvironmentHandle, SQLINTEGER Attribute, SQLPOINTER ValuePtr,
                                               SQLINTEGER /*BufferLength*/, SQLINTEGER* StringLengthPtr) {
    auto* env = static_cast<OdbcEnv*>(EnvironmentHandle);
    if (!env) return SQL_INVALID_HANDLE;
    env->diag.clear();

    if (Attribute == SQL_ATTR_ODBC_VERSION) {
        if (ValuePtr) *static_cast<SQLINTEGER*>(ValuePtr) = env->odbcVersion;
        if (StringLengthPtr) *StringLengthPtr = sizeof(SQLINTEGER);
        return SQL_SUCCESS;
    }
    return SQL_ERROR;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLSetConnectAttr(SQLHDBC ConnectionHandle, SQLINTEGER Attribute, SQLPOINTER ValuePtr,
                                                   SQLINTEGER /*StringLength*/) {
    auto* conn = static_cast<OdbcConnection*>(ConnectionHandle);
    if (!conn) return SQL_INVALID_HANDLE;
    conn->diag.clear();

    switch (Attribute) {
        case SQL_ATTR_AUTOCOMMIT: {
            auto newValue = static_cast<SQLUINTEGER>(reinterpret_cast<std::intptr_t>(ValuePtr));
            // Turning autocommit back on commits the open transaction, as the spec
            // requires.
            if (newValue == SQL_AUTOCOMMIT_ON && conn->transactionOpen) {
                if (!conn->connected || !conn->sqli) {
                    postDriverError(conn->diag, "08003", "connection not open");
                    return SQL_ERROR;
                }
                auto r = conn->sqli->commitTransaction();
                conn->transactionOpen = false;
                if (!r) {
                    postSqliError(conn->diag, r.error());
                    return SQL_ERROR;
                }
            }
            conn->autoCommit = newValue;
            return SQL_SUCCESS;
        }
        case SQL_ATTR_LOGIN_TIMEOUT:
            conn->loginTimeoutSec = static_cast<SQLUINTEGER>(reinterpret_cast<std::intptr_t>(ValuePtr));
            return SQL_SUCCESS;
        default:
            // Accepted and reported back, so routine Driver Manager settings don't fail.
            return SQL_SUCCESS;
    }
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLGetConnectAttr(SQLHDBC ConnectionHandle, SQLINTEGER Attribute, SQLPOINTER ValuePtr,
                                                   SQLINTEGER /*BufferLength*/, SQLINTEGER* StringLengthPtr) {
    auto* conn = static_cast<OdbcConnection*>(ConnectionHandle);
    if (!conn) return SQL_INVALID_HANDLE;
    conn->diag.clear();

    switch (Attribute) {
        case SQL_ATTR_AUTOCOMMIT:
            if (ValuePtr) *static_cast<SQLUINTEGER*>(ValuePtr) = conn->autoCommit;
            if (StringLengthPtr) *StringLengthPtr = sizeof(SQLUINTEGER);
            return SQL_SUCCESS;
        case SQL_ATTR_LOGIN_TIMEOUT:
            if (ValuePtr) *static_cast<SQLUINTEGER*>(ValuePtr) = conn->loginTimeoutSec;
            if (StringLengthPtr) *StringLengthPtr = sizeof(SQLUINTEGER);
            return SQL_SUCCESS;
        default: return SQL_ERROR;
    }
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLDriverConnect(SQLHDBC ConnectionHandle, SQLHWND /*WindowHandle*/,
                                                  SQLCHAR* InConnectionString, SQLSMALLINT StringLength1,
                                                  SQLCHAR* OutConnectionString, SQLSMALLINT BufferLength,
                                                  SQLSMALLINT* StringLength2Ptr, SQLUSMALLINT /*DriverCompletion*/) {
    auto* conn = static_cast<OdbcConnection*>(ConnectionHandle);
    if (!conn) return SQL_INVALID_HANDLE;
    conn->diag.clear();
    if (!InConnectionString) {
        postDriverError(conn->diag, "HY009", "connection string is null");
        return SQL_ERROR;
    }

    std::string_view connStr = (StringLength1 == SQL_NTS)
                                   ? std::string_view(reinterpret_cast<const char*>(InConnectionString))
                                   : std::string_view(reinterpret_cast<const char*>(InConnectionString),
                                                      static_cast<std::size_t>(StringLength1));

    auto attrs = parseConnectionString(connStr);
    SQLRETURN rc = connectWithAttrs(*conn, attrs);
    if (rc != SQL_SUCCESS) return rc;

    // No prompting: the connection string must be complete.
    if (OutConnectionString && BufferLength > 0) {
        auto toCopy = std::min<std::size_t>(connStr.size(), static_cast<std::size_t>(BufferLength - 1));
        std::memcpy(OutConnectionString, connStr.data(), toCopy);
        OutConnectionString[toCopy] = '\0';
    }
    if (StringLength2Ptr) *StringLength2Ptr = static_cast<SQLSMALLINT>(connStr.size());
    return SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLConnect(SQLHDBC ConnectionHandle, SQLCHAR* ServerName, SQLSMALLINT /*NameLength1*/,
                                            SQLCHAR* UserName, SQLSMALLINT /*NameLength2*/, SQLCHAR* Authentication,
                                            SQLSMALLINT /*NameLength3*/) {
    auto* conn = static_cast<OdbcConnection*>(ConnectionHandle);
    if (!conn) return SQL_INVALID_HANDLE;
    conn->diag.clear();

    postDriverError(conn->diag, "HYC00", "SQLConnect (DSN-based connect) is not yet implemented; use SQLDriverConnect");
    (void)ServerName;
    (void)UserName;
    (void)Authentication;
    return SQL_ERROR;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLDisconnect(SQLHDBC ConnectionHandle) {
    auto* conn = static_cast<OdbcConnection*>(ConnectionHandle);
    if (!conn) return SQL_INVALID_HANDLE;
    conn->diag.clear();
    if (!conn->connected || !conn->sqli) {
        postDriverError(conn->diag, "08003", "connection not open");
        return SQL_ERROR;
    }

    // Roll back an open transaction so disconnecting never leaves half-applied
    // work. A failure here doesn't block the disconnect.
    if (conn->transactionOpen) {
        (void)conn->sqli->rollbackTransaction();
        conn->transactionOpen = false;
    }

    auto result = conn->sqli->disconnectOrderly();
    conn->sqli.reset();
    conn->connected = false;
    if (!result) {
        postSqliError(conn->diag, result.error());
        return SQL_ERROR;
    }
    return SQL_SUCCESS;
}

} // extern "C"
