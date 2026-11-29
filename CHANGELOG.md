# Changelog

## [0.1.0] - 2026-11-29

First release.

### Driver

- ODBC 3.x driver for Linux (unixODBC) that talks SQLI directly; no Client
  SDK required.
- `SQLDriverConnect` with the ODBC connection-string grammar, including
  braced values.
- Prepare/execute/fetch, input parameters with `SQLNumParams` and
  `SQLDescribeParam`, mapped SQLSTATEs with Informix sqlcodes as native
  errors.
- Types: SMALLINT, INTEGER, BIGINT, SERIAL, BIGSERIAL, SMALLFLOAT, FLOAT,
  DECIMAL up to 32 digits, CHAR, VARCHAR, NVARCHAR, BOOLEAN, DATE, DATETIME
  with any qualifier to FRACTION(5), and INTERVAL in both classes, all
  readable and writable, NULLs included.
- BYTE, TEXT, BLOB and CLOB in both directions. `SQLGetData` can be called
  repeatedly for chunked reads.
- Transactions through `SQLEndTran` and `SQL_ATTR_AUTOCOMMIT`; a disconnect
  rolls back anything still open.
- `SQLTables`, `SQLColumns`, `SQLGetTypeInfo`.
- `cmake --install` layout with a ready-to-register `odbcinst.ini`.

### ifx-agent

- gRPC service over the protocol layer for Go hosts: streaming results,
  parameters in a format shared by reads and writes, LOBs, transactions,
  graceful shutdown.

### Tooling

- CI on Linux and Windows, ASan and UBSan, clang-format and clang-tidy, and
  live-server integration tests including unixODBC, pyodbc and the agent.
- Protocol reference in `docs/protocol.md` and API docs on GitHub Pages.

[0.1.0]: https://github.com/simichanga/informix-odbc/releases/tag/v0.1.0
