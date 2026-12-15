# 共有メモリの道具（shm_tool）。エンジンの src/shm/ の 2 ファイルだけでビルドできる
# （Chrono も Filament も要らない）。
#   cmake -S samples/shm -B build-shm && cmake --build build-shm --config Release
cmake_minimum_required(VERSION 3.16)
project(charon_shm_tool CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CHARON_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)
add_executable(shm_tool
    shm_tool.cpp
    ${CHARON_ROOT}/src/shm/SharedMemory.cpp
    ${CHARON_ROOT}/src/shm/ShmTable.cpp)
target_include_directories(shm_tool PRIVATE ${CHARON_ROOT}/src)
if(MSVC)
    target_compile_options(shm_tool PRIVATE /utf-8 /W4)
else()
    target_compile_options(shm_tool PRIVATE -Wall -Wextra)
endif()
if(UNIX AND NOT APPLE)
    find_library(SHM_RT_LIB rt)
    if(SHM_RT_LIB)
        target_link_libraries(shm_tool PRIVATE ${SHM_RT_LIB})
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(shm_tool PRIVATE Threads::Threads)
endif()
