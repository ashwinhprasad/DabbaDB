See [docs/architecture.md](docs/architecture.md) for how the storage engine is
organized, and [docs/storage](docs/storage/README.md) for a per-module deep
dive.

## QuickStart

1. Build the image, container  and exec into the container

```bash
docker compose up -d
docker compose exec dev bash
```

2. Install dependencies, build the project and run the application and run the tests

```bash
# 1. Install dependencies with Conan
conan install . --output-folder=build --build=missing -s build_type=Debug

# 2. Configure with CMake (using the toolchain Conan generated)
cmake -B build \
    -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Debug \
    -G Ninja

# 3. Build
cmake --build build

# 4. Run the server, then connect to it from another terminal
./build/dabbadb serve --port 7878
./build/dabbadb connect --port 7878
./build/dabbadb-web --server-port 7878      # or a web UI: http://127.0.0.1:8080

# 5. Run all tests
cd build && ctest --output-on-failure
```

## Server and SQL prompt

`dabbadb serve` hosts a database on a localhost port over gRPC and `dabbadb connect` is
an interactive SQL prompt for it. `dabbadb-web` is a web UI (a query page and a system
catalog page) for a server that is already running. See
[docs/server-and-client.md](docs/server-and-client.md).

## Playground (optional)

A web UI for building query plans by drag and drop and running them against the
engine. It does not start with the dev container; see
[docs/playground.md](docs/playground.md).

```bash
docker compose --profile playground up --build   # then open http://localhost:5173
```
