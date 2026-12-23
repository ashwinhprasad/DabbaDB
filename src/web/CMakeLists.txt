# src/web/CMakeLists.txt
#
# `dabbadb-web`: a web UI (query page, catalog page) for a database that `dabbadb serve`
# is already running. It talks to that server through the same `client` library as
# `dabbadb connect`, and serves a UI that is compiled into the binary.
#
# `web_core` is everything but main(), so tests can reach the API and the routes.

# The UI's files, as URL paths under /.
set(WEB_ASSET_FILES index.html app.css complete.js app.js)

set(WEB_ASSETS_CPP ${CMAKE_CURRENT_BINARY_DIR}/embedded_assets.cpp)
set(WEB_ASSET_DEPENDS "")
foreach(file IN LISTS WEB_ASSET_FILES)
    list(APPEND WEB_ASSET_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/${file})
endforeach()
list(JOIN WEB_ASSET_FILES "|" WEB_ASSET_FILES_ARG)

add_custom_command(
    OUTPUT  ${WEB_ASSETS_CPP}
    COMMAND ${CMAKE_COMMAND}
            -DOUT=${WEB_ASSETS_CPP}
            -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/assets
            -DFILES=${WEB_ASSET_FILES_ARG}
            -P ${PROJECT_SOURCE_DIR}/cmake/embed_assets.cmake
    DEPENDS ${WEB_ASSET_DEPENDS} ${PROJECT_SOURCE_DIR}/cmake/embed_assets.cmake
    COMMENT "Embedding the web UI"
    VERBATIM
)

add_library(web_core STATIC
    src/api.cpp
    src/assets.cpp
    src/json_codec.cpp
    src/routes.cpp
    ${WEB_ASSETS_CPP}
)
target_include_directories(web_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(web_core PUBLIC client dabbadb_httplib nlohmann_json::nlohmann_json)

add_executable(dabbadb-web src/main.cpp)
target_link_libraries(dabbadb-web PRIVATE web_core)

# Next to `dabbadb`, so both are run as ./build/<name>.
set_target_properties(dabbadb-web PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
