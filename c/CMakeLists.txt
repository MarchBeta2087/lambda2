cmake_minimum_required(VERSION 3.16)
project(lambda2c VERSION 0.1.0 LANGUAGES C)

# ---------------------------------------------------------------------------
# lambda2 C 版：λ₂(x) 完全枚举求解器（与 Python v1.2.0 行为 1:1 对齐）。
# 大数依赖 numextend（git submodule: ../vendor/numextend），只取
# bigint_bin + bigfrac 的依赖闭包，避免全库编译。
# ---------------------------------------------------------------------------

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT DEFINED NEX_MODULES OR NEX_MODULES STREQUAL "")
    set(NEX_MODULES "bigfrac" CACHE STRING "nex 模块子集（bigfrac 依赖闭包）" FORCE)
endif()

# nex 默认构建类型是 RelWithDebInfo；本工程要求显式 Release 才对齐基准
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../vendor/numextend
                 ${CMAKE_CURRENT_BINARY_DIR}/nex)

find_package(Threads REQUIRED)

add_library(l2_core STATIC
    src/sha256.c
    src/value.c
    src/hashmap.c
    src/pool.c
    src/render.c
    src/solver.c
    src/cache.c)
target_include_directories(l2_core PUBLIC src)
target_link_libraries(l2_core PUBLIC nex Threads::Threads)

if(NOT WIN32)
    # 严格 C11（C_EXTENSIONS OFF）下 glibc 需要显式开启 POSIX 声明
    # （fileno/fsync/mkdir/opendir…）；MinGW/UCRT 无需。
    # PUBLIC：lambda2c 与 tests 一并继承。
    target_compile_definitions(l2_core PUBLIC _POSIX_C_SOURCE=200809L)
endif()

add_executable(lambda2c src/main.c)
target_link_libraries(lambda2c PRIVATE l2_core)

if(MSVC)
    target_compile_options(l2_core PRIVATE /W4)
    target_compile_options(lambda2c PRIVATE /W4)
    # POSIX 风格的标准 C 函数（getenv/fopen…）在 MSVC 无需 _s 版本
    target_compile_definitions(l2_core PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(lambda2c PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(l2_core PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(lambda2c PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
foreach(t IN ITEMS test_basic test_render test_fuzz test_cache)
    add_executable(${t} tests/${t}.c)
    target_link_libraries(${t} PRIVATE l2_core)
    add_test(NAME ${t} COMMAND ${t})
endforeach()

# 与 Python 基线的逐字节差分对拍（有 python 才注册）
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../lambda2.py)
    add_test(NAME diff_python
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/difftest.py
                --exe $<TARGET_FILE:lambda2c> 7)
endif()
