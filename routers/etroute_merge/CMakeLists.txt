cmake_minimum_required(VERSION 3.16)
project(etroute LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

file(GLOB ETROUTE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)
list(REMOVE_ITEM ETROUTE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/etroute_jni.cpp"
)

add_executable(etroute ${ETROUTE_SOURCES})

add_executable(rwgraph_dump
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/rwgraph_dump.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/rwgraph_reader.cpp"
)
target_include_directories(rwgraph_dump PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_executable(rwgraph_pathfind
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/rwgraph_pathfind.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/rwgraph_reader.cpp"
)
target_include_directories(rwgraph_pathfind PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_executable(rwgraph_route
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/rwgraph_route.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/rwgraph_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pathfinder_common.cpp"
)
target_include_directories(rwgraph_route PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

set(FPGA_INTERCHANGE_CMAKE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../../fpga-interchange-schema/cmake/cxx_static")
if (NOT EXISTS "${FPGA_INTERCHANGE_CMAKE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Missing fpga-interchange-schema/cmake/cxx_static.")
endif()

add_subdirectory(
    "${FPGA_INTERCHANGE_CMAKE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/fpga-interchange-schema")

find_package(CapnProto REQUIRED)
find_package(ZLIB REQUIRED)
find_package(JNI REQUIRED)

target_link_libraries(etroute PRIVATE fpga_interchange_capnp CapnProto::capnp ZLIB::ZLIB)
if (TARGET CapnProto::kj)
    target_link_libraries(etroute PRIVATE CapnProto::kj)
endif()

set_target_properties(etroute PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

# Release performance: native CPU codegen + link-time optimization (LTO).
# -ffp-contract=off prevents FMA contraction that would change float results.
option(ETROUTE_ENABLE_NATIVE "Enable -march=native + LTO for Release builds" ON)
if(ETROUTE_ENABLE_NATIVE AND (CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo"))
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag("-march=native" ETROUTE_HAS_MARCH_NATIVE)
    if(ETROUTE_HAS_MARCH_NATIVE)
        target_compile_options(etroute PRIVATE -march=native -mtune=native -ffp-contract=off)
    endif()
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ETROUTE_IPO_SUPPORTED OUTPUT ETROUTE_IPO_ERROR)
    if(ETROUTE_IPO_SUPPORTED)
        set_property(TARGET etroute PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
endif()

# Debug instrumentation: enable trace/microbench/iter-stats only in Debug builds.
# These add branch checks, ScopedNsTimer objects, and std::cout logging to the
# A* hot loop.  In Release builds they are completely dead-code-eliminated.
option(ETROUTE_ENABLE_TRACE      "Enable per-connection trace logging in A*"    OFF)
option(ETROUTE_ENABLE_MICROBENCH "Enable per-phase nanosecond timing in A*"     OFF)
option(ETROUTE_ENABLE_ITER_STATS "Enable per-iteration edge filter statistics"  OFF)

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(ETROUTE_ENABLE_TRACE      ON CACHE BOOL "" FORCE)
    set(ETROUTE_ENABLE_MICROBENCH ON CACHE BOOL "" FORCE)
    set(ETROUTE_ENABLE_ITER_STATS ON CACHE BOOL "" FORCE)
endif()

if(ETROUTE_ENABLE_TRACE)
    target_compile_definitions(etroute PRIVATE ETROUTE_ENABLE_TRACE)
endif()
if(ETROUTE_ENABLE_MICROBENCH)
    target_compile_definitions(etroute PRIVATE ETROUTE_ENABLE_MICROBENCH)
endif()
if(ETROUTE_ENABLE_ITER_STATS)
    target_compile_definitions(etroute PRIVATE ETROUTE_ENABLE_ITER_STATS)
endif()

add_library(etroute_jni SHARED
    ${ETROUTE_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/src/etroute_jni.cpp"
)
target_compile_definitions(etroute_jni PRIVATE ETROUTE_LIBRARY=1)
target_include_directories(etroute_jni PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    ${JNI_INCLUDE_DIRS}
)
target_link_libraries(etroute_jni PRIVATE fpga_interchange_capnp CapnProto::capnp ZLIB::ZLIB ${JNI_LIBRARIES})
if (TARGET CapnProto::kj)
    target_link_libraries(etroute_jni PRIVATE CapnProto::kj)
endif()

set_target_properties(etroute_jni PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
