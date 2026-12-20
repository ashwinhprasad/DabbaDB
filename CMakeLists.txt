# CMakeLists.txt
cmake_minimum_required(VERSION 3.25)
project(dabbadb VERSION 0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # for IDE/clangd support

# The buffer pool is concurrent; run the suite under TSan periodically.
#   cmake -B build -DDABBADB_SANITIZE_THREAD=ON ...
option(DABBADB_SANITIZE_THREAD "Build with ThreadSanitizer" OFF)
if(DABBADB_SANITIZE_THREAD)
    add_compile_options(-fsanitize=thread -g -O1)
    add_link_options(-fsanitize=thread)
endif()

# Tests are on by default; the playground image turns them off so it does not need GTest.
option(DABBADB_BUILD_TESTS "Build the GoogleTest suites" ON)

# The optional web playground backend (see playground/). Off by default so a normal
# build never needs its extra dependencies (cpp-httplib, nlohmann_json).
option(DABBADB_BUILD_PLAYGROUND "Build the playground HTTP backend" OFF)

# The gRPC server and the REPL client, behind the `dabbadb serve` / `dabbadb connect`
# commands. They need protobuf and gRPC (libgrpc++-dev, libprotobuf-dev and
# protobuf-compiler-grpc on Ubuntu); turn this off to build the engine without them.
option(DABBADB_BUILD_SERVER "Build the gRPC server and the client" ON)

# `dabbadb-web`: a web UI for a running `dabbadb serve`. Needs the client above, plus
# cpp-httplib and nlohmann_json (libcpp-httplib-dev and nlohmann-json3-dev on Ubuntu).
# If they are not installed it is skipped, so a build without them still works.
option(DABBADB_BUILD_WEB "Build dabbadb-web, the web UI for a running server" ON)

if(DABBADB_BUILD_TESTS)
    find_package(GTest REQUIRED)
endif()

# Modules (each is a static library)
add_subdirectory(src/storage)
add_subdirectory(src/transaction)
add_subdirectory(src/access_method)
add_subdirectory(src/catalog)
add_subdirectory(src/execution)
add_subdirectory(src/parser)
add_subdirectory(src/planner)
add_subdirectory(src/database)

# Main executable
add_executable(dabbadb src/main.cpp)
target_link_libraries(dabbadb PRIVATE storage)

if(DABBADB_BUILD_SERVER)
    add_subdirectory(src/rpc)
    add_subdirectory(src/server)
    add_subdirectory(src/client)
    target_compile_definitions(dabbadb PRIVATE DABBADB_BUILD_SERVER)
    target_link_libraries(dabbadb PRIVATE database server client)

    if(DABBADB_BUILD_WEB)
        find_package(httplib QUIET)
        find_package(nlohmann_json QUIET)

        # Conan's cpp-httplib has a CMake config; Ubuntu's (libcpp-httplib-dev, a compiled
        # library) only has a pkg-config file.
        add_library(dabbadb_httplib INTERFACE)
        if(TARGET httplib::httplib)
            target_link_libraries(dabbadb_httplib INTERFACE httplib::httplib)
            set(DABBADB_HAVE_HTTPLIB TRUE)
        else()
            find_package(PkgConfig QUIET)
            if(PkgConfig_FOUND)
                pkg_check_modules(CPP_HTTPLIB QUIET IMPORTED_TARGET cpp-httplib)
            endif()
            if(CPP_HTTPLIB_FOUND)
                target_link_libraries(dabbadb_httplib INTERFACE PkgConfig::CPP_HTTPLIB)
                set(DABBADB_HAVE_HTTPLIB TRUE)
            endif()
        endif()

        if(DABBADB_HAVE_HTTPLIB AND TARGET nlohmann_json::nlohmann_json)
            set(DABBADB_WEB_AVAILABLE TRUE)
            add_subdirectory(src/web)
        else()
            message(WARNING "dabbadb-web will NOT be built: cpp-httplib or nlohmann_json not found.\n"
                            "  Install them (sudo apt install libcpp-httplib-dev nlohmann-json3-dev), or in the\n"
                            "  dev container rebuild the image (docker compose build dev), then re-run cmake.\n"
                            "  Use -DDABBADB_BUILD_WEB=OFF to silence this.")
        endif()
    endif()
endif()

if(DABBADB_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(DABBADB_BUILD_PLAYGROUND)
    add_subdirectory(playground/backend)
endif()
