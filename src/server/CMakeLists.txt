# src/server/CMakeLists.txt
#
# The gRPC server that puts a Database behind a port.
add_library(server STATIC
    src/server.cpp
)

target_include_directories(server
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(server PUBLIC database PRIVATE dabbadb_proto)
