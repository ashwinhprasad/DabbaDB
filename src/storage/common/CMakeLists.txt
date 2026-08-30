# src/storage/common/CMakeLists.txt
# Header-only fundamental types (Page, Result/Error) shared by every storage
# submodule. An INTERFACE library because there is no .cpp to compile.
add_library(storage_common INTERFACE)

target_include_directories(storage_common
    INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include
)
