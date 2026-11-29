
#include "driver/error_map.h"
#include "driver/handles.h"

using namespace ifxodbc;

extern "C" {

IFXODBC_EXPORT SQLRETURN SQL_API SQLEndTran(SQLSMALLINT HandleType, SQLHANDLE Handle, SQLSMALLINT CompletionType) {
    if (!Handle) return SQL_INVALID_HANDLE;

    if (HandleType == SQL_HANDLE_ENV) {
        // SQL_HANDLE_ENV isn't supported: environments don't track their connections.
        auto* env = static_cast<OdbcEnv*>(Handle);
        env->diag.clear();
        postDriverError(env->diag, "HYC00",
                        "SQLEndTran(SQL_HANDLE_ENV) is not yet implemented; call it per-connection");
        return SQL_ERROR;
    }
    if (HandleType != SQL_HANDLE_DBC) return SQL_INVALID_HANDLE;

    auto* conn = static_cast<OdbcConnection*>(Handle);
    conn->diag.clear();
    if (!conn->connected || !conn->sqli) {
        postDriverError(conn->diag, "08003", "connection not open");
        return SQL_ERROR;
    }
    if (!conn->transactionOpen) {
        // No open transaction is a successful no-op.
        return SQL_SUCCESS;
    }

    auto result = (CompletionType == SQL_COMMIT) ? conn->sqli->commitTransaction() : conn->sqli->rollbackTransaction();
    conn->transactionOpen = false;
    if (!result) {
        postSqliError(conn->diag, result.error());
        return SQL_ERROR;
    }
    return SQL_SUCCESS;
}

} // extern "C"
