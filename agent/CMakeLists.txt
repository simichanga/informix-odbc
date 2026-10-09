# ifx-agent: a gRPC server (server_main.cpp) wrapping sqli::SqliConnection/
# SqliStatement directly, so BOP (a Go program) can drive this driver as a
# subprocess instead of linking it in-process - see ifx_agent.proto's file
# header and STATUS.md's integration-mechanism section for the rationale.
# Gated behind IFX_BUILD_AGENT (default OFF, same pattern as
# tests/IFX_ENABLE_INTEGRATION_TESTS) since it needs a system grpc/protobuf
# dev toolchain most driver-only builds (Windows ODBC driver builds
# especially) don't have and don't need.
#
# Ubuntu's grpc++-dev/libprotobuf-dev packages ship pkg-config (.pc) files
# but no CMake config-package files, so this uses CMake's own bundled
# FindProtobuf module (protobuf::libprotobuf + protobuf_generate_cpp) for
# protobuf and pkg-config's IMPORTED_TARGET for grpc++ - confirmed via
# `dpkg -L libprotobuf-dev`/`dpkg -L libgrpc++-dev` turning up
# lib*/pkgconfig/*.pc and no lib*/cmake/ directory.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GRPCXX REQUIRED IMPORTED_TARGET grpc++)
find_package(Protobuf REQUIRED)
find_program(PROTOC_EXECUTABLE NAMES protoc)
find_program(GRPC_CPP_PLUGIN_EXECUTABLE NAMES grpc_cpp_plugin)
if(NOT PROTOC_EXECUTABLE)
  message(FATAL_ERROR "ifx-agent: protoc not found (install protobuf-compiler)")
endif()
if(NOT GRPC_CPP_PLUGIN_EXECUTABLE)
  message(FATAL_ERROR "ifx-agent: grpc_cpp_plugin not found (install protobuf-compiler-grpc)")
endif()

set(PROTO_FILE ${CMAKE_CURRENT_SOURCE_DIR}/ifx_agent.proto)
set(GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${GENERATED_DIR})

set(PROTO_SRCS ${GENERATED_DIR}/ifx_agent.pb.cc)
set(PROTO_HDRS ${GENERATED_DIR}/ifx_agent.pb.h)
set(GRPC_SRCS ${GENERATED_DIR}/ifx_agent.grpc.pb.cc)
set(GRPC_HDRS ${GENERATED_DIR}/ifx_agent.grpc.pb.h)

add_custom_command(
  OUTPUT ${PROTO_SRCS} ${PROTO_HDRS} ${GRPC_SRCS} ${GRPC_HDRS}
  COMMAND ${PROTOC_EXECUTABLE}
  ARGS --cpp_out=${GENERATED_DIR}
       --grpc_out=${GENERATED_DIR}
       --plugin=protoc-gen-grpc=${GRPC_CPP_PLUGIN_EXECUTABLE}
       -I ${CMAKE_CURRENT_SOURCE_DIR}
       ${PROTO_FILE}
  DEPENDS ${PROTO_FILE}
  COMMENT "Generating ifx_agent protobuf/gRPC C++ code"
  VERBATIM)

add_library(ifx_agent_proto STATIC ${PROTO_SRCS} ${PROTO_HDRS} ${GRPC_SRCS} ${GRPC_HDRS})
target_include_directories(ifx_agent_proto SYSTEM PUBLIC ${GENERATED_DIR})
target_link_libraries(ifx_agent_proto PUBLIC protobuf::libprotobuf PkgConfig::GRPCXX)
# Generated code is out of this project's control and doesn't need to pass
# its -Wall -Wextra -Wpedantic bar; keep that noise out of normal builds.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(ifx_agent_proto PRIVATE -Wno-everything)
endif()

# bind_encode.cpp (SQLBindParameter's pure value encoder), convert.cpp
# (formatCellAsText, the pure fetch-side text decoder), and
# insert_table_name.cpp (the "insert into <table>" scan smart-LOB bind
# needs to recover a target table name SqliStatement::paramDescs() doesn't
# carry) are reused directly rather than re-implemented: all three are
# already-tested, standalone - depending only on sqli/ plus, for
# bind_encode.cpp, the ODBC header *type definitions* (sql.h/sqlext.h/
# sqltypes.h, from unixodbc-dev on Linux - no Driver Manager linkage
# needed, same as tests/driver's own standalone compile of this file) -
# not on driver/handles.h or the ifxodbc DLL target, matching
# tests/driver/CMakeLists.txt's existing precedent for pulling isolated
# driver/ logic into a non-ODBC binary.
add_executable(ifx-agent
  server_main.cpp
  ${CMAKE_SOURCE_DIR}/driver/bind_encode.cpp
  ${CMAKE_SOURCE_DIR}/driver/convert.cpp
  ${CMAKE_SOURCE_DIR}/driver/insert_table_name.cpp
)
target_link_libraries(ifx-agent PRIVATE ifx_sqli ifx_agent_proto PkgConfig::GRPCXX)
