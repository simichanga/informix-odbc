// Binds every supported parameter type, then reads the values back with a
// plain SELECT and decodes them.

#include "sqli/connection.h"
#include "sqli/statement.h"
#include "sqli/types.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

using namespace ifxsqli;

namespace {

int g_failures = 0;

BindParam makeBind(int ifxType, bool isNull, std::vector<std::byte> data, std::uint16_t precision,
                   std::optional<std::string> owner = std::nullopt, std::optional<std::string> type = std::nullopt) {
    BindParam p;
    p.ifxType = ifxType;
    p.isNull = isNull;
    p.data = std::move(data);
    p.precisionField = precision;
    p.extendedOwnerName = std::move(owner);
    p.extendedTypeName = std::move(type);
    return p;
}

std::string envOr(const char* name, const std::string& fallback) {
    if (const char* v = std::getenv(name)) return v;
    return fallback;
}

void check(const char* label, bool condition) {
    if (condition) {
        std::printf("  [ok] %s\n", label);
    } else {
        ++g_failures;
        std::printf("  [FAIL] %s\n", label);
    }
}

// Binds `literal` into col_decimal and reads it back. Covers the positive and
// zero exponent forms, which a self round trip can't prove the server accepts.
[[nodiscard]] bool checkDecimalRoundTrip(const std::string& host, int port, const ConnectParams& params,
                                          const char* literal) {
    auto conn = SqliConnection::connect(host, port, params);
    if (!conn) {
        std::fprintf(stderr, "connect failed: %s\n", conn.error().message.c_str());
        return false;
    }
    auto encoded = encodeDecimal(literal);
    if (!encoded) {
        std::fprintf(stderr, "encodeDecimal failed: %s\n", encoded.error().message.c_str());
        return false;
    }
    auto insertStmt = SqliStatement::prepare(*conn, "insert into bind_probe (col_decimal) values (?)");
    if (!insertStmt) {
        std::fprintf(stderr, "prepare insert failed: %s\n", insertStmt.error().message.c_str());
        return false;
    }
    std::vector<BindParam> params2{makeBind(ifxtype::kDecimal, false, encoded->data, encoded->scale)};
    if (auto r = insertStmt->execute(params2); !r) {
        std::fprintf(stderr, "execute insert failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = insertStmt->close(); !r) return false;
    if (auto r = insertStmt->release(); !r) return false;

    auto selectStmt = SqliStatement::prepare(
        *conn, "select col_decimal from bind_probe where col_decimal is not null order by col_decimal desc");
    if (!selectStmt) {
        std::fprintf(stderr, "prepare select failed: %s\n", selectStmt.error().message.c_str());
        return false;
    }
    if (auto r = selectStmt->execute(); !r) {
        std::fprintf(stderr, "execute select failed: %s\n", r.error().message.c_str());
        return false;
    }
    auto row = selectStmt->fetchRow();
    if (!row || !*row) {
        std::fprintf(stderr, "fetchRow failed or no row\n");
        return false;
    }
    auto decoded = decodeDecimal((**row)[0], 10, 2);
    if (auto r = selectStmt->close(); !r) return false;
    if (auto r = selectStmt->release(); !r) return false;
    // Drain all non-NULL rows so the next call's "order by desc" pick is
    // unambiguous.
    if (auto r = conn->executeCommand("delete from bind_probe where col_decimal is not null"); !r) return false;
    if (auto r = conn->disconnectOrderly(); !r) return false;
    if (!decoded) {
        std::fprintf(stderr, "decode failed: %s\n", decoded.error().message.c_str());
        return false;
    }
    check((std::string("bound DECIMAL round-trips (") + literal + ")").c_str(),
          decoded->has_value() && **decoded == literal);
    return true;
}

// DATETIME YEAR TO FRACTION(5) through bind and fetch.
[[nodiscard]] bool checkDatetimeFractionRoundTrip(const std::string& host, int port, const ConnectParams& params) {
    auto conn = SqliConnection::connect(host, port, params);
    if (!conn) {
        std::fprintf(stderr, "connect failed: %s\n", conn.error().message.c_str());
        return false;
    }
    constexpr std::uint32_t kYearToFraction5 = (19u << 8) | 0x0F;
    DatetimeValue value{2024, 6, 15, 13, 45, 52, 12345, 5}; // 2024-06-15 13:45:52.12345
    auto encoded = encodeDatetime(value, kYearToFraction5);
    if (!encoded) {
        std::fprintf(stderr, "encodeDatetime failed: %s\n", encoded.error().message.c_str());
        return false;
    }
    auto insertStmt = SqliStatement::prepare(*conn, "insert into bind_probe (col_datetime_frac) values (?)");
    if (!insertStmt) {
        std::fprintf(stderr, "prepare insert failed: %s\n", insertStmt.error().message.c_str());
        return false;
    }
    std::vector<BindParam> params2{
        makeBind(ifxtype::kDatetime, false, *encoded, static_cast<std::uint16_t>(kYearToFraction5))};
    if (auto r = insertStmt->execute(params2); !r) {
        std::fprintf(stderr, "execute insert failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = insertStmt->close(); !r) return false;
    if (auto r = insertStmt->release(); !r) return false;

    auto selectStmt =
        SqliStatement::prepare(*conn, "select col_datetime_frac from bind_probe where col_datetime_frac is not null");
    if (!selectStmt) {
        std::fprintf(stderr, "prepare select failed: %s\n", selectStmt.error().message.c_str());
        return false;
    }
    if (auto r = selectStmt->execute(); !r) {
        std::fprintf(stderr, "execute select failed: %s\n", r.error().message.c_str());
        return false;
    }
    auto row = selectStmt->fetchRow();
    if (!row || !*row) {
        std::fprintf(stderr, "fetchRow failed or no row\n");
        return false;
    }
    auto decoded = decodeDatetime((**row)[0], kYearToFraction5);
    if (auto r = selectStmt->close(); !r) return false;
    if (auto r = selectStmt->release(); !r) return false;
    if (auto r = conn->executeCommand("delete from bind_probe where col_datetime_frac is not null"); !r) return false;
    if (auto r = conn->disconnectOrderly(); !r) return false;
    if (!decoded) {
        std::fprintf(stderr, "decode failed: %s\n", decoded.error().message.c_str());
        return false;
    }
    check("bound DATETIME YEAR TO FRACTION(5) round-trips",
          decoded->has_value() && (*decoded)->year == 2024 && (*decoded)->month == 6 && (*decoded)->day == 15 &&
              (*decoded)->hour == 13 && (*decoded)->minute == 45 && (*decoded)->second == 52 &&
              (*decoded)->fraction == 12345 && (*decoded)->fractionDigits == 5);
    return true;
}

// INTERVAL YEAR(4) TO MONTH through bind and fetch. 43 months needs stripping
// on fetch, so this checks that the server accepts the unstripped bind form.
// Run for +43 and -43.
[[nodiscard]] bool checkIntervalYearMonthRoundTrip(const std::string& host, int port, const ConnectParams& params,
                                                    std::int64_t months) {
    auto conn = SqliConnection::connect(host, port, params);
    if (!conn) {
        std::fprintf(stderr, "connect failed: %s\n", conn.error().message.c_str());
        return false;
    }
    constexpr std::uint32_t kYearToMonth4 = (6u << 8) | 0x02; // YEAR(4) TO MONTH
    auto encoded = encodeIntervalYearMonth(months, kYearToMonth4);
    if (!encoded) {
        std::fprintf(stderr, "encodeIntervalYearMonth failed: %s\n", encoded.error().message.c_str());
        return false;
    }
    auto insertStmt = SqliStatement::prepare(*conn, "insert into bind_probe (col_interval_ym) values (?)");
    if (!insertStmt) {
        std::fprintf(stderr, "prepare insert failed: %s\n", insertStmt.error().message.c_str());
        return false;
    }
    std::vector<BindParam> params2{
        makeBind(ifxtype::kInterval, false, *encoded, static_cast<std::uint16_t>(kYearToMonth4))};
    if (auto r = insertStmt->execute(params2); !r) {
        std::fprintf(stderr, "execute insert failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = insertStmt->close(); !r) return false;
    if (auto r = insertStmt->release(); !r) return false;

    auto selectStmt =
        SqliStatement::prepare(*conn, "select col_interval_ym from bind_probe where col_interval_ym is not null");
    if (!selectStmt) {
        std::fprintf(stderr, "prepare select failed: %s\n", selectStmt.error().message.c_str());
        return false;
    }
    if (auto r = selectStmt->execute(); !r) {
        std::fprintf(stderr, "execute select failed: %s\n", r.error().message.c_str());
        return false;
    }
    auto row = selectStmt->fetchRow();
    if (!row || !*row) {
        std::fprintf(stderr, "fetchRow failed or no row\n");
        return false;
    }
    auto decoded = decodeIntervalYearMonth((**row)[0], kYearToMonth4);
    if (auto r = selectStmt->close(); !r) return false;
    if (auto r = selectStmt->release(); !r) return false;
    if (auto r = conn->executeCommand("delete from bind_probe where col_interval_ym is not null"); !r) return false;
    if (auto r = conn->disconnectOrderly(); !r) return false;
    if (!decoded) {
        std::fprintf(stderr, "decode failed: %s\n", decoded.error().message.c_str());
        return false;
    }
    check((std::string("bound INTERVAL YEAR TO MONTH round-trips (un-stripped bind form accepted, ") +
           std::to_string(months) + " months)")
              .c_str(),
          decoded->has_value() && **decoded == months);
    return true;
}

// INTERVAL DAY(4) TO FRACTION(3) through bind and fetch, positive and
// negative, with a value that strips on fetch.
[[nodiscard]] bool checkIntervalDayFractionRoundTrip(const std::string& host, int port, const ConnectParams& params,
                                                      const IntervalDayFractionValue& value) {
    auto conn = SqliConnection::connect(host, port, params);
    if (!conn) {
        std::fprintf(stderr, "connect failed: %s\n", conn.error().message.c_str());
        return false;
    }
    constexpr std::uint32_t kDayToFraction3 = (13u << 8) | 0x4D; // DAY(4) TO FRACTION(3)
    auto encoded = encodeIntervalDayFraction(value, kDayToFraction3);
    if (!encoded) {
        std::fprintf(stderr, "encodeIntervalDayFraction failed: %s\n", encoded.error().message.c_str());
        return false;
    }
    auto insertStmt = SqliStatement::prepare(*conn, "insert into bind_probe (col_interval_df) values (?)");
    if (!insertStmt) {
        std::fprintf(stderr, "prepare insert failed: %s\n", insertStmt.error().message.c_str());
        return false;
    }
    std::vector<BindParam> params2{
        makeBind(ifxtype::kInterval, false, *encoded, static_cast<std::uint16_t>(kDayToFraction3))};
    if (auto r = insertStmt->execute(params2); !r) {
        std::fprintf(stderr, "execute insert failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = insertStmt->close(); !r) return false;
    if (auto r = insertStmt->release(); !r) return false;

    auto selectStmt =
        SqliStatement::prepare(*conn, "select col_interval_df from bind_probe where col_interval_df is not null");
    if (!selectStmt) {
        std::fprintf(stderr, "prepare select failed: %s\n", selectStmt.error().message.c_str());
        return false;
    }
    if (auto r = selectStmt->execute(); !r) {
        std::fprintf(stderr, "execute select failed: %s\n", r.error().message.c_str());
        return false;
    }
    auto row = selectStmt->fetchRow();
    if (!row || !*row) {
        std::fprintf(stderr, "fetchRow failed or no row\n");
        return false;
    }
    auto decoded = decodeIntervalDayFraction((**row)[0], kDayToFraction3);
    if (auto r = selectStmt->close(); !r) return false;
    if (auto r = selectStmt->release(); !r) return false;
    if (auto r = conn->executeCommand("delete from bind_probe where col_interval_df is not null"); !r) return false;
    if (auto r = conn->disconnectOrderly(); !r) return false;
    if (!decoded) {
        std::fprintf(stderr, "decode failed: %s\n", decoded.error().message.c_str());
        return false;
    }
    check((std::string("bound INTERVAL DAY TO FRACTION round-trips (un-stripped bind form accepted, ") +
           (value.negative ? "negative" : "positive") + ")")
              .c_str(),
          decoded->has_value() && (*decoded)->negative == value.negative && (*decoded)->day == value.day &&
              (*decoded)->hour == value.hour && (*decoded)->minute == value.minute &&
              (*decoded)->second == value.second && (*decoded)->fraction == value.fraction &&
              (*decoded)->fractionDigits == value.fractionDigits);
    return true;
}

// Binds NULL into every non-character column with the column's real type.
[[nodiscard]] bool checkNullBind(const std::string& host, int port, const ConnectParams& params) {
    auto conn = SqliConnection::connect(host, port, params);
    if (!conn) {
        std::fprintf(stderr, "connect failed: %s\n", conn.error().message.c_str());
        return false;
    }
    auto insertStmt = SqliStatement::prepare(
        *conn, "insert into bind_probe (col_smallint, col_integer, col_bigint, col_date, col_decimal,"
               " col_datetime, col_float, col_smallfloat, col_boolean) values (?, ?, ?, ?, ?, ?, ?, ?, ?)");
    if (!insertStmt) {
        std::fprintf(stderr, "prepare insert failed: %s\n", insertStmt.error().message.c_str());
        return false;
    }
    // BOOLEAN needs owner and name even when NULL.
    std::vector<BindParam> params2{
        makeBind(ifxtype::kSmallInt, true, {}, 0), makeBind(ifxtype::kInteger, true, {}, 0),
        makeBind(ifxtype::kBigInt, true, {}, 0),   makeBind(ifxtype::kDate, true, {}, 0),
        makeBind(ifxtype::kDecimal, true, {}, 0),  makeBind(ifxtype::kDatetime, true, {}, 0),
        makeBind(ifxtype::kFloat, true, {}, 0),    makeBind(ifxtype::kSmallFloat, true, {}, 0),
        makeBind(ifxtype::kBooleanBindType, true, {}, 0, std::string("informix"), std::string("boolean"))};
    if (auto r = insertStmt->execute(params2); !r) {
        std::fprintf(stderr, "execute insert failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = insertStmt->close(); !r) return false;
    if (auto r = insertStmt->release(); !r) return false;

    auto selectStmt = SqliStatement::prepare(
        *conn, "select col_smallint, col_integer, col_bigint, col_date, col_decimal, col_datetime,"
               " col_float, col_smallfloat, col_boolean"
               " from bind_probe where col_char is null and col_varchar is null");
    if (!selectStmt) {
        std::fprintf(stderr, "prepare select failed: %s\n", selectStmt.error().message.c_str());
        return false;
    }
    if (auto r = selectStmt->execute(); !r) {
        std::fprintf(stderr, "execute select failed: %s\n", r.error().message.c_str());
        return false;
    }
    auto row = selectStmt->fetchRow();
    if (!row || !*row) {
        std::fprintf(stderr, "fetchRow failed or no row\n");
        return false;
    }
    auto smallintVal = decodeSmallInt((**row)[0]);
    auto integerVal = decodeInteger((**row)[1]);
    auto bigintVal = decodeBigInt((**row)[2]);
    auto dateVal = decodeDateUnixDays((**row)[3]);
    auto decimalVal = decodeDecimal((**row)[4], 10, 2);
    auto datetimeVal = decodeDatetime((**row)[5], (14u << 8) | 0x0A);
    auto floatVal = decodeFloat((**row)[6]);
    auto smallfloatVal = decodeSmallFloat((**row)[7]);
    auto booleanVal = decodeBoolean((**row)[8]);
    if (auto r = selectStmt->close(); !r) return false;
    if (auto r = selectStmt->release(); !r) return false;
    if (auto r = conn->executeCommand("delete from bind_probe where col_char is null and col_varchar is null");
        !r)
        return false;
    if (auto r = conn->disconnectOrderly(); !r) return false;
    if (!smallintVal || !integerVal || !bigintVal || !dateVal || !decimalVal || !datetimeVal || !floatVal ||
        !smallfloatVal || !booleanVal) {
        std::fprintf(stderr, "decode failed\n");
        return false;
    }
    check("NULL bound with real ifxType round-trips (SMALLINT)", !smallintVal->has_value());
    check("NULL bound with real ifxType round-trips (INTEGER)", !integerVal->has_value());
    check("NULL bound with real ifxType round-trips (BIGINT)", !bigintVal->has_value());
    check("NULL bound with real ifxType round-trips (DATE)", !dateVal->has_value());
    check("NULL bound with real ifxType round-trips (DECIMAL)", !decimalVal->has_value());
    check("NULL bound with real ifxType round-trips (DATETIME)", !datetimeVal->has_value());
    check("NULL bound with real ifxType round-trips (FLOAT)", !floatVal->has_value());
    check("NULL bound with real ifxType round-trips (SMALLFLOAT)", !smallfloatVal->has_value());
    check("NULL bound with real ifxType round-trips (BOOLEAN)", !booleanVal->has_value());
    return true;
}

bool isSimpleLobNull(std::span<const std::byte> descriptor) {
    return std::to_integer<unsigned>(descriptor[38]) == 0 && std::to_integer<unsigned>(descriptor[39]) == 1;
}

// BYTE/TEXT through bind and fetch: a small odd-length TEXT, a NULL TEXT
// ahead of another parameter, and a 5000-byte BYTE that spans several
// SQ_BLOB chunks.
[[nodiscard]] bool checkSimpleLobBind(const std::string& host, int port, const ConnectParams& params) {
    auto conn = SqliConnection::connect(host, port, params);
    if (!conn) {
        std::fprintf(stderr, "connect failed: %s\n", conn.error().message.c_str());
        return false;
    }

    std::string smallText = "hello simple lob bind";
    std::vector<std::byte> smallTextBytes(smallText.size());
    std::memcpy(smallTextBytes.data(), smallText.data(), smallText.size());
    {
        auto insertStmt = SqliStatement::prepare(*conn, "insert into bind_probe (col_text) values (?)");
        if (!insertStmt) {
            std::fprintf(stderr, "prepare insert(text) failed: %s\n", insertStmt.error().message.c_str());
            return false;
        }
        BindParam textParam;
        textParam.ifxType = ifxtype::kText;
        textParam.data = encodeSimpleLobPlaceholder(static_cast<std::uint32_t>(smallTextBytes.size()));
        textParam.simpleLobContent = smallTextBytes;
        std::vector<BindParam> params2{textParam};
        if (auto r = insertStmt->execute(params2); !r) {
            std::fprintf(stderr, "execute insert(text) failed: %s\n", r.error().message.c_str());
            return false;
        }
        if (auto r = insertStmt->close(); !r) return false;
        if (auto r = insertStmt->release(); !r) return false;
    }
    {
        auto insertStmt =
            SqliStatement::prepare(*conn, "insert into bind_probe (col_text, col_integer) values (?, ?)");
        if (!insertStmt) {
            std::fprintf(stderr, "prepare insert(null text) failed: %s\n", insertStmt.error().message.c_str());
            return false;
        }
        BindParam nullTextParam;
        nullTextParam.ifxType = ifxtype::kText;
        nullTextParam.isNull = true;
        std::vector<BindParam> params2{nullTextParam,
                                        makeBind(ifxtype::kInteger, false, encodeInteger(424242), kIntegerBindPrecision)};
        if (auto r = insertStmt->execute(params2); !r) {
            std::fprintf(stderr, "execute insert(null text) failed: %s\n", r.error().message.c_str());
            return false;
        }
        if (auto r = insertStmt->close(); !r) return false;
        if (auto r = insertStmt->release(); !r) return false;
    }
    std::vector<std::byte> bigBytes(5000);
    for (std::size_t i = 0; i < bigBytes.size(); ++i) bigBytes[i] = static_cast<std::byte>((i * 37 + 11) & 0xFF);
    {
        auto insertStmt = SqliStatement::prepare(*conn, "insert into bind_probe (col_byte) values (?)");
        if (!insertStmt) {
            std::fprintf(stderr, "prepare insert(byte) failed: %s\n", insertStmt.error().message.c_str());
            return false;
        }
        BindParam byteParam;
        byteParam.ifxType = ifxtype::kByte;
        byteParam.data = encodeSimpleLobPlaceholder(static_cast<std::uint32_t>(bigBytes.size()));
        byteParam.simpleLobContent = bigBytes;
        std::vector<BindParam> params2{byteParam};
        if (auto r = insertStmt->execute(params2); !r) {
            std::fprintf(stderr, "execute insert(byte) failed: %s\n", r.error().message.c_str());
            return false;
        }
        if (auto r = insertStmt->close(); !r) return false;
        if (auto r = insertStmt->release(); !r) return false;
    }

    auto selectStmt = SqliStatement::prepare(
        *conn, "select col_text, col_integer, col_byte from bind_probe"
               " where col_text is not null or col_integer = 424242 or col_byte is not null");
    if (!selectStmt) {
        std::fprintf(stderr, "prepare select failed: %s\n", selectStmt.error().message.c_str());
        return false;
    }
    if (auto r = selectStmt->execute(); !r) {
        std::fprintf(stderr, "execute select failed: %s\n", r.error().message.c_str());
        return false;
    }
    bool sawSmallText = false, sawNullTextRow = false, sawBigByte = false;
    int rowCount = 0;
    for (;;) {
        auto row = selectStmt->fetchRow();
        if (!row) {
            std::fprintf(stderr, "fetchRow failed: %s\n", row.error().message.c_str());
            return false;
        }
        if (!*row) break;
        ++rowCount;
        const auto& r = **row;
        bool textNull = isSimpleLobNull(r[0]);
        auto integerVal = decodeInteger(r[1]);
        bool byteNull = isSimpleLobNull(r[2]);

        if (!textNull) {
            auto content = conn->fetchSimpleLob(r[0]);
            if (!content) {
                std::fprintf(stderr, "fetchSimpleLob(text) failed: %s\n", content.error().message.c_str());
                return false;
            }
            std::string s(reinterpret_cast<const char*>(content->data()), content->size());
            check("small TEXT bind round-trips", s == smallText);
            sawSmallText = true;
        } else if (integerVal && integerVal->has_value() && **integerVal == 424242) {
            check("NULL TEXT bound ahead of another param leaves that param intact", true);
            sawNullTextRow = true;
        } else if (!byteNull) {
            auto content = conn->fetchSimpleLob(r[2]);
            if (!content) {
                std::fprintf(stderr, "fetchSimpleLob(byte) failed: %s\n", content.error().message.c_str());
                return false;
            }
            bool match = content->size() == bigBytes.size();
            if (match) {
                for (std::size_t i = 0; i < content->size(); ++i) {
                    if ((*content)[i] != bigBytes[i]) { match = false; break; }
                }
            }
            check("5000-byte BYTE bind (multi-chunk write) round-trips exactly", match);
            sawBigByte = true;
        }
    }
    if (auto r = selectStmt->close(); !r) return false;
    if (auto r = selectStmt->release(); !r) return false;
    if (auto r = conn->executeCommand(
            "delete from bind_probe where col_text is not null or col_integer = 424242 or col_byte is not null");
        !r)
        return false;
    if (auto r = conn->disconnectOrderly(); !r) return false;

    check("all three simple LOB bind rows found", rowCount == 3 && sawSmallText && sawNullTextRow && sawBigByte);
    return true;
}

[[nodiscard]] bool run(const std::string& host, int port, const ConnectParams& params) {
    auto setup = SqliConnection::connect(host, port, params);
    if (!setup) {
        std::fprintf(stderr, "connect failed: %s\n", setup.error().message.c_str());
        return false;
    }
    if (auto r = setup->executeCommand("drop table if exists bind_probe"); !r) {
        std::fprintf(stderr, "drop table failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = setup->executeCommand(
            "create table bind_probe (col_smallint smallint, col_integer integer, col_bigint bigint,"
            " col_char char(20), col_varchar varchar(32), col_date date, col_decimal decimal(10,2),"
            " col_datetime datetime year to second, col_float float, col_smallfloat smallfloat,"
            " col_boolean boolean, col_datetime_frac datetime year to fraction(5),"
            " col_interval_ym interval year(4) to month, col_interval_df interval day(4) to fraction(3),"
            " col_text text, col_byte byte)");
        !r) {
        std::fprintf(stderr, "create table failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = setup->disconnectOrderly(); !r) {
        std::fprintf(stderr, "setup disconnect failed: %s\n", r.error().message.c_str());
        return false;
    }

    auto conn = SqliConnection::connect(host, port, params);
    if (!conn) {
        std::fprintf(stderr, "connect failed: %s\n", conn.error().message.c_str());
        return false;
    }

    // Explicit column list; the interval columns stay NULL here.
    auto insertStmt = SqliStatement::prepare(
        *conn, "insert into bind_probe (col_smallint, col_integer, col_bigint, col_char, col_varchar, col_date,"
               " col_decimal, col_datetime, col_float, col_smallfloat, col_boolean, col_datetime_frac)"
               " values (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    if (!insertStmt) {
        std::fprintf(stderr, "prepare insert failed: %s\n", insertStmt.error().message.c_str());
        return false;
    }

    // Odd length on purpose, to exercise the pad byte.
    std::string_view charValue = "hi bind";
    std::string_view varcharValue = "varchar!";
    std::int32_t dateUnixDays = 10957; // 2000-01-01
    auto decimalEncoded = encodeDecimal("-12345.67");
    if (!decimalEncoded) {
        std::fprintf(stderr, "encodeDecimal failed: %s\n", decimalEncoded.error().message.c_str());
        return false;
    }
    DatetimeValue datetimeValue{2026, 7, 29, 12, 34, 56};
    constexpr std::uint32_t kYearToSecond = (14u << 8) | 0x0A;
    auto datetimeEncoded = encodeDatetime(datetimeValue, kYearToSecond);
    if (!datetimeEncoded) {
        std::fprintf(stderr, "encodeDatetime failed: %s\n", datetimeEncoded.error().message.c_str());
        return false;
    }
    std::vector<BindParam> params2;
    params2.push_back(makeBind(ifxtype::kSmallInt, false, encodeSmallInt(-12345), kSmallIntBindPrecision));
    params2.push_back(makeBind(ifxtype::kInteger, false, encodeInteger(1234567890), kIntegerBindPrecision));
    params2.push_back(
        makeBind(ifxtype::kBigInt, false, encodeBigInt(123456789012345), kBigIntBindPrecision));
    params2.push_back(makeBind(ifxtype::kChar, false, encodeChar(charValue),
                                 static_cast<std::uint16_t>(charValue.size())));
    params2.push_back(makeBind(ifxtype::kVarchar, false, encodeChar(varcharValue),
                                 static_cast<std::uint16_t>(varcharValue.size())));
    params2.push_back(makeBind(ifxtype::kDate, false, encodeDateUnixDays(dateUnixDays), 4));
    params2.push_back(makeBind(ifxtype::kDecimal, false, decimalEncoded->data, decimalEncoded->scale));
    params2.push_back(makeBind(ifxtype::kDatetime, false, *datetimeEncoded,
                                 static_cast<std::uint16_t>(kYearToSecond)));
    params2.push_back(makeBind(ifxtype::kFloat, false, encodeFloat(3.14159), kFloatBindPrecision));
    params2.push_back(makeBind(ifxtype::kSmallFloat, false, encodeSmallFloat(2.5f), kSmallFloatBindPrecision));
    params2.push_back(makeBind(ifxtype::kBooleanBindType, false, encodeBoolean(true), kBooleanBindPrecision,
                                 std::string("informix"), std::string("boolean")));
    // col_datetime_frac isn't exercised here - see checkDatetimeFractionRoundTrip.
    params2.push_back(makeBind(ifxtype::kDatetime, true, {}, 0));
    if (auto r = insertStmt->execute(params2); !r) {
        std::fprintf(stderr, "execute insert failed: %s\n", r.error().message.c_str());
        return false;
    }
    if (auto r = insertStmt->close(); !r) return false;
    if (auto r = insertStmt->release(); !r) return false;

    auto selectStmt = SqliStatement::prepare(*conn,
                                              "select col_smallint, col_integer, col_bigint, col_char, col_varchar,"
                                              " col_date, col_decimal, col_datetime, col_float, col_smallfloat,"
                                              " col_boolean"
                                              " from bind_probe");
    if (!selectStmt) {
        std::fprintf(stderr, "prepare select failed: %s\n", selectStmt.error().message.c_str());
        return false;
    }
    if (auto r = selectStmt->execute(); !r) {
        std::fprintf(stderr, "execute select failed: %s\n", r.error().message.c_str());
        return false;
    }
    auto row = selectStmt->fetchRow();
    if (!row) {
        std::fprintf(stderr, "fetchRow failed: %s\n", row.error().message.c_str());
        return false;
    }
    if (!*row) {
        std::fprintf(stderr, "no row came back\n");
        return false;
    }

    auto smallintVal = decodeSmallInt((**row)[0]);
    auto integerVal = decodeInteger((**row)[1]);
    auto bigintVal = decodeBigInt((**row)[2]);
    auto charVal = decodeChar((**row)[3]);
    auto varcharVal = decodeVarchar((**row)[4]);
    auto dateVal = decodeDateUnixDays((**row)[5]);
    auto decimalVal = decodeDecimal((**row)[6], 10, 2);
    auto datetimeVal = decodeDatetime((**row)[7], kYearToSecond);
    auto floatVal = decodeFloat((**row)[8]);
    auto smallfloatVal = decodeSmallFloat((**row)[9]);
    auto booleanVal = decodeBoolean((**row)[10]);
    if (!smallintVal || !integerVal || !bigintVal || !charVal || !varcharVal || !dateVal || !decimalVal ||
        !datetimeVal || !floatVal || !smallfloatVal || !booleanVal) {
        std::fprintf(stderr, "decode failed\n");
        return false;
    }
    check("bound SMALLINT round-trips", smallintVal->has_value() && **smallintVal == -12345);
    check("bound INTEGER round-trips", integerVal->has_value() && **integerVal == 1234567890);
    check("bound BIGINT round-trips", bigintVal->has_value() && **bigintVal == 123456789012345);
    // CHAR(20) comes back space-padded.
    std::string expectedChar = std::string(charValue) + std::string(20 - charValue.size(), ' ');
    check("bound CHAR round-trips (odd byte length)", charVal->has_value() && **charVal == expectedChar);
    check("bound VARCHAR round-trips", varcharVal->has_value() && **varcharVal == "varchar!");
    check("bound DATE round-trips", dateVal->has_value() && **dateVal == dateUnixDays);
    check("bound DECIMAL round-trips", decimalVal->has_value() && **decimalVal == "-12345.67");
    check("bound DATETIME round-trips", datetimeVal->has_value() && (*datetimeVal)->year == 2026 &&
                                             (*datetimeVal)->month == 7 && (*datetimeVal)->day == 29 &&
                                             (*datetimeVal)->hour == 12 && (*datetimeVal)->minute == 34 &&
                                             (*datetimeVal)->second == 56);
    check("bound FLOAT round-trips", floatVal->has_value() && **floatVal == 3.14159);
    check("bound SMALLFLOAT round-trips", smallfloatVal->has_value() && **smallfloatVal == 2.5f);
    check("bound BOOLEAN round-trips", booleanVal->has_value() && **booleanVal == true);

    if (auto r = selectStmt->close(); !r) return false;
    if (auto r = selectStmt->release(); !r) return false;
    if (auto r = conn->disconnectOrderly(); !r) return false;

    return true;
}

} // namespace

int main() {
    std::string host = envOr("IFX_HOST", "127.0.0.1");
    int port = std::atoi(envOr("IFX_PORT", "9088").c_str());

    ConnectParams params;
    params.username = envOr("IFX_USER", "informix");
    params.password = envOr("IFX_PASSWORD", "in4mix");
    params.serverName = envOr("IFX_SERVER", "informix");
    params.database = envOr("IFX_DATABASE", "ifxodbc_test");

    std::printf("connecting to %s:%d (server=%s, db=%s)...\n", host.c_str(), port, params.serverName.c_str(),
                params.database.c_str());

    if (!run(host, port, params)) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }

    if (!checkDecimalRoundTrip(host, port, params, "12345.67")) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkDecimalRoundTrip(host, port, params, "0.00")) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkNullBind(host, port, params)) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkDatetimeFractionRoundTrip(host, port, params)) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkIntervalYearMonthRoundTrip(host, port, params, 43)) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkIntervalYearMonthRoundTrip(host, port, params, -43)) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkIntervalDayFractionRoundTrip(host, port, params, IntervalDayFractionValue{false, 5, 3, 4, 5, 678, 3})) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkIntervalDayFractionRoundTrip(host, port, params, IntervalDayFractionValue{true, 5, 3, 4, 5, 678, 3})) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }
    if (!checkSimpleLobBind(host, port, params)) {
        std::printf("\nbind integration test FAILED to complete (see error above)\n");
        return 1;
    }

    {
        auto cleanup = SqliConnection::connect(host, port, params);
        if (!cleanup) {
            std::fprintf(stderr, "cleanup connect failed: %s\n", cleanup.error().message.c_str());
            return 1;
        }
        if (auto r = cleanup->executeCommand("drop table if exists bind_probe"); !r) {
            std::fprintf(stderr, "cleanup drop table failed: %s\n", r.error().message.c_str());
            return 1;
        }
        if (auto r = cleanup->disconnectOrderly(); !r) {
            std::fprintf(stderr, "cleanup disconnect failed: %s\n", r.error().message.c_str());
            return 1;
        }
    }

    if (g_failures > 0) {
        std::printf("\n%d assertion(s) FAILED\n", g_failures);
        return 1;
    }
    std::printf("\nall assertions passed\n");
    return 0;
}
