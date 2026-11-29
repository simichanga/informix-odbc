# ifx-agent. Needs gRPC and protobuf, so it's off by default (IFX_BUILD_AGENT).
# Ubuntu's packages ship pkg-config files but no CMake configs, hence
# FindProtobuf plus pkg-config for grpc++.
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
# Generated code is exempt from the project's warning flags.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(ifx_agent_proto PRIVATE -Wno-everything)
endif()

# Shared, ODBC-handle-free pieces of the driver.
add_executable(ifx-agent
  server_main.cpp
  ${CMAKE_SOURCE_DIR}/driver/bind_encode.cpp
  ${CMAKE_SOURCE_DIR}/driver/convert.cpp
  ${CMAKE_SOURCE_DIR}/driver/insert_table_name.cpp
)
target_link_libraries(ifx-agent PRIVATE ifx_sqli ifx_agent_proto PkgConfig::GRPCXX)
install(TARGETS ifx-agent RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# Older Abseil, via the gRPC headers, includes <ciso646>, which libstdc++ 15 flags with #warning.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(ifx-agent PRIVATE -Wno-\#warnings)
endif()
