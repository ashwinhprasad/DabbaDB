<p align="center">
  <img src="assets/dabbadb_wide_logo.png" alt="DabbaDB" width="90%" height="400px">
</p>

# DabbaDB

A toy SQL database written in C++ from scratch.

I built it as a learning experiment after watching the [CMU Database Lectures](https://www.youtube.com/@CMUDatabaseGroup), with a lot of help from Claude. It isn't production-ready. It exists to make each layer of a database concrete and readable.

## What's inside

A stack of small layers, each with its own docs:

- **Storage**: disk manager, page directory, clock-replacement buffer pool, RAII page guards
- **Access methods**: typed schemas and rows, slotted-page heap files
- **Catalog**: a system catalog that stores its own metadata in heap tables
- **Parser, binder and planner**: SQL to a typed, name-resolved logical plan
- **Execution**: Volcano-style pull executors (`SeqScan`, `Filter`, `Project`, `Insert`, `Update`, `Delete`) with predicate pushdown into scans
- **Transactions**: pessimistic multigranularity locking (`IS/IX/S/SIX/X`), repeatable read, rollback, and a deadlock-detector skeleton
- **Server and client**: a gRPC server, an interactive SQL prompt, and a small web UI

See [docs/architecture.md](docs/architecture.md) for the full stack diagram, or start at the [docs index](docs/index.md).

## Quick start

Build and run inside the Docker dev container:

```bash
docker compose up -d
docker compose exec dev bash
```

```bash
# Install dependencies, configure and build
conan install . --output-folder=build --build=missing -s build_type=Debug
cmake -B build -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake -DCMAKE_BUILD_TYPE=Debug -G Ninja
cmake --build build

# Start the server, then connect from another terminal
./build/dabbadb serve --port 7878
./build/dabbadb connect --port 7878

# Or use the web UI at http://127.0.0.1:8080
./build/dabbadb-web --server-port 7878

# Run the tests
cd build && ctest --output-on-failure
```

## Acknowledgements

Thanks to the CMU Database Group for the lectures, and to "DATABASE SYSTEMS - The Complete Book: Jeffrey D. Ullman"
