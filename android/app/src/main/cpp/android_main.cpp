// Charon XR ビューアの Android の入口（Quest / Pico のスタンドアロン。スマホでは画面モード）。
//
// NativeActivity + android_native_app_glue。android_main はアプリのスレッドで呼ばれ、
// そのまま xrviewer::run（OpenXR のフレームループ）を回す。Android のイベント（一時停止・
// 再開・終了・窓・タッチ）は毎フレーム pump で処理する（止めると OS に「応答なし」とされる）。
//
// OpenXR のランタイムが無い（スマホ）ときは画面モード: Activity の窓（ANativeWindow）へ
// 描く。タッチ: 画面に描いたスティック 2 本（左下 = 移動、右下 = 回転）に触れた指はその
// スティック、それ以外の所は物の上で触れたら掴む（エンジン版。指を動かした先へ引き、離すと
// 放す = イベントアセット pickup_touch）。何も無い所に触れても何もしない（見回しは回転の
// スティック）。
//
// assets/ は APK に入れない: PC 版のビルド（build-xrviewer/assets）を adb push で
// アプリの外部ファイル領域（/sdcard/Android/data/<パッケージ>/files/assets）へ置き、
// そこをカレントディレクトリにする（CharonCore と同じく assets/ は相対で読む）。
//
// 起動の intent の文字列:
//   scene  … 開くシーン（無ければ xr_gallery）
//   screen … 何か入っていれば OpenXR を試さずに画面モード
//   adb shell am start -n com.wizapply.charon.xrviewer/android.app.NativeActivity -e scene splat
#include <android/log.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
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

// 画面モードのテスト UI = 仮想スティック 2 本の置き場所（窓の px）。左下 = 移動、右下 = 回転。
// 台座の半径は短い辺の 12%、中心は角から半径の 2 倍。台座の 1.3 倍の内で触れた指がスティック。
struct StickLayout {
    float radius = 1.0f;
    float moveX = 0, moveY = 0;  // 移動のスティックの中心
    float turnX = 0, turnY = 0;  // 回転のスティックの中心
    float hit = 1.0f;            // ここまでの距離で触れたらスティック
};
StickLayout stickLayout(float w, float h) {
    StickLayout l;
    l.radius = std::max(1.0f, std::min(w, h) * 0.12f);
    l.moveX = l.radius * 2.0f;
    l.moveY = h - l.radius * 2.0f;
    l.turnX = w - l.radius * 2.0f;
    l.turnY = h - l.radius * 2.0f;
    l.hit = l.radius * 1.3f;
    return l;
}

// 画面モードのタッチの状態（アプリのスレッドだけが触る）。
struct Touch {
    static constexpr int kMax = 10;
    enum class Role { Pointer, Move, Turn };
    struct Finger {
        int id = -1;              // AMotionEvent のポインタ id（-1 = 空き）
        Role role = Role::Pointer;  // スティック（移動 / 回転）か、それ以外（掴む / 見回す）
        float x = 0, y = 0;       // いまの所
    };
    Finger fingers[kMax];
    // 前回の input() から溜めたスティックでない指の押す / 動かす / 離す。押した所に物があれば
    // ビューアが掴む（pickup_touch）。無ければ何もしない。
    wizengine::xrviewer::ScreenInput acc;

    Finger* find(int id) {
        for (auto& f : fingers) {
            if (f.id == id) return &f;
        }
        return nullptr;
    }
    bool held(Role role) const {
        for (const auto& f : fingers) {
            if (f.id >= 0 && f.role == role) return true;
        }
        return false;
    }
    void push(wizengine::xrviewer::ScreenPointer::Phase phase, const Finger& f) {
        wizengine::xrviewer::ScreenPointer p;
        p.phase = phase;
        p.id = f.id;
        p.x = f.x;
        p.y = f.y;
        p.touch = true;
        acc.pointers.push_back(p);
    }
    void down(int id, float x, float y, float width, float height) {
        const StickLayout l = stickLayout(width, height);
        auto near = [&](float cx, float cy) { return std::hypot(x - cx, y - cy) <= l.hit; };
        Role role = Role::Pointer;
        if (near(l.moveX, l.moveY) && !held(Role::Move)) role = Role::Move;
        else if (near(l.turnX, l.turnY) && !held(Role::Turn)) role = Role::Turn;
        for (auto& f : fingers) {
            if (f.id < 0) {
                f = Finger{id, role, x, y};
                if (role == Role::Pointer) push(wizengine::xrviewer::ScreenPointer::Phase::Down, f);
                return;
            }
        }
    }
    void move(int id, float x, float y) {
        Finger* f = find(id);
        if (!f || (f->x == x && f->y == y)) return;
        f->x = x;
        f->y = y;
        if (f->role == Role::Pointer) push(wizengine::xrviewer::ScreenPointer::Phase::Move, *f);
    }
    void up(int id) {
        if (Finger* f = find(id)) {
            if (f->role == Role::Pointer) push(wizengine::xrviewer::ScreenPointer::Phase::Up, *f);
            f->id = -1;
        }
    }
    void clear() {
        for (auto& f : fingers) {
            if (f.id >= 0 && f.role == Role::Pointer) {
                push(wizengine::xrviewer::ScreenPointer::Phase::Up, f);
            }
            f.id = -1;
        }
    }
};

struct AppState {
    wizengine::xrviewer::Options* options = nullptr;
    Touch touch;
};

void onAppCmd(android_app* app, int32_t cmd) {
    auto* st = static_cast<AppState*>(app->userData);
    switch (cmd) {
        case APP_CMD_INIT_WINDOW: LOGI("android", "window ready"); break;
        case APP_CMD_TERM_WINDOW:
            // この処理から戻ると窓が消えるので、窓へ描くビューを今すぐ壊す。
            LOGI("android", "window going away");
            if (st && st->options && *st->options->screen.releaseNow) {
                (*st->options->screen.releaseNow)();
            }
            if (st) st->touch.clear();
            break;
        case APP_CMD_RESUME: LOGI("android", "resumed"); break;
        case APP_CMD_PAUSE: LOGI("android", "paused"); break;
        case APP_CMD_DESTROY: LOGI("android", "destroy requested"); break;
        default: break;
    }
}

int32_t onInputEvent(android_app* app, AInputEvent* event) {
    auto* st = static_cast<AppState*>(app->userData);
    if (!st || AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION) return 0;
    const float width = app->window ? float(ANativeWindow_getWidth(app->window)) : 1.0f;
    const float height = app->window ? float(ANativeWindow_getHeight(app->window)) : 1.0f;
    const int32_t action = AMotionEvent_getAction(event);
    const int32_t kind = action & AMOTION_EVENT_ACTION_MASK;
    const size_t index = size_t((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    Touch& t = st->touch;
    switch (kind) {
        case AMOTION_EVENT_ACTION_DOWN:
        case AMOTION_EVENT_ACTION_POINTER_DOWN:
            t.down(AMotionEvent_getPointerId(event, index), AMotionEvent_getX(event, index),
                   AMotionEvent_getY(event, index), width, height);
            break;
        case AMOTION_EVENT_ACTION_MOVE:
            for (size_t i = 0; i < AMotionEvent_getPointerCount(event); ++i) {
                t.move(AMotionEvent_getPointerId(event, i), AMotionEvent_getX(event, i),
                       AMotionEvent_getY(event, i));
            }
            break;
        case AMOTION_EVENT_ACTION_UP:
        case AMOTION_EVENT_ACTION_POINTER_UP:
            t.up(AMotionEvent_getPointerId(event, index));
            break;
        case AMOTION_EVENT_ACTION_CANCEL: t.clear(); break;
        default: break;
    }
    return 1;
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
    AppState state;
    app->userData = &state;
    app->onAppCmd = onAppCmd;
    app->onInputEvent = onInputEvent;
    // 見ている間は画面を消さない（スマホの画面モードで操作しないまま眺めていても止まらない）。
    ANativeActivity_setWindowFlags(app->activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
    wizengine::logging::init();
    wizengine::logging::setThreadName("main");

    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);

    wizengine::xrviewer::Options options;
    state.options = &options;
    const std::string scene = intentString(env, app->activity->clazz, "scene");
    if (!scene.empty()) options.scene = scene;
    options.forceScreen = !intentString(env, app->activity->clazz, "screen").empty();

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

    // 画面モード（OpenXR が無いスマホ）の窓と入力。
    options.screen.window = [app](int& w, int& h) -> void* {
        if (!app->window) return nullptr;
        w = ANativeWindow_getWidth(app->window);
        h = ANativeWindow_getHeight(app->window);
        return app->window;
    };
    options.screen.input = [app, &state]() {
        Touch& t = state.touch;
        wizengine::xrviewer::ScreenInput in = t.acc;
        t.acc = {};
        // スティック 2 本（左下 = 移動、右下 = 回転）。中心からのずれを台座の半径で 1 に。
        const float h = app->window ? float(ANativeWindow_getHeight(app->window)) : 1.0f;
        const float w = app->window ? float(ANativeWindow_getWidth(app->window)) : 1.0f;
        const StickLayout l = stickLayout(w, h);
        constexpr double kRun = 1.6;  // 移動のスティックを台座の半径のこの倍より遠くへずらすと走る
        auto setStick = [&](wizengine::xrviewer::ScreenStick& st, float cx, float cy) {
            st.visible = true;
            st.radius = l.radius;
            st.baseX = st.knobX = cx;
            st.baseY = st.knobY = cy;
        };
        setStick(in.moveStick, l.moveX, l.moveY);
        setStick(in.turnStick, l.turnX, l.turnY);
        in.moveStick.runRadius = l.radius * kRun;
        for (const auto& f : t.fingers) {
            if (f.id < 0 || f.role == Touch::Role::Pointer) continue;
            const bool moving = f.role == Touch::Role::Move;
            auto& st = moving ? in.moveStick : in.turnStick;
            const double dx = (f.x - st.baseX) / l.radius;
            const double dy = (f.y - st.baseY) / l.radius;  // 下 +
            const double len = std::sqrt(dx * dx + dy * dy);
            const double k = len > 1.0 ? 1.0 / len : 1.0;
            st.active = true;
            st.knobX = st.baseX + dx * k * l.radius;
            st.knobY = st.baseY + dy * k * l.radius;
            if (moving) {
                in.moveX = dx * k;
                in.moveZ = -dy * k;  // 上へ倒す = 前
                in.run = len > kRun;
                st.run = in.run;
            } else {
                in.turnX = dx * k;
                in.turnY = dy * k;
            }
        }
        return in;
    };

    const int code = wizengine::xrviewer::run(options);
    LOGI("android", "viewer finished (%d)", code);
    state.options = nullptr;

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
    app->userData = nullptr;
    app->activity->vm->DetachCurrentThread();
}
