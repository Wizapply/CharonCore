# Android（arm64-v8a）用の Chrono 10.0.0 を作る（XR ビューアのエンジン版が使う。android/README.md の「2.」）。
#
#   .\android\build-chrono-android.ps1            # ソースが third_parties/chrono-src-10.0.0 にあるとき
#   .\android\build-chrono-android.ps1 -Download  # ソースのアーカイブ（約 500 MB）を GitHub から取ってくる
#
# 出力: third_parties/chrono-android-install（include/ と lib/libChrono_core.a。.gitignore 済み）。
# 作るのは Chrono 本体（Core + FEA）だけ: Multicore（OpenMP / Thrust）・Parsers・MPI・TBB・デモは無し。
#
# ソースに当てる手直し（何度流しても同じ結果になる）:
#   1. data/ を空で作る … Chrono の CMake は data/ を必ずインストールへ写す（アーカイブから
#      data/ を外して展開するので、無いと configure が止まる）。
#   2. HACD の __ANDROID__ … hacdMicroAllocator.h が Android を知らず "Unknown platform!" で止まる
#      （中身は Linux と同じでよい）。
#   3. 内蔵のプロファイラを切る（CH_NO_PROFILE）… 大域の状態を持ちスレッドに対して安全でない。
#      布（<cloth>）は布ごとの別の ChSystem をワーカースレッドで解くので、主の系と同時に
#      衝突判定が走ると Start_Profile で落ちた（スマホの earthquake で 11 秒後に SIGSEGV）。
param(
    [switch]$Download,
    [string]$Ndk = "30.0.16248370",
    [int]$Jobs = 0
)
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$tp = Join-Path $root "third_parties"
$src = Join-Path $tp "chrono-src-10.0.0"
$build = Join-Path $tp "chrono-android-build"
$install = Join-Path $tp "chrono-android-install"
$sdk = Join-Path $env:LOCALAPPDATA "Android\Sdk"
$toolchain = Join-Path $sdk "ndk\$Ndk\build\cmake\android.toolchain.cmake"
$ninja = Join-Path $sdk "cmake\3.22.1\bin\ninja.exe"
if (-not (Test-Path $toolchain)) { throw "NDK $Ndk not found: $toolchain (install it from the SDK Manager)" }
if (-not (Test-Path $ninja)) { throw "Ninja not found: $ninja (install CMake 3.22.1 from the SDK Manager)" }
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) { $cmake = Join-Path $sdk "cmake\3.22.1\bin\cmake.exe" }
if ($Jobs -lt 1) { $Jobs = [Environment]::ProcessorCount }

# ---- ソース ------------------------------------------------------------------------------
if (-not (Test-Path (Join-Path $src "CMakeLists.txt"))) {
    if (-not $Download) {
        throw "Chrono source not found at $src. Run with -Download, or extract chrono-10.0.0.tar.gz there."
    }
    $tmp = Join-Path $tp "chrono-dl"
    New-Item -ItemType Directory -Force $tmp | Out-Null
    $archive = Join-Path $tmp "chrono-10.0.0.tar.gz"
    Write-Host "downloading Chrono 10.0.0 source ..."
    Invoke-WebRequest -Uri "https://codeload.github.com/projectchrono/chrono/tar.gz/refs/tags/10.0.0" -OutFile $archive
    Write-Host "extracting (without data/ and doxygen/) ..."
    tar -xzf $archive -C $tp --exclude "chrono-10.0.0/data" --exclude "chrono-10.0.0/doxygen"
    Rename-Item (Join-Path $tp "chrono-10.0.0") $src
    Remove-Item -Recurse -Force $tmp
}

# ---- 手直し ------------------------------------------------------------------------------
New-Item -ItemType Directory -Force (Join-Path $src "data") | Out-Null
$hacd = Join-Path $src "src\chrono_thirdparty\HACD\hacdMicroAllocator.h"
$text = [IO.File]::ReadAllText($hacd)
if ($text -notmatch "__ANDROID__") {
    $text = $text.Replace("#elif __gnu_linux__", "#elif __gnu_linux__ || __ANDROID__")
    [IO.File]::WriteAllText($hacd, $text)
    Write-Host "patched: HACD knows __ANDROID__"
}
$prof = Join-Path $src "src\chrono\utils\ChProfiler.h"
$text = [IO.File]::ReadAllText($prof)
if ($text -notmatch "(?m)^#define CH_NO_PROFILE 1") {
    $text = $text.Replace("// #define CH_NO_PROFILE 1",
        "// Charon: the profiler keeps global state and races when several ChSystem step on`n" +
        "// different threads (the cloth solves its own systems on worker threads).`n" +
        "#define CH_NO_PROFILE 1")
    [IO.File]::WriteAllText($prof, $text)
    Write-Host "patched: Chrono profiler disabled"
}

# ---- configure / build / install ---------------------------------------------------------
# Windows PowerShell 5.1 は外部コマンドの標準エラー（CMake の警告）を "Stop" で例外にするので、
# ここからは終了コードで判断する。
$ErrorActionPreference = "Continue"
& $cmake -S $src -B $build -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_shared `
    -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$install" `
    -DBUILD_SHARED_LIBS=OFF -DBUILD_DEMOS=OFF -DBUILD_TESTING=OFF -DBUILD_BENCHMARKING=OFF `
    -DCH_ENABLE_OPENMP=OFF -DCH_USE_SIMD=OFF `
    "-DEIGEN3_INCLUDE_DIR=$(Join-Path $tp 'eigen')" `
    -DCMAKE_DISABLE_FIND_PACKAGE_MPI=ON -DCMAKE_DISABLE_FIND_PACKAGE_TBB=ON `
    -DCMAKE_DISABLE_FIND_PACKAGE_OpenMP=ON
if ($LASTEXITCODE -ne 0) { throw "Chrono configure failed" }
& $cmake --build $build -j $Jobs
if ($LASTEXITCODE -ne 0) { throw "Chrono build failed" }
& $cmake --install $build | Out-Null
if ($LASTEXITCODE -ne 0) { throw "Chrono install failed" }
Write-Host "done: $install"
