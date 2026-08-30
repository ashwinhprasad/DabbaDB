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

Expected output: `100% tests passed, 0 tests failed out of 41`

## Running a single test suite

Each suite has its own binary under `build/tests/`:

| Suite | Binary |
|---|---|
| DiskManager | `build/tests/disk_manager_test` |
| PageDirectory | `build/tests/page_directory_test` |
| PageGuard | `build/tests/page_guard_test` |
| BufferPoolManager | `build/tests/buffer_pool_manager_test` |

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