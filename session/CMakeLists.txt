cmake_minimum_required(VERSION 3.20)

project(TFE_Coop_Session LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "This TFE Cooperative Edition transport currently targets Windows")
endif()

add_library(tfe_coop_session STATIC session.cpp)
target_include_directories(tfe_coop_session PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(tfe_coop_session PUBLIC cxx_std_17)
target_link_libraries(tfe_coop_session PUBLIC ws2_32 bcrypt iphlpapi)

set(TFE_COOP_SESSION_TEST_DEFAULT OFF)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(TFE_COOP_SESSION_TEST_DEFAULT ON)
endif()
option(TFE_COOP_BUILD_SESSION_TESTS "Build the standalone session tests" ${TFE_COOP_SESSION_TEST_DEFAULT})
if(TFE_COOP_BUILD_SESSION_TESTS)
    enable_testing()
    add_executable(tfe_coop_session_tests tests.cpp)
    target_link_libraries(tfe_coop_session_tests PRIVATE tfe_coop_session)
    add_test(NAME tfe_coop_session COMMAND tfe_coop_session_tests)
endif()
