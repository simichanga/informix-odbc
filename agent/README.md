# ifx-agent

A gRPC server that exposes the `sqli/` protocol layer to programs that can't
or don't want to load an ODBC driver. It was built for
[BOP](https://github.com/simichanga/backup-orchestration-platform), a Go
backup orchestrator. BOP runs the agent as a subprocess, which keeps BOP free
of cgo and C++ toolchains, and means a driver crash takes down only the
agent.

The contract is [`ifx_agent.proto`](ifx_agent.proto): connections,
streaming query results, transactions and a graceful shutdown. Values travel
in one representation for both reads and writes, so a fetched cell can be
bound straight back as a parameter. That makes a backup/restore round trip
lossless without the caller understanding Informix types.

## Building

Linux only. You need `libgrpc++-dev`, `libprotobuf-dev`, `protobuf-compiler`,
`protobuf-compiler-grpc` and `pkg-config`.

```sh
cmake --preset dev -DIFX_BUILD_AGENT=ON
cmake --build --preset dev --target ifx-agent
```

## Running

```sh
./build/dev/agent/ifx-agent [address]     # default 127.0.0.1:0
```

The first line on stdout is `LISTENING <port>`, which tells a parent
process that asked for port 0 where to connect. The agent has no TLS or
authentication of its own; bind it to loopback and let the parent own the
channel.

## End-to-end checks

`testclient/` is a small Go program that spawns the agent and runs checks
against a live server. It checks value fidelity for every scalar type, LOB
round trips (BYTE, TEXT, BLOB, CLOB, multi-chunk, NULL), cells echoed back
as parameters, sbspace resolution, transaction visibility from a second
connection, DECIMAL at 32 digits, FRACTION(5) timestamps, and a shutdown
while a query is running.

```sh
go install google.golang.org/protobuf/cmd/protoc-gen-go@v1.36.6
go install google.golang.org/grpc/cmd/protoc-gen-go-grpc@v1.5.1

cd agent/testclient
mkdir -p pb
protoc --go_out=pb --go_opt=paths=source_relative \
       --go-grpc_out=pb --go-grpc_opt=paths=source_relative \
       -I .. ../ifx_agent.proto
go build -o testclient .

./testclient -agent ../../build/dev/agent/ifx-agent -database ifxodbc_test -params-demo
./testclient -agent ../../build/dev/agent/ifx-agent -shutdown-demo
./testclient -agent ../../build/dev/agent/ifx-agent -sql "select first 5 tabname from systables"
```

The generated `pb/` directory is not committed.
