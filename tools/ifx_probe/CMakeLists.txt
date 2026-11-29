add_executable(ifx_probe main.cpp)
target_link_libraries(ifx_probe PRIVATE ifx_sqli)
install(TARGETS ifx_probe RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
