include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.14.0
)
FetchContent_MakeAvailable(googletest)

add_executable(store_test store_test.cpp)
target_link_libraries(store_test PRIVATE kvstore GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(store_test)
add_executable(shard_test shard_test.cpp)
target_link_libraries(shard_test PRIVATE kvstore GTest::gtest_main)
gtest_discover_tests(shard_test)
add_executable(pool_test pool_test.cpp)
target_link_libraries(pool_test PRIVATE kvstore GTest::gtest_main)
gtest_discover_tests(pool_test)
add_executable(protocol_test protocol_test.cpp)
target_link_libraries(protocol_test PRIVATE kvstore GTest::gtest_main)
gtest_discover_tests(protocol_test)
add_executable(server_test server_test.cpp)
target_link_libraries(server_test PRIVATE kvstore GTest::gtest_main)
gtest_discover_tests(server_test)
add_executable(stress_test stress_test.cpp)
target_link_libraries(stress_test PRIVATE kvstore GTest::gtest_main)
# Labelled so the default run stays fast: ctest -L stress to run these.
gtest_discover_tests(stress_test PROPERTIES LABELS stress)