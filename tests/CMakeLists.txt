find_package(Qt6 REQUIRED COMPONENTS Test)
qt_add_executable(collector_contracts contracts.cpp)
target_link_libraries(collector_contracts PRIVATE topqml Qt6::Test)
add_test(NAME collector_contracts COMMAND collector_contracts)
