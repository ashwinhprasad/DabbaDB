# src/access_method/schema/CMakeLists.txt
# Table schema and row DTOs (Column, Schema, Row). No storage dependency beyond
# Result<T>/Error, which is the app-wide error handling convention.
add_library(access_method_schema STATIC
    src/schema.cpp
    src/row.cpp
)

target_include_directories(access_method_schema
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(access_method_schema PUBLIC storage_common)
