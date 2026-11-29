
#include "driver/handles.h"

#include <cstring>

using namespace ifxodbc;

namespace {

DiagQueue* diagQueueFor(SQLSMALLINT handleType, SQLHANDLE handle) {
    switch (handleType) {
        case SQL_HANDLE_ENV: return handle ? &static_cast<OdbcEnv*>(handle)->diag : nullptr;
        case SQL_HANDLE_DBC: return handle ? &static_cast<OdbcConnection*>(handle)->diag : nullptr;
        case SQL_HANDLE_STMT: return handle ? &static_cast<OdbcStatement*>(handle)->diag : nullptr;
        default: return nullptr;
    }
}

} // namespace

extern "C" {

IFXODBC_EXPORT SQLRETURN SQL_API SQLGetDiagRec(SQLSMALLINT HandleType, SQLHANDLE Handle, SQLSMALLINT RecNumber,
                                               SQLCHAR* SQLState, SQLINTEGER* NativeErrorPtr, SQLCHAR* MessageText,
                                               SQLSMALLINT BufferLength, SQLSMALLINT* TextLengthPtr) {
    DiagQueue* diag = diagQueueFor(HandleType, Handle);
    if (!diag) return SQL_INVALID_HANDLE;
    return diag->getDiagRec(RecNumber, SQLState, NativeErrorPtr, MessageText, BufferLength, TextLengthPtr);
}

// Header fields only (SQL_DIAG_NUMBER, SQL_DIAG_RETURNCODE). Record fields
// are available through SQLGetDiagRec.
IFXODBC_EXPORT SQLRETURN SQL_API SQLGetDiagField(SQLSMALLINT HandleType, SQLHANDLE Handle, SQLSMALLINT /*RecNumber*/,
                                                 SQLSMALLINT DiagIdentifier, SQLPOINTER DiagInfoPtr,
                                                 SQLSMALLINT /*BufferLength*/, SQLSMALLINT* StringLengthPtr) {
    DiagQueue* diag = diagQueueFor(HandleType, Handle);
    if (!diag) return SQL_INVALID_HANDLE;

    switch (DiagIdentifier) {
        case SQL_DIAG_NUMBER:
            if (DiagInfoPtr) *static_cast<SQLINTEGER*>(DiagInfoPtr) = static_cast<SQLINTEGER>(diag->count());
            return SQL_SUCCESS;
        default:
            if (StringLengthPtr) *StringLengthPtr = 0;
            return SQL_NO_DATA;
    }
}

} // extern "C"
