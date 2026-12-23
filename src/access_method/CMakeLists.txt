# src/access_method/CMakeLists.txt
#
# Access methods sit above the storage engine (see pages/docs/index.html):
#
#   access_method_schema  -- Column, Schema, Row (schema-driven row (de)serialization)
#   access_method_heap    -- RID, heap_page layout, TableHeap, TableIterator
#
add_subdirectory(schema)
add_subdirectory(heap)

# `access_method` is a convenience aggregate, mirroring `storage` in
# src/storage/CMakeLists.txt.
add_library(access_method INTERFACE)
target_link_libraries(access_method INTERFACE
    access_method_schema
    access_method_heap
)
