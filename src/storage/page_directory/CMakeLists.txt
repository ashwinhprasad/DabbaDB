# src/storage/page_directory/CMakeLists.txt
# Logical-to-physical page id mapping (PageDirectory, ArrayPageDirectory).
add_library(storage_page_directory STATIC
    src/array_page_directory.cpp
)

target_include_directories(storage_page_directory
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(storage_page_directory PUBLIC storage_common storage_disk)
