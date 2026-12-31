# Charon XR ビューア（Quest / Pico のスタンドアロン）

PC を使わずに、Meta Quest / Pico 4 の上で Charon のシーンを動かすための殻です。
**本体と同じエンジン（Scene + Chrono の物理）で動きます**（Android 版も PC 版も）: シーン文書
（`assets/scenes/*.xml`）を読み、物理・制御器・イベント・布・パーティクル・プレハブ・音などの係を
本体と同じ順番で回し、OpenXR で HMD の両目へ描きます（手で掴む・テレポートも本体の xr モードと
同じ）。無いのは配信・ブラウザ・エディタ・AI です。音は本体と同じミキサー（2D / 3D・距離の減衰・
ドップラー）で作り、Android は **AAudio**、PC は GStreamer（本体の Window / OpenXR モードと同じ出口 =
OS の既定の音声デバイス）へ出します。耳は見ているカメラ（HMD なら頭の位置と向き）。

**普通の Android スマホでも動きます（画面モード）**: OpenXR のランタイムが無い機器では、
HMD の目の代わりにスマホの画面へ 1 枚の絵を描きます。描く経路（Filament の Android 版・
Vulkan・マテリアル・アセット）と物理は HMD と同じなので、HMD に入れる前の確かめに使えます
（下の「5. スマホで試す」）。

- 本体: `src/xrviewer/EngineApp.cpp`（エンジン版。Scene・物理のスレッド・OpenXR / 画面モードの
  ループ）。物理のループと係の登録は本体の main と共用（`src/app/PhysicsLoop.cpp`・
  `src/app/EngineComponents.cpp`）、ソースの一覧も共用（`cmake/CharonSources.cmake`）。
- 音の出口: `src/xrviewer/AudioDevice.h`（Android = `AudioDeviceAAudio.cpp`、PC = `AudioDeviceGst.cpp`、
  GStreamer の無い PC = `AudioDeviceNone.cpp` で音なし）。Android で読める音は WAV だけ（.ogg などは未）。
- 物理なしの版: `src/xrviewer/ViewerScene.cpp` + `XrViewerApp.cpp`（シーンを設計の姿勢のまま
  描くだけ）。CMake の `CHARON_XRVIEWER_ENGINE=OFF`、または Chrono が無いとき（Android は
  `third_parties/chrono-android-install`、PC は本体と同じ `third_parties/chrono-install`）はこちら。
- ネイティブのビルド: `xrviewer/CMakeLists.txt`（PC 版と Android 版で同じファイル）
- Android の入口: `android/app/src/main/cpp/android_main.cpp`（NativeActivity）

描かない物（物理なしの版）: テレイン・水・流体・布・ソフトボディ・車両の組み込みの見た目・
ケーブル・パーティクル・UI・音。エンジン版は本体と同じく描いて鳴らす。
重いシーンはそのまま遅くなります（エンジンは画質を自動で落としません。物理が追いつかなければ
本体と同じくスローモーションになる = 性能はシーン設計の責任）。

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
| 左下のスティック | 歩く（倒した向きへ。外の輪を越えると走る = 橙） |
| 右下のスティック（水色） | 回る（左右 = 向きを変える、上下 = 見上げる / 見下ろす） |
| スティックの外で物に触れてドラッグ | 掴んで動かす（離すと放す。イベントアセット `pickup_touch`。エンジン版だけ） |

PC の画面モードの窓: 左ドラッグ = 物の上なら掴む（`pickup`）、右ドラッグ = 見回す、W / A / S / D = 歩く、Space / C = 上下（fly）、
Shift = 走る、Esc = 閉じる。

立ち位置はシーンの最初の XR カメラ（`<camera type="xr">`）。無ければカメラ 0 の
視点の真下の地面に立ちます。当たり判定は無く、壁も床も抜けられます。

## 1. PC で先に確かめる（HMD の Air Link / Quest Link / Pico Connect）

Android 版と同じコードを PC でビルドして、今の PC VR の環境で見られます（エンジン版。Chrono は
本体と同じ `third_parties/chrono-install` を使い、DLL は exe の隣へ写る。GStreamer は本体と同じく
PATH にあること = 音の出口と WAV 以外の音の読み手）。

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
5. **Android 用の Chrono 10.0.0** を作る（エンジン版に要る。無ければ物理なしの版でビルドされる）:

   ```powershell
   .\android\build-chrono-android.ps1 -Download
   ```

   ソースのアーカイブ（GitHub の projectchrono/chrono のタグ 10.0.0、約 500 MB）を取って
   `third_parties/chrono-src-10.0.0/` に展開し（data/ と doxygen/ は外す）、NDK で
   `third_parties/chrono-android-install/`（`lib/libChrono_core.a`）へ作る。ソースが既にあれば
   `-Download` は要らない。作るのは本体（Core + FEA）だけで、Multicore（OpenMP）・Parsers は無い
   = Android のエンジンはいつも Core（流体粒子は作れない）。スクリプトはソースに 3 つ手直しを
   当てる（空の `data/`、HACD の `__ANDROID__`、内蔵のプロファイラを切る `CH_NO_PROFILE` =
   プロファイラは大域の状態を持ち、布の別の系をワーカースレッドで解くと主の系と取り合って
   落ちた）。どれも `.gitignore` 済みのフォルダの中。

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
  コマンドラインの `gradlew assembleDebug`）。エンジン版の APK は約 28 MB（libcharonxr.so は
  strip して約 18 MB）。
- スマホ（AQUOS A401SH・Android 16・Adreno・Vulkan 1.3）の画面モード: OpenXR のランタイムが
  無いと画面モードへ切り替わる、assets が無いと理由を出して終わる。物理なしの版で xr_gallery が
  2244 × 1080 で 80〜105 fps。
- PC 版（エンジン版、`--screen`）: earthquake が 165 fps（画面のリフレッシュ）・物理は実時間 1.0 倍・
  布の失敗 0、audio の見本で音が出る（GStreamer の autoaudiosink）。
- スマホの AAudio: 48000 Hz・ステレオ・int16 で開ける（burst 192 フレーム）、audio の見本と
  earthquake の再生中に Android の再生の一覧（`dumpsys audio`）で started、audio の見本が
  スピーカーから鳴る（耳で確認）。
- エンジン版で earthquake（ボディ 102・接触 約 700・布 8 枚）: 部屋が地震波形どおりに揺れ、
  家具が滑る・倒れる（姿見・フロアランプ）、カーテンが揺れる（振れの最大 0.45 m = Windows の
  0.42〜0.47 m と同じ程度、布の失敗 0）。物理は実時間の 0.45〜1.0 倍（物理のスレッドが 1 コアを
  使い切る。スマホの温度で変わる）、描画 11〜30 fps。数分回して落ちない。

未確認（HMD で最初に詰まりそうな所）:
- OpenXR のローダーの初期化（`xrInitializeLoaderKHR`）とインスタンスの作成（ランタイムのある端末）
- `VulkanPlatformAndroid` を継いだ OpenXR の Vulkan（HMD の GPU でのデバイスの作成）
- Pico 4 のコントローラのバインディング（`XR_BD_controller_interaction`）
- エンジン版の手（掴む・テレポート）と UI の板
- スマホのタッチの操作の感触
- 音の聞こえ方（3D の定位・ドップラー・途切れ）と、ヘッドホンの抜き差しで AAudio を開き直す所
