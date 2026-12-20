# src/database/CMakeLists.txt
#
# One open database plus the whole SQL pipeline in front of it (parse -> bind -> plan ->
# optimise -> execute). It is the only thing the server needs from the engine, and it
# has no network dependencies, so it is always built and tested.
add_library(database STATIC
    src/query_result.cpp
    src/database.cpp
)

target_include_directories(database
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(database PUBLIC planner parser execution catalog access_method storage)
