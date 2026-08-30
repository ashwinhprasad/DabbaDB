# src/storage/CMakeLists.txt
#
# The storage engine is split into one submodule per responsibility, each its
# own static library with its own public include/ directory:
#
#   storage_common         -- Page, Result/Error (header-only, no dependencies)
#   storage_disk            -- DiskManager (raw file I/O)
#   storage_page_directory  -- PageDirectory, ArrayPageDirectory (logical -> physical)
#   storage_buffer_pool     -- BufferPoolManager, page guards (in-memory cache)
#
# Dependencies flow one way: common <- disk <- page_directory <- buffer_pool.
add_subdirectory(common)
add_subdirectory(disk)
add_subdirectory(page_directory)
add_subdirectory(buffer_pool)

# `storage` is a convenience aggregate so existing consumers (the main
# executable, tests) can link one target instead of naming every submodule.
add_library(storage INTERFACE)
target_link_libraries(storage INTERFACE
    storage_common
    storage_disk
    storage_page_directory
    storage_buffer_pool
)
