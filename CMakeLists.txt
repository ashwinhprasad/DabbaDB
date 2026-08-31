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

# Pull in Conan-generated package finders
find_package(GTest REQUIRED)

# Modules (each is a static library)
add_subdirectory(src/storage)
add_subdirectory(src/access_method)
add_subdirectory(src/catalog)
add_subdirectory(src/execution)

# Main executable
add_executable(dabbadb src/main.cpp)
target_link_libraries(dabbadb PRIVATE storage)

# Tests
enable_testing()
add_subdirectory(tests)