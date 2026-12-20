# Server and client

`dabbadb` is one binary with two modes: `serve` puts a database behind a gRPC port, and
`connect` is a SQL prompt (REPL) that talks to it.

```bash
# terminal 1
./build/dabbadb serve --port 7878 --data-dir ./dabbadb-data

# terminal 2
./build/dabbadb connect --port 7878
```

```
DabbaDB 0.1 at 127.0.0.1:7878
Type \? for help, \q to quit. End a statement with ';'.
dabbadb> CREATE TABLE t (id INT, name VARCHAR(10));
CREATE TABLE (1.15 ms)
dabbadb> INSERT INTO t VALUES (1, 'Alice'), (2, 'Bob');
INSERT 2 (0.63 ms)
dabbadb> SELECT * FROM t;
 id | name
----+-------
  1 | Alice
  2 | Bob
(2 rows) (0.47 ms)
```

## Commands

```
dabbadb serve   [--host HOST] [--port PORT] [--data-dir DIR]
dabbadb connect [--host HOST] [--port PORT] [-c SQL]
```

| Option | Default | |
|---|---|---|
| `--host` | `127.0.0.1` | Address to listen on / connect to. Use `0.0.0.0` to accept other machines (there is no authentication or encryption, so only on a network you trust). |
| `--port` | `7878` | For `serve`, `0` picks a free port and prints it. |
| `--data-dir` | `./dabbadb-data` | `serve` only. Created if missing; reopened if it holds a database. |
| `-c SQL` | | `connect` only: run the statement(s) and exit. |

`serve` runs until Ctrl-C (or SIGTERM), then stops accepting calls, lets running ones
finish, flushes the database and exits. A second `serve` on the same data directory is
refused (`dabbadb.lock`), and so is one on a port that is already taken.

## The prompt

- A statement ends with `;` and may span lines; the prompt changes to `     ...>` while
  one is unfinished. A `;` inside a string, quoted identifier or comment does not end it.
- Several statements on one line run in order.
- Ctrl-C abandons the statement being typed. Ctrl-D or `\q` leaves.
- Line editing and history (`~/.dabbadb_history`) need GNU readline; without it the
  prompt still works, as plain lines.
- Errors point at the problem:

  ```
  Error (parse): expected 'FROM' but found 'FORM'
  LINE 1: SELECT * FORM t;
                   ^
  ```

| Command | |
|---|---|
| `\dt` | list tables |
| `\d TABLE` | describe a table |
| `\?` | help |
| `\q` | quit |

### Scripts

Piped input and `-c` run non-interactively: no banner or prompt, and the exit status is
`0` if every statement succeeded, `1` at the first that did not (later ones are not run).

```bash
./build/dabbadb connect -c "SELECT * FROM t"
./build/dabbadb connect < setup.sql
```

## Web UI: `dabbadb-web`

`dabbadb-web` is a third program: a web UI for a server that is **already running**. It
connects to `dabbadb serve` over gRPC, like `connect` does, and serves two pages over
HTTP. (It is not the [playground](playground.md), which builds query plans and runs the
engine itself, without a server.)

```bash
# terminal 1
./build/dabbadb serve --port 7878 --data-dir ./dabbadb-data

# terminal 2
./build/dabbadb-web --server-port 7878        # then open http://127.0.0.1:8080
```

```
dabbadb-web [--host HOST] [--port PORT] [--server-host HOST] [--server-port PORT]
```

| Option | Default | |
|---|---|---|
| `--host` | `127.0.0.1` | Address the web UI listens on. |
| `--port` | `8080` | Port the web UI listens on. |
| `--server-host` | `127.0.0.1` | Where `dabbadb serve` is. |
| `--server-port` | `7878` | Its port. |

It refuses to start if it cannot reach the server. Once running it keeps working if the
server restarts: the page shows a red "not reachable" banner while it is down and
recovers by itself. There is no authentication, so anyone who can open the page can run
any SQL: leave `--host` on `127.0.0.1` unless the network is trusted.

**Query page.** Type SQL and press **Run** (Ctrl/Cmd+Enter). A buffer may hold several
statements; they run in order and stop at the first error, as with `connect -c`, and each
has its own result tab. A result is a table with the column types, row count and server
time; a result cut off at 5000 rows says so. An error shows the stage, the code and the
message, with a caret under the line and column when the server knows them. The sidebar
lists the tables (click one to insert `SELECT * FROM ...`) and the statements you ran
(kept in the browser, not on the server).

**Catalog page.** The system catalog, read from the server:

- **Tables**: every table's id, name, backing file and columns, plus the two system
  tables, marked `system`. "Browse rows" opens the query page on `SELECT * FROM <table>`.
- **dabbadb_tables** and **dabbadb_columns**: those two catalog tables (see
  [catalog/system-catalog.md](catalog/system-catalog.md)): their own definition and
  the rows they hold, one per table and one per column. The rows are rebuilt from the
  catalog listing, and `column_type` is shown by name where the catalog stores a number.

The system tables are reported by the server apart from the registered ones: they are
not themselves rows of `dabbadb_tables` (`bootstrap()` creates them directly).

### The HTTP API

The page is a client of this JSON API, and so can a script be. Cell values are always
strings, so a `BIGINT` is never rounded by JSON.

| Endpoint | |
|---|---|
| `GET /api/health` | `{"connected", "server", "server_version"}`; always 200. |
| `POST /api/execute` `{"sql": "...", "transaction_id": "..."}` | `{"outcomes": [{"sql", "result"} or {"sql", "error"}]}`. A statement that fails is an outcome with 200, and ends the run. 400 for a malformed request, 502 if the database server cannot be reached (any outcomes already done are kept in the body). `transaction_id` is optional and a decimal string; the reply carries the id still open afterwards (`"0"` for none). See [transactions](transactions.md). |
| `GET /api/catalog[?transaction_id=...]` | `{"tables": [...], "system_tables": [...]}`, each `{"table_id", "name", "file_name", "columns": [...]}`. |

The UI (`src/web/assets`, plain HTML, CSS and JavaScript with no build step) is compiled
into the binary, so `dabbadb-web` is one file and needs nothing at run time.

## Design

```
 dabbadb connect                                    dabbadb serve
┌───────────────────────┐                      ┌────────────────────────┐
│ Repl  (src/client)    │                      │ Service (src/server)   │
│  LineSource, splitter │   gRPC / protobuf    │  proto <-> db types    │
│  render               │ ───────────────────► │                        │
│ Client                │  proto/dabbadb.proto │ Database (src/database)│
└───────────────────────┘                      │  parse → bind → plan → │
                                               │  optimise → execute    │
                                               └────────────────────────┘
```

| Directory | What |
|---|---|
| `proto/dabbadb.proto` | The wire protocol: `Ping`, `Execute`, `ListTables` (tables, with where the catalog keeps them, and the catalog's own tables). |
| `src/database` | `db::Database`: one open database and the whole SQL pipeline. No networking, always built. |
| `src/rpc` | Code generated from the proto, as the `dabbadb_proto` library. |
| `src/server` | `server::Server`: the gRPC service over a `Database`. |
| `src/client` | `client::Client` (the stub), `render` (tables, errors), `statement_splitter`, `LineSource` (readline), `Repl`. `client_core` is the part that needs neither network nor terminal. |
| `src/web` | `dabbadb-web`: `web::Api` (the JSON endpoints over a `client::Client`), the HTTP routes, and the embedded UI in `assets/`. `web_core` is everything but `main()`. |

**One statement at a time.** `Database::execute` holds a lock for the whole statement.
This is required, not a shortcut: only one `ExecutionContext` may exist per database and
it is not thread-safe (see [execution/executors.md](execution/executors.md)), and there
are no transactions. Any number of clients may connect; their statements are queued.

**Statement errors are data.** A statement that fails (bad SQL, unknown table, ...) comes
back as `ExecuteResponse.error` with a stage (`parse`, `bind`, `plan`, `execute`,
`internal`), a code such as `TableNotFound`, a message and, when known, the line and
column. A gRPC error status therefore always means a transport problem.

**Durability.** Every statement that changes data flushes the buffer pool before the
reply is sent.

**Limits.** A SELECT returns at most 5000 rows (`Database::Options::max_result_rows`);
the reply says how many there were, and the prompt notes it. The reply is not streamed.
There is no NULL, so a value always has a type.

## Building

The server and client need protobuf and gRPC. The dev image installs them from apt
(`libgrpc++-dev`, `libprotobuf-dev`, `protobuf-compiler-grpc`, plus `libreadline-dev` for
line editing). Outside the image:

```bash
sudo apt install libgrpc++-dev libprotobuf-dev protobuf-compiler-grpc libreadline-dev pkg-config
```

`-DDABBADB_BUILD_SERVER=OFF` builds the engine without them (`dabbadb` is then a stub).
The playground image does this.

`dabbadb-web` also needs cpp-httplib and nlohmann_json (`libcpp-httplib-dev` and
`nlohmann-json3-dev` in the dev image). Without them CMake says so and skips it; the rest
still builds. `-DDABBADB_BUILD_WEB=OFF` skips it on purpose. (Conan's `cpp-httplib` and
`nlohmann_json`, as the playground uses them, work too.)

## Tests

| Binary | Covers |
|---|---|
| `database_test` | `Database`: results, errors and positions, truncation, reopen, directory lock, concurrent callers |
| `client_render_test` | table / error / result formatting |
| `client_splitter_test` | cutting input into statements |
| `server_client_test` | a real server on a free port, a real client, and the REPL on scripted input |
| `web_api_test` | the JSON API against a real server (results, script stop-on-error, error positions, catalog and system tables, a lost server), and the HTTP routes over a real socket |

Not tested automatically: readline itself (history, Ctrl-C at the prompt), the
`dabbadb` and `dabbadb-web` argument parsing, and the JavaScript of the web UI.
