# informix-odbc

[![ci](https://github.com/simichanga/informix-odbc/actions/workflows/ci.yml/badge.svg)](https://github.com/simichanga/informix-odbc/actions/workflows/ci.yml)
[![docs](https://github.com/simichanga/informix-odbc/actions/workflows/docs.yml/badge.svg)](https://simichanga.github.io/informix-odbc/)
[![license](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

An ODBC driver for IBM Informix, written from scratch in C++26. It speaks
Informix's native SQLI wire protocol directly over TCP, so it needs no
Informix Client SDK, no `INFORMIXDIR`, and nothing installed beyond a single
shared library.

IBM's own ODBC driver comes with the Client SDK: a large native install with
its own licensing and platform matrix. This project replaces it with a
self-contained `libifxodbc.so` / `ifxodbc.dll` that any ODBC application
can load through a Driver Manager; CI exercises it with `isql` and pyodbc.
The same protocol layer also runs as a gRPC service, `ifx-agent`, which
lets a Go program use Informix without cgo.

SQLI is undocumented. The wire format was worked out from recorded traffic
and live experiments against IDS 14.10; [`docs/protocol.md`](docs/protocol.md)
is the resulting reference.

## What works

| Area | Status |
|---|---|
| Connect, disconnect, `SQLDriverConnect` with ODBC connection-string syntax | ✅ |
| Prepare, execute, fetch, `SQLRowCount`, diagnostics with mapped SQLSTATEs | ✅ |
| Parameters (`SQLBindParameter`, `SQLNumParams`, `SQLDescribeParam`) | ✅ |
| Every scalar type: integers, FLOAT, DECIMAL (32 digits), CHAR/VARCHAR, DATE, DATETIME to FRACTION(5), both INTERVAL classes, BOOLEAN | ✅ read and write |
| BYTE/TEXT and BLOB/CLOB, including chunked `SQLGetData` | ✅ read and write |
| Transactions (`SQLEndTran`, `SQL_ATTR_AUTOCOMMIT`) | ✅ |
| `SQLTables`, `SQLColumns`, `SQLGetTypeInfo` | ✅ |
| `ifx-agent`: gRPC service with streaming results, transactions, graceful shutdown | ✅ |
| Unicode (`SQL*W`), DSN-based `SQLConnect`, `SQLPrimaryKeys`/`SQLStatistics` | planned |
| Windows Driver Manager registration | planned (the DLL builds and its tests pass) |

See [`docs/status.md`](docs/status.md) for the complete support matrix and
known limitations, and [`ROADMAP.md`](ROADMAP.md) for what's next.

## Architecture

```mermaid
flowchart LR
    app["ODBC application<br/>isql, pyodbc, ..."] --> dm["Driver Manager<br/>unixODBC"]
    dm --> driver["driver/<br/>libifxodbc.so"]
    go["Go service (BOP)"] -- gRPC --> agent["agent/<br/>ifx-agent"]
    driver --> sqli["sqli/<br/>SQLI protocol"]
    agent --> sqli
    sqli -- "TCP / TLS" --> ifx[("Informix<br/>onsoctcp")]
```

- **`sqli/`**: the wire protocol. It covers the handshake, capability
  negotiation, the statement lifecycle, type codecs, LOB transfer and the
  fastpath RPC used for smart LOBs. It has no ODBC dependency.
- **`driver/`**: the ODBC 3.x surface, with handles, the statement state
  machine, C type conversions, catalog functions and SQLSTATE mapping.
- **`agent/`**: `ifx-agent`, a gRPC front end over `sqli/` that reuses the
  driver's value encoders, so both surfaces agree on every type
  ([`agent/README.md`](agent/README.md)).
- **`tools/`**: `ifx_probe` (protocol-level CLI) and `odbc_dm_probe` (an
  end-to-end suite run through the real Driver Manager).

## Quick start

Requirements: Clang 21 or newer (C++26), CMake 3.28+, Ninja, Docker, and on
Linux `unixodbc-dev` and `libssl-dev`.

```sh
docker compose -f docker/docker-compose.yml up -d    # local Informix, ready in a few minutes
cmake --preset dev && cmake --build --preset dev
ctest --preset dev                                   # unit tests, no server needed

isql -v -k "DRIVER=$PWD/build/dev/driver/libifxodbc.so;HOST=127.0.0.1;SERVICE=9088;\
SERVER=informix;UID=informix;PWD=in4mix;DATABASE=sysmaster"
```

[`docs/getting-started.md`](docs/getting-started.md) covers installing and
registering the driver, connection-string keywords, the integration test
suite, and Windows.

## Testing

- **Unit tests**: codecs checked against captured server bytes,
  bind encoding, connection-string parsing and the `?` counter.
- **Integration tests**: live round trips for every type, both LOB families
  and transactions, against a real server.
- **`odbc_dm_probe`**: nine suites run through unixODBC, the same path an
  application takes: conversions, diagnostics, parameters, smart LOBs,
  transactions and catalog functions.
- **`agent/testclient`**: end-to-end checks of `ifx-agent`, including
  backup-and-restore value fidelity and graceful shutdown under load.

CI runs all of them against a containerized Informix on every push. It also
runs the unit tests under AddressSanitizer and UBSan, builds on Windows, and
checks formatting and clang-tidy.

## Documentation

- [Protocol reference](docs/protocol.md): SQLI as implemented here, byte by byte
- [Status and limitations](docs/status.md)
- [Getting started](docs/getting-started.md)
- [API reference](https://simichanga.github.io/informix-odbc/) (Doxygen)
- [Changelog](CHANGELOG.md)

## License

[Apache 2.0](LICENSE). Informix is a trademark of IBM. This project is not
affiliated with or endorsed by IBM.
