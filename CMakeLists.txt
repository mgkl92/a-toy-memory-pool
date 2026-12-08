cmake_minimum_required(VERSION 3.16)

project(MemoryPool VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(MEMPOOL_BUILD_TESTS "Build the unit test binary" ON)

# The library is deliberately dependency free: no third-party code, no
# exceptions from its internals, metadata only from mmap.
add_library(MemoryPool STATIC
  src/size_class.cpp
  src/metadata_slab.cpp
  src/page_map.cpp
  src/page_heap.cpp
  src/central_freelist.cpp
  src/thread_cache.cpp
  src/pool.cpp
  src/memory_pool.cpp
)
target_include_directories(MemoryPool PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(MemoryPool PRIVATE MGKL_VERSION="${PROJECT_VERSION}")
# The library builds clean under the strict set, so keep it that way.
target_compile_options(MemoryPool PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)

if(MEMPOOL_BUILD_TESTS)
  enable_testing()
  add_executable(mempool_tests
    tests/test_main.cpp
    tests/test_size_class.cpp
    tests/test_metadata_slab.cpp
    tests/test_page_map.cpp
    tests/test_page_heap.cpp
    tests/test_memory_pool.cpp
  )
  target_link_libraries(mempool_tests PRIVATE MemoryPool)
  target_compile_options(mempool_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  find_package(Threads REQUIRED)
  target_link_libraries(mempool_tests PRIVATE Threads::Threads)
  add_test(NAME mempool_tests COMMAND mempool_tests)
endif()
