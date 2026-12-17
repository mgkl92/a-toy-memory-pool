cmake_minimum_required(VERSION 3.10)

project(mgkl_mempool LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED True)

include_directories(include src)

set(MGKL_MEMPOOL_QUARANTINE "1" CACHE STRING "Compile double-free quarantine (0/1)")
set(MGKL_MEMPOOL_STATS "1" CACHE STRING "Compile activity counters (0/1)")

set(MGKL_MEMPOOL_TABLE_SRC "" CACHE FILEPATH
    "Translation unit defining ActiveLadder(); empty selects the default ladder")

if(MGKL_MEMPOOL_TABLE_SRC)
  set(MEMPOOL_LADDER_SRC ${MGKL_MEMPOOL_TABLE_SRC})
else()
  set(MEMPOOL_LADDER_SRC src/config/size_class_table_default.cc)
endif()

add_library(${PROJECT_NAME} STATIC
  src/detail/thread_cache.cc
  src/detail/central_cache.cc
  src/detail/page_cache.cc
  src/detail/page_map.cc
  src/base/metadata_slab.cc
  src/config/size_class_table.cc
  src/config/runtime_class_config.cc
  src/config/adaptive_class_policy.cc
  ${MEMPOOL_LADDER_SRC}
  src/memory_pool.cc
)

find_package(Threads REQUIRED)
target_link_libraries(${PROJECT_NAME} PUBLIC Threads::Threads)
target_compile_definitions(${PROJECT_NAME} PUBLIC
  MGKL_MEMPOOL_QUARANTINE=${MGKL_MEMPOOL_QUARANTINE}
  MGKL_MEMPOOL_STATS=${MGKL_MEMPOOL_STATS})

option(MGKL_MEMPOOL_BUILD_TESTS "Build the unit test binary" ON)
option(MGKL_MEMPOOL_BUILD_TOOLS "Build the tuning recommender" ON)

if(MGKL_MEMPOOL_BUILD_TOOLS)
  # pool_tune is standalone by design: it parses the dump format and must
  # not include or link anything from src/.
  add_executable(pool_tune tools/pool_tune.cc)

  add_executable(workload_demo tools/workload_demo.cc)
  target_link_libraries(workload_demo PRIVATE ${PROJECT_NAME})

  add_executable(runtime_adapt_demo tools/runtime_adapt_demo.cc)
  target_link_libraries(runtime_adapt_demo PRIVATE ${PROJECT_NAME})
endif()

if(MGKL_MEMPOOL_BUILD_TESTS)
  enable_testing()

  # googletest v1.12.0 is the last release that builds under C++11.
  include(FetchContent)
  FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.12.0
    GIT_SHALLOW TRUE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  include(GoogleTest)

  add_executable(mempool_tests
    tests/test_page_cache.cc
  )
  target_link_libraries(mempool_tests PRIVATE ${PROJECT_NAME} gtest gtest_main)
  gtest_discover_tests(mempool_tests)

  add_executable(thread_cache_tests
    tests/test_thread_cache.cc
    src/detail/thread_cache.cc
    src/base/metadata_slab.cc
    src/detail/page_map.cc
    src/config/size_class_table.cc
    src/config/runtime_class_config.cc
    ${MEMPOOL_LADDER_SRC}
  )
  target_link_libraries(thread_cache_tests PRIVATE gtest gtest_main Threads::Threads)
  gtest_discover_tests(thread_cache_tests)

  add_executable(central_cache_tests
    tests/test_central_cache.cc
  )
  target_link_libraries(central_cache_tests PRIVATE ${PROJECT_NAME} gtest gtest_main)
  gtest_discover_tests(central_cache_tests)

  add_executable(pool_tests
    tests/test_memory_pool.cc
  )
  target_link_libraries(pool_tests PRIVATE ${PROJECT_NAME} gtest gtest_main)
  gtest_discover_tests(pool_tests)

  add_executable(runtime_config_tests
    tests/test_runtime_config.cc
  )
  target_link_libraries(runtime_config_tests PRIVATE ${PROJECT_NAME} gtest gtest_main)
  gtest_discover_tests(runtime_config_tests)
endif()

option(MGKL_MEMPOOL_BUILD_BENCH "Build the allocator benchmark" OFF)

if(MGKL_MEMPOOL_BUILD_BENCH)
  include(FetchContent)

  option(MGKL_MEMPOOL_BENCH_MIMALLOC "Benchmark against mimalloc" ON)
  option(MGKL_MEMPOOL_BENCH_JEMALLOC "Benchmark against jemalloc" ON)

  if(MGKL_MEMPOOL_BENCH_MIMALLOC)
    set(MI_STATIC ON CACHE BOOL "" FORCE)
    set(MI_SECURE OFF CACHE BOOL "" FORCE)
    set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(mimalloc
      GIT_REPOSITORY https://github.com/microsoft/mimalloc
      GIT_TAG v2.1.7
      GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(mimalloc)
  endif()

  if(MGKL_MEMPOOL_BENCH_JEMALLOC)
    include(ExternalProject)
    set(JEMALLOC_STAGE ${CMAKE_CURRENT_BINARY_DIR}/jemalloc_ep/stage)
    # Release tarball carries a generated configure, so autogen is not needed.
    ExternalProject_Add(jemalloc
      PREFIX ${CMAKE_CURRENT_BINARY_DIR}/jemalloc_ep
      URL https://github.com/jemalloc/jemalloc/releases/download/5.3.0/jemalloc-5.3.0.tar.bz2
      URL_HASH SHA256=2db82d1e7119df3e71b7640219b6dfe84789bc0537983c3b7ac4f7189aecfeaa
      CONFIGURE_COMMAND <SOURCE_DIR>/configure
        --prefix=${JEMALLOC_STAGE}
        --with-jemalloc-prefix=je_
        --disable-cxx --disable-shared --disable-doc
      BUILD_COMMAND make
      INSTALL_COMMAND make install)
  endif()

  add_executable(mempool_bench bench/bench.cc)
  target_link_libraries(mempool_bench PRIVATE ${PROJECT_NAME})

  if(MGKL_MEMPOOL_BENCH_MIMALLOC)
    target_compile_definitions(mempool_bench PRIVATE MEMPOOL_WITH_MIMALLOC=1)
    target_link_libraries(mempool_bench PRIVATE mimalloc)
  endif()

  if(MGKL_MEMPOOL_BENCH_JEMALLOC)
    add_dependencies(mempool_bench jemalloc)
    target_compile_definitions(mempool_bench PRIVATE MEMPOOL_WITH_JEMALLOC=1)
    target_include_directories(mempool_bench PRIVATE ${JEMALLOC_STAGE}/include)
    target_link_libraries(mempool_bench PRIVATE ${JEMALLOC_STAGE}/lib/libjemalloc.a)
  endif()
endif()
