# Local Informix

```sh
docker compose up -d
docker exec ifxodbc_dev bash -lc 'onstat -'     # wait for "-- On-Line --"
```

IBM's developer image, IDS 14.10.FC7W1DE, pinned by digest.

| Setting | Value |
|---|---|
| Host, port | `localhost:9088` (`onsoctcp`) |
| `INFORMIXSERVER` | `informix` |
| User, password | `informix` / `in4mix` (development defaults baked into the image) |

## Quirks

- The first start builds the system databases and takes a few minutes. The
  container's health status can lag behind; `onstat -` is the reliable check.
- Informix tools are only on `PATH` in a login shell, hence `bash -lc`.
- The image can reinitialize its data directory on restart. If
  `ifxodbc_test` is gone, recreate it:

  ```sh
  docker exec ifxodbc_dev bash -lc \
    'echo "create database ifxodbc_test with buffered log;" | dbaccess sysmaster -'
  ```

- The container occasionally stops shortly after reaching On-Line, with
  `Shutdown Signal Received 15` in `docker logs`. Running
  `docker compose up -d` again brings it back.
