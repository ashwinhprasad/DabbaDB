# src/parser/CMakeLists.txt
#
# The SQL front end: text -> tokens -> AST. It sits beside the execution layer rather
# than on top of it: the AST knows nothing about the catalog, plan nodes or
# expressions, and a later binder/logical planner is what turns it into those.
#
# The only dependency is access_method_schema, for the Column/ColumnType value types
# that CREATE TABLE's AST reuses, so the planner can hand the column list straight to
# CreateTablePlanNode::create().
add_library(parser STATIC
    src/token.cpp
    src/lexer.cpp
    src/ast.cpp
    src/parser.cpp
)

target_include_directories(parser
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(parser PUBLIC access_method_schema)
