# Running Tests

All commands below are run **inside the dev container**. Start it from the host first if it is not already running:

```bash
docker compose up -d
docker compose exec dev bash
```

---

## Running all tests

```bash
cd build && ctest --output-on-failure
```

Expected output: `100% tests passed, 0 tests failed out of 232` (as of this
writing). `gtest_discover_tests` registers every GoogleTest case with CTest
individually, which is why the count is in the hundreds rather than one per
binary. For the current number:

```bash
cd build && ctest -N | tail -1
```

## Running a single test suite

Each suite has its own binary under `build/tests/`:

| Layer | Suite | Binary | Source |
|---|---|---|---|
| Storage | DiskManager | `build/tests/disk_manager_test` | `tests/storage/disk_manager_test.cpp` |
| Storage | PageDirectory | `build/tests/page_directory_test` | `tests/storage/page_directory_test.cpp` |
| Storage | PageGuard | `build/tests/page_guard_test` | `tests/storage/page_guard_test.cpp` |
| Storage | BufferPoolManager | `build/tests/buffer_pool_manager_test` | `tests/storage/buffer_pool_manager_test.cpp` |
| Access method | Schema & Row | `build/tests/schema_test` | `tests/access_method/schema_test.cpp` |
| Access method | TableHeap | `build/tests/table_heap_test` | `tests/access_method/table_heap_test.cpp` |
| Catalog | SystemCatalog | `build/tests/system_catalog_test` | `tests/catalog/system_catalog_test.cpp` |
| Execution | Expressions | `build/tests/expression_test` | `tests/execution/expression_test.cpp` |
| Execution | Executors | `build/tests/executor_test` | `tests/execution/executor_test.cpp` |

Run a binary directly to see verbose output:

```bash
./build/tests/buffer_pool_manager_test
```

## Filtering to a specific test

Pass `--gtest_filter` to the binary:

```bash
./build/tests/buffer_pool_manager_test --gtest_filter='BufferPoolManagerTest.ClockGivesSecondChance'
```

Wildcards work too:

```bash
./build/tests/buffer_pool_manager_test --gtest_filter='*Eviction*'
```

## Rebuilding after a code change

```bash
cmake --build build
cd build && ctest --output-on-failure
```

Ninja only recompiles translation units that changed.

## Sanitizers

The buffer pool is concurrent, so the suite is worth running under ThreadSanitizer
periodically. Configure a separate build directory for it:

```bash
cmake -B build-tsan -G Ninja -DDABBADB_SANITIZE_THREAD=ON \
      -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake
cmake --build build-tsan
cd build-tsan && ctest --output-on-failure
```

An AddressSanitizer run is worth it too, particularly for the execution suite:
`TableIterator` holds a raw `const Schema*` into its `TableHeap`, so a lifetime
mistake there is invisible without ASan until a scan crosses onto a second page
(see [execution/executors.md](execution/executors.md#seqscanexecutor)).