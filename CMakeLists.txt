cmake_minimum_required(VERSION 3.20)

project(
  MemorableAllocator
  VERSION 0.1.0
  DESCRIPTION "A custom C++ memory allocator with small-object size classes and large-object coalescing"
  LANGUAGES CXX
)

option(MEMORABLE_BUILD_TESTS "Build allocator correctness tests" ON)
option(MEMORABLE_BUILD_BENCHMARKS "Build allocator benchmark executable" ON)
option(MEMORABLE_BUILD_INTERPOSITION_DEMO "Build shared-library interposition demo targets" ON)
option(MEMORABLE_ENABLE_SANITIZERS "Enable ASan/UBSan in Debug builds for supported compilers" ON)

add_library(memorable_allocator
  src/large_allocator.cpp
  src/allocator.cpp
  src/platform_memory.cpp
  src/small_allocator.cpp
)

target_include_directories(memorable_allocator
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(memorable_allocator PUBLIC cxx_std_17)
set_target_properties(memorable_allocator PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(MSVC)
  target_compile_options(memorable_allocator PRIVATE /W4 /permissive-)
else()
  target_compile_options(memorable_allocator PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(MEMORABLE_BUILD_INTERPOSITION_DEMO AND NOT WIN32)
  add_library(memorable_interpose SHARED
    src/interpose.cpp
  )

  target_link_libraries(memorable_interpose
    PRIVATE
      memorable_allocator
  )

  target_include_directories(memorable_interpose
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/include
  )

  target_compile_features(memorable_interpose PRIVATE cxx_std_17)
  set_target_properties(memorable_interpose PROPERTIES OUTPUT_NAME memorable_interpose)

  add_executable(memorable_interpose_demo
    demos/interpose_demo.cpp
  )

  target_compile_features(memorable_interpose_demo PRIVATE cxx_std_17)

  if(MSVC)
    target_compile_options(memorable_interpose PRIVATE /W4 /permissive-)
    target_compile_options(memorable_interpose_demo PRIVATE /W4 /permissive-)
  else()
    target_compile_options(memorable_interpose PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(memorable_interpose_demo
      PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -fno-builtin-malloc
        -fno-builtin-free
    )
  endif()

  if(MEMORABLE_ENABLE_SANITIZERS AND NOT MSVC)
    target_compile_options(memorable_interpose
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
    )
    target_link_options(memorable_interpose
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
    )

    target_compile_options(memorable_interpose_demo
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
    )
    target_link_options(memorable_interpose_demo
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
    )
  endif()
endif()

if(MEMORABLE_ENABLE_SANITIZERS AND NOT MSVC)
  target_compile_options(memorable_allocator
    PRIVATE
      $<$<CONFIG:Debug>:-fsanitize=address,undefined>
      $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
  )
  target_link_options(memorable_allocator
    PRIVATE
      $<$<CONFIG:Debug>:-fsanitize=address,undefined>
  )
endif()

if(MEMORABLE_BUILD_TESTS)
  include(CTest)
  include(FetchContent)

  FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
  )
  FetchContent_MakeAvailable(Catch2)

  add_executable(memorable_allocator_tests
    tests/allocator_tests.cpp
  )

  target_link_libraries(memorable_allocator_tests
    PRIVATE
      memorable_allocator
      Catch2::Catch2WithMain
  )

  if(MEMORABLE_ENABLE_SANITIZERS AND NOT MSVC)
    target_compile_options(memorable_allocator_tests
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
    )
    target_link_options(memorable_allocator_tests
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
    )
  endif()

  list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
  include(Catch)
  catch_discover_tests(memorable_allocator_tests)
endif()

if(MEMORABLE_BUILD_BENCHMARKS)
  add_executable(memorable_allocator_benchmark
    benchmarks/allocator_benchmark.cpp
  )

  target_link_libraries(memorable_allocator_benchmark
    PRIVATE
      memorable_allocator
  )

  if(MEMORABLE_ENABLE_SANITIZERS AND NOT MSVC)
    target_compile_options(memorable_allocator_benchmark
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
    )
    target_link_options(memorable_allocator_benchmark
      PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>
    )
  endif()
endif()
