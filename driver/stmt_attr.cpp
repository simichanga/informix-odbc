// Statement attributes. Cursors are forward-only with one-row fetches, so
// attributes are accepted and reported back but not acted on.

#include "driver/handles.h"

using namespace ifxodbc;

extern "C" {

IFXODBC_EXPORT SQLRETURN SQL_API SQLSetStmtAttr(SQLHSTMT StatementHandle, SQLINTEGER /*Attribute*/,
                                                SQLPOINTER /*ValuePtr*/, SQLINTEGER /*StringLength*/) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();
    return SQL_SUCCESS;
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLGetStmtAttr(SQLHSTMT StatementHandle, SQLINTEGER Attribute, SQLPOINTER ValuePtr,
                                                SQLINTEGER /*BufferLength*/, SQLINTEGER* StringLengthPtr) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();

    switch (Attribute) {
        case SQL_ATTR_CURSOR_TYPE:
            if (ValuePtr) *static_cast<SQLULEN*>(ValuePtr) = SQL_CURSOR_FORWARD_ONLY;
            if (StringLengthPtr) *StringLengthPtr = sizeof(SQLULEN);
            return SQL_SUCCESS;
        case SQL_ATTR_ROW_ARRAY_SIZE:
            if (ValuePtr) *static_cast<SQLULEN*>(ValuePtr) = 1;
            if (StringLengthPtr) *StringLengthPtr = sizeof(SQLULEN);
            return SQL_SUCCESS;
        default: return SQL_SUCCESS;
    }
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLCancel(SQLHSTMT StatementHandle) {
    // Calls are synchronous, so there is never anything in flight to cancel.
    return static_cast<OdbcStatement*>(StatementHandle) ? SQL_SUCCESS : SQL_INVALID_HANDLE;
}

} // extern "C"
