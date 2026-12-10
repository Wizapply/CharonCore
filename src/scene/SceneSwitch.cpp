// イベントでのシーンの切り替え（ノード LoadScene = Unity の SceneManager.LoadScene）。
//
//   ・シミュレート中にイベントが LoadScene を発火すると、そのステップのイベントを全部
//     終えてから（stepPhysics の終わり）assets/scenes/<名前>.xml を読み、シミュレートを
//     そのシーンで始め直す（開始の手順 = beginSimulationRun。OnSimStart も新しいシーンで
//     もう一度発火する）。モードはシミュレートのまま。
//   ・フェード（ノードの fade / fadetime / fadergba）: 画面を 1 色で塗りつぶしてから
//     切り替え、新しいシーンで明ける。時間割はシミュレーション時刻（一時停止で止まり、
//     スローで遅くなる = Unity の Time.deltaTime で書いたフェードと同じ）:
//         頼まれた → 暗くなる（fadetime 秒）→ 暗転（kFadeHold）→ 切り替え
//                  → 暗転（kFadeHold）→ 明ける（fadetime 秒）
//     暗くなっている間も古いシーンは走り続ける（物は動き、音は小さくなりながら鳴る）。
//     切り替え先は暗くし始める前に読んで確かめる（読めない・断るなら暗くしない）。
//     暗くなっている途中に来た切り替えは無視する（先に始めた方が勝つ = やり直しの暗転の
//     途中でゴールに触れても、やり直す）。明けている途中に来たフェードの切り替えは、今の
//     暗さから暗くし直す（暗さが跳ねない）。
//     切り替えるのは、暗くなりきって暗転の間を置き、さらに描画が補間する 2 つのフレームも
//     暗くなりきってから（描画は物理より 1 パス遅れて描くので、時刻だけで切り替えると
//     古いシーンが少し透けた絵から新しいシーンの真っ暗な絵へ跳ぶ）。
//     暗さは snapshot が姿勢と一緒に公開し（latestFade_）、描画は全ビュー（カメラの
//     ページ・Window の窓・HMD の目）の一番上に 1 色を重ね（Renderer::setScreenFade）、
//     音も同じ暗さで絞る（耳の音量 × (1 − 暗さ)、Scene::buildAudioFrame）。止める・
//     Reset・利用者の読込 / 全消しで、頼まれた切り替えと暗転ごと捨てる（その場で明るい）。
//   ・シミュレートを止める（エディタへ戻る）・Reset すると、最初に切り替える前のシーンへ
//     戻る（Unity の Play モードと同じ = 走らせている間の切り替えは編集中のシーンを
//     壊さない）。戻り先は切り替えた瞬間の document() の写しで、保存していない編集も
//     そのまま戻る。共通イベント・グローバルの計算式 / プレハブ・共用 UI もファイルから
//     読み直さず写しの中身を使い、保存の目印（libBaseline_・共通イベントの dirty）も
//     入れ直す = 戻った後の 💾 保存で、切り替える前と同じものが書かれる。
//   ・テレインの未保存の編集は写しに入らない（格子は .terrain が持つ）ので、その間は
//     切り替えを断る（ステータスで知らせる）。
//   ・利用者が自分で読込 / XML の適用 / 全消しをしたら、戻り先は捨てる。

#include "scene/SceneInternal.h"

#include "scene/UiFiles.h"

using namespace scene_detail;

namespace {
// loadDocument の切り替え（Scene の bool のメンバ）を、例外で抜けても下ろす。
struct FlagScope {
    bool& flag;
    explicit FlagScope(bool& f) : flag(f) { flag = true; }
    ~FlagScope() { flag = false; }
    FlagScope(const FlagScope&) = delete;
    FlagScope& operator=(const FlagScope&) = delete;
};

// 暗転の間（s、シミュレーション時刻）: 暗くなりきってから切り替えるまでと、切り替えてから
// 明け始めるまで。切り替えの直後は読み込みで描画が詰まり、新しいシーンの物も置いた直後で
// 落ち着いていないので、その間は塗りつぶしたままにする。
constexpr double kFadeHold = 0.1;

// テレインの未保存の編集があるので切り替えを断った、を知らせる。
void reportTerrainBlocksSwitch(EditorState& editor, const std::string& name) {
    // 格子は .terrain が持つので写しに入らない = 戻ったときに失われる。
    LOGW("scene", "loadScene '%s': the terrain has unsaved edits - not switching "
                  "(they would be lost when the simulation stops)",
         name.c_str());
    editor.setStatus("シーンを切り替えません: 保存していないテレインの編集があります"
                     "（止めたときに失われるため。💾 保存してからもう一度）");
}
}  // namespace

void Scene::requestSceneSwitch(const std::string& name, const SceneFadeSpec& fade) {
    sceneSwitchPending_ = true;
    sceneSwitchName_ = name;
    sceneSwitchFade_ = fade;
}

void Scene::startSceneSwitch() {
    sceneSwitchPending_ = false;
    std::string name = std::move(sceneSwitchName_);
    sceneSwitchName_.clear();
    const SceneFadeSpec fade = sceneSwitchFade_;
    // イベントはシミュレート中にしか走らないが、念のため（エディタでは読込の口がある）。
    if (editor_.mode() != ed::AppMode::Simulate) return;
    // 暗くなっている途中 = 先に始めた切り替えが進んでいる。後から来たものは無視する
    // （毎フレームのイベントから繋いでも、暗転のたびに頼み直されて進まない、が起きない）。
    if (sceneFade_.phase == SceneTransition::Phase::Out) return;

    const std::string current = editor_.sceneFile();
    if (name.empty()) name = current;  // 空 = 今のシーンを読み直して最初から
    if (name.empty()) {
        LOGW("scene", "loadScene: no scene name and the current scene is untitled - ignored");
        editor_.setStatus("シーンを切り替えられません: 切り替え先の名前がありません"
                          "（無題のシーンは読み直せません）");
        return;
    }
    auto doc = std::make_unique<ed::SceneDocument>();
    std::string reason;
    std::size_t warnCount = 0;
    if (!readSceneDocument(name, *doc, reason, &warnCount)) {
        LOGW("scene", "loadScene '%s': %s - staying in the current scene", name.c_str(),
             reason.c_str());
        editor_.setStatus("シーンを切り替えられません: " + (reason.empty() ? name : reason));
        return;
    }
    // 断るなら暗くし始める前に（暗くしてから断ると、何も起きないのに画面が明滅する）。
    if (!switchReturn_ && terrainDirty()) {
        reportTerrainBlocksSwitch(editor_, name);
        return;
    }
    if (!fade.on) {
        switchSceneTo(name, *doc, warnCount);
        return;
    }

    // 暗くし始める。明けている途中なら今の暗さから（その暗さのぶん始まりを前へずらす）。
    // 秒数は clampNode で丸めてあるが、ここでも有限で正の値にしておく（0 で割らない）。
    const double seconds = std::isfinite(fade.seconds)
                               ? std::min(10.0, std::max(0.05, fade.seconds))
                               : ed::kSceneFadeSeconds;
    const double level = sceneFadeLevel(simClock_);
    sceneFade_.phase = SceneTransition::Phase::Out;
    sceneFade_.seconds = seconds;
    sceneFade_.start = simClock_ - level * seconds;
    sceneFade_.r = fade.r;
    sceneFade_.g = fade.g;
    sceneFade_.b = fade.b;
    sceneFade_.name = name;
    sceneFade_.doc = std::move(doc);
    sceneFade_.warnCount = warnCount;
    LOGI("scene", "loadScene: fading out to '%s' (%.2f s)", name.c_str(), seconds);
}

void Scene::advanceSceneFade() {
    using Phase = SceneTransition::Phase;
    if (sceneFade_.phase == Phase::In) {
        // 明けきったら終える（色は残す = 描画が補間する最後のフレームの色が変わらない）。
        if (simClock_ >= sceneFade_.start + sceneFade_.seconds) {
            sceneFade_.phase = Phase::None;
        }
        return;
    }
    if (sceneFade_.phase != Phase::Out) return;
    const double full = sceneFade_.start + sceneFade_.seconds;  // 暗くなりきる時刻
    if (simClock_ < full + kFadeHold) return;
    {
        // 描画は前回と今回のパスの終わりのフレームの間を補間する。両方が暗くなりきって
        // いれば、いま描かれている絵は塗りつぶされている（framePrev_ を書くのはこの
        // スレッドの endPhysicsPass だが、描画と同じ鍵の下で読む）。
        std::lock_guard<std::mutex> lk(poseMutex_);
        if (framePrev_.valid && framePrev_.simTime < full) return;
    }

    const std::string name = std::move(sceneFade_.name);
    const std::unique_ptr<ed::SceneDocument> doc = std::move(sceneFade_.doc);
    const std::size_t warnCount = sceneFade_.warnCount;
    sceneFade_.name.clear();
    const bool switched = doc && switchSceneTo(name, *doc, warnCount);
    // 切り替えたら新しいシーンで暗転の間を置いてから明ける。断ったら（暗くしている間に
    // テレインを触った等）今のシーンのまま、すぐ明ける。
    sceneFade_.phase = Phase::In;
    sceneFade_.start = switched ? simClock_ + kFadeHold : simClock_;
}

bool Scene::switchSceneTo(const std::string& name, const ed::SceneDocument& doc,
                          std::size_t warnCount) {
    const std::string current = editor_.sceneFile();
    // 最初の切り替えなら、戻り先（いまのシーン）を写しておく。
    if (!switchReturn_) {
        if (terrainDirty()) {
            reportTerrainBlocksSwitch(editor_, name);
            return false;
        }
        auto r = std::make_unique<SwitchReturn>();
        r->doc = document();
        r->sceneFile = current;
        r->baseline = libBaseline_;
        for (const auto& a : r->doc.eventAssets) {
            if (!a.file.empty() && editor_.eventAssetDirty(a.name)) {
                r->dirtyEvents.push_back(a.name);
            }
        }
        switchReturn_ = std::move(r);
    }

    // イベントの実行状態を先に捨てる（SetFixed が触った物を、消す前に設計の固定へ戻す。
    // 番号は前のシーンの物を指している）。
    resetGraphRuntime();
    {
        FlagScope switching(sceneSwitching_);
        // シミュレート中のまま読むので、読込がジョイント / ケーブルを張る。すぐ下で外して
        // 開始の手順をやり直す（設計の姿勢・流体粒子・モーダル解析まで揃える）。
        loadDocument(doc, false);
    }
    editor_.setSceneFile(name);
    // OpenXR モード: HMD は新しいシーンの XR カメラで見る（無ければカメラ 0 がなる）。
    if (hmdMode_) ensureHmdCamera();
    endSimulationRun();
    beginSimulationRun();
    snapshot();
    editor_.setStatus("シーンを切り替えました: " + name + loadStatusSuffix(warnCount));
    LOGI("scene", "loadScene: switched to '%s' (event)", name.c_str());
    return true;
}

void Scene::cancelSceneTransition() {
    sceneSwitchPending_ = false;
    sceneSwitchName_.clear();
    sceneFade_.phase = SceneTransition::Phase::None;
    sceneFade_.name.clear();
    sceneFade_.doc.reset();
}

double Scene::sceneFadeLevel(double t) const {
    using Phase = SceneTransition::Phase;
    if (sceneFade_.phase == Phase::None) return 0.0;
    const double u = (t - sceneFade_.start) / sceneFade_.seconds;
    const double k = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);
    return sceneFade_.phase == Phase::Out ? k : 1.0 - k;
}

bool Scene::restoreSwitchedScene() {
    if (!switchReturn_) return false;
    const std::unique_ptr<SwitchReturn> r = std::move(switchReturn_);
    resetGraphRuntime();  // 消す前に（switchSceneTo と同じ理由）
    {
        FlagScope switching(sceneSwitching_);
        FlagScope keep(loadKeepsLibraries_);
        loadDocument(r->doc, false);
    }
    if (hmdMode_) ensureHmdCamera();
    // 保存の目印を切り替える前の状態へ（ファイルから読み直していないので、読込が作る
    // 目印は無い）。共用 UI の「読めたか」も目印から決まる。
    libBaseline_ = r->baseline;
    wizengine::uifiles::syncReadable(ui_, libBaseline_);
    for (const auto& n : r->dirtyEvents) editor_.markEventAssetDirty(n);
    editor_.setSceneFile(r->sceneFile);
    loadCaveat_.clear();  // 写しから戻しただけ（読込の注意は出さない）
    LOGI("scene", "loadScene: back to the scene before switching ('%s')",
         r->sceneFile.empty() ? "(untitled)" : r->sceneFile.c_str());
    return true;
}
