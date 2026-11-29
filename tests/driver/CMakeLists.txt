# Pure driver/ logic, compiled straight into the test binary so it doesn't
# depend on the shared library's export set.
add_executable(driver_tests
  test_bind_encode.cpp
  test_insert_table_name.cpp
  test_connstr.cpp
  ${CMAKE_SOURCE_DIR}/driver/bind_encode.cpp
  ${CMAKE_SOURCE_DIR}/driver/insert_table_name.cpp
  ${CMAKE_SOURCE_DIR}/driver/connstr.cpp
)
target_include_directories(driver_tests PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(driver_tests PRIVATE ifx_sqli doctest::doctest)
target_compile_features(driver_tests PUBLIC cxx_std_26)

include(${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake)
doctest_discover_tests(driver_tests)
