#include <doctest/doctest.h>

#include "driver/insert_table_name.h"

using namespace ifxodbc;

TEST_CASE("parseInsertTableName: plain table name") {
    CHECK(parseInsertTableName("insert into foo (a, b) values (?, ?)") == "foo");
    CHECK(parseInsertTableName("insert into foo values (?, ?)") == "foo");
}

TEST_CASE("parseInsertTableName: whitespace tolerance") {
    CHECK(parseInsertTableName("  insert   into\tfoo (a) values (?)") == "foo");
    CHECK(parseInsertTableName("insert\ninto\nfoo\n(a) values (?)") == "foo");
}

TEST_CASE("parseInsertTableName: case insensitivity") {
    CHECK(parseInsertTableName("INSERT INTO foo (a) values (?)") == "foo");
    CHECK(parseInsertTableName("Insert Into foo (a) values (?)") == "foo");
    CHECK(parseInsertTableName("InSeRt InTo foo (a) values (?)") == "foo");
}

// Qualified names keep their ':' and '@' separators.
TEST_CASE("parseInsertTableName: qualified table names") {
    CHECK(parseInsertTableName("insert into owner.foo (a) values (?)") == "owner.foo");
    CHECK(parseInsertTableName("insert into mydb:owner.foo (a) values (?)") == "mydb:owner.foo");
    CHECK(parseInsertTableName("insert into mydb@server:owner.foo (a) values (?)") == "mydb@server:owner.foo");
}

TEST_CASE("parseInsertTableName: rejects non-INSERT statements") {
    CHECK(parseInsertTableName("select * from foo") == std::nullopt);
    CHECK(parseInsertTableName("update foo set a = ?") == std::nullopt);
    CHECK(parseInsertTableName("delete from foo") == std::nullopt);
    CHECK(parseInsertTableName("") == std::nullopt);
}

TEST_CASE("parseInsertTableName: rejects malformed or incomplete INSERT text") {
    CHECK(parseInsertTableName("insert foo (a) values (?)") == std::nullopt);          // missing "into"
    CHECK(parseInsertTableName("insert into") == std::nullopt);                        // no table name at all
    CHECK(parseInsertTableName("insert into ") == std::nullopt);                       // trailing whitespace only
    CHECK(parseInsertTableName("insertinto foo (a) values (?)") == std::nullopt);      // "insert"/"into" must be
                                                                                         // separate words
}

TEST_CASE("parseInsertTableName: table name immediately followed by '('") {
    CHECK(parseInsertTableName("insert into foo(a) values (?)") == "foo");
}
