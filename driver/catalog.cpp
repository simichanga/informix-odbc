// SQLTables, SQLColumns and SQLGetTypeInfo. Each builds a query against the
// system catalog and runs it through the ordinary prepare/execute path, so
// describe, bind and fetch work on the results unchanged.
//
// The connected database is the only catalog and the owner is the schema.
// Not supported yet: the "%" enumeration modes for catalogs and schemas, and
// COLUMN_DEF (always NULL). BUFFER_LENGTH repeats COLUMN_SIZE.

#include "driver/error_map.h"
#include "driver/handles.h"
#include "sqli/types.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <iterator>
#include <optional>

using namespace ifxodbc;

namespace {

std::string toStdString(SQLCHAR* text, SQLSMALLINT length) {
    if (!text) return {};
    if (length == SQL_NTS) return reinterpret_cast<const char*>(text);
    return std::string(reinterpret_cast<const char*>(text), static_cast<std::size_t>(length));
}

// A null or empty filter matches everything.
std::string toPattern(SQLCHAR* text, SQLSMALLINT length) {
    std::string s = toStdString(text, length);
    return s.empty() ? "%" : s;
}

ifxsqli::BindParam charParam(const std::string& s) {
    ifxsqli::BindParam p;
    p.ifxType = ifxsqli::ifxtype::kVarchar;
    p.data = ifxsqli::encodeChar(s);
    p.precisionField = static_cast<std::uint16_t>(s.size());
    return p;
}

// Normalizes a TableType list ("TABLE,VIEW" or "'TABLE','VIEW'"). An empty
// result means no filter.
std::vector<std::string> parseTableTypes(SQLCHAR* text, SQLSMALLINT length) {
    std::string raw = toStdString(text, length);
    if (raw.empty() || raw == "%") return {};

    std::vector<std::string> result;
    std::size_t pos = 0;
    while (pos <= raw.size()) {
        std::size_t comma = raw.find(',', pos);
        std::string token = raw.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        pos = (comma == std::string::npos) ? raw.size() + 1 : comma + 1;

        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        auto begin = std::find_if(token.begin(), token.end(), notSpace);
        auto end = std::find_if(token.rbegin(), token.rend(), notSpace).base();
        if (begin >= end) continue;
        token = std::string(begin, end);
        if (token.size() >= 2 && token.front() == '\'' && token.back() == '\'') {
            token = token.substr(1, token.size() - 2);
        }
        for (char& c : token) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (!token.empty()) result.push_back(std::move(token));
    }
    return result;
}

// Runs a catalog query with its own parameters. It stays outside any open
// manual-commit transaction, since there's nothing to roll back.
SQLRETURN runCatalogQuery(OdbcStatement* s, const std::string& sql, const std::vector<ifxsqli::BindParam>& params) {
    if (!s->conn->connected) {
        postDriverError(s->diag, "08003", "connection is not open");
        return SQL_ERROR;
    }
    auto prepared = ifxsqli::SqliStatement::prepare(*s->conn->sqli, sql);
    if (!prepared) {
        postSqliError(s->diag, prepared.error());
        return SQL_ERROR;
    }
    s->stmt.emplace(std::move(*prepared));
    s->boundColumns.clear();
    s->paramBindings.clear();
    s->currentRow.reset();
    s->state = StmtState::kPrepared;

    auto result = s->stmt->execute(params);
    if (!result) {
        postSqliError(s->diag, result.error());
        return SQL_ERROR;
    }
    s->state = StmtState::kExecuted;
    return SQL_SUCCESS;
}

// TABLE_CAT is the connected database as an escaped literal.
std::string catalogLiteral(const std::string& database) {
    if (database.empty()) return "cast(null as varchar(128))";
    std::string escaped;
    escaped.reserve(database.size() + 2);
    escaped += '\'';
    for (char c : database) {
        if (c == '\'') escaped += '\'';
        escaped += c;
    }
    escaped += '\'';
    return escaped;
}

// tabid <= 99 marks system tables; tabtype 'T' and 'V' are user tables and
// views. Internal rows with a blank tabtype are filtered out.
//
// Informix types a CASE over string literals as CHAR of its widest branch, and
// systables.owner is CHAR, so both are trimmed.
std::pair<std::string, std::vector<ifxsqli::BindParam>>
buildTablesSql(const std::string& database, const std::string& schemaPattern, const std::string& tablePattern,
               const std::vector<std::string>& tableTypes, bool catalogMatches) {
    std::string sql = "select " + catalogLiteral(database) +
                      " as table_cat, table_schem, table_name, table_type,"
                      " cast(null as varchar(254)) as remarks"
                      " from (select trim(owner) as table_schem, tabname as table_name,"
                      " trim(case when tabtype = 'V' then 'VIEW'"
                      " when tabid <= 99 then 'SYSTEM TABLE'"
                      " else 'TABLE' end) as table_type"
                      " from systables where tabtype in ('T', 'V')) t"
                      " where table_name like ? escape '\\'"
                      " and table_schem like ? escape '\\'";

    std::vector<ifxsqli::BindParam> params;
    params.push_back(charParam(tablePattern));
    params.push_back(charParam(schemaPattern));

    if (!tableTypes.empty()) {
        sql += " and table_type in (";
        for (std::size_t i = 0; i < tableTypes.size(); ++i) {
            sql += (i == 0) ? "?" : ", ?";
            params.push_back(charParam(tableTypes[i]));
        }
        sql += ")";
    }
    // A different catalog can't match; keep the query (and its result shape) but
    // make the filter false.
    if (!catalogMatches) sql += " and 1 = 0";
    sql += " order by table_type, table_schem, table_name";
    return {sql, params};
}

// Per-type metadata that the SQLColumns CASE expressions and SQLGetTypeInfo
// both generate from. A radix or datetime sub-code of 0 means NULL.
struct TypeMapEntry {
    int ifxBaseType;
    SQLSMALLINT dataType;
    SQLSMALLINT sqlDataType;
    SQLSMALLINT sqlDatetimeSub;
    const char* typeName;
    int radix;
};

constexpr TypeMapEntry kTypeMap[] = {
    {ifxsqli::ifxtype::kSmallInt, SQL_SMALLINT, SQL_SMALLINT, 0, "smallint", 10},
    {ifxsqli::ifxtype::kInteger, SQL_INTEGER, SQL_INTEGER, 0, "integer", 10},
    {ifxsqli::ifxtype::kSerial, SQL_INTEGER, SQL_INTEGER, 0, "serial", 10},
    {ifxsqli::ifxtype::kBigInt, SQL_BIGINT, SQL_BIGINT, 0, "bigint", 10},
    {ifxsqli::ifxtype::kBigSerial, SQL_BIGINT, SQL_BIGINT, 0, "bigserial", 10},
    {ifxsqli::ifxtype::kChar, SQL_CHAR, SQL_CHAR, 0, "char", 0},
    {ifxsqli::ifxtype::kVarchar, SQL_VARCHAR, SQL_VARCHAR, 0, "varchar", 0},
    {ifxsqli::ifxtype::kNVarchar, SQL_VARCHAR, SQL_VARCHAR, 0, "nvarchar", 0},
    {ifxsqli::ifxtype::kDecimal, SQL_DECIMAL, SQL_DECIMAL, 0, "decimal", 10},
    {ifxsqli::ifxtype::kDate, SQL_TYPE_DATE, SQL_DATETIME, SQL_CODE_DATE, "date", 0},
    {ifxsqli::ifxtype::kDatetime, SQL_TYPE_TIMESTAMP, SQL_DATETIME, SQL_CODE_TIMESTAMP, "datetime", 0},
    {ifxsqli::ifxtype::kBoolean, SQL_BIT, SQL_BIT, 0, "boolean", 0},
    {ifxsqli::ifxtype::kFloat, SQL_DOUBLE, SQL_DOUBLE, 0, "float", 2},
    {ifxsqli::ifxtype::kSmallFloat, SQL_REAL, SQL_REAL, 0, "smallfloat", 2},
    {ifxsqli::ifxtype::kByte, SQL_LONGVARBINARY, SQL_LONGVARBINARY, 0, "byte", 0},
    {ifxsqli::ifxtype::kText, SQL_LONGVARCHAR, SQL_LONGVARCHAR, 0, "text", 0},
};

// Integer CASEs are cast to integer: a single trunc()/mod() branch makes
// Informix type the whole CASE as DECIMAL, which the integer C types reject
// (07006).
std::string caseIntExpr(SQLSMALLINT TypeMapEntry::* field, std::string_view elseSql) {
    std::string sql = "case basetype";
    for (const auto& e : kTypeMap) {
        SQLSMALLINT v = e.*field;
        sql += " when " + std::to_string(e.ifxBaseType) + " then " + (v == 0 ? "null" : std::to_string(v));
    }
    sql += " else " + std::string(elseSql) + " end";
    return sql;
}

std::string caseInt(std::string_view label, SQLSMALLINT TypeMapEntry::* field, std::string_view elseSql) {
    return "cast(" + caseIntExpr(field, elseSql) + " as integer) as " + std::string(label);
}

// BLOB and CLOB share basetype 41 with BOOLEAN; syscolumns.extended_id (10 and
// 11) separates them. This wraps a basetype expression with those two branches.
std::string wrapSmartLob(const std::string& innerSql, const std::string& blobValue, const std::string& clobValue) {
    return "case when basetype = " + std::to_string(ifxsqli::ifxtype::kBoolean) + " and extended_id = 10 then " +
           blobValue + " when basetype = " + std::to_string(ifxsqli::ifxtype::kBoolean) +
           " and extended_id = 11 then " + clobValue + " else (" + innerSql + ") end";
}

std::string caseRadix() {
    std::string sql = "cast(case basetype";
    for (const auto& e : kTypeMap) {
        sql += " when " + std::to_string(e.ifxBaseType) + " then " + (e.radix == 0 ? "null" : std::to_string(e.radix));
    }
    sql += " else null end as integer) as num_prec_radix";
    return sql;
}

// Every INTERVAL column has basetype 14, but ODBC reports one of 13 types
// depending on the qualifier. `end` folds FRACTION(n) into SECOND; the
// fraction digits are reported as DECIMAL_DIGITS. DATA_TYPE uses the ODBC 3
// codes (101-113).
struct IntervalShapeEntry {
    unsigned start;
    unsigned end; // effective end - FRACTION(n) collapsed to 10 (SECOND)
    SQLSMALLINT dataType;
    SQLSMALLINT sqlDatetimeSub;
    const char* typeName;
    bool hasSecondsField; // whether DECIMAL_DIGITS (fractional-seconds precision) applies
    // Display characters beyond the leading field and the fraction digits.
    int displayWidthBase;
};

constexpr IntervalShapeEntry kIntervalShapes[] = {
    // sign, "-", MM
    {0, 0, SQL_INTERVAL_YEAR, SQL_CODE_YEAR, "interval year", false, 4},
    {0, 2, SQL_INTERVAL_YEAR_TO_MONTH, SQL_CODE_YEAR_TO_MONTH, "interval year to month", false, 4},
    {2, 2, SQL_INTERVAL_MONTH, SQL_CODE_MONTH, "interval month", false, 4},
    // sign, " HH:MM:SS"
    {4, 4, SQL_INTERVAL_DAY, SQL_CODE_DAY, "interval day", false, 10},
    {4, 6, SQL_INTERVAL_DAY_TO_HOUR, SQL_CODE_DAY_TO_HOUR, "interval day to hour", false, 10},
    {4, 8, SQL_INTERVAL_DAY_TO_MINUTE, SQL_CODE_DAY_TO_MINUTE, "interval day to minute", false, 10},
    {4, 10, SQL_INTERVAL_DAY_TO_SECOND, SQL_CODE_DAY_TO_SECOND, "interval day to second", true, 10},
    // sign, ":MM:SS"
    {6, 6, SQL_INTERVAL_HOUR, SQL_CODE_HOUR, "interval hour", false, 7},
    {6, 8, SQL_INTERVAL_HOUR_TO_MINUTE, SQL_CODE_HOUR_TO_MINUTE, "interval hour to minute", false, 7},
    {6, 10, SQL_INTERVAL_HOUR_TO_SECOND, SQL_CODE_HOUR_TO_SECOND, "interval hour to second", true, 7},
    {8, 8, SQL_INTERVAL_MINUTE, SQL_CODE_MINUTE, "interval minute", false, 7},
    {8, 10, SQL_INTERVAL_MINUTE_TO_SECOND, SQL_CODE_MINUTE_TO_SECOND, "interval minute to second", true, 7},
    {10, 10, SQL_INTERVAL_SECOND, SQL_CODE_SECOND, "interval second", true, 7},
};

// SQL that decodes collength ((totalDigits << 8) | qualifier) for INTERVAL
// columns. These are evaluated once in the inner derived table and referenced
// by alias everywhere else.
std::string intervalTotalDigitsExpr(std::string_view collength) {
    return "trunc(" + std::string(collength) + " / 256)";
}
std::string intervalStartExpr(std::string_view collength) {
    return "trunc(mod(" + std::string(collength) + ", 256) / 16)";
}
std::string intervalRawEndExpr(std::string_view collength) {
    return "mod(mod(" + std::string(collength) + ", 256), 16)";
}
std::string intervalEndExpr(std::string_view collength) {
    std::string rawEnd = intervalRawEndExpr(collength);
    return "case when (" + rawEnd + ") > 10 then 10 else (" + rawEnd + ") end";
}
std::string intervalFracExpr(std::string_view collength) {
    std::string rawEnd = intervalRawEndExpr(collength);
    return "case when (" + rawEnd + ") > 10 then (" + rawEnd + ") - 10 else 0 end";
}
std::string intervalLeadingExpr(std::string_view collength) {
    return "(" + intervalTotalDigitsExpr(collength) + ") - ((" + intervalEndExpr(collength) + ") - (" +
           intervalStartExpr(collength) + ")) - (" + intervalFracExpr(collength) + ")";
}

// One CASE per output field, keyed on the decoded (start, end) pair.
std::string intervalCaseInt(SQLSMALLINT IntervalShapeEntry::* field) {
    std::string sql = "case interval_start * 16 + interval_end";
    for (const auto& e : kIntervalShapes) {
        sql += " when " + std::to_string(e.start * 16 + e.end) + " then " + std::to_string(e.*field);
    }
    sql += " else null end";
    return sql;
}
std::string intervalCaseTypeName() {
    std::string sql = "case interval_start * 16 + interval_end";
    for (const auto& e : kIntervalShapes) {
        sql += " when " + std::to_string(e.start * 16 + e.end) + " then '" + e.typeName + "'";
    }
    sql += " else 'interval' end";
    return sql;
}
// DECIMAL_DIGITS is NULL for shapes without a seconds field.
std::string intervalCaseDecimalDigits() {
    std::string sql = "case interval_start * 16 + interval_end";
    for (const auto& e : kIntervalShapes) {
        if (e.hasSecondsField) sql += " when " + std::to_string(e.start * 16 + e.end) + " then interval_frac";
    }
    sql += " else null end";
    return sql;
}
// COLUMN_SIZE is the longest text the driver renders for the column.
std::string intervalCaseColumnSize() {
    std::string sql = "(case interval_start * 16 + interval_end";
    for (const auto& e : kIntervalShapes) {
        sql += " when " + std::to_string(e.start * 16 + e.end) + " then " + std::to_string(e.displayWidthBase);
    }
    sql += " else 0 end)"
           " + interval_leading"
           " + (case when interval_frac > 0 then interval_frac + 1 else 0 end)";
    return sql;
}

// Trimmed for the same CHAR-padding reason as TABLE_TYPE.
std::string caseTypeName() {
    std::string sql = "case basetype";
    for (const auto& e : kTypeMap) {
        sql += " when " + std::to_string(e.ifxBaseType) + " then '" + e.typeName + "'";
    }
    sql += " when 14 then (" + intervalCaseTypeName() + ")";
    // Types the driver doesn't model are still listed.
    sql += " else 'unknown' end";
    return "trim(" + wrapSmartLob(sql, "'blob'", "'clob'") + ") as type_name";
}

// COLUMN_SIZE: digits for integers, collength for character types, the
// precision byte for DECIMAL, display width for dates and intervals. DATETIME
// assumes YEAR TO SECOND. Cast to integer for the same reason as caseInt.
std::string caseColumnSize() {
    std::string inner = "case basetype"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kSmallInt) +
                        " then 5"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kInteger) +
                        " then 10"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kSerial) +
                        " then 10"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kBigInt) +
                        " then 19"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kBigSerial) +
                        " then 19"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kChar) +
                        " then collength"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kVarchar) +
                        " then collength"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kNVarchar) +
                        " then collength"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kDecimal) +
                        " then trunc(collength / 256)"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kDate) +
                        " then 10"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kDatetime) +
                        " then 19"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kBoolean) +
                        " then 1"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kFloat) +
                        " then 15"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kSmallFloat) +
                        " then 7"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kByte) +
                        " then 2147483647"
                        " when " +
                        std::to_string(ifxsqli::ifxtype::kText) +
                        " then 2147483647"
                        " when 14 then (" +
                        intervalCaseColumnSize() +
                        ")"
                        " else null end";
    return "cast(" + wrapSmartLob(inner, "2147483647", "2147483647") + " as integer)";
}

// syscolumns.coltype carries NOT NULL as bit 0x100. Base type and nullability
// are split out in a derived table because an outer CASE can't refer to a
// sibling alias.
std::pair<std::string, std::vector<ifxsqli::BindParam>>
buildColumnsSql(const std::string& database, const std::string& schemaPattern, const std::string& tablePattern,
                const std::string& columnPattern, bool catalogMatches) {
    std::string columnSize = caseColumnSize();
    // INTERVAL falls through kTypeMap to the qualifier-keyed CASE. Its
    // SQL_DATA_TYPE is always SQL_INTERVAL.
    std::string dataTypeElse = "case when basetype = 14 then (" + intervalCaseInt(&IntervalShapeEntry::dataType) +
                               ") else " + std::to_string(SQL_VARCHAR) + " end";
    std::string sqlDataTypeElse = "case when basetype = 14 then 10 else " + std::to_string(SQL_VARCHAR) + " end";
    std::string sqlDatetimeSubElse =
        "case when basetype = 14 then (" + intervalCaseInt(&IntervalShapeEntry::sqlDatetimeSub) + ") else null end";
    // BLOB reports like BYTE and CLOB like TEXT.
    std::string dataTypeCase = "cast(" +
                               wrapSmartLob(caseIntExpr(&TypeMapEntry::dataType, dataTypeElse),
                                            std::to_string(SQL_LONGVARBINARY), std::to_string(SQL_LONGVARCHAR)) +
                               " as integer) as data_type";
    std::string sqlDataTypeCase = "cast(" +
                                  wrapSmartLob(caseIntExpr(&TypeMapEntry::sqlDataType, sqlDataTypeElse),
                                               std::to_string(SQL_LONGVARBINARY), std::to_string(SQL_LONGVARCHAR)) +
                                  " as integer) as sql_data_type";
    std::string sql = "select " + catalogLiteral(database) + " as table_cat, table_schem, table_name, column_name, " +
                      dataTypeCase + ", " + caseTypeName() + ", (" + columnSize + ") as column_size, (" + columnSize +
                      ") as buffer_length,"
                      " cast(case when basetype = " +
                      std::to_string(ifxsqli::ifxtype::kDecimal) +
                      " then mod(collength, 256)"
                      " when basetype = 14 then (" +
                      intervalCaseDecimalDigits() +
                      ") else null end as integer) as decimal_digits,"
                      " " +
                      caseRadix() +
                      ","
                      " nullable_flag as nullable,"
                      " cast(null as varchar(254)) as remarks,"
                      " cast(null as varchar(254)) as column_def,"
                      " " +
                      sqlDataTypeCase + ", " +
                      caseInt("sql_datetime_sub", &TypeMapEntry::sqlDatetimeSub, sqlDatetimeSubElse) +
                      ","
                      " case when basetype in (" +
                      std::to_string(ifxsqli::ifxtype::kChar) + ", " + std::to_string(ifxsqli::ifxtype::kVarchar) +
                      ", " + std::to_string(ifxsqli::ifxtype::kNVarchar) +
                      ") then collength else null end as char_octet_length,"
                      " colno as ordinal_position,"
                      " trim(case when nullable_flag = 1 then 'YES' else 'NO' end) as is_nullable"
                      " from ("
                      " select trim(t.owner) as table_schem, t.tabname as table_name, c.colname as column_name,"
                      " case when c.coltype >= 256 then c.coltype - 256 else c.coltype end as basetype,"
                      " c.collength as collength, c.colno as colno, c.extended_id as extended_id,"
                      " case when c.coltype >= 256 then 0 else 1 end as nullable_flag,"
                      " cast(" +
                      intervalStartExpr("c.collength") +
                      " as integer) as interval_start,"
                      " cast(" +
                      intervalEndExpr("c.collength") +
                      " as integer) as interval_end,"
                      " cast(" +
                      intervalLeadingExpr("c.collength") +
                      " as integer) as interval_leading,"
                      " cast(" +
                      intervalFracExpr("c.collength") +
                      " as integer) as interval_frac"
                      " from systables t join syscolumns c on t.tabid = c.tabid"
                      " where t.tabtype in ('T', 'V')"
                      " ) x"
                      " where table_name like ? escape '\\'"
                      " and table_schem like ? escape '\\'"
                      " and column_name like ? escape '\\'";

    std::vector<ifxsqli::BindParam> params{charParam(tablePattern), charParam(schemaPattern), charParam(columnPattern)};

    if (!catalogMatches) sql += " and 1 = 0";
    sql += " order by table_schem, table_name, ordinal_position";
    return {sql, params};
}

// SQLGetTypeInfo: one row per kTypeMap entry, generated by CASE over a 0-based
// `rank` taken from the system tables.
//
// Not a UNION ALL of literals: Informix pads UNION string columns to the
// widest branch, and trim() doesn't undo it. Casting to lvarchar avoids the
// padding, but the driver can't decode lvarchar yet.
//
// NULLABLE and SEARCHABLE are reported per type, not per column. INTERVAL
// types are not listed yet.
std::string sqlSmallInt(int v) {
    return "cast(" + std::to_string(v) + " as smallint)";
}
std::string sqlNullSmallInt() {
    return "cast(null as smallint)";
}
std::string sqlQuotedLiteral(const std::string& s) {
    std::string escaped = "'";
    for (char c : s) {
        if (c == '\'') escaped += '\'';
        escaped += c;
    }
    escaped += '\'';
    return escaped;
}

// Character types report Informix's maximum declared width.
int typeInfoColumnSize(int ifxBaseType) {
    switch (ifxBaseType) {
        case ifxsqli::ifxtype::kSmallInt: return 5;
        case ifxsqli::ifxtype::kInteger:
        case ifxsqli::ifxtype::kSerial: return 10;
        case ifxsqli::ifxtype::kBigInt:
        case ifxsqli::ifxtype::kBigSerial: return 19;
        case ifxsqli::ifxtype::kChar: return 32767;
        case ifxsqli::ifxtype::kVarchar:
        case ifxsqli::ifxtype::kNVarchar: return 255;
        case ifxsqli::ifxtype::kDecimal: return 32;
        case ifxsqli::ifxtype::kDate: return 10;
        case ifxsqli::ifxtype::kDatetime: return 19;
        case ifxsqli::ifxtype::kBoolean: return 1;
        case ifxsqli::ifxtype::kFloat: return 15;
        case ifxsqli::ifxtype::kSmallFloat: return 7;
        default: return 0;
    }
}

// nullopt means NULL; 0 is a real value in several of these columns.
std::string typeInfoCaseInt(std::string_view label, std::string_view elseSql,
                            const std::function<std::optional<int>(const TypeMapEntry&)>& field) {
    std::string sql = "cast(case rank";
    for (std::size_t i = 0; i < std::size(kTypeMap); ++i) {
        std::optional<int> v = field(kTypeMap[i]);
        sql += " when " + std::to_string(i) + " then " + (v ? std::to_string(*v) : "null");
    }
    sql += " else " + std::string(elseSql) + " end as integer) as " + std::string(label);
    return sql;
}

// nullopt means NULL rather than an empty string.
std::string typeInfoCaseString(std::string_view label,
                               const std::function<std::optional<std::string>(const TypeMapEntry&)>& field) {
    std::string sql = "trim(case rank";
    for (std::size_t i = 0; i < std::size(kTypeMap); ++i) {
        std::optional<std::string> v = field(kTypeMap[i]);
        sql += " when " + std::to_string(i) + " then " + (v ? sqlQuotedLiteral(*v) : "null");
    }
    sql += " else null end) as " + std::string(label);
    return sql;
}

std::pair<std::string, std::vector<ifxsqli::BindParam>> buildTypeInfoSql(SQLSMALLINT dataType) {
    auto isString = [](const TypeMapEntry& e) {
        return e.ifxBaseType == ifxsqli::ifxtype::kChar || e.ifxBaseType == ifxsqli::ifxtype::kVarchar ||
               e.ifxBaseType == ifxsqli::ifxtype::kNVarchar;
    };
    auto isDecimal = [](const TypeMapEntry& e) { return e.ifxBaseType == ifxsqli::ifxtype::kDecimal; };
    auto isDateOrTime = [](const TypeMapEntry& e) {
        return e.ifxBaseType == ifxsqli::ifxtype::kDate || e.ifxBaseType == ifxsqli::ifxtype::kDatetime;
    };
    auto isAutoIncrement = [](const TypeMapEntry& e) {
        return e.ifxBaseType == ifxsqli::ifxtype::kSerial || e.ifxBaseType == ifxsqli::ifxtype::kBigSerial;
    };
    auto isIntegerFamily = [&](const TypeMapEntry& e) { return !isString(e) && !isDecimal(e) && !isDateOrTime(e); };

    std::vector<int> matchingRanks;
    for (std::size_t i = 0; i < std::size(kTypeMap); ++i) {
        if (dataType == SQL_ALL_TYPES || kTypeMap[i].dataType == dataType) matchingRanks.push_back(static_cast<int>(i));
    }

    std::string sql =
        "select " + typeInfoCaseString("type_name", [](const TypeMapEntry& e) { return e.typeName; }) + ", " +
        typeInfoCaseInt("data_type", "null", [](const TypeMapEntry& e) { return std::optional<int>(e.dataType); }) +
        ", " +
        typeInfoCaseInt("column_size", "null",
                        [](const TypeMapEntry& e) { return std::optional<int>(typeInfoColumnSize(e.ifxBaseType)); }) +
        ", " +
        typeInfoCaseString("literal_prefix",
                           [&](const TypeMapEntry& e) -> std::optional<std::string> {
                               return (isString(e) || isDateOrTime(e)) ? std::optional<std::string>("'") : std::nullopt;
                           }) +
        ", " +
        typeInfoCaseString("literal_suffix",
                           [&](const TypeMapEntry& e) -> std::optional<std::string> {
                               return (isString(e) || isDateOrTime(e)) ? std::optional<std::string>("'") : std::nullopt;
                           }) +
        ", " +
        typeInfoCaseString("create_params",
                           [&](const TypeMapEntry& e) -> std::optional<std::string> {
                               if (isString(e)) return "max length";
                               if (isDecimal(e)) return "precision,scale";
                               return std::nullopt;
                           }) +
        ", " + sqlSmallInt(SQL_NULLABLE) + " as nullable, " +
        typeInfoCaseInt("case_sensitive", "null",
                        [&](const TypeMapEntry& e) { return std::optional<int>(isString(e) ? 1 : 0); }) +
        ", " + sqlSmallInt(SQL_SEARCHABLE) + " as searchable, " +
        typeInfoCaseInt("unsigned_attribute", "null",
                        [&](const TypeMapEntry& e) -> std::optional<int> {
                            if (!isIntegerFamily(e) && !isDecimal(e)) return std::nullopt;
                            return 0;
                        }) +
        ", " +
        typeInfoCaseInt("fixed_prec_scale", "null",
                        [&](const TypeMapEntry& e) { return std::optional<int>(isDecimal(e) ? 1 : 0); }) +
        ", " +
        typeInfoCaseInt("auto_unique_value", "null",
                        [&](const TypeMapEntry& e) -> std::optional<int> {
                            return isAutoIncrement(e) ? std::optional<int>(1) : std::nullopt;
                        }) +
        ", " + typeInfoCaseString("local_type_name", [](const TypeMapEntry& e) { return e.typeName; }) + ", " +
        typeInfoCaseInt("minimum_scale", "null",
                        [&](const TypeMapEntry& e) -> std::optional<int> {
                            return isDecimal(e) ? std::optional<int>(0) : std::nullopt;
                        }) +
        ", " +
        typeInfoCaseInt("maximum_scale", "null",
                        [&](const TypeMapEntry& e) -> std::optional<int> {
                            return isDecimal(e) ? std::optional<int>(32) : std::nullopt;
                        }) +
        ", " +
        typeInfoCaseInt("sql_data_type", "null",
                        [](const TypeMapEntry& e) { return std::optional<int>(e.sqlDataType); }) +
        ", " +
        typeInfoCaseInt("sql_datetime_sub", "null",
                        [](const TypeMapEntry& e) -> std::optional<int> {
                            return e.sqlDatetimeSub == 0 ? std::nullopt : std::optional<int>(e.sqlDatetimeSub);
                        }) +
        ", " +
        typeInfoCaseInt("num_prec_radix", "null",
                        [](const TypeMapEntry& e) -> std::optional<int> {
                            return e.radix == 0 ? std::nullopt : std::optional<int>(e.radix);
                        }) +
        ", " + sqlNullSmallInt() + " as interval_precision" +
        " from (select (select count(*) from systables s2 where s2.tabid <= 99 and s2.tabid < s1.tabid) as rank"
        " from systables s1 where s1.tabid <= 99) t"
        " where rank < " +
        std::to_string(std::size(kTypeMap));

    if (matchingRanks.empty()) {
        sql += " and 1 = 0";
    } else if (matchingRanks.size() != std::size(kTypeMap)) {
        sql += " and rank in (";
        for (std::size_t i = 0; i < matchingRanks.size(); ++i) {
            sql += (i == 0 ? "" : ", ") + std::to_string(matchingRanks[i]);
        }
        sql += ")";
    }
    sql += " order by data_type";
    return {sql, {}};
}

} // namespace

extern "C" {

IFXODBC_EXPORT SQLRETURN SQL_API SQLGetTypeInfo(SQLHSTMT StatementHandle, SQLSMALLINT DataType) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();

    auto [sql, params] = buildTypeInfoSql(DataType);
    return runCatalogQuery(s, sql, params);
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLTables(SQLHSTMT StatementHandle, SQLCHAR* CatalogName, SQLSMALLINT NameLength1,
                                           SQLCHAR* SchemaName, SQLSMALLINT NameLength2, SQLCHAR* TableName,
                                           SQLSMALLINT NameLength3, SQLCHAR* TableType, SQLSMALLINT NameLength4) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();

    std::string catalog = toStdString(CatalogName, NameLength1);
    std::string schemaPattern = toPattern(SchemaName, NameLength2);
    std::string tablePattern = toPattern(TableName, NameLength3);
    std::vector<std::string> tableTypes = parseTableTypes(TableType, NameLength4);

    bool catalogMatches = catalog.empty() || catalog == s->conn->database;
    auto [sql, params] = buildTablesSql(s->conn->database, schemaPattern, tablePattern, tableTypes, catalogMatches);

    return runCatalogQuery(s, sql, params);
}

IFXODBC_EXPORT SQLRETURN SQL_API SQLColumns(SQLHSTMT StatementHandle, SQLCHAR* CatalogName, SQLSMALLINT NameLength1,
                                            SQLCHAR* SchemaName, SQLSMALLINT NameLength2, SQLCHAR* TableName,
                                            SQLSMALLINT NameLength3, SQLCHAR* ColumnName, SQLSMALLINT NameLength4) {
    auto* s = static_cast<OdbcStatement*>(StatementHandle);
    if (!s) return SQL_INVALID_HANDLE;
    s->diag.clear();

    std::string catalog = toStdString(CatalogName, NameLength1);
    std::string schemaPattern = toPattern(SchemaName, NameLength2);
    std::string tablePattern = toPattern(TableName, NameLength3);
    std::string columnPattern = toPattern(ColumnName, NameLength4);

    bool catalogMatches = catalog.empty() || catalog == s->conn->database;
    auto [sql, params] = buildColumnsSql(s->conn->database, schemaPattern, tablePattern, columnPattern, catalogMatches);

    return runCatalogQuery(s, sql, params);
}

} // extern "C"
