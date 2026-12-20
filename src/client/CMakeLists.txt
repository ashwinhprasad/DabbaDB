# src/client/CMakeLists.txt
#
# The client side: a gRPC stub, text rendering of results, and the REPL.
#
# `client_core` is everything that needs neither the network nor a terminal (rendering
# and statement splitting), so its tests run without a server.
add_library(client_core STATIC
    src/render.cpp
    src/statement_splitter.cpp
)
target_include_directories(client_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_library(client STATIC
    src/client.cpp
    src/line_source.cpp
    src/repl.cpp
)
target_include_directories(client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(client PUBLIC client_core PRIVATE dabbadb_proto)

# GNU readline gives the REPL line editing and history. Without it the REPL still works,
# reading plain lines.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(READLINE QUIET IMPORTED_TARGET readline)
endif()
if(READLINE_FOUND)
    target_compile_definitions(client PRIVATE DABBADB_HAVE_READLINE)
    target_link_libraries(client PRIVATE PkgConfig::READLINE)
else()
    message(STATUS "readline not found: the client will have no line editing")
endif()
