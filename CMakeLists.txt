cmake_minimum_required(VERSION 3.10)

project(MemoryPool LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED True)

include_directories(include src)

add_library(${PROJECT_NAME} STATIC
  src/ThreadCache.cpp
  src/CentralCache.cpp
  src/PageCache.cpp
  src/PageMap.cpp
  src/MetadataSlab.cpp
  src/SizeClassTable.cpp
  src/Pool.cpp
  src/MemoryPool.cpp
)

find_package(Threads REQUIRED)
target_link_libraries(${PROJECT_NAME} PUBLIC Threads::Threads)

option(MEMPOOL_BUILD_TESTS "Build the unit test binary" ON)
option(MEMPOOL_BUILD_TOOLS "Build the tuning recommender" ON)

if(MEMPOOL_BUILD_TOOLS)
  add_executable(mempool_recommender tools/Recommender.cpp)
  target_link_libraries(mempool_recommender PRIVATE ${PROJECT_NAME})
endif()

if(MEMPOOL_BUILD_TESTS)
  enable_testing()
  add_executable(mempool_tests
    tests/test_main.cpp
    tests/test_page_cache.cpp
  )
  target_link_libraries(mempool_tests PRIVATE ${PROJECT_NAME})
  add_test(NAME mempool_tests COMMAND mempool_tests)

  add_executable(thread_cache_tests
    tests/test_main.cpp
    tests/test_thread_cache.cpp
    src/ThreadCache.cpp
    src/MetadataSlab.cpp
    src/PageMap.cpp
    src/SizeClassTable.cpp
  )
  target_link_libraries(thread_cache_tests PRIVATE Threads::Threads)
  add_test(NAME thread_cache_tests COMMAND thread_cache_tests)

  add_executable(central_cache_tests
    tests/test_main.cpp
    tests/test_central_cache.cpp
  )
  target_link_libraries(central_cache_tests PRIVATE ${PROJECT_NAME})
  add_test(NAME central_cache_tests COMMAND central_cache_tests)

  add_executable(pool_tests
    tests/test_main.cpp
    tests/test_memory_pool.cpp
  )
  target_link_libraries(pool_tests PRIVATE ${PROJECT_NAME})
  add_test(NAME pool_tests COMMAND pool_tests)
endif()
