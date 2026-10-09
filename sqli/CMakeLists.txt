add_library(ifx_sqli STATIC
  version.cpp
  transport.cpp
  handshake.cpp
  connection.cpp
  statement.cpp
  types.cpp
)

target_include_directories(ifx_sqli PUBLIC ${CMAKE_SOURCE_DIR})
target_compile_features(ifx_sqli PUBLIC cxx_std_26)

if(WIN32)
  target_link_libraries(ifx_sqli PUBLIC ws2_32)
else()
  # sqli/transport.cpp's TLS mode (SSL over onsocssl - see docs/protocol-notes.md)
  # is Linux-only for now (the agent, this driver's BOP-facing surface, is
  # Linux-only too); on Windows, requesting TLS is a clean runtime error, not
  # a missing symbol, so OpenSSL isn't a Windows build dependency at all.
  find_package(OpenSSL REQUIRED)
  target_link_libraries(ifx_sqli PUBLIC OpenSSL::SSL)
endif()
