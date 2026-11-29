#include <doctest/doctest.h>

#include "driver/connstr.h"

using namespace ifxodbc;

TEST_CASE("parseConnectionString: keys are case-insensitive and trimmed") {
    auto a = parseConnectionString(" host = db1 ;Uid=me;pwd=secret");
    CHECK(a["HOST"] == "db1");
    CHECK(a["UID"] == "me");
    CHECK(a["PWD"] == "secret");
}

TEST_CASE("parseConnectionString: braced values keep ';' '=' and '}}'") {
    auto a = parseConnectionString("UID=me;PWD={a;b=c}}d};DATABASE=x");
    CHECK(a["PWD"] == "a;b=c}d");
    CHECK(a["DATABASE"] == "x");
}

TEST_CASE("parseConnectionString: first occurrence wins") {
    auto a = parseConnectionString("HOST=one;HOST=two");
    CHECK(a["HOST"] == "one");
}

TEST_CASE("parseConnectionString: tolerates junk segments") {
    auto a = parseConnectionString(";;garbage;HOST=h;=nokey;");
    CHECK(a.size() == 1);
    CHECK(a["HOST"] == "h");
}

TEST_CASE("lookupAny: tries synonyms in order") {
    auto a = parseConnectionString("USER=u");
    CHECK(lookupAny(a, {"UID", "USER"}, "fallback") == "u");
    CHECK(lookupAny(a, {"PWD", "PASSWORD"}, "fallback") == "fallback");
}
