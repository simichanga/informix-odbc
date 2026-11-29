# SQLI wire protocol

A working description of the client/server protocol Informix speaks on its
`onsoctcp` listener, as implemented in `sqli/`. IBM doesn't publish it. This
document was built from three sources:

- recorded traffic between clients and a local server (`tests/fixtures/`),
- protocol traces from IBM's JDBC client, used for interoperability,
- live experiments against IBM Informix Dynamic Server 14.10.FC7W1DE.

Every layout below has been exercised against that server unless it's
marked otherwise. All integers are big-endian.

## Contents

- [Conventions](#conventions)
- [Session setup](#session-setup)
- [Statement protocol](#statement-protocol)
- [Parameter binding](#parameter-binding)
- [Scalar types](#scalar-types)
- [Simple large objects (BYTE, TEXT)](#simple-large-objects-byte-text)
- [Smart large objects (BLOB, CLOB)](#smart-large-objects-blob-clob)
- [Transactions](#transactions)
- [Errors](#errors)
- [Informix SQL behavior the catalog functions depend on](#informix-sql-behavior-the-catalog-functions-depend-on)
- [Debugging a desync](#debugging-a-desync)
- [Open questions](#open-questions)

## Conventions

**Tagged records.** After the handshake, each side sends a stream of records,
each a `u16` opcode followed by an opcode-specific body. A client batch, and
every server reply, ends with `SQ_EOT` (12).

**Two string shapes.**

| Name | Layout | Used for |
|---|---|---|
| handshake string | `u16 len` (including NUL), bytes, NUL | handshake fields |
| `ifxChar2` / `ifxChar4` | `u16`/`u32 len` (no NUL), bytes, one `00` pad if `len` is odd | everything after the handshake |

**Even alignment.** Every variable-length field after the handshake is padded
to an even length: SQL text, names, DESCRIBE's string table, TUPLE payloads,
bind values, LOB chunks. A missing pad byte never produces an error. It shifts
every later read by one, which usually shows up as a hang.

**Narrow and wide framing.** Several fields are 2 bytes or 4 bytes depending
on the capabilities negotiated with `SQ_PROTOCOLS` (bit 50, see below):

| Field | Narrow | Wide |
|---|---|---|
| DESCRIBE `stringTableSize`, per-field index and column start | u16 | u32 |
| DESCRIBE per-field extended block (id, owner, name, ...) | absent | present |
| TUPLE `size` | u16 | u32 |
| SQ_FETCH buffer size | u16 | u32 + `u16 fetchArraySize` |
| SQ_COMMAND "# of values" | u16 | u32 |
| SQ_PREPARE `numqmarks` | u16 | u16 count + u16 reserved |

`statementId` and SQ_RETURN_TYPE's `encodedLength` don't depend on it: they
are always u16 and u32 respectively.

## Session setup

A connection goes through four exchanges before any statement can run.

### 1. Connect request

A 6-byte header followed by a binary payload.

```
u16 totalLength      payload + 6
u8  slType           1 = connect request
u8  slAttribute      60 = "SQLI 0600"
u16 slOptions        0
```

Payload, in order:

| # | Field |
|---|---|
| 1 | `u16 100`, `u16 101` (segment marker) |
| 2 | `u32 61` (protocol level) |
| 3 | float format, handshake string: `"IEEEM"` |
| 4 | `u16 108`, then app type, fixed 12 bytes: `"sqlexec"` + NULs |
| 5 | client version, handshake string (informational) |
| 6 | client serial, handshake string (informational) |
| 7 | application id, handshake string: `"sqli"` |
| 8 | `u32 316` (protocol version, echoed back as Cap_1), `u32 0`, `u32 0`, `u16 1` |
| 9 | user name, password (handshake strings) |
| 10 | `u32 61`, protocol `"ol"` (fixed 8), `u32 1`, network `"tlitcp"` (fixed 8) |
| 11 | `u16 104`, `u16 11` (xconnect) |
| 12 | `u32` options bitmask, `3` |
| 13 | server name (`INFORMIXSERVER`) |
| 14 | database name: always empty; the database is opened afterwards |
| 15 | four `u16 0` |
| 16 | `u16 106`, `u16 count`, then name/value pairs (environment) |
| 17 | `u16 107`, `u32 0`, `u32 pid`, `u32 tid`, host name, `u16 0`, working directory |
| 18 | `u16 116`, `u16 len`, `u32 0` ×2, application name |
| 19 | `u16 127` (end) |

The environment block sent is `DBPATH`, `CLIENT_LOCALE`, `CLNT_PAM_CAPABLE`,
`DBDATE`, `IFX_UPDDESC` and `NODEFDAC`.

### Connect reply

`u16 length`, then `u8 slType`: 2 is accepted, 3 is accepted with an error,
13 is a redirect (not supported). After an accept come three skipped bytes,
the `100`/`101` marker, the server's float format (`"IEEEI"`), the `108` tag
with app type `"srvinfx"`, then three handshake strings (server version,
serial, application id), then `Cap_1`..`Cap_3`, several length-prefixed
reserved blocks, a fixed 24 bytes, and a final `u16` that is 127 on success.
The trailing diagnostic block arrives even on success; it only carries an
error when slType is 3.

The version string reads `Informix Dynamic Server Version 9.59.FC7W1` while
`onstat -V` reports 14.10.FC7W1DE. That isn't a parse error: the wire field is
a compatibility stamp, not the product version.

### 2. SQ_PROTOCOLS (126)

```
C: u16 126, u16 8, FF FC 7F FC 3C 8C AA 97      (capability offer)
C: u16 12                                         (separate SQ_EOT, required)
S: u16 126, u16 len, len bytes (+pad), u16 12
```

The reply is the intersection of the offer and what the server supports.
Without the trailing `SQ_EOT` the server never answers. Bits this driver
reads, counting from the most significant bit of byte 0:

| Bit | Byte, mask | Meaning |
|---|---|---|
| 50 | 6, `0x20` | wide framing (see Conventions) |
| 52 | 6, `0x08` | SQ_GETROUTINE uses named-parameter framing |
| 62 | 7, `0x02` | 4-byte string lengths for routine signatures |

All three are set on IDS 14.10.

### 3. SQ_INFO (81), INFO_ENV (6)

```
u16 81, u16 6, u16 totalLength, u16 longestName, u16 longestValue,
ifxChar2 name, ifxChar2 value, ...
u16 0, u16 0, u16 12
```

The server rejects an empty set with sqlcode -208. The driver sends
`DBTEMP=/tmp`, `SUBQCACHESZ=10` and `DBDATE=Y4MD-`. Without an explicit
`DBDATE`, date literals are parsed in whatever order the server defaults to,
which doesn't match `dbaccess`'s. `totalLength` isn't validated strictly. The
reply is a bare `SQ_EOT`.

### 4. SQ_DBOPEN (36)

```
u16 36, ifxChar2 database, u16 0, u16 12
```

The reply is a normal DONE/ERROR record stream. An unknown database answers
sqlcode -329, so a bad database name fails at connect time.

### Disconnect

Send `u16 56` (SQ_EXIT). The server either answers with `56`, possibly after
some SQ_XACTSTAT records, or simply closes the socket. It closes the socket
when the session did nothing but connect. Both count as a clean disconnect.

## Statement protocol

### Opcodes

| Opcode | Value | Direction |
|---|---|---|
| SQ_COMMAND | 1 | C→S |
| SQ_PREPARE | 2 | C→S |
| SQ_CURSORNAME | 3 | C→S |
| SQ_ID | 4 | C→S |
| SQ_BIND | 5 | C→S |
| SQ_OPEN | 6 | C→S |
| SQ_EXECUTE | 7 | C→S |
| SQ_DESCRIBE | 8 | S→C |
| SQ_FETCH | 9 | C→S |
| SQ_CLOSE | 10 | C→S |
| SQ_RELEASE | 11 | C→S |
| SQ_EOT | 12 | both |
| SQ_ERROR | 13 | S→C |
| SQ_TUPLE | 14 | S→C |
| SQ_DONE | 15 | S→C |
| SQ_CMMTWORK | 19 | C→S |
| SQ_RBWORK | 20 | C→S |
| SQ_NDESCRIBE | 22 | C→S |
| SQ_BEGIN | 35 | C→S |
| SQ_DBOPEN | 36 | C→S |
| SQ_FETCHBLOB | 38 | C→S |
| SQ_BLOB | 39 | both |
| SQ_FERR | 40 | C→S |
| SQ_BBIND | 41 | C→S |
| SQ_WANTDONE | 49 | C→S |
| SQ_COST | 55 | S→C |
| SQ_EXIT | 56 | both |
| SQ_INFO | 81 | C→S |
| SQ_INSERTDONE | 94 | S→C |
| SQ_LODATA | 97 | both |
| SQ_XACTSTAT | 99 | S→C |
| SQ_RETURNTYPE | 100 | C→S |
| SQ_GETROUTINE | 101 | both |
| SQ_EXFPROUTINE | 102 | C→S |
| SQ_FPROUTINE | 103 | S→C |
| SQ_PROTOCOLS | 126 | both |

### SQ_COMMAND: run without preparing

```
u16 1, <# of values>, ifxChar2 sql, u16 22, u16 7, u16 11, u16 12
```

Used for statements without parameters or results (`SET ISOLATION`, DDL). The
reply is DESCRIBE (no fields), DONE, then EOT.

### SQ_PREPARE

```
u16 2, <numqmarks>, ifxChar2 sql, u16 22, u16 49, u16 12
```

`numqmarks` is the number of `?` markers. Markers inside quoted literals
and comments (`--`, `{ }`, `/* */`) don't count. On a wide connection the field is
two `u16`s, count and then 0. Sending it as one `u32` makes the server read a
count of 0 and wait for the rest of a message that never comes.

### SQ_DESCRIBE reply

```
u16 statementType, u16 statementId, u32 estCost, u16 tupleSize, u16 nfields,
<stringTableSize>,
nfields × field record,
stringTableSize bytes (+pad): NUL-separated names
```

Field record, wide form:

```
u32 fieldIndex, u32 columnStart, u16 colType,
u32 extendedId, ifxChar2 owner, ifxChar2 typeName,
u16 reference, u16 alignment, u32 sourceType, u32 encodedLength
```

In narrow form, the extended block is missing and `encodedLength` is a `u16`. `colType & 0xFF` is
the base type and `0x100` is NOT NULL.

`statementType` 2 is SELECT (others seen: 4 UPDATE, 6 INSERT, 14 CREATE
TABLE, 15 DROP TABLE). For anything other than a SELECT, the field records
describe the statement's `?` parameters instead of result columns. This is
what SQLDescribeParam reports.

### Executing

A SELECT opens a cursor:

```
u16 4, u16 statementId, [SQ_BIND block], u16 3, ifxChar2 cursorName, u16 6, u16 12
```

Anything else executes directly. Opening a cursor on it fails (-363, or
-255 once parameters are involved):

```
u16 4, u16 statementId, [SQ_BIND block], u16 7, u16 12
```

The reply is DONE with the affected row count. Cursor names aren't validated;
the driver uses `_odbc` followed by a 13-digit counter.

### Fetching

```
u16 4, u16 statementId,
[first fetch only: u16 100, u16 1, u16 ncols, ncols × (u16 type, u32 encodedLength)],
u16 9, <buffer size, 4096>, u16 12
```

SQ_RETURNTYPE is needed once per cursor whenever variable-length columns are
present. Extended types (extendedId ≠ 0, except VARCHAR/NVARCHAR) are sent as
a remapped code followed by owner and name:

| extendedId | code sent |
|---|---|
| 1 | 43 |
| 3 | 46 |
| 4 | 47 |
| 5 | 45 |
| other | 44 |

Leaving that out for a BOOLEAN column gets an SQ_EXIT and a closed socket.

The reply is zero or more `SQ_TUPLE` records, `u16 warning, <size>, size bytes
(+pad)`, followed by EOT. A batch with no tuples means the cursor is
exhausted.

`SQ_CLOSE` (10) and `SQ_RELEASE` (11) are sent as `u16 4, u16 id, u16 op,
u16 12`. A COMMIT doesn't close an open cursor; fetching continues normally.

### SQ_DONE and SQ_INSERTDONE

DONE: `u16 warnings, u32 rowCount, u32 rowid, u32 serial`. For a SELECT the
row count only acknowledges the cursor open.

INSERTDONE (after every INSERT) is 18 bytes. The first 10 are the legacy
serial8: a `u16` sign (0, 1 or -1), the low 32 bits at [2..5] and the high
32 bits at [6..9]. The last 8 are a plain bigserial. Both read 0 unless the
statement was prepared with a generated-keys request, which the driver
doesn't send yet.

## Parameter binding

```
u16 5, u16 count, then per parameter:
  u16 type
  [ifxChar2 owner, ifxChar2 typeName]     extended types only
  u16 indicator                            0, or -1 for NULL
  u16 precision                            always present, even for NULL
  value bytes (+pad)                       non-NULL only
```

Leaving out the precision of a NULL parameter goes unnoticed when it's the
last parameter, and hangs the server otherwise. Extended types need owner
and name even when NULL.

| Type | Wire type | Precision | Value |
|---|---|---|---|
| SMALLINT | 1 | `0x0500` | 2 bytes |
| INTEGER | 2 | `0x0A00` | 4 bytes |
| BIGINT | 52 | `0x1300` | 8 bytes |
| SMALLFLOAT | 4 | 4 | IEEE 754, 4 bytes |
| FLOAT | 3 | 8 | IEEE 754, 8 bytes |
| CHAR / VARCHAR | 0 / 13 | string length | `u16 len` + bytes |
| DATE | 7 | 4 | 4-byte day count |
| DECIMAL | 5 | value's own scale | `u16 len` + exponent + mantissa |
| DATETIME | 10 | qualifier | `u16 len` + exponent + mantissa |
| INTERVAL | 14 | qualifier | `u16 len` + exponent + mantissa (unstripped) |
| BOOLEAN | 45, owner/name `informix`/`boolean` | 1 | `u32 1` + byte |
| BYTE / TEXT | 11 / 12 | 0 | 56-byte placeholder (see below) |
| BLOB / CLOB | 44, owner `informix`, name `blob`/`clob` | 72 | `u32 72` + locator |

Character precision doesn't need to match the column width. DECIMAL may use
the narrowest mantissa that holds the digits; the server rescales.

## Scalar types

How each type appears in a TUPLE.

| Type | Code | Bytes | NULL |
|---|---|---|---|
| CHAR(n) | 0 | n, space padded | first byte `00` |
| SMALLINT | 1 | 2 | `8000` |
| INTEGER, SERIAL | 2, 6 | 4 | `80000000` |
| FLOAT | 3 | 8, IEEE 754 | all `FF` |
| SMALLFLOAT | 4 | 4, IEEE 754 | all `FF` |
| DECIMAL(p,s) | 5 | 1 + ceil(p/2) | all `00` |
| DATE | 7 | 4, days since 1899-12-31 | `80000000` |
| DATETIME | 10 | 1 + ceil(digits/2) | all `00` |
| BYTE, TEXT | 11, 12 | 56-byte descriptor | see below |
| VARCHAR, NVARCHAR | 13, 16 | `u8 len` + bytes | `01 00` |
| INTERVAL | 14 | see below | all `00` |
| BOOLEAN | 41 (bind as 45) | `00 00000001 vv` | `01 00000000` |
| BLOB, CLOB | 41, extendedId 10, 11 | `00 00000048` + 72 | `01 00000000` |
| BIGINT, BIGSERIAL | 52, 53 | 8 | `8000000000000000` |

An empty VARCHAR is length 0, so it's distinct from NULL.

`encodedLength` for DECIMAL is `(precision << 8) | scale`. For DATETIME and
INTERVAL it is `(digits << 8) | qualifier`, where the qualifier byte holds a
start and end time unit: YEAR 0, MONTH 2, DAY 4, HOUR 6, MINUTE 8, SECOND 10,
FRACTION(n) 10+n.

### DECIMAL

One exponent byte, then base-100 digit pairs.

- Bit `0x80` of the exponent is set for positive values. The low 7 bits are
  `64 + e`, where `e` is the base-100 place value of the first pair.
- A negative value complements those 7 bits (`0x7F - x`) and stores the
  hundred's complement of the mantissa: 99 minus each pair, then +1 with
  carry from the right. Applying the transform again restores the original.
- Zero is `80` followed by zeros. NULL is all zeros.

| Value | DECIMAL(10,2) bytes |
|---|---|
| 12345.67 | `c3 01 17 2d 43 00` |
| 0.01 | `c0 01 00 00 00 00` |
| -99.99 | `3e 00 01 00 00 00` |
| -12345.67 | `3c 62 4c 36 21 00` |
| -0.01 | `3f 63 00 00 00 00` |
| -100 | `3d 63 00 00 00 00` |

The bind form prefixes the same bytes with a `u16` byte count.

### DATETIME

DECIMAL's layout, always positive and fixed-point. The digits are the
calendar fields in order: YEAR is 4 digits, every other field 2, FRACTION(n)
n digits padded with a zero on the right to an even count. The exponent
counts the pairs through SECOND only. Counting the fraction pairs too makes
the server reject binds with -1266.

| Value | Qualifier | Bytes |
|---|---|---|
| 2026-07-29 12:34:56 | YEAR TO SECOND (`0E0A`) | `c7 14 1a 07 1d 0c 22 38` |
| 2000-01-01 00:00:00 | YEAR TO SECOND | `c7 14 00 01 01 00 00 00` |
| 2024-06-15 13:45:52.12345 | YEAR TO FRACTION(5) (`130F`) | `c7 14 18 06 0f 0d 2d 34 0c 22 32` |

### INTERVAL

Same digit-pair layout as DECIMAL, including negative values, but
floating-point on fetch:

- `digits` = the leading field's declared width (1-9) + (end - start). For
  example, YEAR(4) TO MONTH is `0602`.
- Leading zero pairs are stripped, the exponent drops by one for each, and
  zero pairs fill the freed slots at the end. Decoding shifts the digits back
  by `(digits + 10 - end + 1) / 2 - exponent` pairs.
- If the leading width is odd, its spare digit is at the front. If FRACTION's
  digit count is odd, its spare digit is at the back. The two are
  independent, so each field's byte span is computed on its own:
  `ceil(leading / 2) + whole fields + ceil(fraction / 2)`.
- MONTH TO MONTH holds total months. A YEAR-anchored qualifier is
  `years * 12 + months`.

| Value | Qualifier | Fetched bytes |
|---|---|---|
| 47-07 | YEAR(2) TO MONTH | `c6 2f 07` |
| 3-07 | YEAR(4) TO MONTH | `c6 03 07 00` |
| 43 | MONTH(3) TO MONTH | `c5 2b 00` |
| 12 03:04:05.67890 | DAY(2) TO FRACTION(5) | `c4 0c 03 04 05 43 59 00` |

**Binding is not the inverse.** Bind values are laid out at the qualifier's
full width, with no stripping, and the exponent is always
`(digits + 10 - end + 1) / 2`. For example, 3-07 binds as `c7 00 03 07`. The
server normalizes it.

## Simple large objects (BYTE, TEXT)

The row holds a 56-byte descriptor, not the data:

| Offset | Size | Field |
|---|---|---|
| 8 | 4 | tb_start |
| 12 | 4 | tb_end |
| 16 | 4 | tb_size (content length) |
| 38 | 2 | tb_flags |

NULL is `tb_flags == 1` with every other byte zero. The rest is server state
and is returned unchanged.

**Read** (after the batch containing the row has been drained):

```
C: u16 38, 56-byte descriptor, u16 12
S: SQ_BLOB (u16 39, u16 len, bytes, pad) ... SQ_EOT
```

**Write.** The bind slot carries a placeholder descriptor: all zero except
`tb_size`. The content follows the whole bind block:

```
u16 41, u16 count of non-NULL BYTE/TEXT parameters,
then for each: SQ_BLOB chunks of up to 1024 bytes, then u16 39, u16 0
```

NULL parameters get no stream at all. Without the `SQ_BBIND` header the
server answers SQ_EXIT and disconnects.

`dbaccess` refuses BYTE/TEXT literals in an INSERT (-617). Test data has to
be bound, or loaded with `LOAD FROM`.

## Smart large objects (BLOB, CLOB)

The row holds a null flag, `u32 72` and a 72-byte locator. Reading and writing
go through *fastpath* calls to built-in routines.

### Fastpath

```
SQ_GETROUTINE  C: u16 101, u8 0, ifxChar4 signature, u16 0, u16 12
               S: u16 101, ifxChar2 database, u32 handle, u16 12
SQ_EXFPROUTINE C: u16 102, ifxChar2 database, u32 handle, u16 nargs, u16 0,
                  u16 5, u16 nargs, argument bodies, u16 12
SQ_FPROUTINE   S: u16 103, u16 count, return values, u16 12
```

Signatures must match the system catalog character for character, for
example `function informix.ifx_lo_open(blob ,integer)`. Arguments use the
SQ_BIND parameter layout. Integers have precision `0x0A00`. UDT arguments
(locator, `ifx_lo_spec`, `lvarchar`) have an *empty* owner, precision 0 and
a `u32`-length-prefixed payload. Return values have the same shape, with
new objects coming back as type 40.

### SQ_LODATA

```
LO_READ   C: u16 97, u16 0, u16 fd, u32 maxBytes, u16 32000, u16 12
          S: u16 97, u16 0, u32 total, chunks (u16 len, bytes, pad) until total, u16 12
LO_WRITE  C: u16 97, u16 2, u16 fd, u32 total, u16 32000, chunks, u16 12
          S: u16 97, u16 2, u32 written, u16 12
```

The descriptor goes out as a `u16` even though the routine returns it as an
INTEGER. Reads carry no terminator chunk. The driver writes in chunks of
30000 bytes.

### Reading

`ifx_lo_open(locator, 8 /* LO_RDWR */)` returns an fd. Then come `LO_READ`
and `ifx_lo_close(fd)`. The locator argument is the row slice without its
null flag. Don't wrap it in a second length prefix: the server answers -937.

### Creating

1. `ifx_lo_col_sbinfo(lvarchar "table.column", ifx_lo_spec template)` returns
   the column's creation spec (596 bytes). The template starts with
   `da da fe ed 00 00 00 00` and is otherwise use-default sentinels. The
   server fills in the sbspace, which makes the same template work for any
   column (checked against both an explicit `PUT ... IN` and the default
   sbspace).
2. `ifx_lo_create(spec, 8, blank 72-byte locator)` returns the new locator
   and an fd.
3. `LO_WRITE` the content, then `ifx_lo_close(fd)`.
4. Bind the locator into the INSERT with owner `informix`, unlike the empty
   owner used in fastpath calls. Writing doesn't change the locator.

Autocommit is enough for the LOB to be readable from another connection. A
rollback of the enclosing transaction also discards the row.

## Transactions

| Request | Bytes |
|---|---|
| begin | `u16 35, u16 12` |
| commit | `u16 19, u16 12` |
| rollback | `u16 20, u16 0 (savepoint), u16 12` |

All three answer `SQ_XACTSTAT` (`u16 99` + three `u16`s) then EOT, for example
`00 63 00 01 00 00 00 01 00 0c`. Without the savepoint field the server waits
for it forever.

## Errors

```
u16 13, i16 sqlcode, u16 isamcode, u32 offset, ifxChar2 message
```

The message is absent when sqlcode is -368. Sqlcode -619 is a resync marker
with a different trailer (three `u16`s, then the message); the driver reports
it as an error. The server keeps sending records after an error until EOT,
so the reader always drains to EOT.

## Informix SQL behavior the catalog functions depend on

- `systables.owner` is CHAR and space padded; `tabname` is not.
- A CASE over string literals is typed CHAR of its widest branch and padded;
  `trim()` fixes it.
- A UNION ALL of string literals is padded too, and `trim()` does *not* fix
  that. Casting to `lvarchar` avoids it, but lvarchar can't be decoded yet,
  which is why SQLGetTypeInfo uses CASE over a rank instead of UNION ALL.
- `trunc()` and `mod()` return DECIMAL, and one DECIMAL branch makes the
  whole CASE DECIMAL. The generated SQL casts integer CASEs explicitly.
- `count(*)` is DECIMAL(16,0).
- `tabid <= 99` is the system catalog. Rows with a blank `tabtype`
  (`GL_COLLATE`, `VERSION`) are internal.
- `syscolumns.coltype` carries NOT NULL as `0x100`. `collength` is packed the
  same way as DESCRIBE's `encodedLength`. `extended_id` 10 and 11 mark BLOB
  and CLOB, which share coltype 41 with BOOLEAN.
- ODBC 3 interval codes are 101-113 (`ODBCVER` 0x0380).

## Debugging a desync

Framing mistakes almost never produce errors. They produce hangs. When a
request hangs:

1. Check `onstat -g ses` and `onstat -g sql <sid>` on the server. An idle
   session with no error means the server has consumed a complete request
   and is waiting for the next one. Either a field is missing from the
   request, or the client over-read the previous reply.
2. Look for an odd-length field without its pad byte, or a u16/u32 width
   mismatch.
3. Capture the raw bytes with `IFX_SQLI_TRACE=1`, which hex-dumps every send
   and receive, or through a logging TCP relay. Compare against a working
   client's trace of the same operation within a single capture; TCP
   chunking differs between runs.

## Open questions

- The wide-framing proxy assumes bits 50, 62 and the related fetch bits
  always appear together. They do on IDS 14.10; another server could differ.
- DECIMAL precisions other than 10 and 32, and DATETIME qualifiers other than
  YEAR TO SECOND and YEAR TO FRACTION(5), follow the same rules but haven't
  each been captured.
- TLS (`onsocssl`) is implemented in the transport but hasn't been tried
  against a real SSL listener.
- `LO_WRITE` chunk size: 30000 bytes works, and the server's true limit is
  unknown.
