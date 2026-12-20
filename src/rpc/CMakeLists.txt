# src/rpc/CMakeLists.txt
#
# The C++ code protoc and the gRPC plugin generate from proto/dabbadb.proto, as one
# static library that both the server and the client link.
find_package(Protobuf REQUIRED)
find_package(gRPC CONFIG REQUIRED)

set(DABBADB_PROTO      ${PROJECT_SOURCE_DIR}/proto/dabbadb.proto)
set(DABBADB_PROTO_GEN  ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${DABBADB_PROTO_GEN})

set(DABBADB_PROTO_SRCS
    ${DABBADB_PROTO_GEN}/dabbadb.pb.cc
    ${DABBADB_PROTO_GEN}/dabbadb.grpc.pb.cc
)
set(DABBADB_PROTO_HDRS
    ${DABBADB_PROTO_GEN}/dabbadb.pb.h
    ${DABBADB_PROTO_GEN}/dabbadb.grpc.pb.h
)

add_custom_command(
    OUTPUT  ${DABBADB_PROTO_SRCS} ${DABBADB_PROTO_HDRS}
    COMMAND ${Protobuf_PROTOC_EXECUTABLE}
            --proto_path=${PROJECT_SOURCE_DIR}/proto
            --cpp_out=${DABBADB_PROTO_GEN}
            --grpc_out=${DABBADB_PROTO_GEN}
            --plugin=protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
            ${DABBADB_PROTO}
    DEPENDS ${DABBADB_PROTO}
    COMMENT "Generating C++ from dabbadb.proto"
    VERBATIM
)

add_library(dabbadb_proto STATIC ${DABBADB_PROTO_SRCS})

# `include/` is the stable include root ("rpc/..."), so generated headers are reached
# as <dabbadb.pb.h> from the build tree.
target_include_directories(dabbadb_proto PUBLIC ${DABBADB_PROTO_GEN})
target_link_libraries(dabbadb_proto PUBLIC gRPC::grpc++ protobuf::libprotobuf)

# The generated code is not ours to keep warning-free.
set_source_files_properties(${DABBADB_PROTO_SRCS} PROPERTIES COMPILE_OPTIONS "-w")
