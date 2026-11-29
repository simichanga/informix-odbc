#include <doctest/doctest.h>

#include "sqli/types.h"

#include <cctype>
#include <span>
#include <vector>

namespace {

std::vector<std::byte> fromHex(std::string_view hexWithSpaces) {
    std::string hex;
    hex.reserve(hexWithSpaces.size());
    for (char c : hexWithSpaces) {
        if (!std::isspace(static_cast<unsigned char>(c))) hex.push_back(c);
    }
    std::vector<std::byte> out;
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        return 10 + (std::tolower(c) - 'a');
    };
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(std::byte(nibble(hex[i]) * 16 + nibble(hex[i + 1])));
    }
    return out;
}

} // namespace

using namespace ifxsqli;

// Byte sequences are column slices captured from IDS 14.10.FC7W1DE unless noted.

TEST_CASE("SMALLINT") {
    auto v = decodeSmallInt(fromHex("3039"));
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == 12345);

    auto neg = decodeSmallInt(fromHex("cfc7"));
    REQUIRE(neg.has_value());
    CHECK(**neg == -12345);

    auto null = decodeSmallInt(fromHex("8000"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());

    CHECK(encodeSmallInt(12345) == fromHex("3039"));
    CHECK(encodeSmallInt(-12345) == fromHex("cfc7"));
}

TEST_CASE("INTEGER") {
    auto v = decodeInteger(fromHex("499602d2"));
    REQUIRE(v.has_value());
    CHECK(**v == 1234567890);

    auto neg = decodeInteger(fromHex("80000288"));
    REQUIRE(neg.has_value());
    CHECK(**neg == -2147483000);

    auto null = decodeInteger(fromHex("80000000"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("BIGINT") {
    auto v = decodeBigInt(fromHex("0000704886 0ddf79"));
    REQUIRE(v.has_value());
    CHECK(**v == 123456789012345);

    auto neg = decodeBigInt(fromHex("ffff8fb779f22087"));
    REQUIRE(neg.has_value());
    CHECK(**neg == -123456789012345);

    auto null = decodeBigInt(fromHex("8000000000000000"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());

    CHECK(encodeBigInt(123456789012345) == fromHex("0000704886 0ddf79"));
    CHECK(encodeBigInt(-123456789012345) == fromHex("ffff8fb779f22087"));
}

TEST_CASE("CHAR") {
    auto v = decodeChar(fromHex("68656c6c6f2020202020")); // "hello     "
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == "hello     ");

    auto null = decodeChar(fromHex("00202020202020202020"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("VARCHAR") {
    auto v = decodeVarchar(fromHex("0d776f726c642076617263686172")); // len 13, "world varchar"
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == "world varchar");

    auto empty = decodeVarchar(fromHex("00"));
    REQUIRE(empty.has_value());
    REQUIRE(empty->has_value());
    CHECK(**empty == "");

    auto null = decodeVarchar(fromHex("0100"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("BOOLEAN") {
    // true, false and NULL rows.
    auto t = decodeBoolean(fromHex("000000000101"));
    REQUIRE(t.has_value());
    REQUIRE(t->has_value());
    CHECK(**t == true);

    auto f = decodeBoolean(fromHex("000000000100"));
    REQUIRE(f.has_value());
    REQUIRE(f->has_value());
    CHECK(**f == false);

    auto null = decodeBoolean(fromHex("0100000000"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("FLOAT") {
    auto v = decodeFloat(fromHex("400921f9f01b866e"));
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == doctest::Approx(3.14159));

    auto v2 = decodeFloat(fromHex("bf50624dd2f1a9fc"));
    REQUIRE(v2.has_value());
    REQUIRE(v2->has_value());
    CHECK(**v2 == doctest::Approx(-0.001));

    auto null = decodeFloat(fromHex("ffffffffffffffff"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("SMALLFLOAT") {
    auto v = decodeSmallFloat(fromHex("40200000"));
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == doctest::Approx(2.5f));

    auto v2 = decodeSmallFloat(fromHex("c2c88000"));
    REQUIRE(v2.has_value());
    REQUIRE(v2->has_value());
    CHECK(**v2 == doctest::Approx(-100.25f));

    auto null = decodeSmallFloat(fromHex("ffffffff"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("DATE") {
    auto v = decodeDateUnixDays(fromHex("0000b497")); // 2026-07-29, day count 46231
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == 46231 - 25568);

    auto v2 = decodeDateUnixDays(fromHex("00008ead")); // 2000-01-01, day count 36525
    REQUIRE(v2.has_value());
    CHECK(**v2 == 36525 - 25568);

    auto null = decodeDateUnixDays(fromHex("80000000"));
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("DECIMAL positive") {
    auto v = decodeDecimal(fromHex("c301172d4300"), 10, 2); // 12345.67
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == "12345.67");

    auto small = decodeDecimal(fromHex("c00100000000"), 10, 2); // 0.01
    REQUIRE(small.has_value());
    CHECK(**small == "0.01");
}

TEST_CASE("DECIMAL negative") {
    auto v = decodeDecimal(fromHex("3e000100 0000"), 10, 2); // -99.99
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK(**v == "-99.99");

    auto v2 = decodeDecimal(fromHex("3c624c362100"), 10, 2); // -12345.67
    REQUIRE(v2.has_value());
    CHECK(**v2 == "-12345.67");

    auto v3 = decodeDecimal(fromHex("3f630000 0000"), 10, 2); // -0.01
    REQUIRE(v3.has_value());
    CHECK(**v3 == "-0.01");

    auto v4 = decodeDecimal(fromHex("3d630000 0000"), 10, 2); // -100
    REQUIRE(v4.has_value());
    CHECK(**v4 == "-100.00");
}

TEST_CASE("DECIMAL zero and NULL") {
    auto zero = decodeDecimal(fromHex("800000 0000 00"), 10, 2);
    REQUIRE(zero.has_value());
    REQUIRE(zero->has_value());
    CHECK(**zero == "0.00");

    auto null = decodeDecimal(fromHex("000000000000"), 10, 2);
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

namespace {

// Round-trips through encodeDecimal and decodeDecimal, dropping the bind-only
// length prefix and decoding at the mantissa width the encoder chose.
std::string roundTripDecimal(std::string_view literal) {
    auto encoded = encodeDecimal(literal);
    REQUIRE(encoded.has_value());
    REQUIRE(encoded->data.size() >= 3);
    std::span<const std::byte> withoutLengthPrefix(encoded->data.data() + 2, encoded->data.size() - 2);
    unsigned mantissaBytes = static_cast<unsigned>(withoutLengthPrefix.size() - 1);
    auto decoded = decodeDecimal(withoutLengthPrefix, mantissaBytes * 2, encoded->scale);
    REQUIRE(decoded.has_value());
    REQUIRE(decoded->has_value());
    return **decoded;
}

} // namespace

TEST_CASE("DECIMAL bind encoding round-trips through decodeDecimal") {
    CHECK(roundTripDecimal("12345.67") == "12345.67");
    CHECK(roundTripDecimal("0.01") == "0.01");
    CHECK(roundTripDecimal("-99.99") == "-99.99");
    CHECK(roundTripDecimal("-12345.67") == "-12345.67");
    CHECK(roundTripDecimal("-0.01") == "-0.01");
    CHECK(roundTripDecimal("-100.00") == "-100.00");
    CHECK(roundTripDecimal("0.00") == "0.00");
    CHECK(roundTripDecimal("100") == "100");
}

TEST_CASE("DECIMAL bind encoding matches hand-derived bytes for -0.01") {
    // Derived by hand: digits "1", scale 2, exponent difference -1 is odd, so a
    // zero digit is prepended. Positive exponent 0x40; negative 0x7F - 0x40 = 0x3F,
    // and the complement of [01] is [99].
    auto encoded = encodeDecimal("-0.01");
    REQUIRE(encoded.has_value());
    CHECK(encoded->scale == 2);
    CHECK(encoded->data == fromHex("0002 3f 63"));
}

TEST_CASE("DATETIME YEAR TO SECOND") {
    // 14 digits, YEAR to SECOND.
    constexpr std::uint32_t kEncLen = (14u << 8) | 0x0A;

    auto v = decodeDatetime(fromHex("c7141a071d0c2238"), kEncLen); // 2026-07-29 12:34:56
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK((*v)->year == 2026);
    CHECK((*v)->month == 7);
    CHECK((*v)->day == 29);
    CHECK((*v)->hour == 12);
    CHECK((*v)->minute == 34);
    CHECK((*v)->second == 56);

    auto v2 = decodeDatetime(fromHex("c71400010100 0000"), kEncLen); // 2000-01-01 00:00:00
    REQUIRE(v2.has_value());
    REQUIRE(v2->has_value());
    CHECK((*v2)->year == 2000);
    CHECK((*v2)->month == 1);
    CHECK((*v2)->day == 1);
    CHECK((*v2)->hour == 0);
    CHECK((*v2)->minute == 0);
    CHECK((*v2)->second == 0);

    auto null = decodeDatetime(fromHex("0000000000000000"), kEncLen);
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("DATETIME YEAR TO SECOND bind encoding") {
    constexpr std::uint32_t kEncLen = (14u << 8) | 0x0A;

    // The bind form is the fetch form plus a u16 length (8).
    DatetimeValue value{2026, 7, 29, 12, 34, 56};
    auto encoded = encodeDatetime(value, kEncLen);
    REQUIRE(encoded.has_value());
    CHECK(*encoded == fromHex("0008 c7141a071d0c2238"));

    auto decoded = decodeDatetime(std::span<const std::byte>(encoded->data() + 2, encoded->size() - 2), kEncLen);
    REQUIRE(decoded.has_value());
    REQUIRE(decoded->has_value());
    CHECK((*decoded)->year == 2026);
    CHECK((*decoded)->month == 7);
    CHECK((*decoded)->day == 29);
    CHECK((*decoded)->hour == 12);
    CHECK((*decoded)->minute == 34);
    CHECK((*decoded)->second == 56);
}

TEST_CASE("DATETIME YEAR TO FRACTION(5)") {
    // 19 digits, YEAR to FRACTION(5): "2024-06-15 13:45:52.12345". The exponent is
    // 7 (pairs through SECOND), and the odd fraction ends in a zero-padded pair
    // [12][34][50].
    constexpr std::uint32_t kEncLen = (19u << 8) | 0x0F;

    auto v = decodeDatetime(fromHex("c71418060f0d2d340c2232"), kEncLen);
    REQUIRE(v.has_value());
    REQUIRE(v->has_value());
    CHECK((*v)->year == 2024);
    CHECK((*v)->month == 6);
    CHECK((*v)->day == 15);
    CHECK((*v)->hour == 13);
    CHECK((*v)->minute == 45);
    CHECK((*v)->second == 52);
    CHECK((*v)->fraction == 12345);
    CHECK((*v)->fractionDigits == 5);

    // An even fraction digit count needs no trailing zero-pad byte.
    auto v2 = decodeDatetime(fromHex("c71418060f0d2d340c22"), (18u << 8) | 0x0E); // .1234
    REQUIRE(v2.has_value());
    REQUIRE(v2->has_value());
    CHECK((*v2)->fraction == 1234);
    CHECK((*v2)->fractionDigits == 4);
}

TEST_CASE("DATETIME YEAR TO FRACTION(5) bind encoding") {
    constexpr std::uint32_t kEncLen = (19u << 8) | 0x0F;

    DatetimeValue value{2024, 6, 15, 13, 45, 52, 12345, 5};
    auto encoded = encodeDatetime(value, kEncLen);
    REQUIRE(encoded.has_value());
    CHECK(*encoded == fromHex("000b c71418060f0d2d340c2232"));

    auto decoded = decodeDatetime(std::span<const std::byte>(encoded->data() + 2, encoded->size() - 2), kEncLen);
    REQUIRE(decoded.has_value());
    REQUIRE(decoded->has_value());
    CHECK((*decoded)->fraction == 12345);
    CHECK((*decoded)->fractionDigits == 5);
}

TEST_CASE("INTERVAL YEAR TO MONTH") {
    // Captured values covering every YEAR-MONTH qualifier and both signs.
    //
    // YEAR(4) TO MONTH holding 3-07: the zero leading pair is stripped, so the
    // exponent is one below the unnormalized value and the mantissa is [3,7,0].

    // INTERVAL YEAR(4) TO MONTH holding 3-07 (3 years, 7 months): the
    // leading field's high digit-pair is zero, so the wire's floating
    // representation strips it - exponent 0xC6's biased magnitude (6) is
    // one less than the unnormalized formula's 7 (see types.h's doc
    // comment for the exact math), and the mantissa's freed slot is
    // backfilled with a trailing zero pair: [3,7,0], not the naive
    // [0,3,7].
    {
        constexpr std::uint32_t kEncLen = (6u << 8) | 0x02; // totalDigits=6, YEAR(0) to MONTH(2)
        auto v = decodeIntervalYearMonth(fromHex("c6 03 07 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == 43); // 3*12 + 7
    }
    {
        constexpr std::uint32_t kEncLen = (6u << 8) | 0x02;
        auto v = decodeIntervalYearMonth(fromHex("39 60 5d 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == -43);
    }
    // YEAR(2) TO MONTH holding 47-07: nothing to strip, mantissa [47,7].
    {
        constexpr std::uint32_t kEncLen = (4u << 8) | 0x02; // totalDigits=4, YEAR(0) to MONTH(2)
        auto v = decodeIntervalYearMonth(fromHex("c6 2f 07"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == 571); // 47*12 + 7
    }
    // MONTH(3) TO MONTH holding 43: odd width, so the spare digit is at the front
    // ("043", not "004").
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0x22; // totalDigits=3, MONTH(2) to MONTH(2)
        auto v = decodeIntervalYearMonth(fromHex("c5 2b 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == 43);
    }
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0x22;
        auto v = decodeIntervalYearMonth(fromHex("3a 39 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == -43);
    }
    // YEAR(3) TO YEAR holding 43 years.
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0x00; // totalDigits=3, YEAR(0) to YEAR(0)
        auto v = decodeIntervalYearMonth(fromHex("c6 2b 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == 516); // 43*12
    }
    // Zero is 0x80 plus a zero mantissa, not the all-zero NULL.
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0x22; // totalDigits=3, MONTH(2) to MONTH(2)
        auto v = decodeIntervalYearMonth(fromHex("80 00 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == 0);
    }
    // YEAR(4) TO MONTH holding 0-05: two pairs stripped.
    {
        constexpr std::uint32_t kEncLen = (6u << 8) | 0x02; // totalDigits=6, YEAR(0) to MONTH(2)
        auto v = decodeIntervalYearMonth(fromHex("c5 05 00 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(**v == 5);
    }

    auto null = decodeIntervalYearMonth(fromHex("00 00 00 00"), (6u << 8) | 0x02);
    REQUIRE(null.has_value());
    CHECK(!null->has_value());
}

TEST_CASE("INTERVAL DAY TO FRACTION") {
    // Captured values covering both signs, DAY- and HOUR-anchored qualifiers, odd
    // and even leading widths, stripping, and FRACTION.
    //
    // DAY(2) TO FRACTION(5) holding 12 03:04:05.67890. The leading field's front
    // pad and FRACTION's back pad are independent.

    // INTERVAL DAY(2) TO FRACTION(5) holding 12 03:04:05.67890: a
    // maximally diagnostic value (distinct digit in every field), leading
    // field DAY=12 already fills its 2-digit width so no stripping
    // occurs. This is also the case that caught the real bug: a first
    // implementation applied YEAR-MONTH's whole-string "drop the front
    // padding digit" fix globally and corrupted the leading DAY field
    // (produced day=20, hour=30 - an invalid hour) instead of realizing
    // FRACTION's own trailing pad is independent of the leading field's
    // front pad.
    {
        constexpr std::uint32_t kEncLen = (13u << 8) | 0x4F; // totalDigits=13, DAY(4) to FRACTION(15=F5)
        auto v = decodeIntervalDayFraction(fromHex("c4 0c 03 04 05 43 59 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(!(*v)->negative);
        CHECK((*v)->day == 12);
        CHECK((*v)->hour == 3);
        CHECK((*v)->minute == 4);
        CHECK((*v)->second == 5);
        CHECK((*v)->fraction == 67890);
        CHECK((*v)->fractionDigits == 5);
    }
    // DAY(4) TO FRACTION(3) holding -12 03:04:05.678: negative, with one pair
    // stripped.
    {
        constexpr std::uint32_t kEncLen = (13u << 8) | 0x4D; // totalDigits=13, DAY(4) to FRACTION(13=F3)
        auto v = decodeIntervalDayFraction(fromHex("3b 57 60 5f 5e 20 14 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->negative);
        CHECK((*v)->day == 12);
        CHECK((*v)->hour == 3);
        CHECK((*v)->minute == 4);
        CHECK((*v)->second == 5);
        CHECK((*v)->fraction == 678);
        CHECK((*v)->fractionDigits == 3);
    }
    {
        constexpr std::uint32_t kEncLen = (13u << 8) | 0x4D;
        auto v = decodeIntervalDayFraction(fromHex("c4 05 03 04 05 43 50 00"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK(!(*v)->negative);
        CHECK((*v)->day == 5);
        CHECK((*v)->hour == 3);
        CHECK((*v)->minute == 4);
        CHECK((*v)->second == 5);
        CHECK((*v)->fraction == 678);
    }
    // HOUR(3) TO SECOND holding 123:04:05: the value lands in `hour`.
    {
        constexpr std::uint32_t kEncLen = (7u << 8) | 0x6A; // totalDigits=7, HOUR(6) to SECOND(10)
        auto v = decodeIntervalDayFraction(fromHex("c4 01 17 04 05"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->day == 0);
        CHECK((*v)->hour == 123);
        CHECK((*v)->minute == 4);
        CHECK((*v)->second == 5);
        CHECK((*v)->fractionDigits == 0);
    }

    // The remaining shapes: HOUR TO HOUR, HOUR TO MINUTE, MINUTE TO MINUTE,
    // MINUTE TO SECOND, SECOND TO SECOND, SECOND TO FRACTION(3).
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0x66; // totalDigits=3, HOUR(6) to HOUR(6)
        auto v = decodeIntervalDayFraction(fromHex("c4 01 17"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->hour == 123);
        CHECK((*v)->minute == 0);
        CHECK((*v)->second == 0);
    }
    {
        constexpr std::uint32_t kEncLen = (5u << 8) | 0x68; // totalDigits=5, HOUR(6) to MINUTE(8)
        auto v = decodeIntervalDayFraction(fromHex("c4 01 17 2d"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->hour == 123);
        CHECK((*v)->minute == 45);
        CHECK((*v)->second == 0);
    }
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0x88; // totalDigits=3, MINUTE(8) to MINUTE(8)
        auto v = decodeIntervalDayFraction(fromHex("c3 01 17"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->hour == 0);
        CHECK((*v)->minute == 123);
        CHECK((*v)->second == 0);
    }
    {
        constexpr std::uint32_t kEncLen = (5u << 8) | 0x8A; // totalDigits=5, MINUTE(8) to SECOND(10)
        auto v = decodeIntervalDayFraction(fromHex("c3 01 17 2d"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->hour == 0);
        CHECK((*v)->minute == 123);
        CHECK((*v)->second == 45);
    }
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0xAA; // totalDigits=3, SECOND(10) to SECOND(10)
        auto v = decodeIntervalDayFraction(fromHex("c2 01 17"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->minute == 0);
        CHECK((*v)->second == 123);
    }
    {
        constexpr std::uint32_t kEncLen = (5u << 8) | 0xAD; // totalDigits=5, SECOND(10) to FRACTION(3)=13
        auto v = decodeIntervalDayFraction(fromHex("c1 2d 43 50"), kEncLen);
        REQUIRE(v.has_value());
        REQUIRE(v->has_value());
        CHECK((*v)->minute == 0);
        CHECK((*v)->second == 45);
        CHECK((*v)->fraction == 678);
        CHECK((*v)->fractionDigits == 3);
    }

    auto null = decodeIntervalDayFraction(fromHex("00 00 00 00 00 00 00 00"), (13u << 8) | 0x4F);
    REQUIRE(null.has_value());
    CHECK(!null->has_value());

    // A YEAR-MONTH-class qualifier is rejected, not silently misread.
    auto wrongClass = decodeIntervalDayFraction(fromHex("c6 03 07 00"), (6u << 8) | 0x02);
    CHECK(!wrongClass.has_value());
}

TEST_CASE("INTERVAL YEAR TO MONTH bind encoding") {
    // The bind form is never stripped, so it matches a fetch capture only when the
    // capture needed no stripping, as with 47-07 here (`c6 2f 07`).
    {
        constexpr std::uint32_t kEncLen = (4u << 8) | 0x02;
        auto encoded = encodeIntervalYearMonth(571, kEncLen); // 47*12 + 7
        REQUIRE(encoded.has_value());
        CHECK(*encoded == fromHex("0003 c6 2f 07"));
    }
    // 3-07 fetches as `c6 03 07 00`, but binds unstripped: exponent 0xC7 and
    // mantissa [00,03,07]. The integration test confirms the server accepts it.
    {
        constexpr std::uint32_t kEncLen = (6u << 8) | 0x02;
        auto encoded = encodeIntervalYearMonth(43, kEncLen);
        REQUIRE(encoded.has_value());
        CHECK(*encoded == fromHex("0004 c7 00 03 07"));

        auto decoded =
            decodeIntervalYearMonth(std::span<const std::byte>(encoded->data() + 2, encoded->size() - 2), kEncLen);
        REQUIRE(decoded.has_value());
        REQUIRE(decoded->has_value());
        CHECK(**decoded == 43);
    }
    {
        constexpr std::uint32_t kEncLen = (6u << 8) | 0x02;
        auto encoded = encodeIntervalYearMonth(-43, kEncLen);
        REQUIRE(encoded.has_value());
        auto decoded =
            decodeIntervalYearMonth(std::span<const std::byte>(encoded->data() + 2, encoded->size() - 2), kEncLen);
        REQUIRE(decoded.has_value());
        REQUIRE(decoded->has_value());
        CHECK(**decoded == -43);
    }
    // MONTH(3) TO MONTH: odd width, padded at the front.
    {
        constexpr std::uint32_t kEncLen = (3u << 8) | 0x22;
        auto encoded = encodeIntervalYearMonth(43, kEncLen);
        REQUIRE(encoded.has_value());
        auto decoded =
            decodeIntervalYearMonth(std::span<const std::byte>(encoded->data() + 2, encoded->size() - 2), kEncLen);
        REQUIRE(decoded.has_value());
        REQUIRE(decoded->has_value());
        CHECK(**decoded == 43);
    }
}

TEST_CASE("INTERVAL DAY TO FRACTION bind encoding") {
    // Needs no stripping, so it matches the fetch capture
    // (`c4 0c 03 04 05 43 59 00`).
    {
        constexpr std::uint32_t kEncLen = (13u << 8) | 0x4F;
        IntervalDayFractionValue value{false, 12, 3, 4, 5, 67890, 5};
        auto encoded = encodeIntervalDayFraction(value, kEncLen);
        REQUIRE(encoded.has_value());
        CHECK(*encoded == fromHex("0008 c4 0c 03 04 05 43 59 00"));
    }
    // 5 03:04:05.678 fetches stripped (`c4 05 03 04 05 43 50 00`) but binds with
    // exponent 0xC5 and mantissa [00,05,...].
    {
        constexpr std::uint32_t kEncLen = (13u << 8) | 0x4D;
        IntervalDayFractionValue value{false, 5, 3, 4, 5, 678, 3};
        auto encoded = encodeIntervalDayFraction(value, kEncLen);
        REQUIRE(encoded.has_value());
        CHECK(*encoded == fromHex("0008 c5 00 05 03 04 05 43 50"));

        auto decoded =
            decodeIntervalDayFraction(std::span<const std::byte>(encoded->data() + 2, encoded->size() - 2), kEncLen);
        REQUIRE(decoded.has_value());
        REQUIRE(decoded->has_value());
        CHECK(!(*decoded)->negative);
        CHECK((*decoded)->day == 5);
        CHECK((*decoded)->hour == 3);
        CHECK((*decoded)->minute == 4);
        CHECK((*decoded)->second == 5);
        CHECK((*decoded)->fraction == 678);
        CHECK((*decoded)->fractionDigits == 3);
    }
    {
        constexpr std::uint32_t kEncLen = (13u << 8) | 0x4D;
        IntervalDayFractionValue value{true, 12, 3, 4, 5, 678, 3};
        auto encoded = encodeIntervalDayFraction(value, kEncLen);
        REQUIRE(encoded.has_value());
        auto decoded =
            decodeIntervalDayFraction(std::span<const std::byte>(encoded->data() + 2, encoded->size() - 2), kEncLen);
        REQUIRE(decoded.has_value());
        REQUIRE(decoded->has_value());
        CHECK((*decoded)->negative);
        CHECK((*decoded)->day == 12);
        CHECK((*decoded)->hour == 3);
        CHECK((*decoded)->minute == 4);
        CHECK((*decoded)->second == 5);
        CHECK((*decoded)->fraction == 678);
        CHECK((*decoded)->fractionDigits == 3);
    }
    // HOUR(3) TO SECOND: the leading value comes from `value.hour`.
    {
        constexpr std::uint32_t kEncLen = (7u << 8) | 0x6A;
        IntervalDayFractionValue value{false, 0, 123, 4, 5, 0, 0};
        auto encoded = encodeIntervalDayFraction(value, kEncLen);
        REQUIRE(encoded.has_value());
        CHECK(*encoded == fromHex("0005 c4 01 17 04 05"));
    }
}
