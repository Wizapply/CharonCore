// イベントでのシーンの切り替え（ノード LoadScene = Unity の SceneManager.LoadScene）。
//
//   ・シミュレート中にイベントが LoadScene を発火すると、そのステップのイベントを全部
//     終えてから（stepPhysics の終わり）assets/scenes/<名前>.xml を読み、シミュレートを
//     そのシーンで始め直す（開始の手順 = beginSimulationRun。OnSimStart も新しいシーンで
//     もう一度発火する）。モードはシミュレートのまま。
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
}  // namespace

void Scene::requestSceneSwitch(const std::string& name) {
    sceneSwitchPending_ = true;
    sceneSwitchName_ = name;
}

void Scene::switchSceneNow() {
    sceneSwitchPending_ = false;
    std::string name = std::move(sceneSwitchName_);
    sceneSwitchName_.clear();
    // イベントはシミュレート中にしか走らないが、念のため（エディタでは読込の口がある）。
    if (editor_.mode() != ed::AppMode::Simulate) return;

    const std::string current = editor_.sceneFile();
    if (name.empty()) name = current;  // 空 = 今のシーンを読み直して最初から
    if (name.empty()) {
        LOGW("scene", "loadScene: no scene name and the current scene is untitled - ignored");
        editor_.setStatus("シーンを切り替えられません: 切り替え先の名前がありません"
                          "（無題のシーンは読み直せません）");
        return;
    }
    ed::SceneDocument doc;
    std::string reason;
    std::size_t warnCount = 0;
    if (!readSceneDocument(name, doc, reason, &warnCount)) {
        LOGW("scene", "loadScene '%s': %s - staying in the current scene", name.c_str(),
             reason.c_str());
        editor_.setStatus("シーンを切り替えられません: " + (reason.empty() ? name : reason));
        return;
    }

    // 最初の切り替えなら、戻り先（いまのシーン）を写しておく。
    if (!switchReturn_) {
        if (terrainDirty()) {
            // 格子は .terrain が持つので写しに入らない = 戻ったときに失われる。
            LOGW("scene", "loadScene '%s': the terrain has unsaved edits - not switching "
                          "(they would be lost when the simulation stops)",
                 name.c_str());
            editor_.setStatus("シーンを切り替えません: 保存していないテレインの編集があります"
                              "（止めたときに失われるため。💾 保存してからもう一度）");
            return;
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
}

bool Scene::restoreSwitchedScene() {
    if (!switchReturn_) return false;
    const std::unique_ptr<SwitchReturn> r = std::move(switchReturn_);
    resetGraphRuntime();  // 消す前に（switchSceneNow と同じ理由）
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
