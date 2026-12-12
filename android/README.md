# Charon XR ビューア（Quest / Pico のスタンドアロン）

PC を使わずに、Meta Quest / Pico 4 の上で Charon のシーンを見るための第 1 段です。
**物理はありません**。シーン文書（`assets/scenes/*.xml`）を設計の姿勢のまま描き、
コントローラで歩いて見回せます。描画と OpenXR が HMD の上で動くことと、どれだけ
描けるかを確かめるための殻です（物理・音・UI・エディタは次の段）。

**普通の Android スマホでも動きます（画面モード）**: OpenXR のランタイムが無い機器では、
HMD の目の代わりにスマホの画面へ 1 枚の絵を描きます。描く経路（Filament の Android 版・
Vulkan・マテリアル・アセット）は HMD と同じなので、HMD に入れる前の確かめに使えます
（下の「5. スマホで試す」）。

- 本体: `src/xrviewer/`（シーンを置く `ViewerScene`・ループの `XrViewerApp`）
- ネイティブのビルド: `xrviewer/CMakeLists.txt`（PC 版と Android 版で同じファイル）
- Android の入口: `android/app/src/main/cpp/android_main.cpp`（NativeActivity）

描く物: ボディの形（箱・球・glTF / スプラットのメッシュ）・プレハブの部品・地面・
ライト・環境光と背景・`<visual>`。描かない物（ログに出る）: テレイン・水・流体・布・
ソフトボディ・車両の組み込みの見た目・ケーブル・パーティクル・UI・音。
重いシーンはそのまま遅くなります（エンジンは画質を自動で落としません）。

## 操作

| 入力 | 動き |
|---|---|
| 左スティック | 歩く（頭の向きに進む） |
| 左スティックの押し込み | 走る |
| 右スティック 左右 | 回る（シーンの XR カメラの設定 = 既定は 30° ずつ） |
| 右スティック 上下 | 上下に動く（XR カメラが `locomotion="fly"` のシーンだけ） |

画面モード（スマホ）:

| 入力 | 動き |
|---|---|
| 画面の左半分に触れてずらす | 歩く（ずらした向きへ。大きくずらすと走る） |
| 画面の右半分をドラッグ | 見回す |

PC の画面モードの窓: 左ドラッグ = 見回す、W / A / S / D = 歩く、Space / C = 上下（fly）、
Shift = 走る、Esc = 閉じる。

立ち位置はシーンの最初の XR カメラ（`<camera type="xr">`）。無ければカメラ 0 の
視点の真下の地面に立ちます。当たり判定は無く、壁も床も抜けられます。

## 1. PC で先に確かめる（HMD の Air Link / Quest Link / Pico Connect）

Android 版と同じコードを PC でビルドして、今の PC VR の環境で見られます。

```powershell
cmake -S xrviewer -B build-xrviewer -G "Visual Studio 18 2026"
```

```powershell
cmake --build build-xrviewer --config Release
```

```powershell
build-xrviewer\Release\CharonXrViewer.exe xr_gallery
```

HMD が無い（OpenXR が使えない）ときは、画面モードの窓で開きます（スマホと同じ経路）。
HMD があっても窓で見たいときは `--screen`:

```powershell
build-xrviewer\Release\CharonXrViewer.exe xr_gallery --screen
```

シーンとアセットが読めるかだけを確かめる（窓も OpenXR も使わない）:

```powershell
build-xrviewer\Release\CharonXrViewer.exe xr_gallery --check
```

このビルドが作る `build-xrviewer/assets/` を、Android 版もそのまま使います
（マテリアルは PC 向けとモバイル向けの両方で作ってあります）。

## 2. Android のビルドに要る物（初回だけ）

1. **Android Studio** を入れる（JDK と Android SDK も一緒に入る）。
2. Android Studio の **SDK Manager → SDK Tools** で次を入れる:
   - NDK (Side by side) **30.0.16248370**（`app/build.gradle.kts` の `ndkVersion`。Filament 1.81.2 の
     Android 版を作った NDK と同じ版でないとリンクが通らない）
   - CMake **3.22.1**
   - Android SDK Platform-Tools（adb）
   - SDK Platforms の **API 37**（`compileSdk`。Java のコードは無いので手元にある版でよい）
   - NDK と CMake は、入っていなければ Gradle の同期・ビルドが自動で入れる（SDK のライセンスに
     同意済みなら）。Android Gradle Plugin は 9.5.0（Android Studio 2026.2 の Gradle 9.6 用。
     8.x は Gradle 9 で同期が `Project.exec` の NoSuchMethodError で止まる）。
3. **Filament の Android 版**を置く: Filament のリリース v1.81.2 の
   `filament-v1.81.2-android-native.tgz` を展開して
   `third_parties/filament-v1.81.2-android-native/` に置く（`include/` と `lib/arm64-v8a/` が
   その直下か、`filament/` の下にある形。どちらでも読める）。`.gitignore` 済み。
4. サブモジュール（`third_parties/openxr`・`filament-bluevk`・`eigen`・`stb`・`cgltf`・`json`）が
   取れていること。

## 3. APK を作る

Android Studio で `android/` フォルダを開き、**Build → Build App Bundle(s) / APK(s) →
Build APK(s)**。初回は Gradle の wrapper を作るか聞かれるので作ってよい（Android Gradle
Plugin の版を上げるよう勧められたら上げてよい）。

コマンドラインなら（wrapper ができた後）:

```powershell
cd android; .\gradlew assembleDebug
```

APK は `android/app/build/outputs/apk/debug/app-debug.apk`。

## 4. HMD に入れて動かす

HMD を開発者モードにする:
- **Quest**: スマホの Meta Horizon アプリ → デバイス → 開発者モードをオン（Meta の開発者
  アカウントが要る）。
- **Pico 4**: 設定 → 概要 → ソフトウェアのバージョンを数回押す → 開発者 → USB デバッグをオン。

USB でつないで、HMD の中で「USB デバッグを許可」を選ぶ。

```powershell
adb devices
```

```powershell
adb install -r android\app\build\outputs\apk\debug\app-debug.apk
```

assets（シーン・モデル・マテリアル）は APK に入れず、アプリの領域へ送ります
（シーンを差し替えても APK を作り直さなくてよい）。先に 1 度アプリを起動すると
フォルダができます:

```powershell
adb shell am start -n com.wizapply.charon.xrviewer/android.app.NativeActivity
```

```powershell
adb push build-xrviewer\assets /sdcard/Android/data/com.wizapply.charon.xrviewer/files/
```

シーンを選んで起動する（既定は xr_gallery）:

```powershell
adb shell am start -S -n com.wizapply.charon.xrviewer/android.app.NativeActivity -e scene xr_gallery
```

ログ（読み込んだ物・描かなかった物・5 秒ごとの fps）:

```powershell
adb logcat -s Charon
```

HMD のアプリ一覧では「提供元不明」（Quest）/「不明なソース」（Pico）の中に Charon XR が
出ます。

## 5. スマホで試す（画面モード）

要るのは **arm64 で Vulkan 1.1 に対応した Android 10 以降のスマホ**（ここ数年の機種なら
たいてい当てはまる）。APK と assets は HMD と同じ物です。

1. スマホを開発者モードにする: 設定 → 端末情報（デバイス情報）→ **ビルド番号を 7 回
   押す** → 設定 → システム → 開発者向けオプション → **USB デバッグ**をオン。
2. USB でつなぎ、スマホに出る「USB デバッグを許可しますか」で許可する。
3. 上の「4.」と同じ手順で APK を入れ、1 度起動してから assets を送り、もう一度起動する:

```powershell
adb install -r android\app\build\outputs\apk\debug\app-debug.apk
```

```powershell
adb shell am start -n com.wizapply.charon.xrviewer/android.app.NativeActivity
```

```powershell
adb push build-xrviewer\assets /sdcard/Android/data/com.wizapply.charon.xrviewer/files/
```

```powershell
adb shell am start -S -n com.wizapply.charon.xrviewer/android.app.NativeActivity -e scene xr_gallery
```

スマホのアプリ一覧にも「Charon XR」が出るので、2 回目からはタップで開けます。
OpenXR のランタイムが無いので、ログに `OpenXR is not available ... drawing to the screen
instead` と出て画面モードになります（HMD で画面モードを試したいときは `-e screen 1`）。
起動しない・黒いままのときは `adb logcat -s Charon` のログを見ます（Filament 自体のログは
`adb logcat -s Filament`）。

`build-xrviewer/assets` には全シーンのモデルが入っていて 100 MB ほどあります。

## 確かめたこと / 未確認のこと

確かめたこと:
- Android 版のビルド（Android Studio 2026.2 の Gradle 9.6・AGP 9.5.0・NDK 30.0.16248370、
  コマンドラインの `gradlew assembleDebug`）。
- スマホ（AQUOS A401SH・Android 16・Adreno・Vulkan 1.3）の画面モード: OpenXR のランタイムが
  無いと画面モードへ切り替わる、assets が無いと理由を出して終わる、xr_gallery が
  2244 × 1080 で 80〜105 fps で描ける。

未確認（HMD で最初に詰まりそうな所）:
- OpenXR のローダーの初期化（`xrInitializeLoaderKHR`）とインスタンスの作成（ランタイムのある端末）
- `VulkanPlatformAndroid` を継いだ OpenXR の Vulkan（HMD の GPU でのデバイスの作成）
- Pico 4 のコントローラのバインディング（`XR_BD_controller_interaction`）
- スマホのタッチの操作の感触
