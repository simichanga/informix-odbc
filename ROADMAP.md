# Roadmap

Roughly in order. Each item ships with tests against a live server.

## Next

- **Windows registration.** Registry entries and a small installer, so the
  Windows Driver Manager and ODBC Administrator can load the driver.
- **Unicode.** `SQL*W` entry points and `SQL_C_WCHAR` conversions, using
  the server's `CLIENT_LOCALE` codeset.
- **DSN connections.** `SQLConnect` with `odbc.ini` / registry lookup, and
  `SQLDriverConnect` completion from a DSN.
- **Catalog.** `SQLPrimaryKeys`, `SQLForeignKeys`, `SQLStatistics`,
  `SQLSpecialColumns` and `SQLProcedures`, which ORMs and BI tools expect.
  INTERVAL, BLOB and CLOB rows in `SQLGetTypeInfo`.

## Then

- **TLS as a connection option**, with CA and verification settings, tested
  against an `onsocssl` listener.
- **Generated keys.** Request SERIAL values at prepare time so
  `SQL_ATTR_*_GENERATED_KEYS` style access works without a second query.
- **ODBC escape sequences** (`{fn}`, `{d}`, `{ts}`, `{call}`) and
  `SQLNativeSql`.
- **Thread safety.** Per-connection locking so handles may be shared the way
  the ODBC spec allows.
- **Smart LOB parameters in any statement**, and creating the LOB inside the
  statement's transaction so a failed INSERT can't orphan it.

## Later

- Scrollable cursors and row-array fetch (`SQL_ATTR_ROW_ARRAY_SIZE`).
- LVARCHAR, collection and ROW types.
- PAM authentication.
- A conformance run with Microsoft's ODBC test tools.
- Benchmarks against IBM's Client SDK driver.
