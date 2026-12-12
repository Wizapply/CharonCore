// Charon XR ビューア（Quest / Pico のスタンドアロン）の APK。
// ネイティブのビルドは ../../xrviewer/CMakeLists.txt（PC 版と同じファイル）。
plugins {
    id("com.android.application")
}

// XR ビューアのソースのあるリポジトリの根（android/ の 1 つ上）。
val charonRoot: File = rootProject.projectDir.parentFile

android {
    namespace = "com.wizapply.charon.xrviewer"
    // Java のコードは無い（NativeActivity だけ）ので、手元の SDK にある版でよい。
    compileSdk = 37
    // Filament 1.81.2 の Android 版を作った NDK と同じ r30（Filament の build/common/versions の
    // GITHUB_NDK_VERSION）。古い NDK の libc++ には Filament が呼ぶ関数（__hash_memory）が無い。
    ndkVersion = "30.0.16248370"

    defaultConfig {
        applicationId = "com.wizapply.charon.xrviewer"
        minSdk = 29     // Pico 4 = Android 10、Quest = Android 12 以降
        targetSdk = 32  // Quest の要件に合わせる
        versionCode = 1
        versionName = "0.1-stage1"

        ndk {
            abiFilters += "arm64-v8a"  // Quest / Pico は arm64 だけ
        }
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_shared",
                    "-DXRVIEWER_ANDROID_MAIN=" +
                        file("src/main/cpp/android_main.cpp").absolutePath.replace('\\', '/'),
                )
                // 本体（libcharonxr.so）と、それが使う Khronos の OpenXR ローダー（共有ライブラリ）。
                targets += listOf("charonxr", "openxr_loader")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = File(charonRoot, "xrviewer/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    buildTypes {
        getByName("debug") {
            // 遅いのでネイティブはデバッグでも最適化する（デバッガで追うときは外す）。
            externalNativeBuild { cmake { arguments += "-DCMAKE_BUILD_TYPE=Release" } }
        }
        getByName("release") {
            isMinifyEnabled = false
            // 手元で入れるだけなのでデバッグの鍵で署名する（ストアに出すときは差し替える）。
            signingConfig = signingConfigs.getByName("debug")
        }
    }

    packaging {
        jniLibs {
            // Filament の .so は無い（静的）。ネイティブのライブラリは展開せずに使う。
            useLegacyPackaging = false
        }
    }
}
