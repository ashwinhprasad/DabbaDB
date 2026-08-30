# Installation

All commands below are run **inside the dev container**. Start it from the host first if it is not already running:

```bash
docker compose up -d
docker compose exec dev bash
```

---

## First-time setup (build from scratch)

```bash
# Install dependencies
conan install . --output-folder=build --build=missing -s build_type=Debug

# Configure
cmake -B build \
    -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Debug \
    -G Ninja

# Build
cmake --build build
```

The build artifacts are stored in a named Docker volume (`build-cache`) and persist across container restarts, so subsequent builds only recompile changed files.