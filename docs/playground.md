# Playground

A web UI for exercising DabbaDB's modules. It is **optional**: a plain
`docker compose up` does not start it. Today it has one page, the **Query Executor**.

## Running it

From the host, nothing but Docker is needed:

```bash
docker compose --profile playground up --build     # UI on http://localhost:5173
docker compose stop playground-backend playground-frontend   # stop just the playground (data is kept)
```

| Service | What | Port |
|---|---|---|
| `playground-backend` | C++ HTTP server over the real engine | 8080 |
| `playground-frontend` | Vite dev server (React + TypeScript), proxies `/api` to the backend | 5173 |

The database lives in the `playground-data` volume and survives restarts. The UI's
**Reset database** button wipes it; so does removing the volume. The frontend's
`node_modules` lives in the `playground-node-modules` volume, not on the host, and
the source is bind-mounted so edits hot-reload.

## Query Executor page

Build a plan by dragging operators onto the canvas and wiring them: an edge runs from
a producer to its consumer. Join nodes have two inputs, `L` and `R`.

- **Operators:** Seq Scan, Filter, Project, Nested Loop Join, Insert, Update, Delete
  and Create Table, i.e. every plan node in `src/execution`.
- **Tables:** the left panel lists the catalog's tables. Click one to preview its rows
  (a generated Seq Scan plan); drag it onto the canvas to scan it.
- **Expressions:** Filter, Project, Join and Update take an expression tree, built in
  the inspector by picking an operator and filling its slots. Column dropdowns show
  the columns of the connected input.
- **Live checking:** the plan is validated as you edit. Each node shows its output
  columns, or the engine's error, in red.
- **Execute** runs the plan and shows the output rows and timing.

Everything the page does goes through a plan, including table creation
(`CreateTablePlanNode`); the only non-plan call is reading the table list from the
catalog.

### Rules the UI enforces

These come from the engine, not the UI:

- The plan must have exactly one output (one node with nothing downstream).
- A node's output can feed only one parent; executors own their children. For a
  self-join, use two scans, and rename one side's columns with a Project.
- Update and Delete need a Seq Scan of their table (optionally through a Filter) as
  input. A Project or Join below them is rejected.
- Insert takes literal rows, or one connected input for `INSERT ... SELECT`.
- INT64 values are sent as strings so they survive JSON.

## HTTP API

| Endpoint | Purpose |
|---|---|
| `GET /api/health` | Liveness, and whether the database opened. |
| `GET /api/catalog/tables` | Tables and columns. |
| `POST /api/executor/validate` | Build a plan without running it; returns per-node schemas and errors. |
| `POST /api/executor/execute` | Build and run a plan; returns columns, rows, timing. |
| `POST /api/admin/reset` | Wipe and re-bootstrap the database. |

The plan wire format is documented in
[plan_builder.h](/playground/backend/src/plan_builder.h).

## Layout

```
playground/
  backend/    C++ server (cpp-httplib, nlohmann_json); built only with
              -DDABBADB_BUILD_PLAYGROUND=ON
  frontend/   React + TypeScript + Vite; pages/ holds one file per module
docker/playground-*.Dockerfile
```

The backend holds one `ExecutionContext` and serializes requests on a mutex, since
the engine allows only one per database. To add a page for another module, add a page
component under `frontend/src/pages` and a route group under `/api/<module>/`.
