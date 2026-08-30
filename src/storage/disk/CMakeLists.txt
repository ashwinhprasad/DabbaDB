# src/storage/disk/CMakeLists.txt
# Raw page I/O against the filesystem (DiskManager).
add_library(storage_disk STATIC
    src/disk_manager.cpp
)

target_include_directories(storage_disk
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(storage_disk PUBLIC storage_common)
