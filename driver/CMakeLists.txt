add_library(ifxodbc SHARED
  handles.cpp
  handle_api.cpp
  connstr.cpp
  connect.cpp
  diag.cpp
  info.cpp
  error_map.cpp
  convert.cpp
  convert_native.cpp
  bind_encode.cpp
  insert_table_name.cpp
  statement.cpp
  stmt_attr.cpp
  transaction.cpp
  catalog.cpp
  $<$<PLATFORM_ID:Windows>:${CMAKE_CURRENT_SOURCE_DIR}/ifxodbc.def>
)

target_include_directories(ifxodbc PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(ifxodbc PRIVATE ifx_sqli)
target_compile_features(ifxodbc PUBLIC cxx_std_26)

set_target_properties(ifxodbc PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)


set_target_properties(ifxodbc PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})
install(TARGETS ifxodbc
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
