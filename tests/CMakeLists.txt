find_package(Qt6 REQUIRED COMPONENTS Test)
qt_add_executable(collector_contracts contracts.cpp)
target_link_libraries(collector_contracts PRIVATE topqml Qt6::Test)
add_test(NAME collector_contracts COMMAND collector_contracts)

# Include engine implementation in the test TU to observe its private worker
# without adding a production test hook or an alternate worker.
set(ENGINE_TEST_SOURCES ${TOPQML_SOURCES})
list(REMOVE_ITEM ENGINE_TEST_SOURCES src/backend/TopEngine.cpp)
list(TRANSFORM ENGINE_TEST_SOURCES PREPEND "${PROJECT_SOURCE_DIR}/")
qt_add_executable(collector_engine engine.cpp ${ENGINE_TEST_SOURCES})
target_include_directories(collector_engine PRIVATE ${PROJECT_SOURCE_DIR}/src/backend)
target_link_libraries(collector_engine PRIVATE Qt6::Core Qt6::Qml Qt6::Test)
add_test(NAME collector_engine COMMAND collector_engine)
set_tests_properties(collector_engine PROPERTIES TIMEOUT 30)

qt_add_executable(nvml_process_api nvml_process_api.cpp)
target_link_libraries(nvml_process_api PRIVATE topqml Qt6::Test)
add_test(NAME nvml_process_api COMMAND nvml_process_api)
set_tests_properties(nvml_process_api PROPERTIES TIMEOUT 30)

qt_add_executable(process_identity process_identity.cpp)
target_link_libraries(process_identity PRIVATE topqml Qt6::Test)
add_test(NAME process_identity COMMAND process_identity)
set_tests_properties(process_identity PROPERTIES TIMEOUT 30)

qt_add_executable(process_actions process_actions.cpp)
target_link_libraries(process_actions PRIVATE topqml Qt6::Test)
add_test(NAME process_actions COMMAND process_actions)
set_tests_properties(process_actions PROPERTIES TIMEOUT 30)

qt_add_executable(process_actions_linux process_actions_linux.cpp)
target_link_libraries(process_actions_linux PRIVATE topqml Qt6::Test)
add_test(NAME process_actions_linux COMMAND process_actions_linux)
set_tests_properties(process_actions_linux PROPERTIES TIMEOUT 40)
