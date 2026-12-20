# src/access_method/heap/CMakeLists.txt
# The heap (slotted-page) access method: RID, heap_page layout, TableHeap,
# TableIterator.
add_library(access_method_heap STATIC
    src/heap_page.cpp
    src/table_heap.cpp
    src/table_iterator.cpp
)

target_include_directories(access_method_heap
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(access_method_heap PUBLIC access_method_schema storage_buffer_pool transaction)
