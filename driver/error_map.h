#pragma once

// Maps sqli errors to SQLSTATEs. Server errors keep the Informix sqlcode as the
// native error; codes missing from the table fall back to HY000.

#include "driver/handles.h"
#include "sqli/error.h"

namespace ifxodbc {

void postSqliError(DiagQueue& diag, const ifxsqli::Error& err);

void postDriverError(DiagQueue& diag, const char* sqlstate, std::string message, SQLINTEGER nativeError = 0);

} // namespace ifxodbc
