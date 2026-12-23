# tests/CMakeLists.txt
include(GoogleTest)   # provides gtest_discover_tests; enable_testing() lives in the root

# add_gtest(<target> <sources>...)
# Builds one GoogleTest binary, links it against the storage/access_method
# libraries and GoogleTest, and registers its cases individually with CTest.
function(add_gtest target)
    add_executable(${target} ${ARGN})
    target_link_libraries(${target} PRIVATE storage transaction access_method catalog execution parser planner database GTest::gtest GTest::gtest_main)
    # So that test sources can include helpers like "fake_page_directory.h".
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/storage)
    gtest_discover_tests(${target})
endfunction()

add_gtest(disk_manager_test         storage/disk_manager_test.cpp)
add_gtest(page_directory_test       storage/page_directory_test.cpp)
add_gtest(page_guard_test           storage/page_guard_test.cpp)
add_gtest(buffer_pool_manager_test  storage/buffer_pool_manager_test.cpp)
add_gtest(schema_test               access_method/schema_test.cpp)
add_gtest(table_heap_test           access_method/table_heap_test.cpp)
add_gtest(system_catalog_test       catalog/system_catalog_test.cpp)
add_gtest(expression_test           execution/expression_test.cpp)
add_gtest(executor_test             execution/executor_test.cpp)
add_gtest(seq_scan_pushdown_test    execution/seq_scan_pushdown_test.cpp)
add_gtest(sort_test                 execution/sort_test.cpp)
add_gtest(group_by_test             execution/group_by_test.cpp)
add_gtest(lexer_test                parser/lexer_test.cpp)
add_gtest(parser_expression_test    parser/expression_test.cpp)
add_gtest(parser_select_test        parser/select_test.cpp)
add_gtest(parser_dml_test           parser/dml_test.cpp)
add_gtest(parser_ddl_test           parser/ddl_test.cpp)
add_gtest(parser_error_test         parser/error_test.cpp)
add_gtest(planner_expression_test   planner/expression_test.cpp)
add_gtest(planner_select_test       planner/select_test.cpp)
add_gtest(planner_dml_test          planner/dml_test.cpp)
add_gtest(planner_ddl_test          planner/ddl_test.cpp)
add_gtest(planner_catalog_test      planner/catalog_test.cpp)
add_gtest(planner_optimizer_test    planner/optimizer_test.cpp)
add_gtest(planner_physical_test     planner/physical_planner_test.cpp)
add_gtest(planner_end_to_end_test   planner/end_to_end_test.cpp)

add_gtest(database_test             database/database_test.cpp)
add_gtest(lock_manager_test         transaction/lock_manager_test.cpp)
add_gtest(undo_log_test             transaction/undo_log_test.cpp)
add_gtest(transaction_test          transaction/transaction_test.cpp)

if(DABBADB_BUILD_SERVER)
    add_gtest(client_render_test        client/render_test.cpp)
    add_gtest(client_splitter_test      client/statement_splitter_test.cpp)
    add_gtest(server_client_test        server/server_client_test.cpp)
    target_link_libraries(client_render_test   PRIVATE client_core)
    target_link_libraries(client_splitter_test PRIVATE client_core)
    target_link_libraries(server_client_test   PRIVATE server client)

    # dabbadb-web's API and routes, if the web target was configured (see the root
    # CMakeLists.txt: it needs cpp-httplib and nlohmann_json).
    if(DABBADB_WEB_AVAILABLE)
        add_gtest(web_api_test web/web_api_test.cpp)
        target_link_libraries(web_api_test PRIVATE server client web_core)
    endif()
endif()

# The web UI's autocomplete engine is JavaScript; tested with node, when there is one.
find_program(NODE_EXECUTABLE node)
if(NODE_EXECUTABLE)
    add_test(NAME web_complete_test
             COMMAND ${NODE_EXECUTABLE} --test ${CMAKE_CURRENT_SOURCE_DIR}/web/complete_test.mjs)
endif()
