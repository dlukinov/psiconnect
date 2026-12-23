add_executable(test_ssd_reclaimer
    test_ssd_reclaimer.cpp
    ${CMAKE_SOURCE_DIR}/src/core/DeviceManifest.cpp
    ${CMAKE_SOURCE_DIR}/src/core/SsdReclaimer.cpp
)
target_include_directories(test_ssd_reclaimer PRIVATE ${CMAKE_SOURCE_DIR}/src/core)
target_link_libraries(test_ssd_reclaimer PRIVATE Qt5::Core plp_static)
add_test(NAME ssd_reclaimer COMMAND test_ssd_reclaimer)
