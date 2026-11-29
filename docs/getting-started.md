# Getting started

## Requirements

- Clang 21 or newer (the code uses C++26), CMake 3.28+, Ninja
- Linux: `unixodbc`, `unixodbc-dev`, `odbcinst`, `libssl-dev`
- Windows: Visual Studio Build Tools, which provide the Windows SDK ODBC
  headers and the MSVC STL
- Docker, for a local Informix server
- For `ifx-agent`: `libgrpc++-dev`, `libprotobuf-dev`, `protobuf-compiler-grpc`,
  `pkg-config`

## A local Informix server

```sh
docker compose -f docker/docker-compose.yml up -d
docker exec ifxodbc_dev bash -lc 'onstat -'     # wait for "On-Line"
```

The first start takes a few minutes. The server listens on `localhost:9088`
with server name `informix`, user `informix` and password `in4mix` (the
image's development defaults). The integration tests use a database of their
own:

```sh
docker exec ifxodbc_dev bash -lc \
  'echo "create database ifxodbc_test with buffered log;" | dbaccess sysmaster -'
```

See [`docker/README.md`](../docker/README.md) for the image's quirks.

## Building

| Preset | Purpose |
|---|---|
| `dev` | RelWithDebInfo, unit tests |
| `debug` | Debug build |
| `sanitize` | Debug build with AddressSanitizer and UBSan |
| `integration` | Adds the live-server tests and `ifx-agent` (Linux) |
| `ci` | `dev` with warnings as errors |
| `release` | Release build, no tests |

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

The driver is `build/dev/driver/libifxodbc.so` (or `ifxodbc.dll`).

If Clang on Linux picks a GCC installation without C++ headers, point it at
one that has them:

```sh
CXXFLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/14 cmake --preset dev
```

## Connecting

No installation is needed to try it: give unixODBC the library path.

```sh
isql -v -k "DRIVER=$PWD/build/dev/driver/libifxodbc.so;HOST=127.0.0.1;SERVICE=9088;\
SERVER=informix;UID=informix;PWD=in4mix;DATABASE=sysmaster"
```

| Keyword | Meaning | Default |
|---|---|---|
| `HOST` | server host | required |
| `SERVICE` or `PORT` | `onsoctcp` port | required |
| `SERVER` | `INFORMIXSERVER` name | `informix` |
| `DATABASE` or `DB` | database to open | none |
| `UID` or `USER` | user | |
| `PWD` or `PASSWORD` | password | |

Values may be braced (`PWD={p;a=ss}`), and `}}` inside braces is a literal
`}`.

## Installing and registering

```sh
cmake --preset release
cmake --build --preset release
sudo cmake --install build/release                  # /usr/local by default
sudo odbcinst -i -d -f /usr/local/share/informix-odbc/odbcinst.ini
```

After that the driver can be referred to by name:

```sh
isql -v -k "DRIVER={Informix ODBC (ifxodbc)};HOST=...;SERVICE=9088;..."
```

and used from Python:

```python
import pyodbc
conn = pyodbc.connect("DRIVER={Informix ODBC (ifxodbc)};HOST=db;SERVICE=9088;"
                      "SERVER=informix;UID=app;PWD=secret;DATABASE=stores")
conn.setencoding(encoding="utf-8")    # the driver has no wide-character API yet
for row in conn.execute("select first 5 tabname from systables"):
    print(row.tabname)
```

## Running every test

```sh
cmake --preset integration
cmake --build --preset integration
ctest --preset integration                           # unit and live-server tests

./build/integration/tools/odbc_dm_probe/odbc_dm_probe \
  "$PWD/build/integration/driver/libifxodbc.so" 127.0.0.1 9088 informix in4mix informix ifxodbc_test
```

The integration tests read `IFX_HOST`, `IFX_PORT`, `IFX_USER`,
`IFX_PASSWORD`, `IFX_SERVER` and `IFX_DATABASE`, and default to the Docker
server. `ifx-agent`'s end-to-end checks are described in
[`agent/README.md`](../agent/README.md).

## Protocol-level probing

`ifx_probe` connects without ODBC and prints decoded rows, which is the
quickest way to see what the server sends:

```sh
./build/dev/tools/ifx_probe/ifx_probe 127.0.0.1 9088 informix in4mix informix sysmaster \
  "select tabid, tabname from systables where tabid <= 3"
```

Set `IFX_SQLI_TRACE=1` to hex-dump every packet.

## Windows

The DLL builds and its unit tests pass on Windows. The Windows Driver
Manager only loads drivers registered in the registry, and the driver
doesn't register itself yet, so for now ODBC use on Windows goes through
WSL2 and unixODBC.
