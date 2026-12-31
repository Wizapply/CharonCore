#!/usr/bin/env bash
# Linux ARM64 のビルド環境で実行する。Steam Frame 実機への転送は行わない。
set -euo pipefail
export LC_ALL=C
if [[ $(uname -s) != Linux || $(uname -m) != aarch64 ]]; then
    echo "Run this script in a Linux ARM64 build environment. See docs/dev/xr-viewer.md." >&2
    exit 1
fi

root=$(cd "$(dirname "$0")/.." && pwd)
out="$root/build-steam-frame"
filament=${FILAMENT_SRC:-"$root/third_parties/filament-1.81.2"}
filament_root=${FILAMENT_ROOT:-"$out/filament-install"}
chrono=${CHRONO_SRC:-"$root/third_parties/chrono"}
export CC=${CC:-clang}
export CXX=${CXX:-clang++}
export CMAKE_BUILD_PARALLEL_LEVEL=${CMAKE_BUILD_PARALLEL_LEVEL:-4}
for tool in "$CC" "$CXX" cmake ninja readelf; do
    command -v "$tool" >/dev/null || { echo "Missing build tool: $tool" >&2; exit 1; }
done
for file in "$chrono/src/chrono/ChConfig.h.in" \
            "$root/third_parties/eigen/Eigen/Core" "$root/third_parties/openxr/CMakeLists.txt"; do
    [[ -f "$file" ]] || { echo "Missing source: $file (see docs/dev/xr-viewer.md)" >&2; exit 1; }
done

# 依存と本体で Clang / libc++ を揃える。公式の arm-linux 版を指定すれば再構築は不要。
release=(-G Ninja -DCMAKE_BUILD_TYPE=Release)
if [[ -z ${FILAMENT_ROOT:-} ]]; then
    cmake -S "$filament" -B "$out/filament" "${release[@]}" \
        -DCMAKE_INSTALL_PREFIX="$filament_root" -DDIST_ARCH=aarch64 \
        -DUSE_STATIC_LIBCXX=ON -DFILAMENT_BUILD_TESTING=OFF \
        -DFILAMENT_SKIP_SAMPLES=ON -DFILAMENT_SKIP_SDL2=ON \
        -DFILAMENT_SUPPORTS_OPENGL=OFF -DFILAMENT_SUPPORTS_WEBGPU=OFF -DFILAMENT_SUPPORTS_VULKAN=ON
    cmake --build "$out/filament" --target install
fi
matc=${MATC:-"$filament_root/bin/matc"}
[[ -x "$matc" ]] || { echo "Set MATC to a runnable Filament 1.81.2 matc" >&2; exit 1; }

# 布の別系と主系で共有されるプロファイラは無効にする。ソースは書き換えない。
cmake -S "$chrono" -B "$out/chrono" "${release[@]}" \
    -DCMAKE_INSTALL_PREFIX="$out/chrono-install" \
    "-DCMAKE_CXX_FLAGS=-stdlib=libc++ -DCH_NO_PROFILE=1" \
    -DEIGEN3_INCLUDE_DIR="$root/third_parties/eigen" \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_DEMOS=OFF -DBUILD_TESTING=OFF -DBUILD_BENCHMARKING=OFF \
    -DCH_USE_SIMD=OFF -DCH_ENABLE_OPENMP=OFF -DCMAKE_DISABLE_FIND_PACKAGE_OpenMP=ON \
    -DCMAKE_DISABLE_FIND_PACKAGE_MPI=ON -DCMAKE_DISABLE_FIND_PACKAGE_TBB=ON
cmake --build "$out/chrono" --target install

cmake -S "$root/xrviewer" -B "$out/viewer" "${release[@]}" \
    -DCHARON_STEAM_FRAME=ON -DCHARON_XRVIEWER_ENGINE=ON \
    -DFILAMENT_ROOT="$filament_root" -DMATC="$matc" -DCHARON_CHRONO_ROOT="$out/chrono-install" \
    -DCMAKE_CXX_FLAGS=-stdlib=libc++ -DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ \
    "-DCMAKE_CXX_STANDARD_LIBRARIES=-l:libc++.a -l:libc++abi.a"
cmake --build "$out/viewer" --target CharonXrViewer

# 過去に転送したファイルが残らないよう、毎回新しいフォルダにまとめる。
package=$(mktemp -d "$out/package.XXXXXXXX")
cmake --install "$out/viewer" --prefix "$package" --config Release
exe="$package/CharonXrViewer"
header=$(readelf -h "$exe")
if [[ ! -x "$exe" || "$header" != *AArch64* || "$header" != *ELF64* ||
      ! -s "$package/assets/shaded.filamat" || ! -s "$package/assets/scenes/xr_gallery.xml" ]]; then
    echo "Incomplete Steam Frame package: $package" >&2
    exit 1
fi
readelf -d "$exe" | grep NEEDED
echo "SteamOS Devkit Client - Local Folder: $package"
