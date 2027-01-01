#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "document/EditorTypes.h"
#include "document/ClothTypes.h"
#include "nodebeam/NodeBeamTypes.h"
#include "document/FluidTypes.h"
#include "document/AudioTypes.h"
#include "transmission/AtTypes.h"

struct LinkedEdit;

// エディタ／シミュレートの切り替えと、まだ適用されていない編集操作を持つ入れ物。
//
// 名前空間について: 値の型（BodyDesc / JointDesc / ...）は `wizengine::editor`
// にまとめてあるが、このクラス自体はグローバル。Scene・PhysicsWorld・
// SceneComponent・PhysicsTuning といったシーン層のクラスが全部グローバルに
// あり、`wizengine` は Renderer やローダーなど下回りに使われている、という
// 既存の分け方に合わせている。
//
// スレッドの約束（ここが一番大事）:
//   * モード（mode_）と切替要求は atomic。誰が読んでもよい。
//   * 編集操作（Op）は INPUT スレッド（ブラウザのコマンド）が push し、
//     PHYSICS スレッドが drain して実行する。PhysicsWorld を触ってよいのは
//     物理スレッドだけなので、実体の生成・削除は必ずこの経路を通る。
//   * ジョイント一覧と設定は mutex 付き。書くのは物理スレッド（Op 実行時）、
//     読むのは HTTP スレッド（サイドバー用 JSON）と物理スレッド。
//
// オブジェクト（BodyDesc）そのものはここではなく Scene が持つ。実体（Chrono の
// ボディと Filament のレンダラブル）と一対一で並べておかないと、番号がずれた
// ときに黙って別の物を動かしてしまうため。
class EditorState {
public:
    // ブラウザから来た 1 個の編集操作。kind はコマンド名（"add" / "remove" /
    // "set" / "joint.add" ...）、args はそのパラメータ。JSON のまま運ぶのは、
    // 操作を増やすときに配管（キュー・構造体・分岐）を触らずに済むから。
    struct Op {
        std::string kind;
        nlohmann::json args;
        std::size_t camera = 0;  // どのカメラのページから来たか
        // 結果を待っている外のプログラムからの頼み（scene/LinkedEdit.h。普段は空）。
        std::shared_ptr<LinkedEdit> linked;
    };

    // ---- モード ---------------------------------------------------------
    wizengine::editor::AppMode mode() const { return mode_.load(); }
    bool isEditor() const { return mode_.load() == wizengine::editor::AppMode::Editor; }
    // 物理スレッドが遷移を終えてから確定させる。値が実際に変わるときだけ
    // modeEpoch を 1 進める。世代を先に進めてからモードを書く: 逆だと、間に
    // 読んだ側が「古い世代 + 新しいモード」を見て、新しいモードの入力に古い
    // 世代を付けてしまう（書くのは物理スレッドだけなので、比べてから書いてよい）。
    void setMode(wizengine::editor::AppMode m) {
        if (mode_.load() == m) return;
        modeEpoch_.fetch_add(1);
        mode_.store(m);
    }
    // モード切替の世代（切り替わるたびに進む）。モードを跨いだ入力を見分ける
    // ため（例: 筆の入力は積んだときの世代と違えば捨てる）。誰が読んでもよい。
    std::uint64_t modeEpoch() const { return modeEpoch_.load(); }
    // 切替要求（INPUT スレッド）。実際の切替は物理スレッドが行う。
    void requestMode(wizengine::editor::AppMode m) {
        request_.store(m == wizengine::editor::AppMode::Editor ? 1 : 2);
    }
    // 物理スレッド: 要求があれば取り出して true。
    bool takeModeRequest(wizengine::editor::AppMode& out) {
        const int r = request_.exchange(0);
        if (r == 0) return false;
        out = (r == 1) ? wizengine::editor::AppMode::Editor : wizengine::editor::AppMode::Simulate;
        return true;
    }

    // ---- 編集操作キュー -------------------------------------------------
    void push(Op op);
    std::vector<Op> drain();
    // 積み残しの有無（物理スレッドが毎パス見る）。
    bool hasPending() const { return pendingCount_.load() > 0; }
    // LinkedEdit の結果を待っている間（HTTP スレッド）。視聴者がいなくて休んでいる
    // エンジンも、この間は動かす（main の描画ループが見る）。
    void beginLinkedWait() { linkedWaits_.fetch_add(1); }
    void endLinkedWait() { linkedWaits_.fetch_sub(1); }
    bool hasLinkedWait() const { return linkedWaits_.load() > 0; }

    // ---- エディタ選択（ライト / カメラ）-----------------------------------
    // オブジェクトの選択は従来どおり BoxController（カメラ毎）が持つ。ここに
    // 持つのは「エディタカメラがライトかカメラを選んでいる」状態だけ。
    // オブジェクト選択と同時には立たないよう、立てる側（EditorComponent /
    // Scene）が反対側を必ず消す。kind / index / sub は 1 つのロックで組として書き、組で
    // 読むときは selection() を使う（selKind() などを別々に呼ぶと、間で選び直されたときに
    // 別の選択の値が混ざる。読む側は必ず alive / active を確かめる）。
    // Part はプレハブ編集モード中の「部品」（index = 部品番号。どのプレハブ
    // かは prefabEditObject() のオブジェクトに付いているもの）。
    // Ground / Terrain はシーンに 1 つずつのオブジェクト（index は使わない、
    // 常に 0）。階層一覧のクリックで選び、Inspector にその節が出る。ギズモで
    // 移動 / 回転できる（GizmoComponent の対象の種類 4 / 5。拡縮は移動に丸める）。
    // Canvas は UI（index = Canvas の番号、sub = 要素の id。-1 = Canvas そのもの）。
    // 立てるのは UiInputComponent（select.ui）。sub を使うのは Canvas だけで、他の
    // 種類は -1。
    // Node は構造編集モード中のノード＆ビーム構造の「ノード」（index = ノード番号。どの
    // 資産かは nodeBeamEditObject() のオブジェクトに付いているもの）。
    enum class SelKind : int {
        None = 0, Light = 1, Camera = 2, Part = 3, Ground = 4, Terrain = 5, Canvas = 6,
        Node = 7,
        // 水面（<water>）と流体粒子（<fluid>）。シーンに 1 つずつのオブジェクト（index = 0）。
        // 流体粒子は sub = 選んでいる水の箱（<block>）の番号、-1 = 流体全体。
        Water = 8, Fluid = 9
    };
    // 選択の組（kind / index / sub を 1 回で読んだ物 = 別々に読むと間で選び直されたときに
    // 別の選択の値が混ざる。selection() で読む）。
    struct Selection {
        SelKind kind = SelKind::None;
        int index = -1;
        int sub = -1;
    };
    void setSel(SelKind kind, int index, int sub = -1) {
        std::lock_guard<std::mutex> lk(selMutex_);
        sel_ = {kind, index, sub};
    }
    void clearSel() { setSel(SelKind::None, -1); }
    Selection selection() const {
        std::lock_guard<std::mutex> lk(selMutex_);
        return sel_;
    }
    SelKind selKind() const { return selection().kind; }
    int selIndex() const { return selection().index; }
    int selSub() const { return selection().sub; }

    // ---- ジョイント -----------------------------------------------------
    std::vector<wizengine::editor::JointDesc> joints() const;
    void setJoints(std::vector<wizengine::editor::JointDesc> joints);
    // 追加した番号を返す。
    int addJoint(const wizengine::editor::JointDesc& joint);
    bool removeJoint(int index);
    std::size_t jointCount() const;
    // 毎フレーム読む係（描画）向け: 一覧が seen の版から変わっていれば out へ写して seen を
    // 進める（変わっていなければ何もしない = 毎フレームの写しと確保を省く）。版の確かめと
    // 写しは同じロックの中。seen は 0 から始める。一覧を書き換える口は上の 3 つだけで、
    // どれも版を進める。
    void jointsIfChanged(std::uint64_t& seen, std::vector<wizengine::editor::JointDesc>& out) const;

    // ---- ケーブル（FEA）--------------------------------------------------
    // ジョイントと同じ流儀（mutex_ の下、番号で参照、シミュレート開始で
    // 実体を作り停止で捨てる）。Scene が cables() を読んで Chrono の FEA
    // メッシュを組む。
    std::vector<wizengine::editor::CableDesc> cables() const;
    void setCables(std::vector<wizengine::editor::CableDesc> cables);
    int addCable(const wizengine::editor::CableDesc& cable);
    bool removeCable(int index);
    std::size_t cableCount() const;
    // jointsIfChanged と同じ（変わったときだけ写す）。
    void cablesIfChanged(std::uint64_t& seen, std::vector<wizengine::editor::CableDesc>& out) const;

    // ---- パーティクルのエミッタ（見た目だけ。<worldbody> の <emitter>）------
    // 書き換えるたびに emitterVersion が進む（EffectsComponent が粒子と光を
    // 作り直す合図。制御器の emitter:<名前> の結び直しにも使う）。
    std::vector<wizengine::editor::EmitterDesc> emitters() const;
    void setEmitters(std::vector<wizengine::editor::EmitterDesc> emitters);
    std::uint64_t emitterVersion() const { return emitterVersion_.load(); }

    // ---- 布（見た目だけ。<worldbody> の <cloth>。document/ClothTypes.h）------
    // 書き換えるたびに clothVersion が進む（ClothComponent が Chrono の系と
    // 描画のメッシュを作り直す合図）。
    std::vector<wizengine::editor::ClothDesc> cloths() const;
    void setCloths(std::vector<wizengine::editor::ClothDesc> cloths);
    std::uint64_t clothVersion() const { return clothVersion_.load(); }

    // ---- オーディオ（<worldbody> の <audiosource> / <audiolistener>）-----------
    // 音源の一覧と耳（Unity の AudioSource / AudioListener）。鳴らすのはブラウザで、
    // ここは設計値だけ。書き換えるたびに audioVersion が進む（制御器の audio:<名前> の
    // 結び直しと、ブラウザが音源を組み直す合図）。hasAudioListener = false は
    // 「各ページのカメラが耳」。
    std::vector<wizengine::editor::AudioSourceDesc> audioSources() const;
    // 個数だけ（一覧を写さない。毎ステップ呼ぶ側 = 制御器の音量の書き込みが使う）。
    std::size_t audioSourceCount() const;
    void setAudioSources(std::vector<wizengine::editor::AudioSourceDesc> sources);
    wizengine::editor::AudioListenerDesc audioListener() const;
    bool hasAudioListener() const;
    void setAudioListener(bool has, const wizengine::editor::AudioListenerDesc& listener);
    std::uint64_t audioVersion() const { return audioVersion_.load(); }

    // ---- 水面と流体粒子（<worldbody> の <water> / <fluid>）--------------------
    // 文書の単一要素。has = false は「無い」（節を書かない文書）。書き換えるたびに
    // 版番号が進む（FluidComponent が浮力の設定・水面と粒子の見た目を取り直す合図）。
    // 流体粒子の実体（Chrono）はシミュレート開始で作る（Scene::buildFluid）。
    // 1 次元のシャフト網（最上位の <shafts>、約束 v35）。文書の読み書きで丸ごと入れ替える。
    wizengine::editor::ShaftsDesc shafts() const;
    void setShafts(const wizengine::editor::ShaftsDesc& shafts);
    wizengine::editor::WaterDesc water() const;
    bool hasWater() const;
    void setWater(bool has, const wizengine::editor::WaterDesc& water);
    std::uint64_t waterVersion() const { return waterVersion_.load(); }
    wizengine::editor::FluidDesc fluid() const;
    bool hasFluid() const;
    void setFluid(bool has, const wizengine::editor::FluidDesc& fluid);
    std::uint64_t fluidVersion() const { return fluidVersion_.load(); }

    // ---- イベントアセット（ノードベースのスクリプト）------------------------
    // ノードとワイヤーの束を「アセット」として名前で持つ（EditorTypes.h の
    // EventAssetDesc）。アセットは付けて初めて動く: オブジェクトに付いたぶんは
    // BodyDesc::events（Scene が持つ）、シーン全体に付いたぶんはここの
    // worldEvents。書くのは物理スレッド（Op 実行時）、読むのは HTTP スレッド
    // （サイドバー用 JSON）と物理スレッド（実行キャッシュの取り込み）。
    // ジョイントと同じ mutex で守る。ノード id はアセットの中で一意で、
    // 削除しても再利用しない（ワイヤーが別のノードを指してしまうため）。
    std::vector<wizengine::editor::EventAssetDesc> eventAssets() const;
    bool hasEventAsset(const std::string& name) const;
    // 丸ごと差し替え（読込・全消し用）。各アセットの採番は id の最大 + 1。
    void setEventAssets(std::vector<wizengine::editor::EventAssetDesc> assets,
                        std::vector<std::string> worldEvents);
    // 空のアセットを作る / 消す（消すときはワールドの付け先も外す。
    // オブジェクト側の付け先を外すのは Scene の仕事）。名前は正規化済みの
    // ものを渡すこと（wizengine::editor::sanitizeEventName）。
    bool addEventAsset(const std::string& name);
    // 中身ごと足す（イベントライブラリから読み込んだもの。file 付き）。
    bool addEventAsset(wizengine::editor::EventAssetDesc desc);
    bool removeEventAsset(const std::string& name);
    // ---- イベントの共通化（イベントライブラリ）-----------------------------
    // file を付け替える（空 = このシーン専用に戻す）。変更の目印は下ろす
    // （付けた瞬間にファイルを書く / 外したら次のシーン保存で XML に埋まる）。
    bool setEventAssetFile(const std::string& name, const std::string& file);
    // 共通化したイベントに、ファイルへ書いていない変更があるか（ノード /
    // ワイヤーの編集で立ち、シーンの保存でファイルを書いたら下ろす）。
    bool eventAssetDirty(const std::string& name) const;
    void clearEventAssetDirty(const std::string& name);
    // 変更の目印を立て直す（イベントでシーンを切り替えた後に元のシーンへ戻すとき =
    // 保存していない変更を、戻った後の保存でファイルへ書けるように）。
    void markEventAssetDirty(const std::string& name);
    // assets/events/ にあるイベントの一覧（拡張子を落とした名前。キャッシュ）。
    // 共通化・読み込み・削除・保存と、ブラウザのタブに戻ったとき（refresh）に
    // 取り直す。
    std::vector<std::string> eventLibrary() const;
    void refreshEventLibrary();
    // イベントライブラリの置き場（assets/ 相対のフォルダ）と拡張子。
    static constexpr const char* kEventLibraryDir = "events";
    static constexpr const char* kEventLibraryExt = ".xml";
    // ライブラリのファイル（assets/ 相対、"events/<名前>.xml"）。名前が不正なら空。
    static std::string eventLibraryFile(const std::string& name);
    // ---- グローバル（ライブラリ）の計算式・プレハブ・メッシュ -------------------
    // 計算式は assets/formulas/<名前>.xml、プレハブは assets/prefabs/<名前>.xml
    // （イベントの assets/events と同じ流儀。一覧は拡張子を落とした名前）。
    // メッシュは assets/ 以下の .glb / .gltf ファイル（assets/ 相対のパス。
    // web / scenes / events / formulas / prefabs / terrains は見ない）。
    // どれも refreshLibraries で取り直す（起動・共通化・削除・保存・ブラウザの
    // タブに戻ったとき）。
    std::vector<std::string> formulaLibrary() const;
    std::vector<std::string> prefabLibrary() const;
    // ノード＆ビーム構造（assets/nodebeams/<名前>.xml）。
    std::vector<std::string> nodeBeamLibrary() const;
    std::vector<std::string> meshLibrary() const;
    // 共用 UI（assets/ui/<名前>.xml の名前。置き場は scene/UiFiles）。
    std::vector<std::string> uiLibrary() const;
    void refreshLibraries();  // イベントも含めて全部
    // ライブラリのファイル（assets/ 相対）。名前が不正なら空。
    static std::string formulaLibraryFile(const std::string& name);
    static std::string prefabLibraryFile(const std::string& name);
    static std::string nodeBeamLibraryFile(const std::string& name);
    // シーン全体に付いているアセット名。
    std::vector<std::string> worldEvents() const;
    bool attachWorldEvent(const std::string& name);
    bool detachWorldEvent(const std::string& name);

    // ---- ノードとワイヤーの編集（必ずどのアセットへの操作かを渡す）--------
    // id を採番して追加し、その id を返す（アセットが無ければ -1）。
    int addGraphNode(const std::string& asset, wizengine::editor::NodeDesc node);
    // 送られてきたキーだけ上書き（クランプ込み）。id が無ければ false。
    bool updateGraphNode(const std::string& asset, int id,
                         const nlohmann::json& patch);
    // ノードと、それに繋がるワイヤーを消す。
    bool removeGraphNode(const std::string& asset, int id);
    // from = トリガー / to = アクション の向きと存在を検証してから張る。
    // 重複や向き違いは false（理由は status に入れない - UI 側が防ぐ前提の
    // 二重チェックなので）。
    bool addGraphWire(const std::string& asset, int from, int to);
    bool removeGraphWire(const std::string& asset, int from, int to);
    // グラフが変わるたびに増える版番号。物理スレッドは毎パスこれだけを見て、
    // 変わったときだけ一覧をコピーし直す（毎ステップのロックを避ける）。
    // オブジェクト側の付け先（BodyDesc::events）を書き換えた Scene も、
    // 実行側に取り込み直させるために bumpGraphVersion() を呼ぶ。
    std::uint64_t graphVersion() const { return graphVersion_.load(); }
    void bumpGraphVersion() { graphVersion_.fetch_add(1); }
    // ノードの発火回数（ノードエディタの ⚡ バッジ用）。キーは（アセット名,
    // ノード id）。書くのは物理スレッド、読むのは HTTP スレッド。
    // シミュレート開始でクリアされる。
    void noteNodeFired(const std::string& asset, int id);
    void clearNodeFireCounts();
    std::map<std::pair<std::string, int>, int> nodeFireCounts() const;

    // ---- 計算式アセット（ノード式。formula/Formula.h）---------------------
    // イベントアセットと同じ流儀: 名前で持ち、制御器が名前で参照する
    // （controllers()）。書くのは物理スレッド（Op 実行時）、読むのは HTTP
    // スレッド（サイドバー用 JSON）と物理スレッド（制御器のコンパイル）。
    // ノード id はアセットの中で一意で、削除しても再利用しない。
    std::vector<wizengine::formula::FormulaGraphDesc> formulaAssets() const;
    bool hasFormulaAsset(const std::string& name) const;
    void setFormulaAssets(std::vector<wizengine::formula::FormulaGraphDesc> assets);
    // graph.name が空 / 重複なら false。中身ごと登録できる（テンプレート用）。
    bool addFormulaAsset(wizengine::formula::FormulaGraphDesc graph);
    // 同じ名前があれば中身を丸ごと差し替え、無ければ足す（式エディタの適用）。
    bool replaceFormulaAsset(wizengine::formula::FormulaGraphDesc graph);
    bool removeFormulaAsset(const std::string& name);
    // id を採番して追加し、その id を返す（アセットが無い・種類が不正なら -1）。
    int addFormulaNode(const std::string& asset,
                       wizengine::formula::FormulaNodeDesc node);
    // 送られてきたキー（x y name params）だけ上書き。種類と id は変えない。
    bool updateFormulaNode(const std::string& asset, int id,
                           const nlohmann::json& patch);
    bool removeFormulaNode(const std::string& asset, int id);
    // 両端とポート番号を検証し、同じ入力ポートへの古い線は張り替える。
    // 循環になる線は張らない（式は前進評価なので）。
    bool addFormulaWire(const std::string& asset,
                        const wizengine::formula::FormulaWireDesc& wire);
    bool removeFormulaWire(const std::string& asset,
                           const wizengine::formula::FormulaWireDesc& wire);
    // 式が変わるたびに増える版番号。ControlComponent が見て、中身
    // （formulaSignature）が変わった制御器だけコンパイルし直す。
    std::uint64_t formulaVersion() const { return formulaVersion_.load(); }
    void bumpFormulaVersion() { formulaVersion_.fetch_add(1); }
    // 車両の設計値（タイヤ・サスなど）や車両そのものが入れ替わるたびに進む
    // 版番号。VehicleComponent が見て、変わっていたら車両モデルを作り直す
    // = シミュレート中の編集もすぐ効く（走行状態は一度リセットされる）。
    std::uint64_t vehicleVersion() const { return vehicleVersion_.load(); }
    void bumpVehicleVersion() { vehicleVersion_.fetch_add(1); }

    // ---- 制御器（計算式をブロック線図として回す。control/）-----------------
    // 書くのは物理スレッド（Op 実行時・読込）、読むのは HTTP スレッド（JSON）と
    // 物理スレッド（ControlComponent。controlVersion が変わったときだけ取る）。
    // 同じ計算式を 2 回は付けない（付け先はシーン全体の 1 か所なので意味が無い）。
    std::vector<wizengine::editor::ControllerDesc> controllers() const;
    void setControllers(std::vector<wizengine::editor::ControllerDesc> list);
    bool addController(const wizengine::editor::ControllerDesc& c);
    bool removeController(const std::string& formula);
    // 送られたキーだけ上書き（period / enabled）。
    bool updateController(const std::string& formula, const nlohmann::json& patch);
    std::uint64_t controlVersion() const { return controlVersion_.load(); }

    // 制御器のパラメータ（式からは param:<名前>）。値の変更は paramVersion だけを
    // 進める = 制御器を作り直さない（PID の積分もターボラグの状態も続く）。
    // ControlComponent は paramVersion が変わったときだけ一覧を写す。
    std::vector<wizengine::editor::ParamDesc> params() const;
    void setParams(std::vector<wizengine::editor::ParamDesc> list);
    bool addParam(const wizengine::editor::ParamDesc& p);   // 同名があれば false
    bool removeParam(const std::string& name);
    // 送られたキーだけ上書き（value / min / max / label / step）。move（-1 / +1）で
    // 並び替え（制御盤のカードの順 = 文書の順）。
    bool updateParam(const std::string& name, const nlohmann::json& patch);
    // 値だけをまとめて書く（制御器の param:<名前> アクチュエータ。PHYSICS スレッド）。
    // 範囲（min / max）と選択肢の番号へ丸める。1 つでも変わったら版を 1 回進める。
    void setParamValues(const std::map<std::string, double>& values);
    std::uint64_t paramVersion() const { return paramVersion_.load(); }

    // 制御盤のグラフ（文書の <chart>）。番号で指す（並び = 表示順）。
    std::vector<wizengine::editor::ChartDesc> charts() const;
    void setCharts(std::vector<wizengine::editor::ChartDesc> list);
    void addChart(const wizengine::editor::ChartDesc& c);
    bool removeChart(int index);
    // 送られたキーだけ上書き（title / signals / span）。move で並びを入れ替える。
    bool updateChart(int index, const nlohmann::json& patch);

    // 時系列の表（文書の <table>。式からは table:<名前>.<列名>）。ファイルを読むのは
    // ControlComponent（tableVersion が変わったときと、シミュレートの開始）。
    std::vector<wizengine::editor::TableDesc> tables() const;
    void setTables(std::vector<wizengine::editor::TableDesc> list);
    // 1 つの表のファイルだけを替える（どのスレッドからでも。scene/TableImport が使う）。同じ
    // ファイルでも版を進める = 中身が変わっていれば読み直す。その名前の表が無ければ false。
    bool setTableFile(const std::string& name, const std::string& file);
    std::uint64_t tableVersion() const { return tableVersion_.load(); }

    // 遊星歯車式 AT（文書の <transmission>）。書くのは物理スレッド（読込・XML の適用）、
    // 読むのは物理スレッド（ControlComponent。transmissionVersion が変わったときだけ
    // 取り、AT のモデルを作り直す）と HTTP スレッド（JSON）。
    std::vector<wizengine::transmission::AtDesc> transmissions() const;
    void setTransmissions(std::vector<wizengine::transmission::AtDesc> list);
    std::uint64_t transmissionVersion() const { return transmissionVersion_.load(); }
    // 組ごとの置き直し（文書の <jump>）。書くのは物理スレッド（読込・XML の適用）、読むのは
    // 物理スレッド（ControlComponent が走行の始めに取る）。
    std::vector<wizengine::editor::JumpDesc> jumps() const;
    void setJumps(std::vector<wizengine::editor::JumpDesc> list);

    // ---- プレハブ（見た目の部品の集合）------------------------------------
    // イベント・計算式と同じ流儀のアセット。部品は番号で参照する（軸と同じ）。
    // 書くのは物理スレッド（Op 実行時とギズモのドラッグ）、読むのは HTTP
    // スレッド（JSON）と RENDER スレッド（部品の描画。prefabVersion で
    // キャッシュ）と INPUT スレッド（ギズモのピック）。
    std::vector<wizengine::editor::PrefabDesc> prefabAssets() const;
    bool hasPrefabAsset(const std::string& name) const;
    bool prefabAsset(const std::string& name, wizengine::editor::PrefabDesc& out) const;
    void setPrefabAssets(std::vector<wizengine::editor::PrefabDesc> assets);
    bool addPrefabAsset(wizengine::editor::PrefabDesc prefab);  // 名前が空 / 重複で false
    bool removePrefabAsset(const std::string& name);
    // 部品。追加は番号を返す（-1 = プレハブが無い）。
    int addPart(const std::string& prefab, wizengine::editor::PartDesc part);
    // 送られてきたキーだけ上書き（partFromJson + clampPart）。
    bool updatePart(const std::string& prefab, int index, const nlohmann::json& patch);
    bool setPartTransform(const std::string& prefab, int index,
                          const wizengine::editor::Vec3d* pos,
                          const wizengine::editor::Vec3d* rot,
                          const wizengine::editor::Vec3d* size);
    bool removePart(const std::string& prefab, int index);
    bool partDesc(const std::string& prefab, int index,
                  wizengine::editor::PartDesc& out) const;
    std::uint64_t prefabVersion() const { return prefabVersion_.load(); }
    void bumpPrefabVersion() { prefabVersion_.fetch_add(1); }
    // プレハブ編集モード: 編集中のオブジェクト番号（-1 = 通常）。Unity の
    // プレハブモードに相当し、その間はそのオブジェクトの部品だけが選べる。
    int prefabEditObject() const { return prefabEdit_.load(); }
    void setPrefabEditObject(int index) { prefabEdit_.store(index); }

    // ---- ノード＆ビーム構造（汎用のソフトボディの網。nodebeam/NodeBeamTypes.h）----
    // プレハブと同じ流儀のアセット（名前で参照、グローバルなら file）。書くのは物理スレッド
    // （Op とギズモのドラッグ）、読むのは HTTP（JSON）・RENDER（描画）・PHYSICS（ソルバ。
    // nodeBeamVersion で写しを取り直す）・INPUT（ギズモのピック）。
    std::vector<wizengine::nodebeam::NodeBeamDesc> nodeBeamAssets() const;
    bool hasNodeBeamAsset(const std::string& name) const;
    bool nodeBeamAsset(const std::string& name, wizengine::nodebeam::NodeBeamDesc& out) const;
    void setNodeBeamAssets(std::vector<wizengine::nodebeam::NodeBeamDesc> assets);
    bool addNodeBeamAsset(wizengine::nodebeam::NodeBeamDesc d);  // 名前が空 / 重複で false
    bool removeNodeBeamAsset(const std::string& name);
    // 同じ名前の資産の中身を差し替える（file は残す）。無ければ false。
    bool replaceNodeBeamAsset(const wizengine::nodebeam::NodeBeamDesc& d);
    std::uint64_t nodeBeamVersion() const { return nodeBeamVersion_.load(); }
    // 構造編集モード: 編集中のオブジェクト番号（-1 = 通常）。プレハブ編集モードと排他。
    int nodeBeamEditObject() const { return nodeBeamEdit_.load(); }
    void setNodeBeamEditObject(int index) { nodeBeamEdit_.store(index); }
    // 構造編集モードで見た目（flexbody）も描くか（既定 = 描かない = 網が見える）。
    bool nodeBeamShowSkin() const { return nodeBeamSkin_.load(); }
    void setNodeBeamShowSkin(bool on) { nodeBeamSkin_.store(on); }

    // ---- シミュレート設定 -----------------------------------------------
    wizengine::editor::SimSettings sim() const;
    void setSim(const wizengine::editor::SimSettings& s);

    // ---- ギズモ設定 -------------------------------------------------------
    // 書くのは INPUT スレッド、読むのは RENDER（描画）と PHYSICS（ドラッグの
    // 適用）。1 回のドラッグの途中で切り替わっても破綻しない値しか無いので、
    // 他の設定と同じ mutex で足りる。
    wizengine::editor::GizmoSettings gizmo() const;
    void setGizmo(const wizengine::editor::GizmoSettings& g);
    // 画面の目印だけはシーンに保存する値（<visual> の <marks>）。読み込みのときに入れる。
    void setViewMarks(const wizengine::editor::ViewMarks& marks);

    // ---- UI 向けの状態 ---------------------------------------------------
    // 直近の操作結果（「保存しました」「ジョイントを作成」など）。
    void setStatus(std::string text);
    std::string status() const;
    // setStatus のたびに 1 進む番号（同じ文が続けて来ても「新しい結果」と
    // 分かるように）。status() より先に読めば、番号が新しいのに文が古い、は
    // 起きない（setStatus は文を書いてから番号を進める）。
    std::uint64_t statusSeq() const { return statusSeq_.load(); }

    void setSceneFile(std::string name);
    std::string sceneFile() const;

    // AI が適用し終えた直後のシーン（XML）。AI の履歴（AutoGenComponent）が
    // 「AI が変えた所」と「その後ユーザーが手で変えた所」を出す基準。書くのは
    // 物理スレッド（AI の Op = "ai" の印付きの xml / xml.append を適用した直後）、
    // 読むのはワーカー / INPUT スレッド。番号は書くたびに 1 進む。
    void setAiBaseline(std::string xml);
    std::string aiBaseline() const;
    std::uint64_t aiBaselineSeq() const { return aiBaselineSeq_.load(); }

    // assets/scenes/ にあるシーンの一覧（拡張子を落とした名前。キャッシュ）。
    // *.xml（今の形式）と *.json（旧形式）の両方を拾い、同じ名前があれば
    // 1 つにまとめる。保存・読込のたびに refresh する。HTTP スレッドが毎回
    // ディレクトリを走査しないための配慮。
    std::vector<std::string> sceneFiles() const;
    void refreshSceneFiles();
    // アセットパネルのフォルダの木（scene/AssetFolders の listTree）の版。ファイルが増減・移動
    // しうる操作（一覧の取り直し・取込・フォルダの操作）で進め、ブラウザは変わったときだけ
    // GET <prefix>/assets/tree で取り直す（/scene に毎回載せると大きいため）。
    std::uint64_t assetTreeVersion() const { return assetTreeVersion_.load(); }
    void bumpAssetTree() { assetTreeVersion_.fetch_add(1); }

    // ---- ファイル ---------------------------------------------------------
    // assets/scenes（無ければ作る）。
    static std::string scenesDir();
    // 保存名の正規化（英数字と _ - のみを残す・64 文字まで）。ファイル名と
    // 文書の model 名の両方にこれを使う - 一覧（sceneFiles）はファイル名の
    // 語幹なので、別々に正規化すると「保存したのにタイルが選択されない」に
    // なる。空になったら不正な名前（呼び出し側で弾く）。
    static std::string sanitizeSceneName(const std::string& name);
    // 受け取った名前から英数字・_ - のみを残し、".xml" を付けたフルパス。
    // 空になった場合は空文字列を返す（呼び出し側で弾く）。シーンの保存は
    // 常にこちら（XML が正）。
    static std::string scenePath(const std::string& name);
    // 同じ名前の旧形式（.json）のフルパス。読み込みの後方互換にだけ使う。
    static std::string legacyScenePath(const std::string& name);

    // テキストファイルの読み書きは scene/SharedAssetFile の readTextFile /
    // writeTextFile（シーンの保存・読込もそれを呼ぶ）。
    // 旧形式（*.json）の読み込み。新規の保存には使わない。
    static bool readJson(const std::string& path, nlohmann::json& doc,
                         std::string& reason);

private:
    std::atomic<wizengine::editor::AppMode> mode_{wizengine::editor::AppMode::Simulate};
    std::atomic<std::uint64_t> modeEpoch_{0};
    std::atomic<int> request_{0};  // 0=なし 1=Editor 2=Simulate

    // 選択（sub = Canvas の要素の id、-1 = Canvas そのもの）。selMutex_ は末端（中で他の
    // ロックを取らない = どのロックの中からでも読み書きできる）。
    mutable std::mutex selMutex_;
    Selection sel_;

    mutable std::mutex mutex_;
    std::vector<Op> pending_;
    std::atomic<int> pendingCount_{0};
    std::atomic<int> linkedWaits_{0};
    std::vector<wizengine::editor::JointDesc> joints_;
    std::vector<wizengine::editor::CableDesc> cables_;  // 同上（mutex_ の下）
    // 一覧の版（mutex_ の下。一覧を書き換える口 = set / add / remove の中だけで進める。
    // 1 から始める = 読む側の「まだ写していない」の 0 と重ならない）。
    std::uint64_t jointsVersion_ = 1;
    std::uint64_t cablesVersion_ = 1;
    std::vector<wizengine::editor::EmitterDesc> emitters_;  // 同上
    std::atomic<std::uint64_t> emitterVersion_{0};
    std::vector<wizengine::editor::ClothDesc> cloths_;  // mutex_ の下
    std::atomic<std::uint64_t> clothVersion_{0};
    std::vector<wizengine::editor::AudioSourceDesc> audioSources_;  // mutex_ の下
    wizengine::editor::AudioListenerDesc audioListener_;            // mutex_ の下
    bool hasAudioListener_ = false;
    std::atomic<std::uint64_t> audioVersion_{0};
    wizengine::editor::ShaftsDesc shafts_;  // mutex_ の下
    wizengine::editor::WaterDesc water_;  // mutex_ の下
    bool hasWater_ = false;
    std::atomic<std::uint64_t> waterVersion_{0};
    wizengine::editor::FluidDesc fluid_;  // mutex_ の下
    bool hasFluid_ = false;
    std::atomic<std::uint64_t> fluidVersion_{0};
    std::atomic<std::uint64_t> assetTreeVersion_{0};
    // イベントアセット（mutex_ の下）。nextNodeId はアセットごとの採番、
    // fireCounts_ は（アセット名, ノード id）-> 発火回数。
    struct EventAssetState {
        wizengine::editor::EventAssetDesc desc;
        int nextNodeId = 1;
        // ファイル（desc.file）へ書いていない変更がある（共通化したものだけ意味を持つ）。
        bool dirty = false;
    };
    std::vector<EventAssetState> events_;
    std::vector<std::string> eventLibrary_;  // mutex_ の下
    std::vector<std::string> formulaLibrary_, prefabLibrary_, nodeBeamLibrary_, meshLibrary_,
        uiLibrary_;  // mutex_ の下
    std::vector<std::string> worldEvents_;
    // 計算式アセット（mutex_ の下）。
    struct FormulaAssetState {
        wizengine::formula::FormulaGraphDesc desc;
        int nextNodeId = 1;
    };
    std::vector<FormulaAssetState> formulas_;
    std::atomic<std::uint64_t> formulaVersion_{0};
    std::atomic<std::uint64_t> vehicleVersion_{0};
    std::vector<wizengine::editor::ControllerDesc> controllers_;
    std::atomic<std::uint64_t> controlVersion_{0};
    std::vector<wizengine::editor::ParamDesc> params_;
    std::atomic<std::uint64_t> paramVersion_{0};
    std::vector<wizengine::editor::ChartDesc> charts_;
    std::vector<wizengine::editor::TableDesc> tables_;
    std::atomic<std::uint64_t> tableVersion_{0};
    std::vector<wizengine::transmission::AtDesc> transmissions_;
    std::atomic<std::uint64_t> transmissionVersion_{0};
    std::vector<wizengine::editor::JumpDesc> jumps_;
    // プレハブ（mutex_ の下）。
    std::vector<wizengine::editor::PrefabDesc> prefabs_;
    std::atomic<std::uint64_t> prefabVersion_{0};
    std::atomic<int> prefabEdit_{-1};
    // ノード＆ビーム構造（mutex_ の下）。
    std::vector<wizengine::nodebeam::NodeBeamDesc> nodeBeams_;
    std::atomic<std::uint64_t> nodeBeamVersion_{0};
    std::atomic<int> nodeBeamEdit_{-1};
    std::atomic<bool> nodeBeamSkin_{false};
    std::atomic<std::uint64_t> graphVersion_{0};
    std::map<std::pair<std::string, int>, int> fireCounts_;
    wizengine::editor::SimSettings sim_;
    wizengine::editor::GizmoSettings gizmo_;
    std::string status_ = "ready";
    std::atomic<std::uint64_t> statusSeq_{0};
    std::string sceneFile_;
    std::vector<std::string> files_;
    std::string aiBaseline_;  // mutex_ の下
    std::atomic<std::uint64_t> aiBaselineSeq_{0};
};
