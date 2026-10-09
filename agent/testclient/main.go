// testclient is a minimal Go program standing in for BOP's eventual usage:
// it spawns ifx-agent as a subprocess, connects to it over gRPC, and either
// runs one ad hoc query (-sql) or a bind-parameter round-trip fidelity
// check (-params-demo) against a live Informix server. It exists to prove
// the whole subprocess+gRPC mechanism end-to-end (process lifecycle, wire
// transport, sqli-layer wiring, and - for -params-demo - that a value
// bound through Param and a value read back through Cell actually agree)
// - see agent/ifx_agent.proto's file header and STATUS.md for the
// rationale.
package main

import (
	"bufio"
	"context"
	"flag"
	"fmt"
	"io"
	"log"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"time"

	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials/insecure"

	pb "ifxagent/testclient/pb"
)

// ODBC SQL_* type constants (sql.h/sqlext.h) - ifx_agent.proto's
// Cell.sql_type/Param.parameter_type share this constant space.
const (
	sqlSmallInt      = 5
	sqlInteger       = 4
	sqlBigInt        = -5
	sqlDouble        = 8
	sqlReal          = 7
	sqlVarchar       = 12
	sqlDecimal       = 3
	sqlBit           = -7
	sqlTypeDate      = 91
	sqlTypeTimestamp = 93
)

func main() {
	agentPath := flag.String("agent", "", "path to the ifx-agent binary (required)")
	host := flag.String("db-host", "127.0.0.1", "Informix server host")
	port := flag.Int("db-port", 9088, "Informix server port")
	user := flag.String("user", "informix", "Informix username")
	password := flag.String("password", "in4mix", "Informix password")
	server := flag.String("server", "informix", "INFORMIXSERVER name")
	database := flag.String("database", "sysmaster", "database to connect to")
	sqlText := flag.String("sql", "select tabid, tabname from systables where tabid <= 5", "query to run")
	paramsDemo := flag.Bool("params-demo", false,
		"run a CREATE/INSERT-with-bound-params/SELECT-back/DROP fidelity check instead of -sql")
	shutdownDemo := flag.Bool("shutdown-demo", false,
		"exercise the Shutdown RPC: race it against an in-flight ExecuteQuery and confirm the "+
			"agent process exits on its own rather than needing to be killed")
	flag.Parse()

	if *agentPath == "" {
		log.Fatal("-agent is required (path to the ifx-agent binary)")
	}

	cmd := exec.Command(*agentPath, "127.0.0.1:0")
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		log.Fatalf("stdout pipe: %v", err)
	}
	cmd.Stderr = os.Stderr
	if err := cmd.Start(); err != nil {
		log.Fatalf("start ifx-agent: %v", err)
	}
	// waited tracks whether something already consumed the process's exit
	// (runShutdownDemo does, via cmd.Wait() itself, to confirm the process
	// exits on its own) - calling cmd.Wait() a second time is an error, so
	// this deferred cleanup only does the kill-and-wait dance when nothing
	// else already reaped the process.
	waited := false
	defer func() {
		if waited {
			return
		}
		_ = cmd.Process.Kill()
		_ = cmd.Wait()
	}()

	agentPort, err := readListeningPort(stdout)
	if err != nil {
		log.Fatalf("read ifx-agent listening port: %v", err)
	}
	log.Printf("ifx-agent listening on port %d (pid %d)", agentPort, cmd.Process.Pid)

	conn, err := grpc.NewClient(fmt.Sprintf("127.0.0.1:%d", agentPort),
		grpc.WithTransportCredentials(insecure.NewCredentials()))
	if err != nil {
		log.Fatalf("dial ifx-agent: %v", err)
	}
	defer conn.Close()

	client := pb.NewIfxAgentClient(conn)
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()

	connectReq := &pb.ConnectRequest{
		Host:       *host,
		Port:       int32(*port),
		Username:   *user,
		Password:   *password,
		ServerName: *server,
		Database:   *database,
	}
	connectResp, err := client.Connect(ctx, connectReq)
	if err != nil {
		log.Fatalf("Connect RPC: %v", err)
	}
	connID := connectResp.GetConnectionId()
	log.Printf("connected: connection_id=%s server_version=%q", connID, connectResp.GetServerVersion())

	if *paramsDemo {
		if err := runParamsDemo(ctx, client, connID); err != nil {
			log.Fatalf("params-demo FAILED: %v", err)
		}
		if err := runLobDemo(ctx, client, connID); err != nil {
			log.Fatalf("lob-demo FAILED: %v", err)
		}
		if err := runTxnDemo(ctx, client, connID, connectReq); err != nil {
			log.Fatalf("txn-demo FAILED: %v", err)
		}
		if err := runFractionalTimestampDemo(ctx, client, connID); err != nil {
			log.Fatalf("fractional-timestamp-demo FAILED: %v", err)
		}
		if err := runDecimalMatrixDemo(ctx, client, connID); err != nil {
			log.Fatalf("decimal-matrix-demo FAILED: %v", err)
		}
	} else if *shutdownDemo {
		if err := runShutdownDemo(ctx, client, connID, cmd); err != nil {
			log.Fatalf("shutdown-demo FAILED: %v", err)
		}
		waited = true
		log.Println("shutdown-demo PASSED: in-flight query drained, agent exited on its own")
		return
	} else {
		columns, rows, doneRowCount, err := executeQuery(ctx, client, connID, *sqlText, nil)
		if err != nil {
			log.Fatalf("ExecuteQuery: %v", err)
		}
		fmt.Println(strings.Join(columns, "\t"))
		for _, row := range rows {
			vals := make([]string, len(row))
			for i, c := range row {
				vals[i] = cellToString(c)
			}
			fmt.Println(strings.Join(vals, "\t"))
		}
		log.Printf("done: row_count=%d (fetched %d rows)", doneRowCount, len(rows))
	}

	if _, err := client.Disconnect(ctx, &pb.DisconnectRequest{ConnectionId: connID}); err != nil {
		log.Fatalf("Disconnect RPC: %v", err)
	}
	log.Println("disconnected")
}

// executeQuery runs one ExecuteQuery RPC to completion and collects its
// three event kinds into plain return values - shared by both the ad hoc
// -sql path and runParamsDemo's CREATE/INSERT/SELECT/DROP sequence.
func executeQuery(ctx context.Context, client pb.IfxAgentClient, connID, sqlText string,
	params []*pb.Param) ([]string, [][]*pb.Cell, uint32, error) {
	stream, err := client.ExecuteQuery(ctx, &pb.ExecuteQueryRequest{ConnectionId: connID, Sql: sqlText, Params: params})
	if err != nil {
		return nil, nil, 0, err
	}
	var columns []string
	var rows [][]*pb.Cell
	var doneRowCount uint32
	for {
		event, err := stream.Recv()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, nil, 0, err
		}
		switch e := event.GetEvent().(type) {
		case *pb.QueryEvent_Columns:
			for _, c := range e.Columns.GetColumns() {
				columns = append(columns, c.GetName())
			}
		case *pb.QueryEvent_Row:
			rows = append(rows, e.Row.GetCells())
		case *pb.QueryEvent_Done:
			doneRowCount = e.Done.GetRowCount()
		}
	}
	return columns, rows, doneRowCount, nil
}

func cellToString(c *pb.Cell) string {
	if c.GetIsNull() {
		return "<NULL>"
	}
	switch v := c.GetValue().GetKind().(type) {
	case *pb.Value_TextValue:
		return v.TextValue
	case *pb.Value_BytesValue:
		return fmt.Sprintf("<%d bytes>", len(v.BytesValue))
	default:
		return ""
	}
}

func textParam(sqlType int32, text string) *pb.Param {
	return &pb.Param{ParameterType: sqlType, Value: &pb.Value{Kind: &pb.Value_TextValue{TextValue: text}}}
}

func nullParam(sqlType int32) *pb.Param {
	return &pb.Param{IsNull: true, ParameterType: sqlType}
}

// runParamsDemo proves the shared Value representation actually round-trips:
// it creates a scratch table covering INTEGER/VARCHAR/DECIMAL/DATE/
// TIMESTAMP plus a NULL, inserts one row via bound Params, reads it back,
// and checks every value against what was written - a fidelity check, not
// just a "did it compile" smoke test (see STATUS.md for why the equivalent
// check on the read-only slice caught a real Done.row_count bug that a
// mere compile-and-run pass had missed).
func runParamsDemo(ctx context.Context, client pb.IfxAgentClient, connID string) error {
	drop := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_bind_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_bind_probe", nil) // in case a prior run left it behind

	if _, _, _, err := executeQuery(ctx, client, connID,
		`create table agent_bind_probe (
			id integer, name varchar(50), amount decimal(10,2),
			born date, created_at datetime year to second, notes varchar(100),
			s smallint, big bigint, dbl float, rl smallfloat, flag boolean)`,
		nil); err != nil {
		return fmt.Errorf("create table: %w", err)
	}
	defer drop()

	// dbl/rl use binary-exact values (2.5/3.5, not e.g. 3.14) deliberately:
	// formatCellAsText's "%.17g" is guaranteed to round-trip the same
	// double/float bit pattern, but not necessarily reproduce the original
	// *text* verbatim for a value that isn't exactly representable in
	// binary - this check compares text, so it needs a value where those
	// two things coincide.
	params := []*pb.Param{
		textParam(sqlInteger, "42"),
		textParam(sqlVarchar, "hello world"),
		textParam(sqlDecimal, "123.45"),
		textParam(sqlTypeDate, "2024-06-15"),
		textParam(sqlTypeTimestamp, "2024-06-15 13:45:52"),
		nullParam(sqlVarchar),
		textParam(sqlSmallInt, "1234"),
		textParam(sqlBigInt, "5000000000"), // past int32 range - exercises SQLBIGINT specifically
		textParam(sqlDouble, "3.5"),
		textParam(sqlReal, "2.5"),
		textParam(sqlBit, "1"),
	}
	_, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_bind_probe values (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", params)
	if err != nil {
		return fmt.Errorf("insert: %w", err)
	}
	if doneRowCount != 1 {
		return fmt.Errorf("insert reported row_count=%d, want 1", doneRowCount)
	}

	_, rows, _, err := executeQuery(ctx, client, connID,
		"select id, name, amount, born, created_at, notes, s, big, dbl, rl, flag from agent_bind_probe", nil)
	if err != nil {
		return fmt.Errorf("select: %w", err)
	}
	if len(rows) != 1 {
		return fmt.Errorf("select returned %d row(s), want 1", len(rows))
	}
	row := rows[0]
	if len(row) != 11 {
		return fmt.Errorf("select returned %d column(s), want 11", len(row))
	}

	// Column 5 (notes) is the deliberate NULL, checked separately below;
	// every other column has an expected non-NULL text value, indexed by
	// its actual row position (not a contiguous 0..N run) since the NULL
	// column sits in the middle.
	type wantCol struct {
		idx  int
		text string
	}
	want := []wantCol{
		{0, "42"}, {1, "hello world"}, {2, "123.45"}, {3, "2024-06-15"}, {4, "2024-06-15 13:45:52"},
		{6, "1234"}, {7, "5000000000"}, {8, "3.5"}, {9, "2.5"}, {10, "1"},
	}
	checkRow := func(label string, r []*pb.Cell) error {
		for _, w := range want {
			if r[w.idx].GetIsNull() {
				return fmt.Errorf("%s column %d: got NULL, want %q", label, w.idx, w.text)
			}
			if got := r[w.idx].GetValue().GetTextValue(); got != w.text {
				return fmt.Errorf("%s column %d: got %q, want %q", label, w.idx, got, w.text)
			}
		}
		if !r[5].GetIsNull() {
			return fmt.Errorf("%s column 5 (notes): got %q, want NULL", label, cellToString(r[5]))
		}
		return nil
	}
	if err := checkRow("original", row); err != nil {
		return err
	}
	log.Println("params-demo: all 11 bound values round-tripped correctly " +
		"(smallint/int/bigint/double/real/text/decimal/date/timestamp/boolean/NULL)")

	// The claim that actually matters for BOP (backup reads a row, restore
	// writes it back) is that a *fetched* Cell can be echoed verbatim into
	// a Param - not just that hand-authored text matches on read. Prove
	// that specifically: build Params directly from row's Cells (no
	// re-authoring), insert a second row, and check it the same way.
	echoParams := make([]*pb.Param, len(row))
	for i, cell := range row {
		echoParams[i] = cellToParam(cell)
	}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_bind_probe values (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", echoParams); err != nil {
		return fmt.Errorf("verbatim echo insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("verbatim echo insert reported row_count=%d, want 1", doneRowCount)
	}
	_, echoRows, _, err := executeQuery(ctx, client, connID,
		"select id, name, amount, born, created_at, notes, s, big, dbl, rl, flag from agent_bind_probe where id = 42",
		nil)
	if err != nil {
		return fmt.Errorf("verbatim echo select: %w", err)
	}
	if len(echoRows) != 2 {
		return fmt.Errorf("verbatim echo select returned %d row(s), want 2 (original + echo)", len(echoRows))
	}
	for _, echoRow := range echoRows {
		if err := checkRow("verbatim echo", echoRow); err != nil {
			return err
		}
	}
	log.Println("params-demo: a fetched Cell echoed verbatim into a Param (no re-authoring) round-tripped correctly")
	return nil
}

// cellToParam builds a Param directly from a fetched Cell with no
// reinterpretation - the operation BOP's backup->restore actually performs
// (read a value, write it back), as opposed to authoring a fresh Param from
// a hand-written text literal the way textParam does.
func cellToParam(cell *pb.Cell) *pb.Param {
	return &pb.Param{IsNull: cell.GetIsNull(), ParameterType: cell.GetSqlType(), Value: cell.GetValue()}
}

// runLobDemo proves two things ExecuteQuery's bind-parameter support
// documents but runParamsDemo doesn't touch: a simple LOB (BYTE) bind+read
// round-trips real byte content (not just scalars), and a smart LOB
// (BLOB) bind target is correctly rejected as UNIMPLEMENTED rather than
// silently mis-encoded as a simple LOB (the ambiguity both share
// SQL_LONGVARBINARY as their parameter_type - see ifx_agent.proto's Value
// comment).
func runLobDemo(ctx context.Context, client pb.IfxAgentClient, connID string) error {
	const sqlLongVarBinary = -4

	dropSimple := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_lob_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_lob_probe", nil)
	if _, _, _, err := executeQuery(ctx, client, connID,
		"create table agent_lob_probe (id integer, content byte)", nil); err != nil {
		return fmt.Errorf("create simple LOB table: %w", err)
	}
	defer dropSimple()

	payload := make([]byte, 5000)
	for i := range payload {
		payload[i] = byte(i % 251)
	}
	simpleParam := &pb.Param{ParameterType: sqlLongVarBinary,
		Value: &pb.Value{Kind: &pb.Value_BytesValue{BytesValue: payload}}}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_lob_probe values (?, ?)", []*pb.Param{textParam(sqlInteger, "1"), simpleParam}); err != nil {
		return fmt.Errorf("simple LOB insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("simple LOB insert reported row_count=%d, want 1", doneRowCount)
	}

	_, rows, _, err := executeQuery(ctx, client, connID, "select content from agent_lob_probe", nil)
	if err != nil {
		return fmt.Errorf("simple LOB select: %w", err)
	}
	if len(rows) != 1 {
		return fmt.Errorf("simple LOB select returned %d row(s), want 1", len(rows))
	}
	got, ok := rows[0][0].GetValue().GetKind().(*pb.Value_BytesValue)
	if rows[0][0].GetIsNull() || !ok {
		return fmt.Errorf("simple LOB column: got is_null=%v kind=%T, want 5000 bytes",
			rows[0][0].GetIsNull(), rows[0][0].GetValue().GetKind())
	}
	if len(got.BytesValue) != len(payload) {
		return fmt.Errorf("simple LOB column: got %d bytes, want %d", len(got.BytesValue), len(payload))
	}
	for i := range payload {
		if got.BytesValue[i] != payload[i] {
			return fmt.Errorf("simple LOB column: byte %d mismatch: got %d, want %d", i, got.BytesValue[i], payload[i])
		}
	}
	log.Println("lob-demo: simple LOB (BYTE) 5000-byte bind+read round-tripped byte-exact")

	// TEXT (SQL_LONGVARCHAR) specifically: a real bug lived here until
	// caught by this exact check - fillCell reads TEXT into bytes_value,
	// but the first encodeParam only accepted bytes_value for
	// SQL_LONGVARBINARY, so a fetched TEXT Cell echoed verbatim into a
	// Param was rejected outright. Covering only BYTE above wouldn't have
	// caught it (BYTE's read/write pairing was never broken).
	dropText := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_text_lob_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_text_lob_probe", nil)
	if _, _, _, err := executeQuery(ctx, client, connID,
		"create table agent_text_lob_probe (id integer, content text)", nil); err != nil {
		return fmt.Errorf("create TEXT LOB table: %w", err)
	}
	defer dropText()

	const sqlLongVarChar = -1
	textPayload := []byte("the quick brown fox jumps over the lazy dog, repeated for length\n")
	textLobParam := &pb.Param{ParameterType: sqlLongVarChar,
		Value: &pb.Value{Kind: &pb.Value_BytesValue{BytesValue: textPayload}}}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_text_lob_probe values (?, ?)",
		[]*pb.Param{textParam(sqlInteger, "1"), textLobParam}); err != nil {
		return fmt.Errorf("TEXT LOB insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("TEXT LOB insert reported row_count=%d, want 1", doneRowCount)
	}

	_, textRows, _, err := executeQuery(ctx, client, connID, "select content from agent_text_lob_probe", nil)
	if err != nil {
		return fmt.Errorf("TEXT LOB select: %w", err)
	}
	if len(textRows) != 1 {
		return fmt.Errorf("TEXT LOB select returned %d row(s), want 1", len(textRows))
	}
	textCell := textRows[0][0]
	textGot, ok := textCell.GetValue().GetKind().(*pb.Value_BytesValue)
	if textCell.GetIsNull() || !ok || string(textGot.BytesValue) != string(textPayload) {
		return fmt.Errorf("TEXT LOB column: got %q, want %q", cellToString(textCell), textPayload)
	}
	if textCell.GetSqlType() != sqlLongVarChar {
		return fmt.Errorf("TEXT LOB column: sql_type=%d, want SQL_LONGVARCHAR(%d)", textCell.GetSqlType(), sqlLongVarChar)
	}

	// The actual regression check: echo the fetched Cell verbatim, exactly
	// as runParamsDemo does for scalars.
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_text_lob_probe values (?, ?)",
		[]*pb.Param{textParam(sqlInteger, "2"), cellToParam(textCell)}); err != nil {
		return fmt.Errorf("TEXT LOB verbatim echo insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("TEXT LOB verbatim echo insert reported row_count=%d, want 1", doneRowCount)
	}
	_, echoTextRows, _, err := executeQuery(ctx, client, connID,
		"select content from agent_text_lob_probe where id = 2", nil)
	if err != nil {
		return fmt.Errorf("TEXT LOB verbatim echo select: %w", err)
	}
	if len(echoTextRows) != 1 {
		return fmt.Errorf("TEXT LOB verbatim echo select returned %d row(s), want 1", len(echoTextRows))
	}
	echoGot, ok := echoTextRows[0][0].GetValue().GetKind().(*pb.Value_BytesValue)
	if echoTextRows[0][0].GetIsNull() || !ok || string(echoGot.BytesValue) != string(textPayload) {
		return fmt.Errorf("TEXT LOB verbatim echo: got %q, want %q", cellToString(echoTextRows[0][0]), textPayload)
	}
	log.Println("lob-demo: TEXT (SQL_LONGVARCHAR) bind+read and verbatim Cell->Param echo both round-tripped correctly")

	dropSmart := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_smart_lob_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_smart_lob_probe", nil)
	if _, _, _, err := executeQuery(ctx, client, connID,
		"create table agent_smart_lob_probe (id integer, b blob, c clob) put b in (sbspace1), c in (sbspace1)",
		nil); err != nil {
		return fmt.Errorf("create smart LOB table: %w", err)
	}
	defer dropSmart()

	// 70000 bytes specifically to exercise createSmartLob's multi-chunk
	// LO_WRITE framing (30000-byte chunks - see sqli/connection.cpp), not
	// just a single-chunk value every earlier smart-LOB test happened to
	// use before that was caught as a real gap in an earlier pass.
	blobPayload := make([]byte, 70000)
	for i := range blobPayload {
		blobPayload[i] = byte(i % 251)
	}
	clobPayload := []byte("smart LOB (CLOB) content written through ifx-agent's bind path\n")

	blobParam := &pb.Param{ParameterType: sqlLongVarBinary, Value: &pb.Value{Kind: &pb.Value_BytesValue{BytesValue: blobPayload}}}
	clobParam := &pb.Param{ParameterType: sqlLongVarChar, Value: &pb.Value{Kind: &pb.Value_BytesValue{BytesValue: clobPayload}}}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_smart_lob_probe values (?, ?, ?)",
		[]*pb.Param{textParam(sqlInteger, "1"), blobParam, clobParam}); err != nil {
		return fmt.Errorf("smart LOB insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("smart LOB insert reported row_count=%d, want 1", doneRowCount)
	}
	// A NULL smart LOB bind, in the same statement shape a real restore
	// batch would use (some rows have LOB content, some don't).
	nullBlobParam := &pb.Param{IsNull: true, ParameterType: sqlLongVarBinary}
	nullClobParam := &pb.Param{IsNull: true, ParameterType: sqlLongVarChar}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_smart_lob_probe values (?, ?, ?)",
		[]*pb.Param{textParam(sqlInteger, "2"), nullBlobParam, nullClobParam}); err != nil {
		return fmt.Errorf("smart LOB NULL insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("smart LOB NULL insert reported row_count=%d, want 1", doneRowCount)
	}

	_, smartRows, _, err := executeQuery(ctx, client, connID,
		"select b, c from agent_smart_lob_probe where id = 1", nil)
	if err != nil {
		return fmt.Errorf("smart LOB select: %w", err)
	}
	if len(smartRows) != 1 {
		return fmt.Errorf("smart LOB select returned %d row(s), want 1", len(smartRows))
	}
	blobCell, clobCell := smartRows[0][0], smartRows[0][1]
	blobGot, ok := blobCell.GetValue().GetKind().(*pb.Value_BytesValue)
	if blobCell.GetIsNull() || !ok || string(blobGot.BytesValue) != string(blobPayload) {
		return fmt.Errorf("smart LOB (BLOB) column: content mismatch (is_null=%v)", blobCell.GetIsNull())
	}
	clobGot, ok := clobCell.GetValue().GetKind().(*pb.Value_BytesValue)
	if clobCell.GetIsNull() || !ok || string(clobGot.BytesValue) != string(clobPayload) {
		return fmt.Errorf("smart LOB (CLOB) column: got %q, want %q", cellToString(clobCell), clobPayload)
	}

	_, nullSmartRows, _, err := executeQuery(ctx, client, connID,
		"select b, c from agent_smart_lob_probe where id = 2", nil)
	if err != nil {
		return fmt.Errorf("smart LOB NULL select: %w", err)
	}
	if len(nullSmartRows) != 1 || !nullSmartRows[0][0].GetIsNull() || !nullSmartRows[0][1].GetIsNull() {
		return fmt.Errorf("smart LOB NULL row: got non-NULL, want both columns NULL")
	}
	log.Println("lob-demo: smart LOB (BLOB 70000-byte multi-chunk + CLOB) bind+read round-tripped byte-exact, " +
		"NULL smart LOB bind round-tripped correctly")

	// Verbatim echo, same standard as the scalar and TEXT-LOB checks above.
	echoParams := []*pb.Param{textParam(sqlInteger, "3"), cellToParam(blobCell), cellToParam(clobCell)}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_smart_lob_probe values (?, ?, ?)", echoParams); err != nil {
		return fmt.Errorf("smart LOB verbatim echo insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("smart LOB verbatim echo insert reported row_count=%d, want 1", doneRowCount)
	}
	_, echoSmartRows, _, err := executeQuery(ctx, client, connID,
		"select b, c from agent_smart_lob_probe where id = 3", nil)
	if err != nil {
		return fmt.Errorf("smart LOB verbatim echo select: %w", err)
	}
	if len(echoSmartRows) != 1 {
		return fmt.Errorf("smart LOB verbatim echo select returned %d row(s), want 1", len(echoSmartRows))
	}
	echoBlobGot, ok := echoSmartRows[0][0].GetValue().GetKind().(*pb.Value_BytesValue)
	if echoSmartRows[0][0].GetIsNull() || !ok || string(echoBlobGot.BytesValue) != string(blobPayload) {
		return fmt.Errorf("smart LOB (BLOB) verbatim echo: content mismatch")
	}
	echoClobGot, ok := echoSmartRows[0][1].GetValue().GetKind().(*pb.Value_BytesValue)
	if echoSmartRows[0][1].GetIsNull() || !ok || string(echoClobGot.BytesValue) != string(clobPayload) {
		return fmt.Errorf("smart LOB (CLOB) verbatim echo: content mismatch")
	}
	log.Println("lob-demo: smart LOB Cell->Param verbatim echo (BLOB+CLOB) round-tripped correctly")

	// A statement shape createSmartLob's table-name recovery doesn't
	// support (not a leading "insert into <table>") must fail loudly
	// (FAILED_PRECONDITION) rather than silently mis-encode the value as
	// a simple LOB.
	_, _, _, err = executeQuery(ctx, client, connID,
		"update agent_smart_lob_probe set b = ? where id = 1", []*pb.Param{blobParam})
	if err == nil {
		return fmt.Errorf("smart LOB bind via UPDATE: expected a FAILED_PRECONDITION error, got success")
	}
	if !strings.Contains(err.Error(), "target table") {
		return fmt.Errorf("smart LOB bind via UPDATE: expected a table-name-recovery error, got: %v", err)
	}
	log.Printf("lob-demo: smart LOB bind via an unsupported statement shape (UPDATE) correctly rejected: %v", err)

	// The whole point of informix.ifx_lo_col_sbinfo (see sqli/connection.cpp's
	// createSmartLob and docs/protocol-notes.md) is that createSmartLob
	// sends one fixed, environment-independent template and lets the server
	// resolve the column's *actual* sbspace - every smart LOB check above
	// only exercises a column explicitly declared "put ... in (sbspace1)",
	// so it can't distinguish "col_sbinfo genuinely resolves per column"
	// from "sbspace1 happens to be baked into the template and nothing else
	// was ever tried." Prove the resolution is real by using a column with
	// NO put clause at all (the server's own configured default sbspace,
	// a different one - see onstat -d - from sbspace1).
	dropSmartDefault := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_smart_lob_probe2", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_smart_lob_probe2", nil)
	if _, _, _, err := executeQuery(ctx, client, connID,
		"create table agent_smart_lob_probe2 (id integer, b blob)", nil); err != nil {
		return fmt.Errorf("create default-sbspace smart LOB table: %w", err)
	}
	defer dropSmartDefault()

	defaultSbspacePayload := []byte("smart LOB content in the server's default sbspace, not sbspace1\n")
	defaultBlobParam := &pb.Param{ParameterType: sqlLongVarBinary,
		Value: &pb.Value{Kind: &pb.Value_BytesValue{BytesValue: defaultSbspacePayload}}}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_smart_lob_probe2 values (?, ?)",
		[]*pb.Param{textParam(sqlInteger, "1"), defaultBlobParam}); err != nil {
		return fmt.Errorf("default-sbspace smart LOB insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("default-sbspace smart LOB insert reported row_count=%d, want 1", doneRowCount)
	}
	_, defaultRows, _, err := executeQuery(ctx, client, connID, "select b from agent_smart_lob_probe2 where id = 1", nil)
	if err != nil {
		return fmt.Errorf("default-sbspace smart LOB select: %w", err)
	}
	if len(defaultRows) != 1 {
		return fmt.Errorf("default-sbspace smart LOB select returned %d row(s), want 1", len(defaultRows))
	}
	defaultGot, ok := defaultRows[0][0].GetValue().GetKind().(*pb.Value_BytesValue)
	if defaultRows[0][0].GetIsNull() || !ok || string(defaultGot.BytesValue) != string(defaultSbspacePayload) {
		return fmt.Errorf("default-sbspace smart LOB: content mismatch")
	}
	log.Println("lob-demo: smart LOB bind+read round-tripped correctly against a column with NO put clause " +
		"(server default sbspace, not sbspace1) - confirms ifx_lo_col_sbinfo resolves per column, " +
		"not just for the one sbspace every other check here uses")
	return nil
}

// runTxnDemo proves BeginTransaction/CommitTransaction/RollbackTransaction
// actually control visibility, not just that the RPCs return success - the
// same "test the claim, not the compile" standard as the earlier demos.
// Checking visibility from the *same* connection that ran the transaction
// wouldn't prove anything (read-your-own-writes holds even inside an open
// transaction), so this opens a second, independent connection
// (ConnectionRegistry supports more than one live connection per
// ifx-agent process - see ifx_agent.proto's Connect comment) and checks
// from there, mirroring how the ODBC driver's own SQLEndTran verification
// was done (see STATUS.md).
func runTxnDemo(ctx context.Context, client pb.IfxAgentClient, connID string, connectReq *pb.ConnectRequest) error {
	connectResp2, err := client.Connect(ctx, connectReq)
	if err != nil {
		return fmt.Errorf("second Connect: %w", err)
	}
	connID2 := connectResp2.GetConnectionId()
	defer func() { _, _ = client.Disconnect(ctx, &pb.DisconnectRequest{ConnectionId: connID2}) }()

	drop := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_txn_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_txn_probe", nil)
	if _, _, _, err := executeQuery(ctx, client, connID, "create table agent_txn_probe (id integer)", nil); err != nil {
		return fmt.Errorf("create table: %w", err)
	}
	defer drop()

	countOnConn2 := func(id int) (int, error) {
		_, rows, _, err := executeQuery(ctx, client, connID2,
			fmt.Sprintf("select id from agent_txn_probe where id = %d", id), nil)
		if err != nil {
			return 0, err
		}
		return len(rows), nil
	}

	// Two statements per transaction, not one - a single-statement
	// transaction can't distinguish "the transaction boundary works" from
	// "each ExecuteQuery's own prepare->execute->close->release teardown
	// happens to leave the transaction alone by accident." Two statements
	// is the smallest case that actually exercises the claim these RPCs
	// exist for: batching several ExecuteQuery calls into one atomic unit.

	// Rollback case: two inserts, then roll back - a second connection
	// must see neither row.
	if _, err := client.BeginTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("BeginTransaction (rollback case): %w", err)
	}
	if _, _, _, err := executeQuery(ctx, client, connID, "insert into agent_txn_probe values (1)", nil); err != nil {
		return fmt.Errorf("insert 1 before rollback: %w", err)
	}
	if _, _, _, err := executeQuery(ctx, client, connID, "insert into agent_txn_probe values (2)", nil); err != nil {
		return fmt.Errorf("insert 2 before rollback: %w", err)
	}
	if _, err := client.RollbackTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("RollbackTransaction: %w", err)
	}
	for _, id := range []int{1, 2} {
		if n, err := countOnConn2(id); err != nil {
			return fmt.Errorf("post-rollback visibility check (id=%d): %w", id, err)
		} else if n != 0 {
			return fmt.Errorf("post-rollback visibility check (id=%d): visible from a second connection, want invisible", id)
		}
	}

	// Commit case: two inserts, then commit - a second connection must
	// see both rows.
	if _, err := client.BeginTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("BeginTransaction (commit case): %w", err)
	}
	if _, _, _, err := executeQuery(ctx, client, connID, "insert into agent_txn_probe values (3)", nil); err != nil {
		return fmt.Errorf("insert 3 before commit: %w", err)
	}
	if _, _, _, err := executeQuery(ctx, client, connID, "insert into agent_txn_probe values (4)", nil); err != nil {
		return fmt.Errorf("insert 4 before commit: %w", err)
	}
	if _, err := client.CommitTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("CommitTransaction: %w", err)
	}
	for _, id := range []int{3, 4} {
		if n, err := countOnConn2(id); err != nil {
			return fmt.Errorf("post-commit visibility check (id=%d): %w", id, err)
		} else if n != 1 {
			return fmt.Errorf("post-commit visibility check (id=%d): not visible from a second connection, want visible", id)
		}
	}

	log.Println("txn-demo: a two-statement rollback made both inserts invisible and a two-statement commit made " +
		"both visible, checked from a second independent connection")

	// Transactions and smart LOB bind were built and proven in separate
	// passes - neither alone proves the composition a real DR restore
	// batch actually is (a transactional batch containing LOB columns).
	// createSmartLob fires its own fastpath ifx_lo_create/LO_WRITE
	// sequence *during bind*, on the same connection, before the
	// enclosing INSERT even runs - untested whether a later Rollback
	// actually undoes that (does the row disappear? does the smart LOB
	// itself get cleaned up, or does it survive as an orphan the same way
	// STATUS.md's autocommit-INSERT-failure gap describes?). Check the
	// row's visibility - the operationally meaningful half of that
	// question - the same way as above, from a second connection.
	dropLobTxn := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_txn_lob_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_txn_lob_probe", nil)
	if _, _, _, err := executeQuery(ctx, client, connID,
		"create table agent_txn_lob_probe (id integer, content blob) put content in (sbspace1)", nil); err != nil {
		return fmt.Errorf("create smart LOB txn table: %w", err)
	}
	defer dropLobTxn()

	const sqlLongVarBinaryTxn = -4
	lobPayload := []byte("smart LOB content bound inside an explicit transaction")
	lobParam := func() *pb.Param {
		return &pb.Param{ParameterType: sqlLongVarBinaryTxn, Value: &pb.Value{Kind: &pb.Value_BytesValue{BytesValue: lobPayload}}}
	}
	countLobOnConn2 := func(id int) (int, error) {
		_, rows, _, err := executeQuery(ctx, client, connID2,
			fmt.Sprintf("select id from agent_txn_lob_probe where id = %d", id), nil)
		if err != nil {
			return 0, err
		}
		return len(rows), nil
	}

	if _, err := client.BeginTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("BeginTransaction (smart LOB rollback case): %w", err)
	}
	if _, _, _, err := executeQuery(ctx, client, connID,
		"insert into agent_txn_lob_probe values (?, ?)", []*pb.Param{textParam(sqlInteger, "1"), lobParam()}); err != nil {
		return fmt.Errorf("smart LOB insert before rollback: %w", err)
	}
	if _, err := client.RollbackTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("RollbackTransaction (smart LOB case): %w", err)
	}
	if n, err := countLobOnConn2(1); err != nil {
		return fmt.Errorf("smart LOB post-rollback visibility check: %w", err)
	} else if n != 0 {
		return fmt.Errorf("smart LOB post-rollback visibility check: row is visible from a second connection, want invisible")
	}

	if _, err := client.BeginTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("BeginTransaction (smart LOB commit case): %w", err)
	}
	if _, _, _, err := executeQuery(ctx, client, connID,
		"insert into agent_txn_lob_probe values (?, ?)", []*pb.Param{textParam(sqlInteger, "2"), lobParam()}); err != nil {
		return fmt.Errorf("smart LOB insert before commit: %w", err)
	}
	if _, err := client.CommitTransaction(ctx, &pb.TransactionRequest{ConnectionId: connID}); err != nil {
		return fmt.Errorf("CommitTransaction (smart LOB case): %w", err)
	}
	_, contentRows, _, err := executeQuery(ctx, client, connID2, "select content from agent_txn_lob_probe where id = 2", nil)
	if err != nil {
		return fmt.Errorf("smart LOB post-commit select: %w", err)
	}
	if len(contentRows) != 1 {
		return fmt.Errorf("smart LOB post-commit visibility check: got %d row(s) from a second connection, want 1", len(contentRows))
	}
	got, ok := contentRows[0][0].GetValue().GetKind().(*pb.Value_BytesValue)
	if contentRows[0][0].GetIsNull() || !ok || string(got.BytesValue) != string(lobPayload) {
		return fmt.Errorf("smart LOB post-commit content check: mismatch")
	}

	log.Println("txn-demo: a transactional smart LOB insert was correctly invisible after rollback and visible " +
		"(byte-exact) after commit, checked from a second independent connection")
	return nil
}

// runFractionalTimestampDemo confirms fractional-second TIMESTAMP bind
// through this RPC specifically - STATUS.md flagged this as independently
// confirmed live through the ODBC surface (driver/bind_encode.cpp's
// SQL_TYPE_TIMESTAMP branch) but not yet through ifx-agent, since
// runParamsDemo's own TIMESTAMP column/value above is whole-second only
// (YEAR TO SECOND). Uses a YEAR TO FRACTION(5) column and a 5-digit
// fraction - Informix DATETIME's finest resolution - so the bound text
// should round-trip through convert.cpp's formatDatetime byte-exact, not
// just close.
func runFractionalTimestampDemo(ctx context.Context, client pb.IfxAgentClient, connID string) error {
	drop := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_frac_ts_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_frac_ts_probe", nil)

	if _, _, _, err := executeQuery(ctx, client, connID,
		"create table agent_frac_ts_probe (id integer, ts datetime year to fraction(5))", nil); err != nil {
		return fmt.Errorf("create table: %w", err)
	}
	defer drop()

	const wantText = "2024-06-15 13:45:52.12345"
	params := []*pb.Param{textParam(sqlInteger, "1"), textParam(sqlTypeTimestamp, wantText)}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_frac_ts_probe values (?, ?)", params); err != nil {
		return fmt.Errorf("insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("insert reported row_count=%d, want 1", doneRowCount)
	}

	_, rows, _, err := executeQuery(ctx, client, connID, "select ts from agent_frac_ts_probe where id = 1", nil)
	if err != nil {
		return fmt.Errorf("select: %w", err)
	}
	if len(rows) != 1 {
		return fmt.Errorf("select returned %d row(s), want 1", len(rows))
	}
	got := rows[0][0]
	if got.GetIsNull() {
		return fmt.Errorf("got NULL, want %q", wantText)
	}
	if gotText := got.GetValue().GetTextValue(); gotText != wantText {
		return fmt.Errorf("fractional TIMESTAMP bind round trip: got %q, want %q", gotText, wantText)
	}
	log.Printf("fractional-timestamp-demo: YEAR TO FRACTION(5) bind+read round-tripped exactly (%q) through ifx-agent directly", wantText)
	return nil
}

// runDecimalMatrixDemo exercises encodeDecimal/decodeDecimal (sqli/types.cpp)
// across precision/scale combinations wider than runParamsDemo's single
// DECIMAL(10,2)/"123.45" case: Informix's max DECIMAL precision (32 digits),
// a value exercising the hundreds-complement negative-encoding path at that
// width, an exact-zero at a nonzero scale (decodeDecimal's own documented
// special case - canonical zero drops the sign and uses an all-zero
// mantissa regardless of the literal's sign), and scale 0 (no fractional
// part, so no trailing "." in the expected text at all). Each literal's
// fractional digit count matches its column's declared scale exactly -
// decodeDecimal pads/truncates fracPart to the column's scale, so a
// mismatched digit count would make this test measure that truncation
// instead of proving the round trip.
func runDecimalMatrixDemo(ctx context.Context, client pb.IfxAgentClient, connID string) error {
	drop := func() { _, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_decimal_matrix_probe", nil) }
	_, _, _, _ = executeQuery(ctx, client, connID, "drop table agent_decimal_matrix_probe", nil)

	if _, _, _, err := executeQuery(ctx, client, connID,
		`create table agent_decimal_matrix_probe (
			id integer, d320 decimal(32,0), d3216 decimal(32,16), zero decimal(10,4), negwide decimal(32,16))`,
		nil); err != nil {
		return fmt.Errorf("create table: %w", err)
	}
	defer drop()

	// Built programmatically, not as hand-typed literals, so the 32-digit
	// precision/scale combinations are self-evidently the right digit
	// count rather than easy to miscount by hand.
	d320Val := strings.Repeat("9", 32)                    // decimal(32,0): 32 nines, no fraction
	d3216Val := strings.Repeat("1", 16) + "." + strings.Repeat("9", 16) // decimal(32,16): 16+16 digits
	negWideVal := "-" + strings.Repeat("8", 16) + "." + strings.Repeat("7", 16)

	params := []*pb.Param{
		textParam(sqlInteger, "1"),
		textParam(sqlDecimal, d320Val),
		textParam(sqlDecimal, d3216Val),
		textParam(sqlDecimal, "0.0000"),
		textParam(sqlDecimal, negWideVal),
	}
	if _, _, doneRowCount, err := executeQuery(ctx, client, connID,
		"insert into agent_decimal_matrix_probe values (?, ?, ?, ?, ?)", params); err != nil {
		return fmt.Errorf("insert: %w", err)
	} else if doneRowCount != 1 {
		return fmt.Errorf("insert reported row_count=%d, want 1", doneRowCount)
	}

	_, rowsGot, _, err := executeQuery(ctx, client, connID,
		"select d320, d3216, zero, negwide from agent_decimal_matrix_probe where id = 1", nil)
	if err != nil {
		return fmt.Errorf("select: %w", err)
	}
	if len(rowsGot) != 1 {
		return fmt.Errorf("select returned %d row(s), want 1", len(rowsGot))
	}
	want := []string{d320Val, d3216Val, "0.0000", negWideVal}
	got := rowsGot[0]
	for i, w := range want {
		if got[i].GetIsNull() {
			return fmt.Errorf("column %d: got NULL, want %q", i, w)
		}
		if g := got[i].GetValue().GetTextValue(); g != w {
			return fmt.Errorf("column %d: got %q, want %q", i, g, w)
		}
	}
	log.Println("decimal-matrix-demo: DECIMAL(32,0) all-nines, DECIMAL(32,16) at max precision+scale, " +
		"an exact zero at scale 4, and a wide negative value (hundreds-complement path) all round-tripped exactly")
	return nil
}

// runShutdownDemo proves two things about the Shutdown RPC that a trivial
// "call it and check the process exits" test wouldn't: (1) an in-flight
// ExecuteQuery racing a concurrent Shutdown call is drained to completion,
// not cut off mid-stream (the whole point of a graceful shutdown RPC over
// a spawning parent just killing the process), and (2) the agent process
// actually exits on its own afterward, so a real caller (BOP) never needs
// to fall back to a kill.
func runShutdownDemo(ctx context.Context, client pb.IfxAgentClient, connID string, cmd *exec.Cmd) error {
	stream, err := client.ExecuteQuery(ctx, &pb.ExecuteQueryRequest{
		ConnectionId: connID,
		Sql:          "select tabid, tabname from systables",
	})
	if err != nil {
		return fmt.Errorf("start in-flight ExecuteQuery: %w", err)
	}
	// Receive the first event (column metadata) so Shutdown is raced
	// against a query that has genuinely started, not one still sitting
	// in a client-side send buffer.
	if _, err := stream.Recv(); err != nil {
		return fmt.Errorf("receive columns before racing Shutdown: %w", err)
	}

	shutdownErrCh := make(chan error, 1)
	go func() {
		_, err := client.Shutdown(ctx, &pb.ShutdownRequest{})
		shutdownErrCh <- err
	}()

	rowCount := 0
	for {
		_, err := stream.Recv()
		if err == io.EOF {
			break
		}
		if err != nil {
			return fmt.Errorf("in-flight ExecuteQuery was cut short by a concurrent Shutdown "+
				"(expected it to drain cleanly): %w", err)
		}
		rowCount++
	}
	if rowCount == 0 {
		return fmt.Errorf("in-flight query produced no rows - too weak a race to prove anything")
	}
	log.Printf("shutdown-demo: in-flight ExecuteQuery drained %d row(s) to a clean EOF despite a concurrent Shutdown", rowCount)

	if err := <-shutdownErrCh; err != nil {
		return fmt.Errorf("Shutdown RPC: %w", err)
	}

	// grpc::Server::Shutdown() has already returned inside the agent
	// process by the time our RPC completed, so main()'s server->Wait()
	// should unblock and the process should exit on its own - no kill
	// needed. Give it a few seconds, not cmd.Wait() with no bound, so a
	// regression (Shutdown wired up but main() never actually exits)
	// fails this check instead of hanging the test client forever.
	exitErrCh := make(chan error, 1)
	go func() { exitErrCh <- cmd.Wait() }()
	select {
	case err := <-exitErrCh:
		if err != nil {
			return fmt.Errorf("ifx-agent exited with an error after Shutdown: %w", err)
		}
		log.Println("shutdown-demo: ifx-agent process exited on its own after Shutdown, no kill needed")
		return nil
	case <-time.After(5 * time.Second):
		_ = cmd.Process.Kill()
		return fmt.Errorf("ifx-agent did not exit within 5s of a successful Shutdown RPC")
	}
}

// readListeningPort reads ifx-agent's required first stdout line,
// "LISTENING <port>", and returns the port. See agent/server_main.cpp's
// doc comment on why this is how the port is discovered.
func readListeningPort(r io.Reader) (int, error) {
	scanner := bufio.NewScanner(r)
	if !scanner.Scan() {
		if err := scanner.Err(); err != nil {
			return 0, err
		}
		return 0, fmt.Errorf("ifx-agent closed stdout before printing a listening port")
	}
	line := scanner.Text()
	const prefix = "LISTENING "
	if !strings.HasPrefix(line, prefix) {
		return 0, fmt.Errorf("unexpected first line from ifx-agent: %q", line)
	}
	return strconv.Atoi(strings.TrimPrefix(line, prefix))
}
