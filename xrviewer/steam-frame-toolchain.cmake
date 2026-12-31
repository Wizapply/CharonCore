# Windows から Steam Frame（Linux ARM64）向けにクロスビルドする CMake のツールチェーン。
# 普段は build-steam-frame.ps1 が渡す。直接使うときは次の 2 つを -D で指定する:
#   STEAM_FRAME_LLVM    … bin/clang.exe のあるフォルダ（Android NDK の toolchains/llvm/prebuilt/windows-x86_64）
#   STEAM_FRAME_SYSROOT … steam_frame_files.py sysroot が作るフォルダ（Debian 11 = Sniper と同じ glibc 2.31）
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
# CMake の試しコンパイルにも同じ値を渡す（無いと sysroot なしで試して失敗する）。
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES STEAM_FRAME_LLVM STEAM_FRAME_SYSROOT)
if(NOT EXISTS "${STEAM_FRAME_LLVM}/bin/clang.exe" OR NOT EXISTS "${STEAM_FRAME_SYSROOT}/usr/include")
    message(FATAL_ERROR "Set STEAM_FRAME_LLVM and STEAM_FRAME_SYSROOT (see xrviewer/build-steam-frame.ps1)")
endif()

set(CMAKE_SYSROOT "${STEAM_FRAME_SYSROOT}")
set(CMAKE_LIBRARY_ARCHITECTURE aarch64-linux-gnu)
set(CMAKE_C_COMPILER "${STEAM_FRAME_LLVM}/bin/clang.exe")
set(CMAKE_CXX_COMPILER "${STEAM_FRAME_LLVM}/bin/clang++.exe")
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_AR "${STEAM_FRAME_LLVM}/bin/llvm-ar.exe" CACHE FILEPATH "")
set(CMAKE_RANLIB "${STEAM_FRAME_LLVM}/bin/llvm-ranlib.exe" CACHE FILEPATH "")
set(CMAKE_STRIP "${STEAM_FRAME_LLVM}/bin/llvm-strip.exe" CACHE FILEPATH "")

# C++ 標準ライブラリは Filament の配布版と同じ libc++。sysroot には静的版しか無い = 実機に libc++ は
# 要らない。NDK の Clang は既定で compiler-rt / libunwind を探すので、Debian の libgcc に戻す。
set(CMAKE_CXX_FLAGS_INIT "-stdlib=libc++")
set(CMAKE_CXX_STANDARD_LIBRARIES_INIT "-lc++abi")
set(CMAKE_EXE_LINKER_FLAGS_INIT
    "-fuse-ld=lld --rtlib=libgcc --unwindlib=libgcc -L\"${STEAM_FRAME_SYSROOT}/usr/lib/llvm-19/lib\"")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${CMAKE_EXE_LINKER_FLAGS_INIT}")

# ライブラリとヘッダーは sysroot だけから探す（Windows 側の物を混ぜない）。
set(CMAKE_FIND_ROOT_PATH "${STEAM_FRAME_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
