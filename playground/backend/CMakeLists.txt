# playground/backend/CMakeLists.txt
#
# The playground's HTTP server. Only configured when DABBADB_BUILD_PLAYGROUND=ON
# (see the root CMakeLists.txt), because it needs cpp-httplib and nlohmann_json.
find_package(httplib REQUIRED)
find_package(nlohmann_json REQUIRED)

add_executable(playground_server
    src/main.cpp
    src/db_session.cpp
    src/json_codec.cpp
    src/plan_builder.cpp
)

target_include_directories(playground_server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(playground_server PRIVATE
    execution catalog storage
    httplib::httplib nlohmann_json::nlohmann_json
)
