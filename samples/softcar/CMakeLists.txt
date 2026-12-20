# ソフトボディ車の雛形を書き出す道具（gen_softcar）。エンジンのビルドには入らない。
# 車の網の生成器（SoftCarBuilder / SoftCarMesh）と、エンジンの汎用のノード＆ビーム構造の
# XML（src/nodebeam/）だけでビルドできる（Chrono も Filament も要らない）。
#   cmake -S samples/softcar -B build-softcar && cmake --build build-softcar --config Release
#   build-softcar/Release/gen_softcar softcar     （カレント = リポジトリの直下）
cmake_minimum_required(VERSION 3.16)
project(charon_gen_softcar CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CHARON_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)
add_executable(gen_softcar
    gen_softcar.cpp
    SoftCarBuilder.cpp
    SoftCarMesh.cpp
    ${CHARON_ROOT}/src/nodebeam/NodeBeamTypes.cpp
    ${CHARON_ROOT}/src/nodebeam/NodeBeamXml.cpp
    ${CHARON_ROOT}/src/vehicle/VehicleTypes.cpp
    ${CHARON_ROOT}/src/vehicle/VehicleXml.cpp
    ${CHARON_ROOT}/src/core/Xml.cpp)
# "softcar/..." は samples/softcar/、それ以外はエンジンの src/ から引く。
target_include_directories(gen_softcar PRIVATE ${CHARON_ROOT}/samples ${CHARON_ROOT}/src)
if(MSVC)
    target_compile_options(gen_softcar PRIVATE /utf-8 /W3)
endif()
