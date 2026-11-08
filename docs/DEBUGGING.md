# Debugging

This guide covers two independent debugging features:

1. **GDB via VSCode** — set breakpoints and step through test binaries interactively.
2. **`DLOG` debug logging** — lightweight runtime log statements, off by default.

---

## Prerequisites

### Rebuild the container image

`gdb` has been added to the Dockerfile. Rebuild once so it is available inside the container:

```bash
docker compose build
docker compose up -d
```

---

## GDB via VSCode (Dev Containers)

### Required VSCode extensions

- **C/C++** (`ms-vscode.cpptools`) — provides the `cppdbg` debug adapter that drives GDB.
- **Dev Containers** (`ms-vscode-remote.remote-containers`) — lets VSCode attach to the running Docker container.

### Connect VSCode to the container

1. Start the container: `docker compose up -d`
2. Open the Command Palette (`Ctrl+Shift+P`) → **Dev Containers: Attach to Running Container…**
3. Select the `dabbadb-dev-1` container.
4. VSCode opens a new window rooted at `/workspace` inside the container.

### Create `.vscode/launch.json`

The `.vscode/` directory is owned by root (it was first created inside the container). Run the following **once** from inside the container to write the launch config:

```bash
docker compose exec dev bash
```

Then inside the container:

```bash
cat > /workspace/.vscode/launch.json << 'EOF'
{
    "version": "0.2.0",
    "configurations": [
        {
            "name": "Debug: disk_manager_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/disk_manager_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: page_directory_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/page_directory_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: page_guard_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/page_guard_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: buffer_pool_manager_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/buffer_pool_manager_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: schema_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/schema_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: table_heap_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/table_heap_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: system_catalog_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/system_catalog_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: expression_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/expression_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: executor_test",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/tests/executor_test",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        },
        {
            "name": "Debug: dabbadb (main)",
            "type": "cppdbg",
            "request": "launch",
            "program": "${workspaceFolder}/build/dabbadb",
            "args": [],
            "stopAtEntry": false,
            "cwd": "${workspaceFolder}",
            "environment": [],
            "externalConsole": false,
            "MIMode": "gdb",
            "miDebuggerPath": "/usr/bin/gdb",
            "setupCommands": [
                { "text": "-enable-pretty-printing", "ignoreFailures": true }
            ],
            "preLaunchTask": "cmake-build"
        }
    ]
}
EOF
```

### Create `.vscode/tasks.json`

Also from inside the container, create the build task that `preLaunchTask` refers to:

```bash
cat > /workspace/.vscode/tasks.json << 'EOF'
{
    "version": "2.0.0",
    "tasks": [
        {
            "label": "cmake-build",
            "type": "shell",
            "command": "cmake --build /workspace/build",
            "group": { "kind": "build", "isDefault": true },
            "presentation": {
                "reveal": "silent",
                "panel": "shared"
            },
            "problemMatcher": "$gcc"
        }
    ]
}
EOF
```

### Start a debug session

1. Open the **Run and Debug** panel (`Ctrl+Shift+D`).
2. Pick a configuration from the dropdown, e.g. **Debug: buffer_pool_manager_test**.
3. Press `F5`.

VSCode will rebuild the project, then launch the test binary under GDB. Set breakpoints by clicking in the gutter — execution stops there and you can inspect variables, step through code, and evaluate expressions in the Debug Console.

### Run a single test under the debugger

Pass `--gtest_filter` via the `args` field in launch.json, or just edit it temporarily:

```json
"args": ["--gtest_filter=BufferPoolManagerTest.ClockGivesSecondChance"]
```

---

## `DLOG` debug logging

`src/common/include/common/debug.h` provides a `DLOG(fmt, ...)` macro that works like `printf` but writes to `stderr` with file/line context. It is a no-op unless the `DABBADB_DEBUG` environment variable is set.

**No recompile is needed to enable or disable it.**

### Usage in source code

```cpp
#include "common/debug.h"

// Somewhere in your code:
DLOG("fetching page %d, pool size %zu", page_id, pool_.size());
```

### Enabling at runtime

```bash
# Run a test binary with debug output
DABBADB_DEBUG=1 ./build/tests/buffer_pool_manager_test

# Run a specific test with debug output
DABBADB_DEBUG=1 ./build/tests/buffer_pool_manager_test \
    --gtest_filter='BufferPoolManagerTest.ClockGivesSecondChance'
```

Leave the variable unset (or empty) to suppress all `DLOG` output — the check is a single `static bool` comparison after the first call, so there is no measurable overhead.

### Finding all DLOG call sites

```bash
grep -rn 'DLOG(' src/
```
