include(FetchContent)
FetchContent_Declare(
  doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG v2.4.12
  SYSTEM
)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_MakeAvailable(doctest)
unset(CMAKE_POLICY_VERSION_MINIMUM)

# doctest's TEST_CASE macros expand to __COUNTER__, which -Wpedantic flags.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wno-c2y-extensions)
endif()

add_subdirectory(sqli)
add_subdirectory(driver)

option(IFX_ENABLE_INTEGRATION_TESTS
       "Build/run tests that require a live Informix server (see tests/integration)" OFF)
if(IFX_ENABLE_INTEGRATION_TESTS)
  add_subdirectory(integration)
endif()
