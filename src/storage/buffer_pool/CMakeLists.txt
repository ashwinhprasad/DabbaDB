# src/storage/buffer_pool/CMakeLists.txt
# The in-memory page cache (BufferPoolManager, ReadPageGuard/WritePageGuard).
find_package(Threads REQUIRED)

add_library(storage_buffer_pool STATIC
    src/page_guard.cpp
    src/buffer_pool_manager.cpp
)

target_include_directories(storage_buffer_pool
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# PUBLIC: buffer_pool_manager.h exposes std::thread and std::shared_mutex to
# anything that includes it, so consumers need to link the threading library too.
target_link_libraries(storage_buffer_pool
    PUBLIC storage_common storage_disk storage_page_directory Threads::Threads
)
