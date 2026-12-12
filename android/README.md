# Charon XR ビューア（Quest / Pico のスタンドアロン）

PC を使わずに、Meta Quest / Pico 4 の上で Charon のシーンを見るための第 1 段です。
**物理はありません**。シーン文書（`assets/scenes/*.xml`）を設計の姿勢のまま描き、
コントローラで歩いて見回せます。描画と OpenXR が HMD の上で動くことと、どれだけ
描けるかを確かめるための殻です（物理・音・UI・エディタは次の段）。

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

HMD が無くても、シーンとアセットが読めるかだけは確かめられます:

```powershell
build-xrviewer\Release\CharonXrViewer.exe xr_gallery --check
```

このビルドが作る `build-xrviewer/assets/` を、Android 版もそのまま使います
（マテリアルは PC 向けとモバイル向けの両方で作ってあります）。

## 2. Android のビルドに要る物（初回だけ）

1. **Android Studio** を入れる（JDK と Android SDK も一緒に入る）。
2. Android Studio の **SDK Manager → SDK Tools** で次を入れる:
   - NDK (Side by side) **27.2.12479018**（`app/build.gradle.kts` の `ndkVersion`）
   - CMake **3.22.1**
   - Android SDK Platform-Tools（adb）
   - SDK Platforms の **Android 14（API 34）**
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

## 未確認のこと

このフォルダは Android のビルド環境の無い PC で書いたので、**Android 版はビルドも
実機での動作も確かめていません**。確かめたのは PC 版（同じ `src/xrviewer/`）の
ビルドと、ヘッドレスでのシーンの読み込み（`--check`）まで。HMD で最初に詰まりそうな所:

- Filament の Android 版の配布物のライブラリ名（`xrviewer/CMakeLists.txt` は無い物を
  飛ばしてリンクする。未解決のシンボルが出たら、`lib/arm64-v8a/` の中を見て足す）
- OpenXR のローダーの初期化（`xrInitializeLoaderKHR`）とインスタンスの作成
- `VulkanPlatformAndroid` を継いだ OpenXR の Vulkan（HMD の GPU でのデバイスの作成）
- Pico 4 のコントローラのバインディング（`XR_BD_controller_interaction`）
