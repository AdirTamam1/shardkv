add_executable(bench_store bench_store.cpp)
target_link_libraries(bench_store PRIVATE kvstore)

# Benchmarks are meaningless at -O0.
target_compile_options(bench_store PRIVATE -O2)
add_executable(kvserver kvserver.cpp)
target_link_libraries(kvserver PRIVATE kvstore)
target_compile_options(kvserver PRIVATE -O2)