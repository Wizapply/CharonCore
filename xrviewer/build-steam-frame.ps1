# Windows から Steam Frame（Linux ARM64）版の XR ビューアをクロスビルドする（docs/dev/xr-viewer.md）。
# WSL も Linux も要らない。Linux ARM64 の環境で作るときは build-steam-frame.sh を使う。
#
#   .\xrviewer\build-steam-frame.ps1            # Filament の ARM64 版が third_parties にあるとき
#   .\xrviewer\build-steam-frame.ps1 -Download  # 無ければ GitHub から取ってくる（約 74 MB）
#
# 必要な物: Android SDK の NDK と CMake 3.22.1（Ninja）、Python 3、Windows 版の Filament（matc.exe）。
# 出力（build-steam-frame/。.gitignore 済み。sysroot/ と chrono-install/ は次回も使う）:
#   package/            … SteamOS Devkit Client の Local Folder に指定するフォルダ
#   steam-frame.tar.gz  … 同じ中身に実行権限を付けた物（Windows のフォルダは実行権限を持てない）
# 実機への転送はしない。GStreamer は入れないので音は出ない。
param(
    [switch]$Download,
    [string]$Ndk = "30.0.16248370",
    [int]$Jobs = 0
)
$ErrorActionPreference = "Stop"

$root = (Split-Path -Parent $PSScriptRoot).Replace("\", "/")
$out = "$root/build-steam-frame"
$tp = "$root/third_parties"
$sdk = "$env:LOCALAPPDATA/Android/Sdk".Replace("\", "/")
$llvm = "$sdk/ndk/$Ndk/toolchains/llvm/prebuilt/windows-x86_64"
$ninja = "$sdk/cmake/3.22.1/bin/ninja.exe"
$filament = "$tp/filament-v1.81.2-arm-linux"
$matc = "$tp/filament-v1.81.2-windows/bin/matc.exe"
$files = "$PSScriptRoot/steam_frame_files.py"
if (-not (Test-Path "$llvm/bin/clang++.exe")) { throw "NDK $Ndk not found: $llvm (install it from the SDK Manager)" }
if (-not (Test-Path $ninja)) { throw "Ninja not found: $ninja (install CMake 3.22.1 from the SDK Manager)" }
if (-not (Test-Path $matc)) { throw "matc not found: $matc (the Windows Filament release. See README.md)" }
foreach ($f in "chrono/src/chrono/ChConfig.h.in", "eigen/Eigen/Core", "openxr/CMakeLists.txt") {
    if (-not (Test-Path "$tp/$f")) { throw "Missing source: $tp/$f (git submodule update --init --recursive)" }
}
$python = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $python) { throw "Python 3 not found" }
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) { $cmake = "$sdk/cmake/3.22.1/bin/cmake.exe" }
if ($Jobs -lt 1) { $Jobs = [Environment]::ProcessorCount }
New-Item -ItemType Directory -Force $out | Out-Null

# ---- Filament の公式 ARM64 版 --------------------------------------------------------------
if (-not (Test-Path "$filament/filament/include/filament/Engine.h")) {
    if (-not $Download) {
        throw "Filament for Linux ARM64 not found at $filament. Run with -Download, or extract filament-v1.81.2-arm-linux.tgz there."
    }
    $archive = "$out/filament-v1.81.2-arm-linux.tgz"
    Write-Host "downloading Filament 1.81.2 (Linux ARM64) ..."
    $ProgressPreference = "SilentlyContinue"  # 進み具合の表示があると 5.1 では桁違いに遅い
    Invoke-WebRequest -UseBasicParsing -OutFile $archive `
        -Uri "https://github.com/google/filament/releases/download/v1.81.2/filament-v1.81.2-arm-linux.tgz"
    if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne "79336dc201347e72cb115344353d06e5b9dd939a7dda6f6ddf3a35a888a7b783") {
        Remove-Item $archive
        throw "SHA-256 mismatch: filament-v1.81.2-arm-linux.tgz"
    }
    New-Item -ItemType Directory -Force $filament | Out-Null
    & "$env:SystemRoot\System32\tar.exe" -xzf $archive -C $filament
    if ($LASTEXITCODE -ne 0) { throw "Filament extract failed" }
    Remove-Item $archive
}

# Windows PowerShell 5.1 は外部コマンドの標準エラー（CMake の警告）を "Stop" で例外にするので、
# ここからは終了コードで判断する。
$ErrorActionPreference = "Continue"

# ---- Linux ARM64 のヘッダーとライブラリ ------------------------------------------------------
& $python -I $files sysroot "$out/debs" "$out/sysroot"
if ($LASTEXITCODE -ne 0) { throw "sysroot failed" }

$common = @(
    "-G", "Ninja", "-DCMAKE_MAKE_PROGRAM=$ninja", "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_TOOLCHAIN_FILE=$root/xrviewer/steam-frame-toolchain.cmake",
    "-DSTEAM_FRAME_LLVM=$llvm", "-DSTEAM_FRAME_SYSROOT=$out/sysroot")

# ---- Chrono（build-steam-frame.sh と同じ構成。プロファイラは布の別系と競合するので切る）----------
& $cmake -S "$tp/chrono" -B "$out/chrono" @common "-DCMAKE_INSTALL_PREFIX=$out/chrono-install" `
    "-DCMAKE_CXX_FLAGS=-stdlib=libc++ -DCH_NO_PROFILE=1" "-DEIGEN3_INCLUDE_DIR=$tp/eigen" `
    -DBUILD_SHARED_LIBS=OFF -DBUILD_DEMOS=OFF -DBUILD_TESTING=OFF -DBUILD_BENCHMARKING=OFF `
    -DCH_USE_SIMD=OFF -DCH_ENABLE_OPENMP=OFF -DCMAKE_DISABLE_FIND_PACKAGE_OpenMP=ON `
    -DCMAKE_DISABLE_FIND_PACKAGE_MPI=ON -DCMAKE_DISABLE_FIND_PACKAGE_TBB=ON
if ($LASTEXITCODE -ne 0) { throw "Chrono configure failed" }
& $cmake --build "$out/chrono" -j $Jobs
if ($LASTEXITCODE -ne 0) { throw "Chrono build failed" }
& $cmake --install "$out/chrono" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "Chrono install failed" }

# ---- ビューア ----------------------------------------------------------------------------
& $cmake -S "$root/xrviewer" -B "$out/viewer" @common `
    -DCHARON_STEAM_FRAME=ON -DCHARON_XRVIEWER_ENGINE=ON `
    "-DFILAMENT_ROOT=$filament/filament" "-DMATC=$matc" "-DCHARON_CHRONO_ROOT=$out/chrono-install"
if ($LASTEXITCODE -ne 0) { throw "viewer configure failed" }
& $cmake --build "$out/viewer" --target CharonXrViewer -j $Jobs
if ($LASTEXITCODE -ne 0) { throw "viewer build failed" }

# ---- まとめ（前回のファイルが残らないように作り直す）------------------------------------------
$package = "$out/package"
if (Test-Path $package) { Remove-Item -Recurse -Force $package -ErrorAction Stop }
& $cmake --install "$out/viewer" --prefix $package --config Release | Out-Null
if ($LASTEXITCODE -ne 0) { throw "package failed" }
$exe = "$package/CharonXrViewer"
$header = (& "$llvm/bin/llvm-readelf.exe" -h $exe) -join "`n"
if ($header -notmatch "ELF64" -or $header -notmatch "AArch64") { throw "Not a Linux ARM64 executable: $exe" }
foreach ($f in "assets/shaded.filamat", "assets/scenes/xr_gallery.xml") {
    if (-not (Test-Path "$package/$f")) { throw "Incomplete Steam Frame package: $package/$f is missing" }
}
& $python -I $files archive $package "$out/steam-frame.tar.gz"
if ($LASTEXITCODE -ne 0) { throw "archive failed" }
& "$llvm/bin/llvm-readelf.exe" -d $exe | Select-String "NEEDED" | ForEach-Object { $_.Line.Trim() }
Write-Host "SteamOS Devkit Client - Local Folder: $package"
Write-Host "with the executable bit: $out/steam-frame.tar.gz"
