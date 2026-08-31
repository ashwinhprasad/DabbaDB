# The system catalog: table/column metadata backed by the heap access method.
add_library(catalog STATIC
    src/system_catalog.cpp
)

target_include_directories(catalog
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(catalog PUBLIC access_method_heap access_method_schema storage_buffer_pool storage_page_directory)
