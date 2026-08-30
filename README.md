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

# 4. Run the app
./build/dabbadb

# 5. Run all tests
cd build && ctest --output-on-failure
```