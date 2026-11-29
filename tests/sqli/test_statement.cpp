#include <doctest/doctest.h>

#include "sqli/statement.h"

using ifxsqli::countParamMarkers;

TEST_CASE("countParamMarkers: plain markers") {
    CHECK(countParamMarkers("select 1") == 0);
    CHECK(countParamMarkers("insert into t values (?, ?, ?)") == 3);
}

TEST_CASE("countParamMarkers: ignores markers in literals") {
    CHECK(countParamMarkers("select '?' from t where a = ?") == 1);
    CHECK(countParamMarkers("select \"?\" from t") == 0);
    CHECK(countParamMarkers("select 'it''s ?' from t where a = ?") == 1);
}

TEST_CASE("countParamMarkers: ignores markers in comments") {
    CHECK(countParamMarkers("select a -- why?\nfrom t where b = ?") == 1);
    CHECK(countParamMarkers("select a { what? } from t where b = ?") == 1);
    CHECK(countParamMarkers("select a /* ? */ from t where b = ?") == 1);
    CHECK(countParamMarkers("select a from t -- trailing ?") == 0);
}

TEST_CASE("countParamMarkers: unterminated literal or comment") {
    CHECK(countParamMarkers("select ? from t where a = 'oops ?") == 1);
    CHECK(countParamMarkers("select ? /* never closed ?") == 1);
}
