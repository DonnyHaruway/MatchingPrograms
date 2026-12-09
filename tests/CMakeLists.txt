# tests/CMakeLists.txt

include(FetchContent)
FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/heads/main.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

enable_testing()

# includeディレクトリを設定
include_directories(${CMAKE_SOURCE_DIR}/include)

# テストディレクトリの一覧
file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*/*.cpp")

foreach(TEST_SRC ${TEST_SOURCES})
    get_filename_component(TEST_NAME ${TEST_SRC} NAME_WE)

    add_executable(
        ${TEST_NAME}
        ${TEST_SRC}
        ${CMAKE_SOURCE_DIR}/src/MatchingSystem.cpp
        ${CMAKE_SOURCE_DIR}/src/Matching.cpp
        ${CMAKE_SOURCE_DIR}/src/Utils.cpp
        ${CMAKE_SOURCE_DIR}/src/MatchingUtils.cpp
        ${CMAKE_SOURCE_DIR}/src/algorithms.cpp
        ${CMAKE_SOURCE_DIR}/src/algorithmsUtils.cpp
    )

    target_link_libraries(${TEST_NAME} gtest_main gmock)
    if(TEST_SRC MATCHES "/research/test_.*_on_binary_col_prefs.cpp$")
        # Research-scale exhaustive simulations are opt-in, not routine unit checks.
        gtest_discover_tests(${TEST_NAME} DISCOVERY_TIMEOUT 60 PROPERTIES LABELS exhaustive)
    else()
        gtest_discover_tests(${TEST_NAME} DISCOVERY_TIMEOUT 60)
    endif()
endforeach()