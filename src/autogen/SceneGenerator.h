#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "autogen/AiConfig.h"
#include "autogen/ScenePrompt.h"
#include "document/EditorTypes.h"

// AI によるシーンの自動構築（パイプライン + ワーカースレッド）。
//
//   依頼文 + （編集 / 追加なら）今のシーンの XML と要約（SceneDigest: 大きさ・色・
//            何の上に載っているか・ユーザーの視点での位置・選択中の物・@名前）
//          ──► LLM（OpenAI 互換）── シーン文書の XML
//                │  壊れた XML・文書の警告は LLM に直させる（cfg.llmRepairs 回）
//                ▼
//   <mesh rocky="..." height="..."> ──► 仮の箱 + 「Charon Rocky で作る物」の一覧
//                │  （モデルはここでは作らない。ブラウザが Rocky を開くよう促す）
//                ▼
//   重なりの後始末（SceneLayout）
//                ▼
//   正規化した XML ──► apply（エンジン側: EditorState の Op で物理スレッドへ）
//                ▼  （cfg.visionRounds 回。snapshot を渡したときだけ）
//   見た目の見直し: 適用後のシーンを低解像度で撮る（エディタカメラ・正面・横・上。
//                撮るのは RENDER スレッド）──► 画像付きで LLM へ「依頼どおりか」
//                ──► NO_CHANGES なら終わり、直した全文なら上と同じ道で置き換え
//
// **Chrono も Filament も知らない**（文書層と HTTP だけ）。エンジンとの接続は
// components/AutoGenComponent。ネットワークの待ちは分単位なので、どの
// エンジンのスレッドでも回さず、1 本の専用スレッドで 1 件ずつ回す。
namespace wizengine {
namespace autogen {

struct GenRequest {
    GenMode mode = GenMode::New;
    std::string prompt;
    std::string currentXml;    // Edit / Append のとき今のシーン
    // ユーザーの指し示し（Edit / Append のとき、要約 SceneDigest に入る）。
    // focus = エディタで選んでいる物の名前（currentXml の中の名前）、
    // editorCamera = 文書の cameras の何番がユーザーの見ている視点か。
    // 依頼文の @名前 はここではなく依頼文から拾う（resolveMentions）。
    std::vector<std::string> focus;
    int editorCamera = 0;
    // 「新規」でカメラを並べ直すとき、LLM が書かなかったスロットを埋める今の
    // カメラ（編集モードは currentXml のカメラを使う）。
    std::vector<editor::CameraPose> currentCameras;
    // これまでの流れ（SceneHistory.h の formatHistory。空なら付けない）。
    std::string history;
    // 見た目の見直し（2 回目以降の往復）。空でなければ「適用済みのシーンの画像
    // （data URL）を添えて、直す所があれば直した全文を返させる」往復になる
    // （mode は Edit、currentXml は適用後のシーン全体）。reviewViews は画像の順の説明。
    std::vector<std::string> reviewImages;
    std::vector<std::string> reviewViews;
    // 見直しのとき: Charon Rocky で作る物の代わりに置いた仮の箱の名前。
    std::vector<std::string> placeholders;
};

// LLM が rocky= で申告した、Charon Rocky で作る物 1 つ（シーンには仮の箱を置いた）。
struct RockyPart {
    std::string name;                 // <mesh name>
    std::string description;          // 何を作るか（ユーザーの言葉）
    std::vector<std::string> bodies;  // 仮の箱にした body の名前
};

struct GenOutcome {
    bool ok = false;
    GenMode mode = GenMode::New;
    std::string xml;            // 適用する文書（正規化済み）
    std::string error;          // 失敗の理由（日本語。ブラウザに出る）
    int bodies = 0;
    std::vector<RockyPart> rockyParts;  // Charon Rocky で作る物
    int warnings = 0;
    bool unchanged = false;     // 見直しで「直す所なし」と答えた（xml は空）
};

// 適用したシーンの撮影（見直し用）。SceneGenerator のワーカースレッドから呼ばれ、
// 撮り終わるまで待つ（RENDER スレッドが撮る。AutoGenComponent が用意する）。
struct Snapshot {
    std::string view;          // どこから見た絵か（英語。LLM へそのまま渡す）
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;  // 上の行から
};
struct SnapshotSet {
    std::vector<Snapshot> shots;
    std::string sceneXml;       // 撮ったときのシーン全体（見直しの元にする）
};
using SnapshotFn = std::function<bool(SnapshotSet& out, std::string& error)>;

// パイプライン本体（同期）。テストはこれを直接呼ぶ。
struct GenHooks {
    // 段階と進み（0..1）。stage は "llm" / "layout"。
    std::function<void(const std::string& stage, double progress)> stage;
    // ブラウザのログ欄に出す 1 行（日本語）。コンソールには別に英語で出す。
    std::function<void(const std::string& line)> note;
    const std::atomic<bool>* cancel = nullptr;
};
GenOutcome generateScene(const AiConfig& cfg, const GenRequest& req, const GenHooks& hooks);

// 1 件ずつ回す実行係。apply は**ワーカースレッドから**呼ばれる（成功時だけ）。
class SceneGenerator {
public:
    // false = 適用しなかった（呼び手が断った。例: もうシミュレート中 = エディタの AI は
    // シーンを書き換えない）。以後の見直しもしない。
    using ApplyFn = std::function<bool(const GenOutcome&)>;
    // 1 件の生成が終わったとき（適用できたか・見た目の見直しで直した回数）。
    // ワーカースレッドから、busy のうちに呼ばれる。終了処理の後は呼ばれない。
    using DoneFn = std::function<void(const GenOutcome&, bool applied, int revisions)>;

    explicit SceneGenerator(AiConfig cfg);
    ~SceneGenerator();  // shutdown() と同じ

    SceneGenerator(const SceneGenerator&) = delete;
    SceneGenerator& operator=(const SceneGenerator&) = delete;

    // 走っていれば false（whyNot に日本語の理由）。snapshot を渡すと、適用の後に
    // 見た目の見直し（cfg.visionRounds 回）をする。空なら見直さない。
    bool start(GenRequest req, ApplyFn apply, std::string& whyNot,
               SnapshotFn snapshot = {}, DoneFn done = {});
    void cancel();
    // 以後 apply を呼ばない。走っている通信は待たない（スレッドは切り離し
    // てあり、終わり次第自分で消える）- 終了時に LLM の応答を最大数分
    // 待たされないため。Scene より先に呼ぶ（apply が Scene を触るので）。
    void shutdown();

    const AiConfig& config() const { return cfg_; }
    // /scene の "ai"。キーは返さない（設定済みかどうかと接続先のホストだけ）。
    nlohmann::json statusJson() const;

private:
    struct Shared;
    AiConfig cfg_;
    std::shared_ptr<Shared> st_;
};

}  // namespace autogen
}  // namespace wizengine
