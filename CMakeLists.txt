cmake_minimum_required(VERSION 3.28)
project(informix_odbc
  VERSION 0.1.0
  DESCRIPTION "ODBC driver for IBM Informix that speaks the SQLI wire protocol directly"
  HOMEPAGE_URL "https://github.com/simichanga/informix-odbc"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++ modules; scanning only slows the build and confuses clang-tidy.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# ifx_sqli is a static library linked into the shared driver.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(IFXODBC_BUILD_TESTS "Build unit tests" ON)
option(IFXODBC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(IFXODBC_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(IFX_BUILD_AGENT "Build ifx-agent (needs gRPC and protobuf)" OFF)

if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(/W4 /permissive-)
  if(IFXODBC_WARNINGS_AS_ERRORS)
    add_compile_options(/WX)
  endif()
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
  if(IFXODBC_WARNINGS_AS_ERRORS)
    add_compile_options(-Werror)
  endif()
endif()
if(WIN32)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()

if(IFXODBC_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

include(GNUInstallDirs)

add_subdirectory(sqli)
add_subdirectory(driver)
add_subdirectory(tools/ifx_probe)
add_subdirectory(tools/odbc_dm_probe)

if(IFX_BUILD_AGENT)
  add_subdirectory(agent)
endif()

if(IFXODBC_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

install(FILES LICENSE README.md DESTINATION ${CMAKE_INSTALL_DATADIR}/informix-odbc)
if(NOT WIN32)
  # Generated at install time so the driver path follows --prefix.
  install(CODE "
    set(PROJECT_VERSION ${PROJECT_VERSION})
    set(LIBDIR \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}\")
    configure_file(${CMAKE_SOURCE_DIR}/packaging/odbcinst.ini.in
      \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/informix-odbc/odbcinst.ini\" @ONLY)
  ")
endif()

set(CPACK_PACKAGE_NAME informix-odbc)
set(CPACK_PACKAGE_VENDOR "Simi")
set(CPACK_RESOURCE_FILE_LICENSE ${CMAKE_SOURCE_DIR}/LICENSE)
set(CPACK_GENERATOR TGZ)
if(WIN32)
  set(CPACK_GENERATOR ZIP)
endif()
include(CPack)
