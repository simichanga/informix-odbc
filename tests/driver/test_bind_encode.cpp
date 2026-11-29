#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "driver/bind_encode.h"
#include "sqli/types.h"

using namespace ifxodbc;

// Expected values are syscolumns.collength of real columns with each qualifier.
TEST_CASE("intervalEncodedLengthFor matches live-captured qualifiers") {
    // INTERVAL YEAR(4) TO MONTH
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_YEAR_TO_MONTH, 4, 0) == 1538u);
    // INTERVAL DAY(4) TO FRACTION(3)
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_DAY_TO_SECOND, 4, 3) == 3405u);
    // INTERVAL MONTH(2) TO MONTH
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_MONTH, 2, 0) == 546u);
}

TEST_CASE("intervalEncodedLengthFor covers every qualifier shape") {
    // YEAR-MONTH class.
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_YEAR, 4, 0) == ((4u << 8) | 0x00));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_MONTH, 3, 0) == ((3u << 8) | 0x22));

    // DAY-anchored.
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_DAY, 2, 0) == ((2u << 8) | 0x44));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_DAY_TO_HOUR, 2, 0) == ((4u << 8) | 0x46));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_DAY_TO_MINUTE, 2, 0) == ((6u << 8) | 0x48));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_DAY_TO_SECOND, 2, 0) == ((8u << 8) | 0x4A));

    // HOUR/MINUTE/SECOND-anchored.
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_HOUR, 3, 0) == ((3u << 8) | 0x66));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_HOUR_TO_MINUTE, 3, 0) == ((5u << 8) | 0x68));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_MINUTE, 3, 0) == ((3u << 8) | 0x88));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_MINUTE_TO_SECOND, 3, 0) == ((5u << 8) | 0x8A));
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_SECOND, 3, 0) == ((3u << 8) | 0xAA));
    // SECOND(2) TO FRACTION(3).
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_SECOND, 2, 3) == ((5u << 8) | 0xAD));
}

TEST_CASE("intervalEncodedLengthFor rejects malformed input") {
    // Not a recognized SQL_INTERVAL_* constant.
    CHECK(!intervalEncodedLengthFor(SQL_INTEGER, 4, 0).has_value());
    // ColumnSize outside Informix's own 1-9 leading-field digit-width limit.
    CHECK(!intervalEncodedLengthFor(SQL_INTERVAL_YEAR, 0, 0).has_value());
    CHECK(!intervalEncodedLengthFor(SQL_INTERVAL_YEAR, 10, 0).has_value());
    // DecimalDigits is ignored when there's no seconds field.
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_YEAR_TO_MONTH, 4, 3) == 1538u);
    // FRACTION above 5 digits would overflow the qualifier nibble.
    CHECK(intervalEncodedLengthFor(SQL_INTERVAL_SECOND, 2, 5).has_value());
    CHECK(!intervalEncodedLengthFor(SQL_INTERVAL_SECOND, 2, 6).has_value());
}

// These compare encodeBindParam against the sqli encoder called directly with
// the expected value, covering how SQL_INTERVAL_STRUCT fields are read.
TEST_CASE("encodeBindParam: MONTH TO MONTH reads month as the total, not year*12+month") {
    // MONTH TO MONTH must ignore `year`; reading it would encode 103, not 43.
    SQL_INTERVAL_STRUCT s{};
    s.interval_type = SQL_IS_MONTH;
    s.interval_sign = SQL_FALSE;
    s.intval.year_month.year = 5;
    s.intval.year_month.month = 43;

    auto result = encodeBindParam(SQL_C_DEFAULT, SQL_INTERVAL_MONTH, &s, 0, /*columnSize=*/2, /*decimalDigits=*/0);
    REQUIRE(result.status == BindEncodeStatus::kOk);

    auto encodedLength = intervalEncodedLengthFor(SQL_INTERVAL_MONTH, 2, 0);
    REQUIRE(encodedLength.has_value());
    auto expected = ifxsqli::encodeIntervalYearMonth(43, *encodedLength);
    REQUIRE(expected.has_value());
    CHECK(result.param.data == *expected);

    // Negative sign flips the total, same single field.
    s.interval_sign = SQL_TRUE;
    auto negResult = encodeBindParam(SQL_C_DEFAULT, SQL_INTERVAL_MONTH, &s, 0, 2, 0);
    REQUIRE(negResult.status == BindEncodeStatus::kOk);
    auto negExpected = ifxsqli::encodeIntervalYearMonth(-43, *encodedLength);
    REQUIRE(negExpected.has_value());
    CHECK(negResult.param.data == *negExpected);
}

TEST_CASE("encodeBindParam: DAY-FRACTION scales SQL_DAY_SECOND_STRUCT's nanosecond fraction down, truncating") {
    // 678999999 ns at FRACTION(3) must truncate to 678, not round to 679.
    SQL_INTERVAL_STRUCT s{};
    s.interval_type = SQL_IS_SECOND;
    s.interval_sign = SQL_FALSE;
    s.intval.day_second.second = 45;
    s.intval.day_second.fraction = 678999999;

    auto result = encodeBindParam(SQL_C_DEFAULT, SQL_INTERVAL_SECOND, &s, 0, /*columnSize=*/2, /*decimalDigits=*/3);
    REQUIRE(result.status == BindEncodeStatus::kOk);

    auto encodedLength = intervalEncodedLengthFor(SQL_INTERVAL_SECOND, 2, 3);
    REQUIRE(encodedLength.has_value());
    ifxsqli::IntervalDayFractionValue v;
    v.second = 45;
    v.fraction = 678;
    v.fractionDigits = 3;
    auto expected = ifxsqli::encodeIntervalDayFraction(v, *encodedLength);
    REQUIRE(expected.has_value());
    CHECK(result.param.data == *expected);
}

TEST_CASE("encodeBindParam: BOOLEAN from SQL_C_BIT and from text") {
    SQLCHAR one = 1;
    auto fromBit = encodeBindParam(SQL_C_BIT, SQL_BIT, &one, sizeof(one), 0, 0);
    REQUIRE(fromBit.status == BindEncodeStatus::kOk);
    CHECK(fromBit.param.ifxType == ifxsqli::ifxtype::kBooleanBindType);
    CHECK(fromBit.param.data == ifxsqli::encodeBoolean(true));

    char text[] = "false";
    auto fromText = encodeBindParam(SQL_C_CHAR, SQL_BIT, text, SQL_NTS, 0, 0);
    REQUIRE(fromText.status == BindEncodeStatus::kOk);
    CHECK(fromText.param.data == ifxsqli::encodeBoolean(false));
}
