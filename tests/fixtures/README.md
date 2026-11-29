# Wire capture fixtures

Recorded SQLI traffic between a client and the local Docker Informix
instance, taken through a logging TCP relay. These are the ground truth the
encoders and decoders are tested against.

- `handshake_capture_ids14.10.txt`: one full session from the IBM JDBC
  client. It covers the connect handshake, database open, the two
  `SET ISOLATION` statements that client issues on its own, one `SELECT`
  through prepare/describe/execute/fetch/close, and a disconnect the server
  acknowledges. Server: IDS 14.10.FC7W1DE (`ibmcom/informix-developer-database`),
  name `informix`, database `sysmaster`, port 9088.
- `probe_db_select_and_exit.txt`: this project's `ifx_probe` doing the
  handshake, database open and an immediate `SQ_EXIT`. With no statement
  traffic in between, the server closes the socket instead of replying,
  which is why `disconnectOrderly` treats a closed connection as success.
