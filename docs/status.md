# Status

Version 0.1.0. Everything marked supported is covered by automated tests
against IBM Informix Dynamic Server 14.10.FC7W1DE, through the unixODBC Driver
Manager where an ODBC function is involved.

## Platforms

| Platform | Build | Unit tests | Through a Driver Manager |
|---|---|---|---|
| Linux x86-64 (Clang, libstdc++) | ✅ | ✅ | ✅ unixODBC, by full path or via `odbcinst` registration |
| Windows x64 (Clang, MSVC STL) | ✅ | ✅ | ❌ needs registry registration (planned) |

## ODBC functions

| Function | Notes |
|---|---|
| `SQLAllocHandle`, `SQLFreeHandle` | ENV, DBC, STMT. DESC handles are not supported. |
| `SQLSetEnvAttr`, `SQLGetEnvAttr` | `SQL_ATTR_ODBC_VERSION`; others accepted and ignored |
| `SQLDriverConnect` | Keyword form only. No prompting. |
| `SQLConnect` | Returns "not implemented" (DSN lookup is planned) |
| `SQLDisconnect` | Rolls back an open manual-commit transaction |
| `SQLSetConnectAttr`, `SQLGetConnectAttr` | `SQL_ATTR_AUTOCOMMIT`, `SQL_ATTR_LOGIN_TIMEOUT`; others stored, not enforced |
| `SQLGetInfo`, `SQLGetFunctions` | Enough for unixODBC and isql |
| `SQLGetDiagRec` | Mapped SQLSTATE, Informix sqlcode as the native error |
| `SQLGetDiagField` | Header fields only |
| `SQLPrepare`, `SQLExecute`, `SQLExecDirect` | |
| `SQLNumParams`, `SQLDescribeParam`, `SQLBindParameter` | Input parameters |
| `SQLNumResultCols`, `SQLDescribeCol`, `SQLColAttribute(s)` | All ODBC 3 column descriptor fields |
| `SQLBindCol`, `SQLFetch`, `SQLGetData` | Forward-only, one row per fetch. `SQLGetData` can be called repeatedly on LOBs. |
| `SQLRowCount` | Affected rows for DML, -1 for SELECT |
| `SQLFreeStmt`, `SQLCancel` | `SQLCancel` is a no-op since calls are synchronous |
| `SQLSetStmtAttr`, `SQLGetStmtAttr` | Accepted; only cursor type and array size are reported |
| `SQLEndTran` | Connection handles |
| `SQLTables`, `SQLColumns`, `SQLGetTypeInfo` | See limitations |

## Connection string

`DRIVER`, `HOST`, `SERVICE` (or `PORT`), `SERVER`, `DATABASE` (or `DB`),
`UID` (or `USER`), `PWD` (or `PASSWORD`). Values follow the ODBC grammar,
so braces may hold `;` and `=` and `}}` is a literal `}`. Keywords are
case-insensitive, and the first occurrence of a keyword wins.

## Types

| Informix type | SQL type | Fetch C types | Bind C types |
|---|---|---|---|
| SMALLINT, INTEGER, BIGINT, SERIAL, BIGSERIAL | `SQL_SMALLINT`/`INTEGER`/`BIGINT` | char, short, long, bigint, double | short, long, bigint |
| SMALLFLOAT, FLOAT | `SQL_REAL`/`DOUBLE` | char, double | double |
| DECIMAL(p,s), up to 32 digits | `SQL_DECIMAL` | char (exact), double | char |
| CHAR, VARCHAR, NVARCHAR | `SQL_CHAR`/`VARCHAR` | char | char |
| BOOLEAN | `SQL_BIT` | bit, char (`1`/`0`) | bit, char (`1`, `0`, `t`, `f`, `true`, `false`) |
| DATE | `SQL_TYPE_DATE` | char, `SQL_DATE_STRUCT`, `SQL_TIMESTAMP_STRUCT` | `SQL_DATE_STRUCT` |
| DATETIME, any qualifier up to FRACTION(5) | `SQL_TYPE_TIMESTAMP` | char, `SQL_TIMESTAMP_STRUCT`, `SQL_DATE_STRUCT` | `SQL_TIMESTAMP_STRUCT` |
| INTERVAL, both classes | `SQL_INTERVAL_*` | char | `SQL_INTERVAL_STRUCT` |
| BYTE, BLOB | `SQL_LONGVARBINARY` | binary | binary |
| TEXT, CLOB | `SQL_LONGVARCHAR` | char | char |

LVARCHAR, collection types (SET, LIST, MULTISET), ROW types and opaque UDTs
other than BOOLEAN and the smart LOBs are not decoded.

## Known limitations

- **Unicode**: there are no `SQL*W` entry points. unixODBC converts for
  applications that use the wide API, but data travels in the session
  codeset.
- **Threads**: handles aren't synchronized. Each connection has to be used
  from one thread at a time. `ifx-agent` serializes access per connection.
- **Cursors**: forward-only and read-only, one row per `SQLFetch`. There is
  no positioned update, no `SQLSetPos`, and no `SQLMoreResults`.
- **SQL text** is sent unchanged. ODBC escape sequences (`{fn ...}`,
  `{d '...'}`, `{call ...}`) aren't translated; Informix treats braces as
  comments.
- **Catalog**: `SQLPrimaryKeys`, `SQLForeignKeys`, `SQLStatistics`,
  `SQLProcedures` and `SQLSpecialColumns` are missing. `COLUMN_DEF` is always
  NULL. `SQLGetTypeInfo` lists no INTERVAL, BLOB or CLOB rows.
- **Generated keys**: the server only reports SERIAL values when asked for
  them at prepare time, and the driver doesn't ask yet. Query them instead.
- **Smart LOB parameters** are only supported in statements that start with
  `INSERT INTO <table>`, because the driver needs the table to create the
  LOB. In autocommit mode an INSERT that fails after the LOB was created
  leaves the LOB orphaned.
- **Security**: username and password only. TLS is implemented in the
  transport (with certificate and host verification) but isn't exposed as a
  connection option yet. There is no PAM or Kerberos support.
- **Pooling**: the driver does no connection pooling itself; Driver Manager
  pooling hasn't been tested.

## How it's tested

| Suite | Covers | Runs |
|---|---|---|
| `tests/sqli`, `tests/driver` | codecs against captured bytes, bind encoding, connection strings, the `?` counter | every build, also under ASan + UBSan |
| `tests/integration` | every type, NULLs, both LOB families and transactions, against a live server | CI |
| `tools/odbc_dm_probe` | nine suites through unixODBC | CI |
| `tools/pyodbc_smoke.py` | a real third-party ODBC client | CI |
| `agent/testclient` | ifx-agent: value fidelity, LOBs, transactions, DECIMAL and FRACTION edges, shutdown | CI |
