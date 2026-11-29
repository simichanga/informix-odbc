// Exercises the driver through the platform Driver Manager, the same path
// isql or pyodbc take. The driver is loaded with DRIVER={path}, so nothing
// needs installing.

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <sql.h>
#include <sqlext.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

void printDiag(SQLSMALLINT handleType, SQLHANDLE handle, const char* context) {
    SQLCHAR sqlState[6];
    SQLINTEGER nativeError = 0;
    SQLCHAR message[512];
    SQLSMALLINT textLength = 0;
    SQLSMALLINT rec = 1;
    while (SQLGetDiagRec(handleType, handle, rec, sqlState, &nativeError, message, sizeof(message), &textLength) ==
           SQL_SUCCESS) {
        std::printf("  [%s] diag #%d: SQLSTATE=%s native=%d: %s\n", context, rec, sqlState,
                    static_cast<int>(nativeError), message);
        ++rec;
    }
}

bool execDirect(SQLHDBC dbc, const char* sql) {
    SQLHSTMT stmt = SQL_NULL_HSTMT;
    if (SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt) != SQL_SUCCESS) return false;
    SQLRETURN rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql)), SQL_NTS);
    if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO) {
        std::printf("execDirect(\"%s\") failed rc=%d\n", sql, static_cast<int>(rc));
        printDiag(SQL_HANDLE_STMT, stmt, "stmt");
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return false;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    return true;
}

// FLOAT/SMALLFLOAT as SQL_C_DOUBLE and BOOLEAN as SQL_C_BIT, the C types most
// clients use for them.
bool runFloatTest(SQLHDBC dbc) {
    bool ok = true;
    ok &= execDirect(dbc, "drop table if exists float_probe");
    ok &= execDirect(dbc, "create table float_probe (id integer, f float, sf smallfloat, b boolean)");
    ok &= execDirect(dbc, "insert into float_probe values (1, 2.5, -100.25, 't')");
    ok &= execDirect(dbc, "insert into float_probe values (2, null, null, null)");
    if (!ok) return false;

    SQLHSTMT stmt = SQL_NULL_HSTMT;
    if (SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt) != SQL_SUCCESS) return false;
    const char* insert = "insert into float_probe (id, b) values (3, ?)";
    SQLCHAR bitIn = 0;
    SQLLEN bitInLen = sizeof(bitIn);
    if (SQLPrepare(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(insert)), SQL_NTS) != SQL_SUCCESS ||
        SQLBindParameter(stmt, 1, SQL_PARAM_INPUT, SQL_C_BIT, SQL_BIT, 1, 0, &bitIn, 0, &bitInLen) != SQL_SUCCESS ||
        SQLExecute(stmt) != SQL_SUCCESS) {
        printDiag(SQL_HANDLE_STMT, stmt, "stmt");
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return false;
    }
    SQLFreeStmt(stmt, SQL_RESET_PARAMS);
    SQLFreeStmt(stmt, SQL_CLOSE);

    const char* sql = "select f, sf, b from float_probe order by id";
    if (SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql)), SQL_NTS) != SQL_SUCCESS) {
        printDiag(SQL_HANDLE_STMT, stmt, "stmt");
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return false;
    }

    SQLDOUBLE f = 0, sf = 0;
    SQLLEN fInd = 0, sfInd = 0;
    SQLBindCol(stmt, 1, SQL_C_DOUBLE, &f, 0, &fInd);
    SQLBindCol(stmt, 2, SQL_C_DOUBLE, &sf, 0, &sfInd);
    SQLCHAR b = 0;
    SQLLEN bInd = 0;
    SQLBindCol(stmt, 3, SQL_C_BIT, &b, 0, &bInd);

    auto expect = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };
    char typeName[32] = {};
    SQLSMALLINT typeNameLen = 0;
    SQLLEN attr = -1;
    expect("SQL_DESC_TYPE_NAME is float", SQLColAttribute(stmt, 1, SQL_DESC_TYPE_NAME, typeName, sizeof(typeName),
                                                          &typeNameLen, nullptr) == SQL_SUCCESS &&
                                              std::strcmp(typeName, "float") == 0);
    expect("SQL_DESC_OCTET_LENGTH is 8",
           SQLColAttribute(stmt, 1, SQL_DESC_OCTET_LENGTH, nullptr, 0, nullptr, &attr) == SQL_SUCCESS && attr == 8);
    expect("SQL_DESC_UNSIGNED is false",
           SQLColAttribute(stmt, 1, SQL_DESC_UNSIGNED, nullptr, 0, nullptr, &attr) == SQL_SUCCESS && attr == SQL_FALSE);
    {
        SQLHSTMT ds = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &ds);
        const char* dateSql = "select DATE('2026-07-29') from systables where tabid = 1";
        SQL_TIMESTAMP_STRUCT asTs{};
        SQLLEN asTsInd = 0;
        bool fetched =
            SQLExecDirect(ds, reinterpret_cast<SQLCHAR*>(const_cast<char*>(dateSql)), SQL_NTS) == SQL_SUCCESS &&
            SQLFetch(ds) == SQL_SUCCESS &&
            SQLGetData(ds, 1, SQL_C_TYPE_TIMESTAMP, &asTs, sizeof(asTs), &asTsInd) == SQL_SUCCESS;
        expect("DATE as SQL_C_TYPE_TIMESTAMP is midnight",
               fetched && asTs.year == 2026 && asTs.month == 7 && asTs.day == 29 && asTs.hour == 0);
        SQLFreeHandle(SQL_HANDLE_STMT, ds);
    }
    expect("SQL_DESC_COUNT is 3",
           SQLColAttribute(stmt, 0, SQL_DESC_COUNT, nullptr, 0, nullptr, &attr) == SQL_SUCCESS && attr == 3);

    SQLRETURN rc = SQLFetch(stmt);
    expect("row 1 fetched", rc == SQL_SUCCESS);
    expect("FLOAT 2.5", fInd == sizeof(SQLDOUBLE) && f == 2.5);
    expect("SMALLFLOAT -100.25", sfInd == sizeof(SQLDOUBLE) && sf == -100.25);
    expect("BOOLEAN true as SQL_C_BIT", bInd == 1 && b == 1);
    rc = SQLFetch(stmt);
    expect("row 2 fetched", rc == SQL_SUCCESS);
    expect("NULL FLOAT", fInd == SQL_NULL_DATA);
    expect("NULL SMALLFLOAT", sfInd == SQL_NULL_DATA);
    expect("NULL BOOLEAN", bInd == SQL_NULL_DATA);
    rc = SQLFetch(stmt);
    expect("row 3 fetched", rc == SQL_SUCCESS);
    expect("SQL_C_BIT bind stored false", bInd == 1 && b == 0);
    expect("end of data", SQLFetch(stmt) == SQL_NO_DATA);

    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    execDirect(dbc, "drop table float_probe");
    return ok;
}

// Native C type conversions and SQLRowCount for an UPDATE, against the same
// fixture rows as test_type_probe.
bool runNativeTypeTest(SQLHDBC dbc) {
    bool ok = true;
    ok &= execDirect(dbc, "drop table if exists native_probe");
    ok &= execDirect(dbc, "create table native_probe ("
                          "  id serial not null, col_smallint smallint, col_integer integer,"
                          "  col_bigint bigint, col_decimal decimal(10,2), col_date date,"
                          "  col_datetime datetime year to second)");
    ok &= execDirect(dbc, "insert into native_probe (col_smallint, col_integer, col_bigint,"
                          " col_decimal, col_date, col_datetime) values (12345, 1234567890,"
                          " 123456789012345, 12345.67, DATE('2026-07-29'),"
                          " DATETIME(2026-07-29 12:34:56) YEAR TO SECOND)");
    ok &= execDirect(dbc, "insert into native_probe (col_smallint, col_integer, col_bigint,"
                          " col_decimal, col_date, col_datetime) values (-12345, -2147483000,"
                          " -123456789012345, -99.99, DATE('2000-01-01'),"
                          " DATETIME(2000-01-01 00:00:00) YEAR TO SECOND)");
    ok &= execDirect(dbc, "insert into native_probe (col_smallint, col_integer, col_bigint,"
                          " col_decimal, col_date, col_datetime) values (null, null, null,"
                          " null, null, null)");
    if (!ok) {
        std::printf("[native] fixture setup failed, aborting native-type test\n");
        return false;
    }

    SQLHSTMT stmt = SQL_NULL_HSTMT;
    if (SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt) != SQL_SUCCESS) return false;

    const char* sql = "select col_smallint, col_integer, col_bigint, col_decimal, col_date, col_datetime"
                      " from native_probe order by id";
    SQLRETURN rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql)), SQL_NTS);
    if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO) {
        std::printf("[native] SQLExecDirect(select) failed rc=%d\n", static_cast<int>(rc));
        printDiag(SQL_HANDLE_STMT, stmt, "stmt");
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return false;
    }

    SQLSMALLINT smallintVal = 0;
    SQLLEN smallintInd = 0;
    SQLINTEGER integerVal = 0;
    SQLLEN integerInd = 0;
    SQLBIGINT bigintVal = 0;
    SQLLEN bigintInd = 0;
    SQLDOUBLE decimalVal = 0;
    SQLLEN decimalInd = 0;
    SQL_DATE_STRUCT dateVal{};
    SQLLEN dateInd = 0;
    SQL_TIMESTAMP_STRUCT tsVal{};
    SQLLEN tsInd = 0;

    SQLBindCol(stmt, 1, SQL_C_SSHORT, &smallintVal, 0, &smallintInd);
    SQLBindCol(stmt, 2, SQL_C_SLONG, &integerVal, 0, &integerInd);
    SQLBindCol(stmt, 3, SQL_C_SBIGINT, &bigintVal, 0, &bigintInd);
    SQLBindCol(stmt, 4, SQL_C_DOUBLE, &decimalVal, 0, &decimalInd);
    SQLBindCol(stmt, 5, SQL_C_TYPE_DATE, &dateVal, 0, &dateInd);
    SQLBindCol(stmt, 6, SQL_C_TYPE_TIMESTAMP, &tsVal, 0, &tsInd);

    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    int rowNum = 0;
    while ((rc = SQLFetch(stmt)) == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
        ++rowNum;
        std::printf("native row %d: smallint=%d integer=%d bigint=%lld decimal=%f date=%04d-%02d-%02d"
                    " ts=%04d-%02d-%02d %02d:%02d:%02d\n",
                    rowNum, static_cast<int>(smallintVal), static_cast<int>(integerVal),
                    static_cast<long long>(bigintVal), decimalVal, dateVal.year, dateVal.month, dateVal.day, tsVal.year,
                    tsVal.month, tsVal.day, tsVal.hour, tsVal.minute, tsVal.second);
        if (rowNum == 1) {
            expectEq("row1 smallint == 12345", smallintInd != SQL_NULL_DATA && smallintVal == 12345);
            expectEq("row1 integer == 1234567890", integerInd != SQL_NULL_DATA && integerVal == 1234567890);
            expectEq("row1 bigint == 123456789012345", bigintInd != SQL_NULL_DATA && bigintVal == 123456789012345LL);
            expectEq("row1 decimal ~= 12345.67",
                     decimalInd != SQL_NULL_DATA && decimalVal > 12345.66 && decimalVal < 12345.68);
            expectEq("row1 date == 2026-07-29",
                     dateInd != SQL_NULL_DATA && dateVal.year == 2026 && dateVal.month == 7 && dateVal.day == 29);
            expectEq("row1 timestamp == 2026-07-29 12:34:56",
                     tsInd != SQL_NULL_DATA && tsVal.year == 2026 && tsVal.month == 7 && tsVal.day == 29 &&
                         tsVal.hour == 12 && tsVal.minute == 34 && tsVal.second == 56);
        } else if (rowNum == 2) {
            expectEq("row2 smallint == -12345", smallintInd != SQL_NULL_DATA && smallintVal == -12345);
            expectEq("row2 integer == -2147483000", integerInd != SQL_NULL_DATA && integerVal == -2147483000);
            expectEq("row2 bigint == -123456789012345", bigintInd != SQL_NULL_DATA && bigintVal == -123456789012345LL);
            expectEq("row2 decimal ~= -99.99",
                     decimalInd != SQL_NULL_DATA && decimalVal > -100.0 && decimalVal < -99.98);
            expectEq("row2 date == 2000-01-01",
                     dateInd != SQL_NULL_DATA && dateVal.year == 2000 && dateVal.month == 1 && dateVal.day == 1);
            expectEq("row2 timestamp == 2000-01-01 00:00:00",
                     tsInd != SQL_NULL_DATA && tsVal.year == 2000 && tsVal.month == 1 && tsVal.day == 1 &&
                         tsVal.hour == 0 && tsVal.minute == 0 && tsVal.second == 0);
        } else if (rowNum == 3) {
            expectEq("row3 smallint is NULL", smallintInd == SQL_NULL_DATA);
            expectEq("row3 integer is NULL", integerInd == SQL_NULL_DATA);
            expectEq("row3 bigint is NULL", bigintInd == SQL_NULL_DATA);
            expectEq("row3 decimal is NULL", decimalInd == SQL_NULL_DATA);
            expectEq("row3 date is NULL", dateInd == SQL_NULL_DATA);
            expectEq("row3 timestamp is NULL", tsInd == SQL_NULL_DATA);
        } else {
            expectEq("no unexpected 4th row", false);
        }
    }
    expectEq("SQLFetch loop ended with SQL_NO_DATA", rc == SQL_NO_DATA);
    expectEq("exactly 3 rows fetched", rowNum == 3);
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);

    // Rows 1 and 2 have a non-NULL col_integer, so 2 rows update.
    SQLHSTMT updStmt = SQL_NULL_HSTMT;
    if (SQLAllocHandle(SQL_HANDLE_STMT, dbc, &updStmt) == SQL_SUCCESS) {
        const char* upd = "update native_probe set col_integer = col_integer + 1 where col_integer is not null";
        rc = SQLExecDirect(updStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(upd)), SQL_NTS);
        if (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
            SQLLEN rowCount = -99;
            SQLRowCount(updStmt, &rowCount);
            expectEq("SQLRowCount after UPDATE == 2", rowCount == 2);
        } else {
            std::printf("[native] UPDATE failed rc=%d\n", static_cast<int>(rc));
            printDiag(SQL_HANDLE_STMT, updStmt, "stmt");
            ok = false;
        }
        SQLFreeHandle(SQL_HANDLE_STMT, updStmt);
    } else {
        ok = false;
    }

    execDirect(dbc, "drop table if exists native_probe");
    return ok;
}

// Bad SQL maps to a specific SQLSTATE, and out-of-sequence calls return a
// diagnostic instead of crashing.
bool runDiagnosticsTest(SQLHDBC dbc) {
    bool ok = true;
    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    // Malformed query #1: syntax error.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        const char* sql = "seelct 1 from systables";
        SQLRETURN rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql)), SQL_NTS);
        expectEq("syntax error returns SQL_ERROR", rc == SQL_ERROR);
        SQLCHAR sqlState[6] = {};
        SQLINTEGER nativeError = 0;
        SQLCHAR message[512] = {};
        SQLSMALLINT textLength = 0;
        SQLRETURN diagRc =
            SQLGetDiagRec(SQL_HANDLE_STMT, stmt, 1, sqlState, &nativeError, message, sizeof(message), &textLength);
        expectEq("syntax error has a diag record", diagRc == SQL_SUCCESS);
        std::printf("  syntax error: SQLSTATE=%s native=%d\n", sqlState, static_cast<int>(nativeError));
        expectEq("syntax error SQLSTATE == 42000", std::strcmp(reinterpret_cast<char*>(sqlState), "42000") == 0);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // Malformed query #2: table not found.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        const char* sql = "select 1 from no_such_table_xyz";
        SQLRETURN rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql)), SQL_NTS);
        expectEq("table-not-found returns SQL_ERROR", rc == SQL_ERROR);
        SQLCHAR sqlState[6] = {};
        SQLINTEGER nativeError = 0;
        SQLCHAR message[512] = {};
        SQLSMALLINT textLength = 0;
        SQLGetDiagRec(SQL_HANDLE_STMT, stmt, 1, sqlState, &nativeError, message, sizeof(message), &textLength);
        std::printf("  table not found: SQLSTATE=%s native=%d\n", sqlState, static_cast<int>(nativeError));
        expectEq("table-not-found SQLSTATE == 42S02", std::strcmp(reinterpret_cast<char*>(sqlState), "42S02") == 0);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // Out-of-sequence: SQLFetch with no prior SQLPrepare/SQLExecute at all.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLFetch(stmt);
        expectEq("SQLFetch with no prior execute returns SQL_ERROR (not a crash)", rc == SQL_ERROR);
        SQLCHAR sqlState[6] = {};
        SQLINTEGER nativeError = 0;
        SQLCHAR message[512] = {};
        SQLSMALLINT textLength = 0;
        SQLRETURN diagRc =
            SQLGetDiagRec(SQL_HANDLE_STMT, stmt, 1, sqlState, &nativeError, message, sizeof(message), &textLength);
        expectEq("out-of-sequence SQLFetch has a diag record", diagRc == SQL_SUCCESS);
        std::printf("  out-of-sequence SQLFetch: SQLSTATE=%s: %s\n", sqlState, message);
        expectEq("out-of-sequence SQLFetch SQLSTATE == HY010",
                 std::strcmp(reinterpret_cast<char*>(sqlState), "HY010") == 0);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // Out-of-sequence: SQLExecute with no prior SQLPrepare.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLExecute(stmt);
        expectEq("SQLExecute with no prior prepare returns SQL_ERROR (not a crash)", rc == SQL_ERROR);
        SQLCHAR sqlState[6] = {};
        SQLINTEGER nativeError = 0;
        SQLCHAR message[512] = {};
        SQLSMALLINT textLength = 0;
        SQLRETURN diagRc =
            SQLGetDiagRec(SQL_HANDLE_STMT, stmt, 1, sqlState, &nativeError, message, sizeof(message), &textLength);
        expectEq("out-of-sequence SQLExecute has a diag record", diagRc == SQL_SUCCESS);
        expectEq("out-of-sequence SQLExecute SQLSTATE == HY010",
                 std::strcmp(reinterpret_cast<char*>(sqlState), "HY010") == 0);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    return ok;
}

// An INTEGER parameter through both the INSERT (no cursor) and SELECT
// (cursor) paths, including NULL and rebinding between executes.
bool runBindParamTest(SQLHDBC dbc) {
    bool ok = true;
    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    ok &= execDirect(dbc, "drop table if exists bind_probe");
    ok &= execDirect(dbc, "create table bind_probe (id serial not null, col_integer integer)");
    if (!ok) {
        std::printf("[bind] fixture setup failed, aborting bind-parameter test\n");
        return false;
    }

    // One prepared INSERT executed with three values, one of them NULL.
    SQLHSTMT insStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &insStmt);
    const char* insSql = "insert into bind_probe (col_integer) values (?)";
    SQLRETURN rc = SQLPrepare(insStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(insSql)), SQL_NTS);
    expectEq("SQLPrepare(insert ... values (?)) succeeds", rc == SQL_SUCCESS);

    SQLINTEGER boundValue = 0;
    SQLLEN boundInd = 0;
    rc = SQLBindParameter(insStmt, 1, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER, 0, 0, &boundValue, 0, &boundInd);
    expectEq("SQLBindParameter(1, SQL_C_SLONG, SQL_INTEGER) succeeds", rc == SQL_SUCCESS);

    boundValue = 42;
    boundInd = 0;
    rc = SQLExecute(insStmt);
    expectEq("SQLExecute #1 (value=42) succeeds", rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, insStmt, "insStmt");

    boundValue = -7;
    boundInd = 0;
    rc = SQLExecute(insStmt);
    expectEq("SQLExecute #2 (rebind to -7) succeeds", rc == SQL_SUCCESS);

    boundInd = SQL_NULL_DATA;
    rc = SQLExecute(insStmt);
    expectEq("SQLExecute #3 (NULL) succeeds", rc == SQL_SUCCESS);

    SQLFreeHandle(SQL_HANDLE_STMT, insStmt);

    SQLHSTMT selStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &selStmt);
    const char* selSql = "select col_integer from bind_probe where col_integer = ?";
    rc = SQLPrepare(selStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(selSql)), SQL_NTS);
    expectEq("SQLPrepare(select ... where col_integer = ?) succeeds", rc == SQL_SUCCESS);

    SQLINTEGER whereValue = 42;
    SQLLEN whereInd = 0;
    SQLBindParameter(selStmt, 1, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER, 0, 0, &whereValue, 0, &whereInd);

    SQLINTEGER fetchedValue = 0;
    SQLLEN fetchedInd = 0;
    SQLBindCol(selStmt, 1, SQL_C_SLONG, &fetchedValue, 0, &fetchedInd);

    rc = SQLExecute(selStmt);
    expectEq("SQLExecute(select where col_integer = 42) succeeds", rc == SQL_SUCCESS);
    rc = SQLFetch(selStmt);
    expectEq("row found for col_integer = 42", rc == SQL_SUCCESS);
    expectEq("fetched value == 42", fetchedInd != SQL_NULL_DATA && fetchedValue == 42);
    rc = SQLFetch(selStmt);
    expectEq("exactly one row for col_integer = 42", rc == SQL_NO_DATA);

    // The value is read at execute time, not at bind time.
    whereValue = -7;
    rc = SQLExecute(selStmt);
    expectEq("SQLExecute(select where col_integer = -7) succeeds after rebind", rc == SQL_SUCCESS);
    rc = SQLFetch(selStmt);
    expectEq("row found for col_integer = -7", rc == SQL_SUCCESS);
    expectEq("fetched value == -7", fetchedInd != SQL_NULL_DATA && fetchedValue == -7);

    SQLFreeHandle(SQL_HANDLE_STMT, selStmt);

    // A NULL ahead of another parameter, bound with SQL_NULL_DATA.
    ok &= execDirect(dbc, "drop table if exists null_order_probe");
    ok &= execDirect(dbc, "create table null_order_probe (col_smallint smallint, col_integer integer)");
    SQLHSTMT nullOrderStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &nullOrderStmt);
    const char* nullOrderSql = "insert into null_order_probe (col_smallint, col_integer) values (?, ?)";
    rc = SQLPrepare(nullOrderStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(nullOrderSql)), SQL_NTS);
    expectEq("SQLPrepare(null_order_probe insert) succeeds", rc == SQL_SUCCESS);

    SQLSMALLINT nullParamPlaceholder = 0;
    SQLLEN nullInd = SQL_NULL_DATA;
    rc = SQLBindParameter(nullOrderStmt, 1, SQL_PARAM_INPUT, SQL_C_SSHORT, SQL_SMALLINT, 0, 0, &nullParamPlaceholder, 0,
                          &nullInd);
    expectEq("SQLBindParameter(1, NULL smallint) succeeds", rc == SQL_SUCCESS);
    SQLINTEGER nullOrderIntVal = 99;
    SQLLEN nullOrderIntInd = 0;
    rc = SQLBindParameter(nullOrderStmt, 2, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER, 0, 0, &nullOrderIntVal, 0,
                          &nullOrderIntInd);
    expectEq("SQLBindParameter(2, integer 99) succeeds", rc == SQL_SUCCESS);

    rc = SQLExecute(nullOrderStmt);
    expectEq("SQLExecute(NULL-then-value insert) succeeds, not a hang", rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, nullOrderStmt, "nullOrderStmt");
    SQLFreeHandle(SQL_HANDLE_STMT, nullOrderStmt);

    SQLHSTMT nullOrderSelStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &nullOrderSelStmt);
    const char* nullOrderSelSql = "select col_smallint, col_integer from null_order_probe";
    rc = SQLExecDirect(nullOrderSelStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(nullOrderSelSql)), SQL_NTS);
    expectEq("select-back after NULL-then-value insert succeeds", rc == SQL_SUCCESS);
    SQLSMALLINT roSmallint = 0;
    SQLLEN roSmallintInd = 0;
    SQLINTEGER roInteger = 0;
    SQLLEN roIntegerInd = 0;
    SQLBindCol(nullOrderSelStmt, 1, SQL_C_SSHORT, &roSmallint, 0, &roSmallintInd);
    SQLBindCol(nullOrderSelStmt, 2, SQL_C_SLONG, &roInteger, 0, &roIntegerInd);
    rc = SQLFetch(nullOrderSelStmt);
    expectEq("row found after NULL-then-value insert", rc == SQL_SUCCESS);
    expectEq("col_smallint round-tripped as NULL", roSmallintInd == SQL_NULL_DATA);
    expectEq("col_integer round-tripped as 99", roIntegerInd != SQL_NULL_DATA && roInteger == 99);
    SQLFreeHandle(SQL_HANDLE_STMT, nullOrderSelStmt);

    execDirect(dbc, "drop table if exists null_order_probe");
    execDirect(dbc, "drop table if exists bind_probe");
    return ok;
}

// BLOB/CLOB parameters: SQLNumParams and SQLDescribeParam report the column
// type, and LONGVARBINARY/LONGVARCHAR binds go through createSmartLob rather
// than the BYTE/TEXT path. Also covers NULL and rebinding.
bool runSmartLobBindTest(SQLHDBC dbc) {
    bool ok = true;
    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    ok &= execDirect(dbc, "drop table if exists smart_lob_bind_probe");
    ok &= execDirect(dbc, "create table smart_lob_bind_probe (id integer, b blob, c clob)"
                          " put b in (sbspace1), c in (sbspace1)");
    if (!ok) {
        std::printf("[smart-lob-bind] fixture setup failed, aborting smart LOB bind test\n");
        return false;
    }

    SQLHSTMT insStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &insStmt);
    const char* insSql = "insert into smart_lob_bind_probe (id, b) values (?, ?)";
    SQLRETURN rc = SQLPrepare(insStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(insSql)), SQL_NTS);
    expectEq("SQLPrepare(insert ... b values (?, ?)) succeeds", rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, insStmt, "insStmt");

    SQLSMALLINT numParams = 0;
    rc = SQLNumParams(insStmt, &numParams);
    expectEq("SQLNumParams succeeds", rc == SQL_SUCCESS);
    expectEq("SQLNumParams reports 2", numParams == 2);

    SQLSMALLINT paramDataType = 0;
    SQLULEN paramSize = 0;
    SQLSMALLINT paramDecimalDigits = 0;
    SQLSMALLINT paramNullable = 0;
    rc = SQLDescribeParam(insStmt, 2, &paramDataType, &paramSize, &paramDecimalDigits, &paramNullable);
    expectEq("SQLDescribeParam(2) succeeds", rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, insStmt, "insStmt");
    expectEq("SQLDescribeParam(2) reports SQL_LONGVARBINARY for the blob column", paramDataType == SQL_LONGVARBINARY);

    SQLINTEGER idVal = 1;
    SQLLEN idInd = 0;
    rc = SQLBindParameter(insStmt, 1, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER, 0, 0, &idVal, 0, &idInd);
    expectEq("SQLBindParameter(1, id) succeeds", rc == SQL_SUCCESS);

    std::string content1 = "smart lob bind through the real driver manager";
    SQLLEN contentInd = static_cast<SQLLEN>(content1.size());
    rc = SQLBindParameter(insStmt, 2, SQL_PARAM_INPUT, SQL_C_BINARY, SQL_LONGVARBINARY, 0, 0,
                          const_cast<char*>(content1.data()), 0, &contentInd);
    expectEq("SQLBindParameter(2, blob content, SQL_LONGVARBINARY) succeeds", rc == SQL_SUCCESS);

    rc = SQLExecute(insStmt);
    expectEq("SQLExecute(insert with smart-LOB bind, id=1) succeeds", rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, insStmt, "insStmt");

    // A NULL smart LOB must not hang the connection.
    idVal = 2;
    contentInd = SQL_NULL_DATA;
    rc = SQLExecute(insStmt);
    expectEq("SQLExecute(insert with NULL smart-LOB bind, id=2) succeeds", rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, insStmt, "insStmt");

    // 70000 bytes spans several LO_WRITE chunks. The pattern doesn't repeat, so
    // a misordered or dropped chunk shows up as a mismatch.
    idVal = 3;
    std::string content3(70000, '\0');
    for (std::size_t k = 0; k < content3.size(); ++k) {
        content3[k] = static_cast<char>(static_cast<unsigned char>(k % 251));
    }
    contentInd = static_cast<SQLLEN>(content3.size());
    rc = SQLBindParameter(insStmt, 2, SQL_PARAM_INPUT, SQL_C_BINARY, SQL_LONGVARBINARY, 0, 0,
                          const_cast<char*>(content3.data()), 0, &contentInd);
    rc = SQLExecute(insStmt);
    expectEq("SQLExecute(insert with 70000-byte (multi-chunk LO_WRITE) smart-LOB bind, id=3) succeeds",
             rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, insStmt, "insStmt");

    SQLFreeHandle(SQL_HANDLE_STMT, insStmt);

    // Read every row back through SQLGetData and compare bytes.
    SQLHSTMT selStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &selStmt);
    const char* selSql = "select id, b from smart_lob_bind_probe order by id";
    rc = SQLExecDirect(selStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(selSql)), SQL_NTS);
    expectEq("select-back after smart-LOB bind inserts succeeds", rc == SQL_SUCCESS);

    static char buf[80000]; // fits content3 in one call
    for (int expectedId = 1; expectedId <= 3; ++expectedId) {
        rc = SQLFetch(selStmt);
        expectEq(("row found for id=" + std::to_string(expectedId)).c_str(), rc == SQL_SUCCESS);
        if (rc != SQL_SUCCESS) break;

        SQLINTEGER fetchedId = 0;
        SQLLEN fetchedIdInd = 0;
        SQLGetData(selStmt, 1, SQL_C_SLONG, &fetchedId, 0, &fetchedIdInd);
        expectEq(("fetched id == " + std::to_string(expectedId)).c_str(),
                 fetchedIdInd != SQL_NULL_DATA && fetchedId == expectedId);

        SQLLEN bInd = 0;
        SQLRETURN getRc = SQLGetData(selStmt, 2, SQL_C_BINARY, buf, sizeof(buf), &bInd);
        if (expectedId == 2) {
            expectEq("id=2 blob round-trips as NULL", bInd == SQL_NULL_DATA);
        } else {
            const std::string& expected = expectedId == 1 ? content1 : content3;
            bool matches = getRc == SQL_SUCCESS && bInd == static_cast<SQLLEN>(expected.size()) &&
                           std::memcmp(buf, expected.data(), expected.size()) == 0;
            expectEq(("id=" + std::to_string(expectedId) + " blob content round-trips byte-exact").c_str(), matches);
        }
    }
    rc = SQLFetch(selStmt);
    expectEq("no unexpected 4th row", rc == SQL_NO_DATA);
    SQLFreeHandle(SQL_HANDLE_STMT, selStmt);

    // A CLOB parameter describes as SQL_LONGVARCHAR.
    SQLHSTMT clobStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &clobStmt);
    const char* clobInsSql = "insert into smart_lob_bind_probe (id, c) values (?, ?)";
    rc = SQLPrepare(clobStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(clobInsSql)), SQL_NTS);
    expectEq("SQLPrepare(insert ... c values (?, ?)) succeeds", rc == SQL_SUCCESS);

    SQLSMALLINT clobParamDataType = 0;
    rc = SQLDescribeParam(clobStmt, 2, &clobParamDataType, &paramSize, &paramDecimalDigits, &paramNullable);
    expectEq("SQLDescribeParam(2) succeeds for clob column", rc == SQL_SUCCESS);
    expectEq("SQLDescribeParam(2) reports SQL_LONGVARCHAR for the clob column", clobParamDataType == SQL_LONGVARCHAR);

    SQLINTEGER clobId = 10;
    SQLLEN clobIdInd = 0;
    SQLBindParameter(clobStmt, 1, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER, 0, 0, &clobId, 0, &clobIdInd);
    std::string clobContent = "smart lob bind, clob column, through the real driver manager";
    SQLLEN clobContentInd = static_cast<SQLLEN>(clobContent.size());
    rc = SQLBindParameter(clobStmt, 2, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_LONGVARCHAR, 0, 0,
                          const_cast<char*>(clobContent.data()), 0, &clobContentInd);
    rc = SQLExecute(clobStmt);
    expectEq("SQLExecute(insert with clob smart-LOB bind) succeeds", rc == SQL_SUCCESS);
    if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, clobStmt, "clobStmt");
    SQLFreeHandle(SQL_HANDLE_STMT, clobStmt);

    SQLHSTMT clobSelStmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &clobSelStmt);
    const char* clobSelSql = "select c from smart_lob_bind_probe where id = 10";
    rc = SQLExecDirect(clobSelStmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(clobSelSql)), SQL_NTS);
    expectEq("select-back for clob row succeeds", rc == SQL_SUCCESS);
    rc = SQLFetch(clobSelStmt);
    expectEq("clob row found", rc == SQL_SUCCESS);
    SQLLEN clobFetchInd = 0;
    SQLRETURN clobGetRc = SQLGetData(clobSelStmt, 1, SQL_C_CHAR, buf, sizeof(buf), &clobFetchInd);
    bool clobMatches = clobGetRc == SQL_SUCCESS && clobFetchInd == static_cast<SQLLEN>(clobContent.size()) &&
                       std::memcmp(buf, clobContent.data(), clobContent.size()) == 0;
    expectEq("clob content round-trips byte-exact", clobMatches);
    SQLFreeHandle(SQL_HANDLE_STMT, clobSelStmt);

    execDirect(dbc, "drop table if exists smart_lob_bind_probe");
    return ok;
}

// Manual commit: autocommit changes behavior, the first statement opens a
// transaction, and SQLEndTran ends it. Also checks what COMMIT does to an
// open cursor; the driver never declares WITH HOLD.
bool runTransactionTest(SQLHENV env, SQLHDBC dbc, const std::string& connStr) {
    bool ok = true;
    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    ok &= execDirect(dbc, "drop table if exists txn_probe");
    ok &= execDirect(dbc, "create table txn_probe (id serial not null, tag varchar(32))");
    if (!ok) {
        std::printf("[txn] fixture setup failed, aborting transaction test\n");
        return false;
    }

    auto countTag = [&](SQLHDBC handle, const char* tag) -> long long {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, handle, &stmt);
        std::string sql = std::string("select count(*) from txn_probe where tag = '") + tag + "'";
        SQLRETURN rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql.c_str())), SQL_NTS);
        if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO) {
            printDiag(SQL_HANDLE_STMT, stmt, "count");
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            return -1;
        }
        // count(*) is DECIMAL here, which has no SQL_C_SBIGINT conversion.
        char countBuf[32] = {};
        SQLLEN ind = 0;
        SQLBindCol(stmt, 1, SQL_C_CHAR, countBuf, sizeof(countBuf), &ind);
        SQLRETURN fetchRc = SQLFetch(stmt);
        if (fetchRc != SQL_SUCCESS && fetchRc != SQL_SUCCESS_WITH_INFO) {
            printDiag(SQL_HANDLE_STMT, stmt, "count-fetch");
            SQLFreeHandle(SQL_HANDLE_STMT, stmt);
            return -1;
        }
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return ind == SQL_NULL_DATA ? -1 : std::strtoll(countBuf, nullptr, 10);
    };

    SQLRETURN rc = SQLSetConnectAttr(dbc, SQL_ATTR_AUTOCOMMIT, reinterpret_cast<SQLPOINTER>(SQL_AUTOCOMMIT_OFF), 0);
    expectEq("SQLSetConnectAttr(AUTOCOMMIT_OFF) succeeds", rc == SQL_SUCCESS);

    // Rollback: insert, roll back, confirm absent on this same connection.
    ok &= execDirect(dbc, "insert into txn_probe (tag) values ('rollback-me')");
    rc = SQLEndTran(SQL_HANDLE_DBC, dbc, SQL_ROLLBACK);
    expectEq("SQLEndTran(ROLLBACK) succeeds", rc == SQL_SUCCESS);
    expectEq("rolled-back row is absent on the same connection", countTag(dbc, "rollback-me") == 0);

    // Commit, then check from a second connection.
    ok &= execDirect(dbc, "insert into txn_probe (tag) values ('commit-me')");
    ok &= execDirect(dbc, "insert into txn_probe (tag) values ('commit-me')");
    rc = SQLEndTran(SQL_HANDLE_DBC, dbc, SQL_COMMIT);
    expectEq("SQLEndTran(COMMIT) succeeds", rc == SQL_SUCCESS);

    SQLHDBC dbc2 = SQL_NULL_HDBC;
    SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc2);
    SQLCHAR outConnStr[1024];
    SQLSMALLINT outConnStrLen = 0;
    rc = SQLDriverConnect(dbc2, nullptr, reinterpret_cast<SQLCHAR*>(const_cast<char*>(connStr.c_str())),
                          static_cast<SQLSMALLINT>(connStr.size()), outConnStr, sizeof(outConnStr), &outConnStrLen,
                          SQL_DRIVER_NOPROMPT);
    if (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
        expectEq("committed rows are visible from a separate connection", countTag(dbc2, "commit-me") == 2);
        SQLDisconnect(dbc2);
    } else {
        printDiag(SQL_HANDLE_DBC, dbc2, "dbc2");
        expectEq("second connection for commit-visibility check succeeded", false);
    }
    SQLFreeHandle(SQL_HANDLE_DBC, dbc2);

    // Fetch, commit, fetch again on the same cursor.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        const char* sql = "select tag from txn_probe where tag = 'commit-me'";
        rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql)), SQL_NTS);
        expectEq("cursor-probe SQLExecDirect succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        rc = SQLFetch(stmt);
        expectEq("cursor-probe first SQLFetch succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);

        rc = SQLEndTran(SQL_HANDLE_DBC, dbc, SQL_COMMIT);
        std::printf("  [info] SQLEndTran(COMMIT) with an open cursor: rc=%d\n", static_cast<int>(rc));
        printDiag(SQL_HANDLE_DBC, dbc, "dbc (post-commit-with-open-cursor)");

        rc = SQLFetch(stmt);
        std::printf("  [info] SQLFetch after commit-with-open-cursor: rc=%d\n", static_cast<int>(rc));
        printDiag(SQL_HANDLE_STMT, stmt, "stmt (post-commit-with-open-cursor fetch)");

        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // Autocommit OFF -> ON transition: commits whatever's currently open.
    ok &= execDirect(dbc, "insert into txn_probe (tag) values ('autocommit-flip')");
    rc = SQLSetConnectAttr(dbc, SQL_ATTR_AUTOCOMMIT, reinterpret_cast<SQLPOINTER>(SQL_AUTOCOMMIT_ON), 0);
    expectEq("SQLSetConnectAttr(AUTOCOMMIT_ON) with an open transaction succeeds", rc == SQL_SUCCESS);

    SQLHDBC dbc3 = SQL_NULL_HDBC;
    SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc3);
    rc = SQLDriverConnect(dbc3, nullptr, reinterpret_cast<SQLCHAR*>(const_cast<char*>(connStr.c_str())),
                          static_cast<SQLSMALLINT>(connStr.size()), outConnStr, sizeof(outConnStr), &outConnStrLen,
                          SQL_DRIVER_NOPROMPT);
    if (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
        expectEq("autocommit ON->OFF->ON flip's row is visible from a separate connection",
                 countTag(dbc3, "autocommit-flip") == 1);
        SQLDisconnect(dbc3);
    } else {
        expectEq("third connection for autocommit-flip check succeeded", false);
    }
    SQLFreeHandle(SQL_HANDLE_DBC, dbc3);

    // Back under autocommit ON: statements need no SQLEndTran at all.
    ok &= execDirect(dbc, "insert into txn_probe (tag) values ('plain-autocommit')");
    expectEq("plain autocommit insert is visible on the same connection with no SQLEndTran",
             countTag(dbc, "plain-autocommit") == 1);

    // Disconnect with an open transaction must roll it back. A restore that dies
    // mid-batch should leave nothing applied.
    {
        SQLHDBC dbc4 = SQL_NULL_HDBC;
        SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc4);
        rc = SQLDriverConnect(dbc4, nullptr, reinterpret_cast<SQLCHAR*>(const_cast<char*>(connStr.c_str())),
                              static_cast<SQLSMALLINT>(connStr.size()), outConnStr, sizeof(outConnStr), &outConnStrLen,
                              SQL_DRIVER_NOPROMPT);
        if (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
            rc = SQLSetConnectAttr(dbc4, SQL_ATTR_AUTOCOMMIT, reinterpret_cast<SQLPOINTER>(SQL_AUTOCOMMIT_OFF), 0);
            expectEq("dbc4 SQLSetConnectAttr(AUTOCOMMIT_OFF) succeeds", rc == SQL_SUCCESS);
            ok &= execDirect(dbc4, "insert into txn_probe (tag) values ('disconnect-me')");
            rc = SQLDisconnect(dbc4);
            expectEq("SQLDisconnect with an open, unresolved transaction succeeds", rc == SQL_SUCCESS);
        } else {
            printDiag(SQL_HANDLE_DBC, dbc4, "dbc4");
            expectEq("fourth connection for disconnect-rollback check succeeded", false);
        }
        SQLFreeHandle(SQL_HANDLE_DBC, dbc4);

        SQLHDBC dbc5 = SQL_NULL_HDBC;
        SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc5);
        rc = SQLDriverConnect(dbc5, nullptr, reinterpret_cast<SQLCHAR*>(const_cast<char*>(connStr.c_str())),
                              static_cast<SQLSMALLINT>(connStr.size()), outConnStr, sizeof(outConnStr), &outConnStrLen,
                              SQL_DRIVER_NOPROMPT);
        if (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
            expectEq("row from a transaction never SQLEndTran'd before SQLDisconnect was rolled back",
                     countTag(dbc5, "disconnect-me") == 0);
            SQLDisconnect(dbc5);
        } else {
            expectEq("fifth connection for disconnect-rollback check succeeded", false);
        }
        SQLFreeHandle(SQL_HANDLE_DBC, dbc5);
    }

    execDirect(dbc, "drop table if exists txn_probe");
    return ok;
}

// SQLTables filters: name, pattern, table type, system tables, catalog.
bool runCatalogTest(SQLHDBC dbc, const std::string& database) {
    bool ok = true;
    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    ok &= execDirect(dbc, "drop view if exists catalog_probe_v");
    ok &= execDirect(dbc, "drop table if exists catalog_probe");
    ok &= execDirect(dbc, "create table catalog_probe (id integer)");
    ok &= execDirect(dbc, "create view catalog_probe_v as select id from catalog_probe");
    if (!ok) {
        std::printf("[catalog] fixture setup failed, aborting catalog test\n");
        return false;
    }

    // Every column of one row.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLTables(stmt, nullptr, 0, nullptr, 0,
                                 reinterpret_cast<SQLCHAR*>(const_cast<char*>("catalog_probe")), SQL_NTS, nullptr, 0);
        expectEq("SQLTables(TableName=catalog_probe) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO) printDiag(SQL_HANDLE_STMT, stmt, "SQLTables");

        char cat[128] = {}, schem[128] = {}, name[128] = {}, type[128] = {};
        SQLLEN catInd = 0, schemInd = 0, nameInd = 0, typeInd = 0;
        SQLBindCol(stmt, 1, SQL_C_CHAR, cat, sizeof(cat), &catInd);
        SQLBindCol(stmt, 2, SQL_C_CHAR, schem, sizeof(schem), &schemInd);
        SQLBindCol(stmt, 3, SQL_C_CHAR, name, sizeof(name), &nameInd);
        SQLBindCol(stmt, 4, SQL_C_CHAR, type, sizeof(type), &typeInd);

        rc = SQLFetch(stmt);
        expectEq("row found for TableName=catalog_probe", rc == SQL_SUCCESS);
        expectEq("TABLE_CAT == connected database", catInd != SQL_NULL_DATA && database == cat);
        expectEq("TABLE_SCHEM == informix (owner)", schemInd != SQL_NULL_DATA && std::string("informix") == schem);
        expectEq("TABLE_NAME == catalog_probe", nameInd != SQL_NULL_DATA && std::string("catalog_probe") == name);
        expectEq("TABLE_TYPE == TABLE", typeInd != SQL_NULL_DATA && std::string("TABLE") == type);
        rc = SQLFetch(stmt);
        expectEq("exactly one row for TableName=catalog_probe", rc == SQL_NO_DATA);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // Wildcard pattern (LIKE, not exact match).
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc =
            SQLTables(stmt, nullptr, 0, nullptr, 0, reinterpret_cast<SQLCHAR*>(const_cast<char*>("catalog\\_probe%")),
                      SQL_NTS, nullptr, 0);
        expectEq("SQLTables(TableName=catalog\\_probe%) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        char name[128] = {};
        SQLLEN nameInd = 0;
        SQLBindCol(stmt, 3, SQL_C_CHAR, name, sizeof(name), &nameInd);
        int rowCount = 0;
        while ((rc = SQLFetch(stmt)) == SQL_SUCCESS) ++rowCount;
        expectEq("wildcard pattern matches both catalog_probe and catalog_probe_v", rowCount == 2);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc =
            SQLTables(stmt, nullptr, 0, nullptr, 0, reinterpret_cast<SQLCHAR*>(const_cast<char*>("catalog%")), SQL_NTS,
                      reinterpret_cast<SQLCHAR*>(const_cast<char*>("VIEW")), SQL_NTS);
        expectEq("SQLTables(TableType=VIEW) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        char name[128] = {};
        SQLLEN nameInd = 0;
        SQLBindCol(stmt, 3, SQL_C_CHAR, name, sizeof(name), &nameInd);
        rc = SQLFetch(stmt);
        expectEq("TableType=VIEW filter finds exactly catalog_probe_v",
                 rc == SQL_SUCCESS && nameInd != SQL_NULL_DATA && std::string("catalog_probe_v") == name);
        rc = SQLFetch(stmt);
        expectEq("TableType=VIEW filter finds only that one row", rc == SQL_NO_DATA);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLTables(stmt, nullptr, 0, nullptr, 0,
                                 reinterpret_cast<SQLCHAR*>(const_cast<char*>("systables")), SQL_NTS, nullptr, 0);
        char type[128] = {};
        SQLLEN typeInd = 0;
        SQLBindCol(stmt, 4, SQL_C_CHAR, type, sizeof(type), &typeInd);
        rc = SQLFetch(stmt);
        expectEq("systables is reported as SYSTEM TABLE",
                 rc == SQL_SUCCESS && typeInd != SQL_NULL_DATA && std::string("SYSTEM TABLE") == type);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // A foreign catalog returns zero rows.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc =
            SQLTables(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>("no_such_database")), SQL_NTS, nullptr, 0,
                      reinterpret_cast<SQLCHAR*>(const_cast<char*>("catalog_probe")), SQL_NTS, nullptr, 0);
        expectEq("SQLTables(CatalogName=no_such_database) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        rc = SQLFetch(stmt);
        expectEq("mismatched CatalogName returns zero rows", rc == SQL_NO_DATA);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // Catalog reads also work under manual commit.
    {
        SQLRETURN rc = SQLSetConnectAttr(dbc, SQL_ATTR_AUTOCOMMIT, reinterpret_cast<SQLPOINTER>(SQL_AUTOCOMMIT_OFF), 0);
        expectEq("SQLSetConnectAttr(AUTOCOMMIT_OFF) for catalog-under-transaction check succeeds", rc == SQL_SUCCESS);
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        rc = SQLTables(stmt, nullptr, 0, nullptr, 0, reinterpret_cast<SQLCHAR*>(const_cast<char*>("catalog_probe")),
                       SQL_NTS, nullptr, 0);
        expectEq("SQLTables succeeds under SQL_ATTR_AUTOCOMMIT_OFF", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        rc = SQLFetch(stmt);
        expectEq("SQLTables still finds catalog_probe under autocommit off", rc == SQL_SUCCESS);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        rc = SQLEndTran(SQL_HANDLE_DBC, dbc, SQL_COMMIT);
        expectEq("SQLEndTran after the autocommit-off catalog check succeeds", rc == SQL_SUCCESS);
        SQLSetConnectAttr(dbc, SQL_ATTR_AUTOCOMMIT, reinterpret_cast<SQLPOINTER>(SQL_AUTOCOMMIT_ON), 0);
    }

    execDirect(dbc, "drop view if exists catalog_probe_v");
    execDirect(dbc, "drop table if exists catalog_probe");
    return ok;
}

// SQLColumns metadata derived from syscolumns.
bool runColumnsTest(SQLHDBC dbc, const std::string& database) {
    bool ok = true;
    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    ok &= execDirect(dbc, "drop table if exists columns_probe");
    ok &= execDirect(dbc, "create table columns_probe (c_smallint smallint, c_integer integer not null,"
                          " c_char char(20), c_decimal decimal(10,2), c_date date,"
                          " c_datetime datetime year to second)");
    if (!ok) {
        std::printf("[columns] fixture setup failed, aborting columns test\n");
        return false;
    }

    struct ColRow {
        char name[128] = {};
        SQLLEN nameInd = 0;
        SQLSMALLINT dataType = 0;
        SQLLEN dataTypeInd = 0;
        char typeName[64] = {};
        SQLLEN typeNameInd = 0;
        SQLINTEGER columnSize = 0;
        SQLLEN columnSizeInd = 0;
        SQLSMALLINT decimalDigits = 0;
        SQLLEN decimalDigitsInd = 0;
        SQLSMALLINT nullable = 0;
        SQLLEN nullableInd = 0;
        char isNullable[8] = {};
        SQLLEN isNullableInd = 0;
        SQLINTEGER ordinalPosition = 0;
        SQLLEN ordinalPositionInd = 0;
        SQLSMALLINT sqlDataType = 0;
        SQLLEN sqlDataTypeInd = 0;
        SQLSMALLINT sqlDatetimeSub = 0;
        SQLLEN sqlDatetimeSubInd = 0;
    };

    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLColumns(stmt, nullptr, 0, nullptr, 0,
                                  reinterpret_cast<SQLCHAR*>(const_cast<char*>("columns_probe")), SQL_NTS, nullptr, 0);
        expectEq("SQLColumns(TableName=columns_probe) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO) printDiag(SQL_HANDLE_STMT, stmt, "SQLColumns");

        ColRow row;
        SQLBindCol(stmt, 4, SQL_C_CHAR, row.name, sizeof(row.name), &row.nameInd);
        SQLBindCol(stmt, 5, SQL_C_SSHORT, &row.dataType, 0, &row.dataTypeInd);
        SQLBindCol(stmt, 6, SQL_C_CHAR, row.typeName, sizeof(row.typeName), &row.typeNameInd);
        SQLBindCol(stmt, 7, SQL_C_SLONG, &row.columnSize, 0, &row.columnSizeInd);
        SQLBindCol(stmt, 9, SQL_C_SSHORT, &row.decimalDigits, 0, &row.decimalDigitsInd);
        SQLBindCol(stmt, 11, SQL_C_SSHORT, &row.nullable, 0, &row.nullableInd);
        SQLBindCol(stmt, 17, SQL_C_SLONG, &row.ordinalPosition, 0, &row.ordinalPositionInd);
        SQLBindCol(stmt, 18, SQL_C_CHAR, row.isNullable, sizeof(row.isNullable), &row.isNullableInd);
        SQLBindCol(stmt, 14, SQL_C_SSHORT, &row.sqlDataType, 0, &row.sqlDataTypeInd);
        SQLBindCol(stmt, 15, SQL_C_SSHORT, &row.sqlDatetimeSub, 0, &row.sqlDatetimeSubInd);

        rc = SQLFetch(stmt);
        if (rc != SQL_SUCCESS) printDiag(SQL_HANDLE_STMT, stmt, "columns-row1");
        expectEq("row 1 (c_smallint) found", rc == SQL_SUCCESS);
        expectEq("c_smallint: COLUMN_NAME", std::string("c_smallint") == row.name);
        expectEq("c_smallint: DATA_TYPE == SQL_SMALLINT", row.dataType == SQL_SMALLINT);
        expectEq("c_smallint: TYPE_NAME == smallint", std::string("smallint") == row.typeName);
        expectEq("c_smallint: COLUMN_SIZE == 5", row.columnSize == 5);
        expectEq("c_smallint: DECIMAL_DIGITS is NULL", row.decimalDigitsInd == SQL_NULL_DATA);
        expectEq("c_smallint: NULLABLE == SQL_NULLABLE", row.nullable == SQL_NULLABLE);
        expectEq("c_smallint: IS_NULLABLE == YES", std::string("YES") == row.isNullable);
        expectEq("c_smallint: ORDINAL_POSITION == 1", row.ordinalPosition == 1);
        expectEq("c_smallint: SQL_DATA_TYPE == SQL_SMALLINT", row.sqlDataType == SQL_SMALLINT);
        expectEq("c_smallint: SQL_DATETIME_SUB is NULL", row.sqlDatetimeSubInd == SQL_NULL_DATA);

        rc = SQLFetch(stmt);
        expectEq("row 2 (c_integer) found", rc == SQL_SUCCESS);
        expectEq("c_integer: DATA_TYPE == SQL_INTEGER", row.dataType == SQL_INTEGER);
        expectEq("c_integer: NULLABLE == SQL_NO_NULLS", row.nullable == SQL_NO_NULLS);
        expectEq("c_integer: IS_NULLABLE == NO", std::string("NO") == row.isNullable);
        expectEq("c_integer: ORDINAL_POSITION == 2", row.ordinalPosition == 2);

        rc = SQLFetch(stmt);
        expectEq("row 3 (c_char) found", rc == SQL_SUCCESS);
        expectEq("c_char: DATA_TYPE == SQL_CHAR", row.dataType == SQL_CHAR);
        expectEq("c_char: COLUMN_SIZE == 20", row.columnSize == 20);

        rc = SQLFetch(stmt);
        expectEq("row 4 (c_decimal) found", rc == SQL_SUCCESS);
        expectEq("c_decimal: DATA_TYPE == SQL_DECIMAL", row.dataType == SQL_DECIMAL);
        expectEq("c_decimal: COLUMN_SIZE == 10 (precision)", row.columnSize == 10);
        expectEq("c_decimal: DECIMAL_DIGITS == 2 (scale)",
                 row.decimalDigitsInd != SQL_NULL_DATA && row.decimalDigits == 2);

        rc = SQLFetch(stmt);
        expectEq("row 5 (c_date) found", rc == SQL_SUCCESS);
        expectEq("c_date: DATA_TYPE == SQL_TYPE_DATE", row.dataType == SQL_TYPE_DATE);
        expectEq("c_date: TYPE_NAME == date", std::string("date") == row.typeName);
        expectEq("c_date: COLUMN_SIZE == 10", row.columnSize == 10);
        expectEq("c_date: SQL_DATA_TYPE == SQL_DATETIME", row.sqlDataType == SQL_DATETIME);
        expectEq("c_date: SQL_DATETIME_SUB == SQL_CODE_DATE",
                 row.sqlDatetimeSubInd != SQL_NULL_DATA && row.sqlDatetimeSub == SQL_CODE_DATE);

        rc = SQLFetch(stmt);
        expectEq("row 6 (c_datetime) found", rc == SQL_SUCCESS);
        expectEq("c_datetime: DATA_TYPE == SQL_TYPE_TIMESTAMP", row.dataType == SQL_TYPE_TIMESTAMP);
        expectEq("c_datetime: TYPE_NAME == datetime", std::string("datetime") == row.typeName);
        expectEq("c_datetime: COLUMN_SIZE == 19", row.columnSize == 19);
        expectEq("c_datetime: SQL_DATA_TYPE == SQL_DATETIME", row.sqlDataType == SQL_DATETIME);
        expectEq("c_datetime: SQL_DATETIME_SUB == SQL_CODE_TIMESTAMP",
                 row.sqlDatetimeSubInd != SQL_NULL_DATA && row.sqlDatetimeSub == SQL_CODE_TIMESTAMP);

        rc = SQLFetch(stmt);
        expectEq("exactly 6 columns for columns_probe", rc == SQL_NO_DATA);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    // ColumnName filter.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc =
            SQLColumns(stmt, nullptr, 0, nullptr, 0, reinterpret_cast<SQLCHAR*>(const_cast<char*>("columns_probe")),
                       SQL_NTS, reinterpret_cast<SQLCHAR*>(const_cast<char*>("c_int%")), SQL_NTS);
        expectEq("SQLColumns(ColumnName=c_int%) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        char name[128] = {};
        SQLLEN nameInd = 0;
        SQLBindCol(stmt, 4, SQL_C_CHAR, name, sizeof(name), &nameInd);
        rc = SQLFetch(stmt);
        expectEq("ColumnName=c_int% finds exactly c_integer",
                 rc == SQL_SUCCESS && nameInd != SQL_NULL_DATA && std::string("c_integer") == name);
        rc = SQLFetch(stmt);
        expectEq("ColumnName=c_int% finds only that one column", rc == SQL_NO_DATA);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc =
            SQLColumns(stmt, nullptr, 0, nullptr, 0, reinterpret_cast<SQLCHAR*>(const_cast<char*>("columns_probe")),
                       SQL_NTS, reinterpret_cast<SQLCHAR*>(const_cast<char*>("c_smallint")), SQL_NTS);
        char cat[128] = {}, schem[128] = {};
        SQLLEN catInd = 0, schemInd = 0;
        SQLBindCol(stmt, 1, SQL_C_CHAR, cat, sizeof(cat), &catInd);
        SQLBindCol(stmt, 2, SQL_C_CHAR, schem, sizeof(schem), &schemInd);
        rc = SQLFetch(stmt);
        expectEq("TABLE_CAT == connected database", rc == SQL_SUCCESS && catInd != SQL_NULL_DATA && database == cat);
        expectEq("TABLE_SCHEM == informix", schemInd != SQL_NULL_DATA && std::string("informix") == schem);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);

        SQLHSTMT stmt2 = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt2);
        rc = SQLColumns(stmt2, reinterpret_cast<SQLCHAR*>(const_cast<char*>("no_such_database")), SQL_NTS, nullptr, 0,
                        reinterpret_cast<SQLCHAR*>(const_cast<char*>("columns_probe")), SQL_NTS, nullptr, 0);
        expectEq("SQLColumns(CatalogName=no_such_database) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        rc = SQLFetch(stmt2);
        expectEq("mismatched CatalogName returns zero rows", rc == SQL_NO_DATA);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt2);
    }

    execDirect(dbc, "drop table if exists columns_probe");
    return ok;
}

// SQLGetTypeInfo: all types, one type (INTEGER and SERIAL share
// SQL_INTEGER), and a type with no rows.
bool runTypeInfoTest(SQLHDBC dbc) {
    bool ok = true;
    auto expectEq = [&ok](const char* label, bool cond) {
        std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", label);
        if (!cond) ok = false;
    };

    struct TypeRow {
        char typeName[64] = {};
        SQLLEN typeNameInd = 0;
        SQLSMALLINT dataType = 0;
        SQLLEN dataTypeInd = 0;
        SQLINTEGER columnSize = 0;
        SQLLEN columnSizeInd = 0;
        char literalPrefix[4] = {};
        SQLLEN literalPrefixInd = 0;
        char createParams[32] = {};
        SQLLEN createParamsInd = 0;
        SQLSMALLINT nullable = 0;
        SQLLEN nullableInd = 0;
        SQLSMALLINT caseSensitive = 0;
        SQLLEN caseSensitiveInd = 0;
        SQLSMALLINT unsignedAttr = 0;
        SQLLEN unsignedAttrInd = 0;
        SQLSMALLINT autoUnique = 0;
        SQLLEN autoUniqueInd = 0;
        SQLSMALLINT sqlDataType = 0;
        SQLLEN sqlDataTypeInd = 0;
        SQLSMALLINT sqlDatetimeSub = 0;
        SQLLEN sqlDatetimeSubInd = 0;
    };

    // SQL_ALL_TYPES: find "integer" among the rows and check its fields.
    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLGetTypeInfo(stmt, SQL_ALL_TYPES);
        expectEq("SQLGetTypeInfo(SQL_ALL_TYPES) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO) printDiag(SQL_HANDLE_STMT, stmt, "SQLGetTypeInfo");

        TypeRow row;
        SQLBindCol(stmt, 1, SQL_C_CHAR, row.typeName, sizeof(row.typeName), &row.typeNameInd);
        SQLBindCol(stmt, 2, SQL_C_SSHORT, &row.dataType, 0, &row.dataTypeInd);
        SQLBindCol(stmt, 3, SQL_C_SLONG, &row.columnSize, 0, &row.columnSizeInd);
        SQLBindCol(stmt, 4, SQL_C_CHAR, row.literalPrefix, sizeof(row.literalPrefix), &row.literalPrefixInd);
        SQLBindCol(stmt, 6, SQL_C_CHAR, row.createParams, sizeof(row.createParams), &row.createParamsInd);
        SQLBindCol(stmt, 7, SQL_C_SSHORT, &row.nullable, 0, &row.nullableInd);
        SQLBindCol(stmt, 8, SQL_C_SSHORT, &row.caseSensitive, 0, &row.caseSensitiveInd);
        SQLBindCol(stmt, 10, SQL_C_SSHORT, &row.unsignedAttr, 0, &row.unsignedAttrInd);
        SQLBindCol(stmt, 12, SQL_C_SSHORT, &row.autoUnique, 0, &row.autoUniqueInd);
        // SQL_DATA_TYPE and SQL_DATETIME_SUB are columns 16 and 17 here.
        SQLBindCol(stmt, 16, SQL_C_SSHORT, &row.sqlDataType, 0, &row.sqlDataTypeInd);
        SQLBindCol(stmt, 17, SQL_C_SSHORT, &row.sqlDatetimeSub, 0, &row.sqlDatetimeSubInd);

        bool foundInteger = false;
        bool foundChar = false;
        bool foundDate = false;
        bool foundDatetime = false;
        int rowCount = 0;
        while (SQLFetch(stmt) == SQL_SUCCESS) {
            ++rowCount;
            std::string name = row.typeNameInd != SQL_NULL_DATA ? row.typeName : "";
            if (name == "integer") {
                foundInteger = true;
                expectEq("integer: DATA_TYPE == SQL_INTEGER", row.dataType == SQL_INTEGER);
                expectEq("integer: COLUMN_SIZE == 10", row.columnSize == 10);
                expectEq("integer: LITERAL_PREFIX is NULL", row.literalPrefixInd == SQL_NULL_DATA);
                expectEq("integer: NULLABLE == SQL_NULLABLE", row.nullable == SQL_NULLABLE);
                expectEq("integer: CASE_SENSITIVE == 0", row.caseSensitive == 0);
                expectEq("integer: UNSIGNED_ATTRIBUTE == 0",
                         row.unsignedAttrInd != SQL_NULL_DATA && row.unsignedAttr == 0);
                expectEq("integer: AUTO_UNIQUE_VALUE is NULL", row.autoUniqueInd == SQL_NULL_DATA);
            } else if (name == "serial") {
                expectEq("serial: DATA_TYPE == SQL_INTEGER (collides with integer)", row.dataType == SQL_INTEGER);
                expectEq("serial: AUTO_UNIQUE_VALUE == 1", row.autoUniqueInd != SQL_NULL_DATA && row.autoUnique == 1);
            } else if (name == "varchar") {
                foundChar = true;
                expectEq("varchar: LITERAL_PREFIX == '",
                         row.literalPrefixInd != SQL_NULL_DATA && std::string(row.literalPrefix) == "'");
                expectEq("varchar: CASE_SENSITIVE == 1", row.caseSensitive == 1);
                expectEq("varchar: CREATE_PARAMS == max length",
                         row.createParamsInd != SQL_NULL_DATA && std::string(row.createParams) == "max length");
            } else if (name == "date") {
                foundDate = true;
                expectEq("date: SQL_DATA_TYPE == SQL_DATETIME",
                         row.sqlDataTypeInd != SQL_NULL_DATA && row.sqlDataType == SQL_DATETIME);
                expectEq("date: SQL_DATETIME_SUB == SQL_CODE_DATE",
                         row.sqlDatetimeSubInd != SQL_NULL_DATA && row.sqlDatetimeSub == SQL_CODE_DATE);
            } else if (name == "datetime") {
                foundDatetime = true;
                expectEq("datetime: SQL_DATA_TYPE == SQL_DATETIME",
                         row.sqlDataTypeInd != SQL_NULL_DATA && row.sqlDataType == SQL_DATETIME);
                expectEq("datetime: SQL_DATETIME_SUB == SQL_CODE_TIMESTAMP",
                         row.sqlDatetimeSubInd != SQL_NULL_DATA && row.sqlDatetimeSub == SQL_CODE_TIMESTAMP);
                expectEq("datetime: SQL_DATETIME_SUB is not SQL_CODE_DATE (date/datetime are distinguishable)",
                         row.sqlDatetimeSub != SQL_CODE_DATE);
            } else {
                expectEq((name + ": SQL_DATETIME_SUB is NULL (not a datetime type)").c_str(),
                         row.sqlDatetimeSubInd == SQL_NULL_DATA);
            }
        }
        expectEq("SQL_ALL_TYPES found an 'integer' row", foundInteger);
        expectEq("SQL_ALL_TYPES found a 'varchar' row", foundChar);
        expectEq("SQL_ALL_TYPES found a 'date' row", foundDate);
        expectEq("SQL_ALL_TYPES found a 'datetime' row", foundDatetime);
        expectEq("SQL_ALL_TYPES returned all 16 kTypeMap rows", rowCount == 16);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLGetTypeInfo(stmt, SQL_INTEGER);
        expectEq("SQLGetTypeInfo(SQL_INTEGER) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);

        char name[64] = {};
        SQLLEN nameInd = 0;
        SQLBindCol(stmt, 1, SQL_C_CHAR, name, sizeof(name), &nameInd);
        int rowCount = 0;
        bool sawInteger = false, sawSerial = false;
        while (SQLFetch(stmt) == SQL_SUCCESS) {
            ++rowCount;
            std::string n = nameInd != SQL_NULL_DATA ? name : "";
            if (n == "integer") sawInteger = true;
            if (n == "serial") sawSerial = true;
        }
        expectEq("DataType=SQL_INTEGER returns exactly 2 rows", rowCount == 2);
        expectEq("DataType=SQL_INTEGER includes integer and serial", sawInteger && sawSerial);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    {
        SQLHSTMT stmt = SQL_NULL_HSTMT;
        SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
        SQLRETURN rc = SQLGetTypeInfo(stmt, SQL_WCHAR);
        expectEq("SQLGetTypeInfo(SQL_WCHAR) succeeds", rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
        rc = SQLFetch(stmt);
        expectEq("DataType with no match returns zero rows", rc == SQL_NO_DATA);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    return ok;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 6) {
        std::printf("usage: odbc_dm_probe <driver_path> <host> <port> <user> <password> [server] [database]\n");
        return 1;
    }
    std::string driverPath = argv[1];
    std::string host = argv[2];
    std::string port = argv[3];
    std::string user = argv[4];
    std::string password = argv[5];
    std::string server = argc > 6 ? argv[6] : "informix";
    std::string database = argc > 7 ? argv[7] : "";

    SQLHENV env = SQL_NULL_HENV;
    SQLRETURN rc = SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env);
    if (rc != SQL_SUCCESS) {
        std::printf("SQLAllocHandle(ENV) failed: rc=%d\n", static_cast<int>(rc));
        return 1;
    }
    std::printf("SQLAllocHandle(ENV) ok\n");

    rc = SQLSetEnvAttr(env, SQL_ATTR_ODBC_VERSION, reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3), 0);
    std::printf("SQLSetEnvAttr(ODBC3) rc=%d\n", static_cast<int>(rc));

    SQLHDBC dbc = SQL_NULL_HDBC;
    rc = SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc);
    if (rc != SQL_SUCCESS) {
        std::printf("SQLAllocHandle(DBC) failed: rc=%d\n", static_cast<int>(rc));
        printDiag(SQL_HANDLE_ENV, env, "env");
        SQLFreeHandle(SQL_HANDLE_ENV, env);
        return 1;
    }
    std::printf("SQLAllocHandle(DBC) ok\n");

    std::string connStr = "DRIVER={" + driverPath + "};HOST=" + host + ";SERVICE=" + port + ";SERVER=" + server +
                          ";UID=" + user + ";PWD=" + password;
    if (!database.empty()) connStr += ";DATABASE=" + database;

    SQLCHAR outConnStr[1024];
    SQLSMALLINT outConnStrLen = 0;
    std::printf("SQLDriverConnect: %s\n", connStr.c_str());
    rc = SQLDriverConnect(dbc, nullptr, reinterpret_cast<SQLCHAR*>(connStr.data()),
                          static_cast<SQLSMALLINT>(connStr.size()), outConnStr, sizeof(outConnStr), &outConnStrLen,
                          SQL_DRIVER_NOPROMPT);
    std::printf("SQLDriverConnect rc=%d\n", static_cast<int>(rc));
    printDiag(SQL_HANDLE_DBC, dbc, "dbc");
    if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO) {
        SQLFreeHandle(SQL_HANDLE_DBC, dbc);
        SQLFreeHandle(SQL_HANDLE_ENV, env);
        return 1;
    }

    SQLCHAR dbmsName[128];
    SQLSMALLINT dbmsNameLen = 0;
    if (SQLGetInfo(dbc, SQL_DBMS_VER, dbmsName, sizeof(dbmsName), &dbmsNameLen) == SQL_SUCCESS) {
        std::printf("SQLGetInfo(SQL_DBMS_VER) = %s\n", dbmsName);
    }

    SQLHSTMT stmt = SQL_NULL_HSTMT;
    rc = SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
    std::printf("SQLAllocHandle(STMT) rc=%d\n", static_cast<int>(rc));
    if (rc == SQL_SUCCESS) {
        const char* sql = "select tabid, tabname from systables where tabid <= 3";
        rc = SQLExecDirect(stmt, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql)), SQL_NTS);
        std::printf("SQLExecDirect rc=%d\n", static_cast<int>(rc));
        printDiag(SQL_HANDLE_STMT, stmt, "stmt");

        if (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
            SQLSMALLINT numCols = 0;
            SQLNumResultCols(stmt, &numCols);
            std::printf("SQLNumResultCols = %d\n", static_cast<int>(numCols));

            for (SQLSMALLINT i = 1; i <= numCols; ++i) {
                SQLCHAR colName[128];
                SQLSMALLINT colNameLen = 0, dataType = 0, decimalDigits = 0, nullable = 0;
                SQLULEN colSize = 0;
                rc = SQLDescribeCol(stmt, static_cast<SQLUSMALLINT>(i), colName, sizeof(colName), &colNameLen,
                                    &dataType, &colSize, &decimalDigits, &nullable);
                std::printf("SQLDescribeCol(%d) rc=%d name=\"%s\" nameLen=%d type=%d size=%lu\n", i,
                            static_cast<int>(rc), colName, static_cast<int>(colNameLen), static_cast<int>(dataType),
                            static_cast<unsigned long>(colSize));
            }

            int rowNum = 0;
            while ((rc = SQLFetch(stmt)) == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO) {
                ++rowNum;
                std::printf("row %d:", rowNum);
                for (SQLSMALLINT i = 1; i <= numCols; ++i) {
                    SQLCHAR buf[256];
                    SQLLEN ind = 0;
                    SQLGetData(stmt, static_cast<SQLUSMALLINT>(i), SQL_C_CHAR, buf, sizeof(buf), &ind);
                    std::printf(" [%s]", ind == SQL_NULL_DATA ? "NULL" : reinterpret_cast<char*>(buf));
                }
                std::printf("\n");
            }
            std::printf("SQLFetch loop ended rc=%d\n", static_cast<int>(rc));
        }
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }

    std::printf("--- native C type conversions ---\n");
    bool nativeOk = runNativeTypeTest(dbc);
    std::printf("native-type test: %s\n", nativeOk ? "PASS" : "FAIL");

    std::printf("--- FLOAT as SQL_C_DOUBLE, BOOLEAN as SQL_C_BIT ---\n");
    bool floatOk = runFloatTest(dbc);
    std::printf("float test: %s\n", floatOk ? "PASS" : "FAIL");

    std::printf("--- diagnostics and SQLSTATEs ---\n");
    bool diagOk = runDiagnosticsTest(dbc);
    std::printf("diagnostics test: %s\n", diagOk ? "PASS" : "FAIL");

    std::printf("--- INTEGER parameters ---\n");
    bool bindOk = runBindParamTest(dbc);
    std::printf("bind-parameter test: %s\n", bindOk ? "PASS" : "FAIL");

    std::printf("--- Smart LOB (BLOB/CLOB) bind parameters ---\n");
    bool smartLobBindOk = runSmartLobBindTest(dbc);
    std::printf("smart-LOB bind-parameter test: %s\n", smartLobBindOk ? "PASS" : "FAIL");

    std::printf("--- SQLEndTran + SQL_ATTR_AUTOCOMMIT ---\n");
    bool txnOk = runTransactionTest(env, dbc, connStr);
    std::printf("transaction test: %s\n", txnOk ? "PASS" : "FAIL");

    std::printf("--- SQLTables ---\n");
    bool catalogOk = runCatalogTest(dbc, database);
    std::printf("catalog test: %s\n", catalogOk ? "PASS" : "FAIL");

    std::printf("--- SQLColumns ---\n");
    bool columnsOk = runColumnsTest(dbc, database);
    std::printf("columns test: %s\n", columnsOk ? "PASS" : "FAIL");

    std::printf("--- SQLGetTypeInfo ---\n");
    bool typeInfoOk = runTypeInfoTest(dbc);
    std::printf("type-info test: %s\n", typeInfoOk ? "PASS" : "FAIL");

    rc = SQLDisconnect(dbc);
    std::printf("SQLDisconnect rc=%d\n", static_cast<int>(rc));
    printDiag(SQL_HANDLE_DBC, dbc, "dbc");

    SQLFreeHandle(SQL_HANDLE_DBC, dbc);
    SQLFreeHandle(SQL_HANDLE_ENV, env);
    std::printf("done.\n");
    bool disconnectOk = (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO);
    return (disconnectOk && nativeOk && floatOk && diagOk && bindOk && smartLobBindOk && txnOk && catalogOk &&
            columnsOk && typeInfoOk)
               ? 0
               : 1;
}
