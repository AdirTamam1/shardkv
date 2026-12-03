cmake_minimum_required(VERSION 3.20)
project(kvstore LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(kvstore src/store.cpp src/shard.cpp src/pool.cpp src/protocol.cpp)
target_include_directories(kvstore PUBLIC include)

enable_testing()
add_subdirectory(tests)