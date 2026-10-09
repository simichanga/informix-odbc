// ifx-agent: a gRPC server wrapping sqli::SqliConnection/SqliStatement
// directly (not the ODBC layer - see ifx_agent.proto's file header for why).
// Bind-parameter encoding and row-value decoding reuse driver/
// bind_encode.h's encodeBindParam and driver/convert.h's formatCellAsText
// directly (both pure, standalone functions - see agent/CMakeLists.txt's
// comment) rather than re-deriving Informix's wire encode/decode logic here.

#include "ifx_agent.grpc.pb.h"

#include "driver/bind_encode.h"
#include "driver/convert.h"
#include "driver/insert_table_name.h"
#include "sqli/connection.h"
#include "sqli/statement.h"
#include "sqli/types.h"

#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

#include <grpcpp/grpcpp.h>

namespace {

grpc::Status toGrpcStatus(const ifxsqli::Error& err) {
    grpc::StatusCode code = grpc::StatusCode::UNKNOWN;
    switch (err.kind) {
        case ifxsqli::ErrorKind::Transport: code = grpc::StatusCode::UNAVAILABLE; break;
        case ifxsqli::ErrorKind::Protocol: code = grpc::StatusCode::INTERNAL; break;
        case ifxsqli::ErrorKind::Server: code = grpc::StatusCode::UNKNOWN; break;
    }
    return grpc::Status(code, err.message);
}

// Smart LOBs (BLOB/CLOB) share wire type kBoolean with real BOOLEAN columns
// - an independent copy of driver/statement.cpp's isSmartLobColumn, kept
// separate rather than pulled in from there per that file's own stated
// precedent for small, per-file mappings (see bind_encode.cpp's
// IntervalParamShape comment) - driver/statement.cpp itself isn't
// standalone-compilable (depends on driver/handles.h's ODBC handle state
// machine), unlike bind_encode.cpp/convert.cpp.
bool isSmartLobColumn(const ifxsqli::ColumnDesc& col) {
    return col.ifxType == ifxsqli::ifxtype::kBoolean &&
           (col.extendedTypeName == "blob" || col.extendedTypeName == "clob");
}

// One live connection plus a mutex serializing every RPC that drives it -
// sqli::SqliConnection/SqliStatement were never designed for concurrent
// access (see STATUS.md's "single-threaded, no locking" gap), and gRPC
// dispatches handlers concurrently by default, so without this a
// Disconnect racing an in-flight ExecuteQuery on the same connection_id
// could destroy the connection out from under it.
struct ConnectionEntry {
    std::mutex mutex;
    ifxsqli::SqliConnection conn;
    explicit ConnectionEntry(ifxsqli::SqliConnection c) : conn(std::move(c)) {}
};

// Live connections, keyed by an opaque id handed out by Connect. A plain
// incrementing counter (not a UUID) is enough: the id only needs to be
// unique within one ifx-agent process's lifetime and is never persisted or
// compared across processes.
//
// find() returns a shared_ptr, not a raw pointer: a caller that has taken
// one keeps the ConnectionEntry (and its mutex) alive even if remove()
// erases it from the map concurrently, so acquiring entry->mutex after
// find() is always safe - the entry just won't be found by anyone else
// afterward. This is what actually closes the use-after-free race a raw
// pointer would leave open, not the mutex alone.
class ConnectionRegistry {
public:
    std::string add(ifxsqli::SqliConnection conn) {
        std::string id = std::to_string(nextId_.fetch_add(1));
        auto entry = std::make_shared<ConnectionEntry>(std::move(conn));
        std::lock_guard<std::mutex> lock(mutex_);
        conns_.emplace(id, std::move(entry));
        return id;
    }

    std::shared_ptr<ConnectionEntry> find(const std::string& id) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = conns_.find(id);
        return it == conns_.end() ? nullptr : it->second;
    }

    bool remove(const std::string& id) {
        std::lock_guard<std::mutex> lock(mutex_);
        return conns_.erase(id) > 0;
    }

private:
    std::mutex mutex_;
    std::atomic<std::uint64_t> nextId_{1};
    std::unordered_map<std::string, std::shared_ptr<ConnectionEntry>> conns_;
};

// ---- Bind parameter encoding (Param -> ifxsqli::BindParam) ----
//
// Materializes the native SQL_C_* buffer ifxodbc::encodeBindParam expects
// from a Param's text/bytes Value, then calls it directly - the same
// function SQLBindParameter's own encode path uses, so the actual wire
// encoding (SQ_BIND framing, DECIMAL's packed digits, DATETIME's exponent
// byte, ...) is entirely reused, not re-derived. The only new logic here is
// trivial text-to-native-buffer parsing for the handful of types
// encodeBindParam requires a native buffer for rather than SQL_C_CHAR text
// (integers, floats, DATE, TIMESTAMP) - see ifx_agent.proto's Value comment
// for why this parsing is considered safe to hand-roll (it inverts
// convert.cpp's own straightforward printf-style formatting, not any
// bit-level wire encoding).

struct ParamEncodeResult {
    bool ok = false;
    grpc::Status error;  // meaningful only if !ok
    ifxsqli::BindParam param;
};

ParamEncodeResult paramError(grpc::StatusCode code, const std::string& message) {
    return ParamEncodeResult{false, grpc::Status(code, message), {}};
}

// Parses "YYYY-MM-DD" into an SQL_DATE_STRUCT. Returns false on any format
// mismatch (wrong field count/non-digit) - the exact inverse of
// convert.cpp's formatDate("%04d-%02u-%02u"), not a general date parser.
bool parseDateText(const std::string& s, SQL_DATE_STRUCT& out) {
    int year, month, day;
    if (std::sscanf(s.c_str(), "%d-%d-%d", &year, &month, &day) != 3) return false;
    out.year = static_cast<SQLSMALLINT>(year);
    out.month = static_cast<SQLUSMALLINT>(month);
    out.day = static_cast<SQLUSMALLINT>(day);
    return true;
}

// Parses "YYYY-MM-DD HH:MM:SS[.fraction]" into an SQL_TIMESTAMP_STRUCT -
// the inverse of convert.cpp's formatDatetime. `fraction` (if present) is
// right-padded/truncated to 9 digits and stored as nanoseconds, matching
// SQL_TIMESTAMP_STRUCT.fraction's own unit (bind_encode.cpp's
// SQL_TYPE_TIMESTAMP branch further truncates that down to Informix's own
// ten-microsecond FRACTION resolution - this function doesn't need to know
// that, it just reproduces the struct textFormatDatetime's inverse expects).
bool parseTimestampText(const std::string& s, SQL_TIMESTAMP_STRUCT& out) {
    int year, month, day, hour, minute, second;
    char fracBuf[16] = {};
    int consumed = 0;
    int matched = std::sscanf(s.c_str(), "%d-%d-%d %d:%d:%d%n", &year, &month, &day, &hour, &minute, &second, &consumed);
    if (matched != 6) return false;
    out.year = static_cast<SQLSMALLINT>(year);
    out.month = static_cast<SQLUSMALLINT>(month);
    out.day = static_cast<SQLUSMALLINT>(day);
    out.hour = static_cast<SQLUSMALLINT>(hour);
    out.minute = static_cast<SQLUSMALLINT>(minute);
    out.second = static_cast<SQLUSMALLINT>(second);
    out.fraction = 0;
    if (static_cast<std::size_t>(consumed) < s.size() && s[static_cast<std::size_t>(consumed)] == '.') {
        std::string_view digits(s.data() + consumed + 1, s.size() - static_cast<std::size_t>(consumed) - 1);
        std::size_t n = std::min<std::size_t>(digits.size(), 9);
        std::memcpy(fracBuf, digits.data(), n);
        for (std::size_t i = n; i < 9; ++i) fracBuf[i] = '0';
        out.fraction = static_cast<SQLUINTEGER>(std::strtoul(fracBuf, nullptr, 10));
    }
    return true;
}

ParamEncodeResult encodeScalarParam(SQLSMALLINT parameterType, const ifxagent::Value& value) {
    if (value.kind_case() != ifxagent::Value::kTextValue) {
        return paramError(grpc::StatusCode::INVALID_ARGUMENT,
                           "parameter_type expects a text_value, got bytes_value");
    }
    const std::string& text = value.text_value();

    // Every branch validates encodeBindParam's status even though most of
    // these exact (valueType, parameterType) pairings can't actually fail
    // internally (fixed-width encoders with no format to reject) - DECIMAL
    // and DATE/TIMESTAMP genuinely can (malformed decimal literal, an
    // internal qualifier mismatch), and checking uniformly is cheap and
    // avoids silently returning a default-constructed BindParam if that
    // ever changes.
    auto finish = [](ifxodbc::BindEncodeResult encoded) -> ParamEncodeResult {
        if (encoded.status != ifxodbc::BindEncodeStatus::kOk) {
            return paramError(grpc::StatusCode::INVALID_ARGUMENT, "malformed value text for parameter_type");
        }
        return ParamEncodeResult{true, {}, std::move(encoded.param)};
    };

    switch (parameterType) {
        case SQL_INTEGER: {
            SQLINTEGER v = 0;
            auto r = std::from_chars(text.data(), text.data() + text.size(), v);
            if (r.ec != std::errc{}) return paramError(grpc::StatusCode::INVALID_ARGUMENT, "malformed SQL_INTEGER text");
            return finish(ifxodbc::encodeBindParam(SQL_C_SLONG, parameterType, &v, 0, 0, 0));
        }
        case SQL_SMALLINT: {
            SQLSMALLINT v = 0;
            auto r = std::from_chars(text.data(), text.data() + text.size(), v);
            if (r.ec != std::errc{}) return paramError(grpc::StatusCode::INVALID_ARGUMENT, "malformed SQL_SMALLINT text");
            return finish(ifxodbc::encodeBindParam(SQL_C_SSHORT, parameterType, &v, 0, 0, 0));
        }
        case SQL_BIGINT: {
            SQLBIGINT v = 0;
            auto r = std::from_chars(text.data(), text.data() + text.size(), v);
            if (r.ec != std::errc{}) return paramError(grpc::StatusCode::INVALID_ARGUMENT, "malformed SQL_BIGINT text");
            return finish(ifxodbc::encodeBindParam(SQL_C_SBIGINT, parameterType, &v, 0, 0, 0));
        }
        case SQL_DOUBLE:
        case SQL_REAL: {
            SQLDOUBLE v = 0;
            auto r = std::from_chars(text.data(), text.data() + text.size(), v);
            if (r.ec != std::errc{}) return paramError(grpc::StatusCode::INVALID_ARGUMENT, "malformed float text");
            return finish(ifxodbc::encodeBindParam(SQL_C_DOUBLE, parameterType, &v, 0, 0, 0));
        }
        case SQL_CHAR:
        case SQL_VARCHAR:
        case SQL_DECIMAL:
        case SQL_NUMERIC:
        case SQL_BIT:
            return finish(ifxodbc::encodeBindParam(SQL_C_CHAR, parameterType, const_cast<char*>(text.data()),
                                                     static_cast<SQLLEN>(text.size()), 0, 0));
        case SQL_TYPE_DATE: {
            SQL_DATE_STRUCT ds{};
            if (!parseDateText(text, ds)) {
                return paramError(grpc::StatusCode::INVALID_ARGUMENT, "malformed SQL_TYPE_DATE text (want YYYY-MM-DD)");
            }
            return finish(ifxodbc::encodeBindParam(SQL_C_TYPE_DATE, parameterType, &ds, 0, 0, 0));
        }
        case SQL_TYPE_TIMESTAMP: {
            SQL_TIMESTAMP_STRUCT ts{};
            if (!parseTimestampText(text, ts)) {
                return paramError(grpc::StatusCode::INVALID_ARGUMENT,
                                   "malformed SQL_TYPE_TIMESTAMP text (want YYYY-MM-DD HH:MM:SS[.fraction])");
            }
            return finish(ifxodbc::encodeBindParam(SQL_C_TYPE_TIMESTAMP, parameterType, &ts, 0, 0, 0));
        }
        default:
            return paramError(grpc::StatusCode::UNIMPLEMENTED,
                               "parameter_type " + std::to_string(parameterType) +
                                   " not yet supported (INTERVAL bind is a deferred follow-on - see "
                                   "ifx_agent.proto's Value comment)");
    }
}

// Builds the ordinary-column-bind BindParam for a smart LOB locator
// SqliConnection::createSmartLob just returned - an independent copy of
// driver/statement.cpp's buildSmartLobBindParam (same reasoning as
// isSmartLobColumn above for why it's copied rather than shared):
// ifxType=kUdt, ExtendedOwner="informix" (matching BOOLEAN's own
// ordinary-bind convention), ExtendedTypeName the target column's own
// "blob"/"clob", data=[4-byte big-endian length=72][the 72 locator
// bytes] - confirmed live in the ODBC driver (tools/ifx_probe,
// tests/integration/test_smart_lob.cpp).
ifxsqli::BindParam buildSmartLobBindParam(std::span<const std::byte> locator, const std::string& extendedTypeName) {
    ifxsqli::BindParam p;
    p.ifxType = ifxsqli::ifxtype::kUdt;
    p.isNull = false;
    p.extendedOwnerName = "informix";
    p.extendedTypeName = extendedTypeName;
    p.precisionField = static_cast<std::uint16_t>(locator.size());
    p.data.resize(4 + locator.size());
    auto len = static_cast<std::uint32_t>(locator.size());
    p.data[0] = static_cast<std::byte>((len >> 24) & 0xFF);
    p.data[1] = static_cast<std::byte>((len >> 16) & 0xFF);
    p.data[2] = static_cast<std::byte>((len >> 8) & 0xFF);
    p.data[3] = static_cast<std::byte>(len & 0xFF);
    std::copy(locator.begin(), locator.end(), p.data.begin() + 4);
    return p;
}

ParamEncodeResult encodeParam(const ifxagent::Param& param, const ifxsqli::ColumnDesc* targetColumn,
                               ifxsqli::SqliConnection& conn, const std::optional<std::string>& tableName) {
    auto parameterType = static_cast<SQLSMALLINT>(param.parameter_type());

    // Simple vs. smart LOB share SQL_LONGVARBINARY/SQL_LONGVARCHAR as their
    // parameter_type - the same ambiguity ODBC's SQLDescribeParam can't
    // resolve either; paramDescs()-based dispatch (the target column's
    // real, DESCRIBE-sourced type) is what resolves it, exactly mirroring
    // driver/statement.cpp's buildBindParams.
    if (targetColumn && isSmartLobColumn(*targetColumn) &&
        (parameterType == SQL_LONGVARBINARY || parameterType == SQL_LONGVARCHAR)) {
        if (param.is_null()) {
            // Same "real target type, not a placeholder" convention as the
            // ordinary NULL path below - a smart LOB's plain wire type
            // (kBoolean, shared with real BOOLEAN) plus its
            // ExtendedTypeName is what tells a fetched NULL smart LOB apart
            // from a NULL BOOLEAN elsewhere in this driver, so a NULL bind
            // needs the same identity even though it carries no locator.
            ifxsqli::BindParam p;
            p.ifxType = ifxsqli::ifxtype::kBoolean;
            p.isNull = true;
            p.extendedOwnerName = "informix";
            p.extendedTypeName = targetColumn->extendedTypeName;
            return ParamEncodeResult{true, {}, std::move(p)};
        }
        if (param.value().kind_case() != ifxagent::Value::kBytesValue) {
            return paramError(grpc::StatusCode::INVALID_ARGUMENT, "smart LOB bind expects bytes_value");
        }
        if (!tableName) {
            return paramError(grpc::StatusCode::FAILED_PRECONDITION,
                               "cannot determine target table for smart LOB parameter (only a leading "
                               "INSERT INTO <table> is currently supported)");
        }
        const std::string& content = param.value().bytes_value();
        std::span<const std::byte> contentBytes(reinterpret_cast<const std::byte*>(content.data()), content.size());
        auto locator = conn.createSmartLob(*tableName + "." + targetColumn->name, contentBytes);
        if (!locator) return ParamEncodeResult{false, toGrpcStatus(locator.error()), {}};
        return ParamEncodeResult{true, {}, buildSmartLobBindParam(*locator, targetColumn->extendedTypeName)};
    }

    if (param.is_null()) {
        auto ifxType = ifxodbc::ifxTypeForParameterType(parameterType);
        if (!ifxType) {
            return paramError(grpc::StatusCode::INVALID_ARGUMENT,
                               "unsupported parameter_type " + std::to_string(parameterType) + " for NULL bind");
        }
        ifxsqli::BindParam p;
        p.ifxType = *ifxType;
        p.isNull = true;
        // Extended types (currently just BOOLEAN) need their owner/name
        // fields even for a NULL bind - see BindParam's own doc comment;
        // encodeBindParam's non-NULL branches set these themselves, this
        // NULL path builds the BindParam directly so it has to too.
        if (*ifxType == ifxsqli::ifxtype::kBooleanBindType) {
            p.extendedOwnerName = "informix";
            p.extendedTypeName = "boolean";
        }
        return ParamEncodeResult{true, {}, std::move(p)};
    }

    // Both simple-LOB families read into bytes_value (fillCell below), not
    // just BYTE - a TEXT column's content isn't guaranteed valid UTF-8
    // (protobuf's `string` type's implicit contract), so it goes through
    // `bytes` on the wire regardless of "char" vs "binary" labeling. Write
    // side, SQL_C_CHAR vs SQL_C_BINARY only matters to encodeBindParam for
    // choosing kText vs kByte's wire identity - charBindValue (bind_encode.cpp)
    // treats both as an opaque, explicitly-length-bounded byte range
    // either way, never NUL-scanning, so feeding it bytes_value's raw
    // content under either valueType is safe. This is what makes a fetched
    // Cell.value for a TEXT column echo verbatim into a Param here - the
    // earlier version only accepted bytes_value for SQL_LONGVARBINARY,
    // which silently broke a TEXT round trip (a real bug, caught before
    // this was believed proven - see STATUS.md).
    if (parameterType == SQL_LONGVARBINARY || parameterType == SQL_LONGVARCHAR) {
        if (param.value().kind_case() != ifxagent::Value::kBytesValue) {
            return paramError(grpc::StatusCode::INVALID_ARGUMENT,
                               "SQL_LONGVARBINARY/SQL_LONGVARCHAR expects bytes_value");
        }
        const std::string& bytes = param.value().bytes_value();
        SQLSMALLINT valueType = parameterType == SQL_LONGVARBINARY ? SQL_C_BINARY : SQL_C_CHAR;
        auto encoded = ifxodbc::encodeBindParam(valueType, parameterType, const_cast<char*>(bytes.data()),
                                                 static_cast<SQLLEN>(bytes.size()), 0, 0);
        return ParamEncodeResult{true, {}, std::move(encoded.param)};
    }

    return encodeScalarParam(parameterType, param.value());
}

// ---- Row value decoding (raw wire bytes -> Cell) ----
//
// Reuses ifxodbc::formatCellAsText for every non-LOB scalar type (the same
// function this driver's own ODBC SQL_C_CHAR fetch path uses) and this
// driver's own fetchSimpleLob/fetchSmartLob for the two LOB families -
// dereferencing to their real content rather than returning the opaque
// in-row descriptor/locator bytes a naive "just forward fetchRow's bytes"
// design would (the bug this revision specifically fixes - see STATUS.md).

grpc::Status fillCell(ifxagent::Cell* cell, const ifxsqli::ColumnDesc& col, std::span<const std::byte> raw,
                       ifxsqli::SqliConnection& conn) {
    if (col.ifxType == ifxsqli::ifxtype::kByte || col.ifxType == ifxsqli::ifxtype::kText) {
        if (raw.size() != ifxsqli::kSimpleLobDescriptorSize) {
            return grpc::Status(grpc::StatusCode::INTERNAL, "malformed simple LOB descriptor");
        }
        // NULL sentinel: tb_flags (offset 38-39) exactly 1 - see
        // sqli/types.h's kSimpleLobDescriptorSize doc comment, mirrored
        // from driver/statement.cpp's writeSimpleLobColumnValue.
        if (std::to_integer<unsigned>(raw[38]) == 0 && std::to_integer<unsigned>(raw[39]) == 1) {
            cell->set_is_null(true);
            cell->set_sql_type(col.ifxType == ifxsqli::ifxtype::kText ? SQL_LONGVARCHAR : SQL_LONGVARBINARY);
            return grpc::Status::OK;
        }
        auto content = conn.fetchSimpleLob(raw);
        if (!content) return toGrpcStatus(content.error());
        cell->set_sql_type(col.ifxType == ifxsqli::ifxtype::kText ? SQL_LONGVARCHAR : SQL_LONGVARBINARY);
        cell->mutable_value()->set_bytes_value(reinterpret_cast<const char*>(content->data()), content->size());
        return grpc::Status::OK;
    }

    if (isSmartLobColumn(col)) {
        if (raw.empty()) return grpc::Status(grpc::StatusCode::INTERNAL, "malformed smart LOB column");
        SQLSMALLINT sqlType = col.extendedTypeName == "clob" ? SQL_LONGVARCHAR : SQL_LONGVARBINARY;
        // raw[0] is the TUPLE row's own null-flag byte (see
        // driver/statement.cpp's writeSmartLobColumnValue) - 1 means NULL,
        // and fetchSmartLob wants the rest of `raw` with that byte
        // stripped off.
        if (raw[0] == std::byte{1}) {
            cell->set_is_null(true);
            cell->set_sql_type(sqlType);
            return grpc::Status::OK;
        }
        auto content = conn.fetchSmartLob(raw.subspan(1));
        if (!content) return toGrpcStatus(content.error());
        cell->set_sql_type(sqlType);
        cell->mutable_value()->set_bytes_value(reinterpret_cast<const char*>(content->data()), content->size());
        return grpc::Status::OK;
    }

    auto text = ifxodbc::formatCellAsText(col, raw);
    if (!text) return toGrpcStatus(text.error());
    // sql_type is set unconditionally, before the is_null check - a NULL
    // Cell still needs a real sql_type for cellToParam-style verbatim
    // echoing to work (ifxTypeForParameterType(0) has no mapping, so a
    // NULL Cell missing this would reject on the write side with
    // "unsupported parameter_type 0" - a real bug this exact case caught
    // live, since the LOB branches above already set sql_type before their
    // own is_null checks and only this generic scalar path had it
    // backwards). Mirrors driver/statement.cpp's sqlTypeFor for the cases
    // formatCellAsText itself supports (everything reaching this point);
    // INTERVAL has no single SQL_INTERVAL_* constant (13 distinct
    // qualifier shapes), so it's left as 0/unset - matching the "not
    // bindable back yet" convention ifx_agent.proto's Value documents.
    using namespace ifxsqli::ifxtype;
    switch (col.ifxType) {
        case kSmallInt: cell->set_sql_type(SQL_SMALLINT); break;
        case kInteger:
        case kSerial: cell->set_sql_type(SQL_INTEGER); break;
        case kBigInt:
        case kBigSerial: cell->set_sql_type(SQL_BIGINT); break;
        case kChar: cell->set_sql_type(SQL_CHAR); break;
        case kVarchar:
        case kNVarchar: cell->set_sql_type(SQL_VARCHAR); break;
        case kDecimal: cell->set_sql_type(SQL_DECIMAL); break;
        case kDate: cell->set_sql_type(SQL_TYPE_DATE); break;
        case kDatetime: cell->set_sql_type(SQL_TYPE_TIMESTAMP); break;
        case kBoolean: cell->set_sql_type(SQL_BIT); break;
        case kFloat: cell->set_sql_type(SQL_DOUBLE); break;
        case kSmallFloat: cell->set_sql_type(SQL_REAL); break;
        default: break;  // INTERVAL and anything else: sql_type stays 0
    }
    if (text->isNull) {
        cell->set_is_null(true);
        return grpc::Status::OK;
    }
    cell->mutable_value()->set_text_value(text->text);
    return grpc::Status::OK;
}

class IfxAgentServiceImpl final : public ifxagent::IfxAgent::Service {
public:
    grpc::Status Connect(grpc::ServerContext*, const ifxagent::ConnectRequest* req,
                         ifxagent::ConnectResponse* resp) override {
        ifxsqli::ConnectParams params;
        params.username = req->username();
        params.password = req->password();
        params.serverName = req->server_name();
        params.database = req->database();
        if (!req->app_name().empty()) params.appName = req->app_name();

        auto result = ifxsqli::SqliConnection::connect(req->host(), req->port(), params);
        if (!result) return toGrpcStatus(result.error());

        resp->set_server_version(result->serverInfo().serverVersion);
        resp->set_connection_id(registry_.add(std::move(*result)));
        return grpc::Status::OK;
    }

    grpc::Status Disconnect(grpc::ServerContext*, const ifxagent::DisconnectRequest* req,
                            ifxagent::DisconnectResponse*) override {
        auto entry = registry_.find(req->connection_id());
        if (!entry) return grpc::Status(grpc::StatusCode::NOT_FOUND, "unknown connection_id");

        std::expected<void, ifxsqli::Error> result;
        {
            std::lock_guard<std::mutex> lock(entry->mutex);
            result = entry->conn.disconnectOrderly();
        }
        // Erased only after disconnectOrderly() returns, so no concurrent
        // ExecuteQuery on this id can still be waiting on entry->mutex when
        // a *new* lookup for the same id starts failing with NOT_FOUND -
        // any ExecuteQuery already holding a shared_ptr to this entry when
        // remove() runs keeps it alive regardless (see ConnectionRegistry's
        // doc comment), it just gets a real error from the now-disconnected
        // connection rather than touching freed memory.
        registry_.remove(req->connection_id());
        if (!result) return toGrpcStatus(result.error());
        return grpc::Status::OK;
    }

    grpc::Status ExecuteQuery(grpc::ServerContext*, const ifxagent::ExecuteQueryRequest* req,
                              grpc::ServerWriter<ifxagent::QueryEvent>* writer) override {
        auto entry = registry_.find(req->connection_id());
        if (!entry) return grpc::Status(grpc::StatusCode::NOT_FOUND, "unknown connection_id");
        std::lock_guard<std::mutex> lock(entry->mutex);

        auto stmt = ifxsqli::SqliStatement::prepare(entry->conn, req->sql());
        if (!stmt) return toGrpcStatus(stmt.error());

        if (static_cast<std::size_t>(req->params_size()) != stmt->paramCount()) {
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                 "statement has " + std::to_string(stmt->paramCount()) +
                                     " placeholder(s), " + std::to_string(req->params_size()) + " param(s) given");
        }

        const auto& paramDescs = stmt->paramDescs();
        // Only needed if some parameter turns out to target a smart LOB
        // column, but computing it once here (rather than per-parameter)
        // is both cheaper and matches driver/statement.cpp's own
        // buildBindParams, which resolves the table name once per
        // statement, not once per smart-LOB parameter.
        auto tableName = ifxodbc::parseInsertTableName(req->sql());
        std::vector<ifxsqli::BindParam> boundParams;
        boundParams.reserve(static_cast<std::size_t>(req->params_size()));
        for (int i = 0; i < req->params_size(); ++i) {
            const ifxsqli::ColumnDesc* targetColumn =
                (static_cast<std::size_t>(i) < paramDescs.size()) ? &paramDescs[static_cast<std::size_t>(i)] : nullptr;
            auto encoded = encodeParam(req->params(i), targetColumn, entry->conn, tableName);
            if (!encoded.ok) return encoded.error;
            boundParams.push_back(std::move(encoded.param));
        }

        auto execResult = stmt->execute(boundParams);
        if (!execResult) return toGrpcStatus(execResult.error());

        ifxagent::QueryEvent metaEvent;
        auto* meta = metaEvent.mutable_columns();
        for (const auto& col : stmt->columns()) {
            auto* out = meta->add_columns();
            out->set_name(col.name);
            out->set_ifx_type(col.ifxType);
            out->set_not_null(col.notNull);
            out->set_encoded_length(col.encodedLength);
            out->set_extended_id(col.extendedId);
            out->set_extended_owner_name(col.extendedOwnerName);
            out->set_extended_type_name(col.extendedTypeName);
        }
        writer->Write(metaEvent);

        // stmt->rowCount() is only meaningful for a statement with no
        // result set (SqliStatement::rowCount()'s own doc comment: for a
        // SELECT it's the cursor-open acknowledgement, not a real row
        // count) - so only a non-SELECT statement fetches nothing here and
        // reports a real Done.row_count; a SELECT fetches its rows and
        // reports 0, matching QueryEvent's proto comment.
        if (stmt->hasResultSet()) {
            const auto& cols = stmt->columns();
            while (true) {
                auto row = stmt->fetchRow();
                if (!row) return toGrpcStatus(row.error());
                if (!row->has_value()) break;

                ifxagent::QueryEvent rowEvent;
                auto* out = rowEvent.mutable_row();
                const auto& rawCols = **row;
                for (std::size_t i = 0; i < rawCols.size() && i < cols.size(); ++i) {
                    auto status = fillCell(out->add_cells(), cols[i], rawCols[i], entry->conn);
                    if (!status.ok()) return status;
                }
                writer->Write(rowEvent);
            }
        }

        ifxagent::QueryEvent doneEvent;
        doneEvent.mutable_done()->set_row_count(stmt->hasResultSet() ? 0 : stmt->rowCount());
        writer->Write(doneEvent);

        auto closeResult = stmt->close();
        if (!closeResult) return toGrpcStatus(closeResult.error());
        auto releaseResult = stmt->release();
        if (!releaseResult) return toGrpcStatus(releaseResult.error());

        return grpc::Status::OK;
    }

    grpc::Status BeginTransaction(grpc::ServerContext*, const ifxagent::TransactionRequest* req,
                                  ifxagent::TransactionResponse*) override {
        auto entry = registry_.find(req->connection_id());
        if (!entry) return grpc::Status(grpc::StatusCode::NOT_FOUND, "unknown connection_id");
        std::lock_guard<std::mutex> lock(entry->mutex);
        auto result = entry->conn.beginTransaction();
        if (!result) return toGrpcStatus(result.error());
        return grpc::Status::OK;
    }

    grpc::Status CommitTransaction(grpc::ServerContext*, const ifxagent::TransactionRequest* req,
                                   ifxagent::TransactionResponse*) override {
        auto entry = registry_.find(req->connection_id());
        if (!entry) return grpc::Status(grpc::StatusCode::NOT_FOUND, "unknown connection_id");
        std::lock_guard<std::mutex> lock(entry->mutex);
        auto result = entry->conn.commitTransaction();
        if (!result) return toGrpcStatus(result.error());
        return grpc::Status::OK;
    }

    grpc::Status RollbackTransaction(grpc::ServerContext*, const ifxagent::TransactionRequest* req,
                                     ifxagent::TransactionResponse*) override {
        auto entry = registry_.find(req->connection_id());
        if (!entry) return grpc::Status(grpc::StatusCode::NOT_FOUND, "unknown connection_id");
        std::lock_guard<std::mutex> lock(entry->mutex);
        auto result = entry->conn.rollbackTransaction();
        if (!result) return toGrpcStatus(result.error());
        return grpc::Status::OK;
    }

    // `server_` is set once from main(), after BuildAndStart() (the Server
    // doesn't exist yet when this service object is constructed and
    // registered with the builder).
    void setServer(grpc::Server* server) { server_ = server; }

    grpc::Status Shutdown(grpc::ServerContext*, const ifxagent::ShutdownRequest*,
                          ifxagent::ShutdownResponse*) override {
        if (shutdownRequested_.exchange(true)) {
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "shutdown already in progress");
        }
        // grpc::Server::Shutdown() blocks until every in-flight RPC
        // (including this one) completes, so calling it synchronously
        // here would deadlock this handler waiting on itself. Running it
        // on a detached thread lets this RPC return OK immediately while
        // the server still drains in-flight work (and rejects new RPCs)
        // before main()'s server->Wait() returns and the process exits.
        std::thread([this] { server_->Shutdown(); }).detach();
        return grpc::Status::OK;
    }

private:
    ConnectionRegistry registry_;
    grpc::Server* server_ = nullptr;
    std::atomic<bool> shutdownRequested_{false};
};

} // namespace

int main(int argc, char** argv) {
    std::string address = "127.0.0.1:0";
    if (argc > 1) address = argv[1];

    IfxAgentServiceImpl service;
    grpc::ServerBuilder builder;
    int selectedPort = 0;
    builder.AddListeningPort(address, grpc::InsecureServerCredentials(), &selectedPort);
    builder.RegisterService(&service);

    std::unique_ptr<grpc::Server> server(builder.BuildAndStart());
    if (!server) {
        std::fprintf(stderr, "ifx-agent: failed to start on %s\n", address.c_str());
        return 1;
    }
    service.setServer(server.get());

    // Print "LISTENING <port>" on stdout, then flush immediately - how a
    // subprocess-spawning parent (BOP, or this repo's own Go test client)
    // discovers the actual port when told to bind an ephemeral one
    // (port 0), without a separate readiness side-channel.
    std::printf("LISTENING %d\n", selectedPort);
    std::fflush(stdout);

    server->Wait();
    return 0;
}
