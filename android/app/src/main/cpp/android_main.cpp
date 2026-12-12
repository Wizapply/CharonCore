// Charon XR ビューアの Android の入口（Quest / Pico のスタンドアロン）。
//
// NativeActivity + android_native_app_glue。android_main はアプリのスレッドで呼ばれ、
// そのまま xrviewer::run（OpenXR のフレームループ）を回す。Android のイベント（一時停止・
// 再開・終了）は毎フレーム pump で処理する（止めると OS に「応答なし」とされる）。
//
// assets/ は APK に入れない: PC 版のビルド（build-xrviewer/assets）を adb push で
// アプリの外部ファイル領域（/sdcard/Android/data/<パッケージ>/files/assets）へ置き、
// そこをカレントディレクトリにする（CharonCore と同じく assets/ は相対で読む）。
//
// 開くシーンは起動の intent の文字列 "scene"（無ければ xr_gallery）:
//   adb shell am start -n com.wizapply.charon.xrviewer/android.app.NativeActivity -e scene splat
#include <android/log.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <unistd.h>

#include <string>

#include "core/Log.h"
#include "openxr/OpenXrSession.h"
#include "xrviewer/XrViewerApp.h"

namespace {

// Activity の getIntent().getStringExtra(name)。無ければ空。
std::string intentString(JNIEnv* env, jobject activity, const char* name) {
    std::string out;
    jclass activityClass = env->GetObjectClass(activity);
    jmethodID getIntent = env->GetMethodID(activityClass, "getIntent", "()Landroid/content/Intent;");
    jobject intent = getIntent ? env->CallObjectMethod(activity, getIntent) : nullptr;
    if (intent) {
        jclass intentClass = env->GetObjectClass(intent);
        jmethodID getExtra =
            env->GetMethodID(intentClass, "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;");
        jstring key = env->NewStringUTF(name);
        auto value = getExtra ? static_cast<jstring>(env->CallObjectMethod(intent, getExtra, key))
                              : nullptr;
        if (value) {
            const char* chars = env->GetStringUTFChars(value, nullptr);
            if (chars) out = chars;
            env->ReleaseStringUTFChars(value, chars);
            env->DeleteLocalRef(value);
        }
        env->DeleteLocalRef(key);
        env->DeleteLocalRef(intentClass);
        env->DeleteLocalRef(intent);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(activityClass);
    return out;
}

void onAppCmd(android_app* app, int32_t cmd) {
    switch (cmd) {
        case APP_CMD_RESUME: LOGI("android", "resumed"); break;
        case APP_CMD_PAUSE: LOGI("android", "paused"); break;
        case APP_CMD_DESTROY: LOGI("android", "destroy requested"); break;
        default: break;
    }
    (void)app;
}

// 溜まっている Android のイベントを全部処理する（待たない）。
void pumpEvents(android_app* app) {
    for (;;) {
        int events = 0;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(0, nullptr, &events, reinterpret_cast<void**>(&source)) < 0) break;
        if (source) source->process(app, source);
    }
}

}  // namespace

void android_main(android_app* app) {
    app->onAppCmd = onAppCmd;
    wizengine::logging::init();
    wizengine::logging::setThreadName("main");

    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);

    wizengine::xrviewer::Options options;
    const std::string scene = intentString(env, app->activity->clazz, "scene");
    if (!scene.empty()) options.scene = scene;

    // 外部ファイル領域を作業場所に（assets/ は adb push で置く）。
    const char* files = app->activity->externalDataPath;
    if (!files || chdir(files) != 0) {
        LOGE("android", "cannot enter the app's external files folder (%s)", files ? files : "null");
    } else if (access("assets/shaded.filamat", R_OK) != 0) {
        LOGE("android",
             "assets are missing: push them with\n"
             "  adb push build-xrviewer/assets %s/",
             files);
    }
    LOGI("android", "scene '%s', working folder %s", options.scene.c_str(), files ? files : "?");

    wizengine::openxr::Session::setAndroidContext(app->activity->vm, app->activity->clazz);
    options.pump = [app]() {
        pumpEvents(app);
        return app->destroyRequested == 0;
    };
    const int code = wizengine::xrviewer::run(options);
    LOGI("android", "viewer finished (%d)", code);

    // ビューアが自分で終わった（失敗・セッションの終了）ときは Activity も閉じ、OS が
    // 壊しに来るまでイベントを処理する（android_main から戻ると glue が後始末する）。
    if (!app->destroyRequested) ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(100, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 &&
            source) {
            source->process(app, source);
        }
    }
    app->activity->vm->DetachCurrentThread();
}
