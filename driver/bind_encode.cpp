#include "driver/bind_encode.h"

#include "sqli/types.h"

#include <chrono>
#include <cstring>
#include <string_view>

namespace ifxodbc {

namespace {

std::int32_t unixDaysFromDateStruct(const SQL_DATE_STRUCT& ds) {
    using namespace std::chrono;
    year_month_day ymd{year{ds.year}, month{static_cast<unsigned>(ds.month)}, day{static_cast<unsigned>(ds.day)}};
    return static_cast<std::int32_t>(sys_days{ymd}.time_since_epoch().count());
}

// StrLen_or_IndPtr semantics: SQL_NTS means NUL-terminated, anything else is
// a byte count.
std::string_view charBindValue(SQLPOINTER parameterValuePtr, SQLLEN strLenOrInd) {
    const auto* text = static_cast<const char*>(parameterValuePtr);
    return strLenOrInd == SQL_NTS ? std::string_view(text)
                                  : std::string_view(text, static_cast<std::size_t>(strLenOrInd));
}

// Accepts 1/0, t/f and true/false, case-insensitively.
std::optional<bool> boolFromText(std::string_view s) {
    if (s == "1" || s == "t" || s == "T" || s == "true" || s == "TRUE") return true;
    if (s == "0" || s == "f" || s == "F" || s == "false" || s == "FALSE") return false;
    return std::nullopt;
}

// Qualifier start and whole-field end for each SQL_INTERVAL_* type. The
// fraction digits come from DecimalDigits.
struct IntervalParamShape {
    SQLSMALLINT parameterType;
    unsigned start;
    unsigned end;
};

constexpr IntervalParamShape kIntervalParamShapes[] = {
    {SQL_INTERVAL_YEAR, 0, 0},           {SQL_INTERVAL_YEAR_TO_MONTH, 0, 2},
    {SQL_INTERVAL_MONTH, 2, 2},          {SQL_INTERVAL_DAY, 4, 4},
    {SQL_INTERVAL_DAY_TO_HOUR, 4, 6},    {SQL_INTERVAL_DAY_TO_MINUTE, 4, 8},
    {SQL_INTERVAL_DAY_TO_SECOND, 4, 10}, {SQL_INTERVAL_HOUR, 6, 6},
    {SQL_INTERVAL_HOUR_TO_MINUTE, 6, 8}, {SQL_INTERVAL_HOUR_TO_SECOND, 6, 10},
    {SQL_INTERVAL_MINUTE, 8, 8},         {SQL_INTERVAL_MINUTE_TO_SECOND, 8, 10},
    {SQL_INTERVAL_SECOND, 10, 10},
};

std::optional<IntervalParamShape> findIntervalShape(SQLSMALLINT parameterType) {
    for (const auto& e : kIntervalParamShapes) {
        if (e.parameterType == parameterType) return e;
    }
    return std::nullopt;
}

std::uint32_t pow10(unsigned n) {
    std::uint32_t r = 1;
    for (unsigned i = 0; i < n; ++i) r *= 10;
    return r;
}

} // namespace

std::optional<std::uint32_t> intervalEncodedLengthFor(SQLSMALLINT parameterType, SQLULEN columnSize,
                                                      SQLSMALLINT decimalDigits) {
    auto shape = findIntervalShape(parameterType);
    if (!shape) return std::nullopt;
    if (columnSize < 1 || columnSize > 9) return std::nullopt;
    auto leadingWidth = static_cast<unsigned>(columnSize);

    // Only the *_TO_SECOND shapes (and SECOND) carry FRACTION. Informix allows at
    // most 5 digits; more would overflow the qualifier nibble.
    if (shape->end == 10 && decimalDigits > 5) return std::nullopt;
    unsigned fractionDigits = (shape->end == 10 && decimalDigits > 0) ? static_cast<unsigned>(decimalDigits) : 0;
    unsigned qualifierEnd = fractionDigits > 0 ? (10 + fractionDigits) : shape->end;
    unsigned totalDigits = leadingWidth + (shape->end - shape->start) + fractionDigits;
    unsigned qualifierByte = (shape->start << 4) | qualifierEnd;
    return static_cast<std::uint32_t>((totalDigits << 8) | qualifierByte);
}

BindEncodeResult encodeBindParam(SQLSMALLINT valueType, SQLSMALLINT parameterType, SQLPOINTER parameterValuePtr,
                                 SQLLEN strLenOrInd, SQLULEN columnSize, SQLSMALLINT decimalDigits) {
    if (parameterType == SQL_INTEGER &&
        (valueType == SQL_C_SLONG || valueType == SQL_C_LONG || valueType == SQL_C_DEFAULT)) {
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kInteger;
        p.isNull = false;
        p.data = ifxsqli::encodeInteger(*static_cast<SQLINTEGER*>(parameterValuePtr));
        p.precisionField = ifxsqli::kIntegerBindPrecision;
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if (parameterType == SQL_SMALLINT && (valueType == SQL_C_SSHORT || valueType == SQL_C_SHORT)) {
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kSmallInt;
        p.isNull = false;
        p.data = ifxsqli::encodeSmallInt(*static_cast<SQLSMALLINT*>(parameterValuePtr));
        p.precisionField = ifxsqli::kSmallIntBindPrecision;
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if (parameterType == SQL_BIGINT && (valueType == SQL_C_SBIGINT || valueType == SQL_C_DEFAULT)) {
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kBigInt;
        p.isNull = false;
        p.data = ifxsqli::encodeBigInt(*static_cast<SQLBIGINT*>(parameterValuePtr));
        p.precisionField = ifxsqli::kBigIntBindPrecision;
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if (parameterType == SQL_DOUBLE && (valueType == SQL_C_DOUBLE || valueType == SQL_C_DEFAULT)) {
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kFloat;
        p.isNull = false;
        p.data = ifxsqli::encodeFloat(*static_cast<SQLDOUBLE*>(parameterValuePtr));
        p.precisionField = ifxsqli::kFloatBindPrecision;
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    // SMALLFLOAT binds from SQL_C_DOUBLE and is narrowed here.
    if (parameterType == SQL_REAL && (valueType == SQL_C_DOUBLE || valueType == SQL_C_DEFAULT)) {
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kSmallFloat;
        p.isNull = false;
        p.data = ifxsqli::encodeSmallFloat(static_cast<float>(*static_cast<SQLDOUBLE*>(parameterValuePtr)));
        p.precisionField = ifxsqli::kSmallFloatBindPrecision;
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if (parameterType == SQL_BIT && (valueType == SQL_C_BIT || valueType == SQL_C_CHAR || valueType == SQL_C_DEFAULT)) {
        std::optional<bool> b;
        if (valueType == SQL_C_BIT) {
            b = *static_cast<const SQLCHAR*>(parameterValuePtr) != 0;
        } else {
            b = boolFromText(charBindValue(parameterValuePtr, strLenOrInd));
        }
        if (!b) return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kBooleanBindType;
        p.isNull = false;
        p.data = ifxsqli::encodeBoolean(*b);
        p.precisionField = ifxsqli::kBooleanBindPrecision;
        p.extendedOwnerName = "informix";
        p.extendedTypeName = "boolean";
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if ((parameterType == SQL_CHAR || parameterType == SQL_VARCHAR) &&
        (valueType == SQL_C_CHAR || valueType == SQL_C_DEFAULT)) {
        std::string_view s = charBindValue(parameterValuePtr, strLenOrInd);
        ifxsqli::BindParam p;
        p.ifxType = parameterType == SQL_CHAR ? ifxsqli::ifxtype::kChar : ifxsqli::ifxtype::kVarchar;
        p.isNull = false;
        p.data = ifxsqli::encodeChar(s);
        p.precisionField = static_cast<std::uint16_t>(s.size());
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    // BYTE/TEXT: `data` is the placeholder descriptor and the content travels
    // separately (see BindParam::simpleLobContent). BYTE takes SQL_C_BINARY;
    // TEXT takes SQL_C_CHAR.
    if (parameterType == SQL_LONGVARBINARY && (valueType == SQL_C_BINARY || valueType == SQL_C_DEFAULT)) {
        if (strLenOrInd < 0) return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
        const auto* bytes = static_cast<const std::byte*>(parameterValuePtr);
        std::vector<std::byte> content(bytes, bytes + strLenOrInd);
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kByte;
        p.isNull = false;
        p.data = ifxsqli::encodeSimpleLobPlaceholder(static_cast<std::uint32_t>(content.size()));
        p.precisionField = 0;
        p.simpleLobContent = std::move(content);
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if (parameterType == SQL_LONGVARCHAR && (valueType == SQL_C_CHAR || valueType == SQL_C_DEFAULT)) {
        std::string_view s = charBindValue(parameterValuePtr, strLenOrInd);
        std::vector<std::byte> content(s.size());
        std::memcpy(content.data(), s.data(), s.size());
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kText;
        p.isNull = false;
        p.data = ifxsqli::encodeSimpleLobPlaceholder(static_cast<std::uint32_t>(content.size()));
        p.precisionField = 0;
        p.simpleLobContent = std::move(content);
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if (parameterType == SQL_TYPE_DATE && (valueType == SQL_C_TYPE_DATE || valueType == SQL_C_DATE)) {
        auto unixDays = unixDaysFromDateStruct(*static_cast<SQL_DATE_STRUCT*>(parameterValuePtr));
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kDate;
        p.isNull = false;
        p.data = ifxsqli::encodeDateUnixDays(unixDays);
        p.precisionField = 4;
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if ((parameterType == SQL_DECIMAL || parameterType == SQL_NUMERIC) &&
        (valueType == SQL_C_CHAR || valueType == SQL_C_DEFAULT)) {
        // DECIMAL binds from a decimal string, which keeps full precision.
        // SQL_NUMERIC_STRUCT is not supported.
        std::string_view s = charBindValue(parameterValuePtr, strLenOrInd);
        auto encoded = ifxsqli::encodeDecimal(s);
        if (!encoded) return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kDecimal;
        p.isNull = false;
        p.data = std::move(encoded->data);
        p.precisionField = encoded->scale;
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    if (parameterType == SQL_TYPE_TIMESTAMP && (valueType == SQL_C_TYPE_TIMESTAMP || valueType == SQL_C_TIMESTAMP)) {
        const auto& ts = *static_cast<SQL_TIMESTAMP_STRUCT*>(parameterValuePtr);
        ifxsqli::DatetimeValue value{static_cast<int>(ts.year),   static_cast<int>(ts.month),
                                     static_cast<int>(ts.day),    static_cast<int>(ts.hour),
                                     static_cast<int>(ts.minute), static_cast<int>(ts.second)};
        // Bound as YEAR TO SECOND, or YEAR TO FRACTION(5) when there is a fraction.
        // The nanosecond fraction is truncated to Informix's 10 microsecond resolution.
        std::uint32_t qualifier;
        if (ts.fraction != 0) {
            value.fraction = static_cast<int>(ts.fraction / 10000);
            value.fractionDigits = 5;
            qualifier = (19u << 8) | 0x0F;
        } else {
            qualifier = (14u << 8) | 0x0A;
        }
        auto encoded = ifxsqli::encodeDatetime(value, qualifier);
        if (!encoded) return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kDatetime;
        p.isNull = false;
        p.data = std::move(*encoded);
        p.precisionField = static_cast<std::uint16_t>(qualifier);
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    // The C and SQL interval type constants share values, so ValueType must equal
    // ParameterType or be SQL_C_DEFAULT.
    if (auto shape = findIntervalShape(parameterType);
        shape && (valueType == SQL_C_DEFAULT || valueType == parameterType)) {
        auto encodedLength = intervalEncodedLengthFor(parameterType, columnSize, decimalDigits);
        if (!encodedLength) return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
        const auto& s = *static_cast<SQL_INTERVAL_STRUCT*>(parameterValuePtr);
        bool negative = s.interval_sign != 0;

        if (shape->start <= 2) {
            // MONTH TO MONTH binds the month count as-is.
            std::int64_t months = shape->start == 2 ? static_cast<std::int64_t>(s.intval.year_month.month)
                                                    : static_cast<std::int64_t>(s.intval.year_month.year) * 12 +
                                                          static_cast<std::int64_t>(s.intval.year_month.month);
            if (negative) months = -months;
            auto encoded = ifxsqli::encodeIntervalYearMonth(months, *encodedLength);
            if (!encoded) return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
            ifxsqli::BindParam p;
            p.ifxType = ifxsqli::ifxtype::kInterval;
            p.isNull = false;
            p.data = std::move(*encoded);
            p.precisionField = static_cast<std::uint16_t>(*encodedLength);
            return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
        }

        // Only the fields inside the qualifier are read from day_second.
        unsigned wholeEnd = shape->end < 10u ? shape->end : 10u;
        ifxsqli::IntervalDayFractionValue v;
        v.negative = negative;
        switch (shape->start) {
            case 4: v.day = s.intval.day_second.day; break;
            case 6: v.hour = s.intval.day_second.hour; break;
            case 8: v.minute = s.intval.day_second.minute; break;
            case 10: v.second = s.intval.day_second.second; break;
        }
        for (unsigned tu = shape->start + 2; tu <= wholeEnd; tu += 2) {
            switch (tu) {
                case 6: v.hour = s.intval.day_second.hour; break;
                case 8: v.minute = s.intval.day_second.minute; break;
                case 10: v.second = s.intval.day_second.second; break;
            }
        }
        unsigned qualifierEnd = *encodedLength & 0xF;
        if (qualifierEnd > 10) {
            // The fraction is in nanoseconds; truncate it to the qualifier's digits.
            unsigned fractionDigits = qualifierEnd - 10;
            v.fraction = static_cast<int>(s.intval.day_second.fraction / pow10(9 - fractionDigits));
            v.fractionDigits = static_cast<int>(fractionDigits);
        }
        auto encoded = ifxsqli::encodeIntervalDayFraction(v, *encodedLength);
        if (!encoded) return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
        ifxsqli::BindParam p;
        p.ifxType = ifxsqli::ifxtype::kInterval;
        p.isNull = false;
        p.data = std::move(*encoded);
        p.precisionField = static_cast<std::uint16_t>(*encodedLength);
        return BindEncodeResult{BindEncodeStatus::kOk, std::move(p)};
    }
    return BindEncodeResult{BindEncodeStatus::kUnsupported, {}};
}

std::optional<int> ifxTypeForParameterType(SQLSMALLINT parameterType) {
    switch (parameterType) {
        case SQL_INTEGER: return ifxsqli::ifxtype::kInteger;
        case SQL_SMALLINT: return ifxsqli::ifxtype::kSmallInt;
        case SQL_BIGINT: return ifxsqli::ifxtype::kBigInt;
        case SQL_DOUBLE: return ifxsqli::ifxtype::kFloat;
        case SQL_REAL: return ifxsqli::ifxtype::kSmallFloat;
        case SQL_BIT: return ifxsqli::ifxtype::kBooleanBindType;
        case SQL_CHAR: return ifxsqli::ifxtype::kChar;
        case SQL_VARCHAR: return ifxsqli::ifxtype::kVarchar;
        case SQL_TYPE_DATE: return ifxsqli::ifxtype::kDate;
        case SQL_DECIMAL:
        case SQL_NUMERIC: return ifxsqli::ifxtype::kDecimal;
        case SQL_TYPE_TIMESTAMP: return ifxsqli::ifxtype::kDatetime;
        case SQL_LONGVARBINARY: return ifxsqli::ifxtype::kByte;
        case SQL_LONGVARCHAR: return ifxsqli::ifxtype::kText;
        default:
            if (findIntervalShape(parameterType)) return ifxsqli::ifxtype::kInterval;
            return std::nullopt;
    }
}

} // namespace ifxodbc
