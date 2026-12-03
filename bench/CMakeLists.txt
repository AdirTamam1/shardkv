add_executable(bench_store bench_store.cpp)
target_link_libraries(bench_store PRIVATE kvstore)

# Benchmarks are meaningless at -O0.
target_compile_options(bench_store PRIVATE -O2)