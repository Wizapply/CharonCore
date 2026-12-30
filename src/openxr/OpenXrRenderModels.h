#pragma once
// コントローラの見た目（デバイス本物の glTF）をランタイムからもらう係。OpenXrSession.cpp だけが
// 使う（OpenXR のヘッダを含む = main.cpp からは見えない）。
//
// 拡張は 3 つのうち、ランタイムが持つ最初の 1 つだけを使う（chooseExtensions）:
//   1. XR_EXT_interaction_render_model（+ XR_EXT_render_model + XR_EXT_uuid）… Khronos 共通。
//      アクションに結び付いたデバイスのモデルの ID を数え上げ（xrEnumerateInteractionRenderModelIdsEXT。
//      変わったら XrEventDataInteractionRenderModelsChangedEXT）、ID ごとにモデル → 性質（cacheId・
//      動くノードの数）→ 資産（GLB とノード名）を作る。置き場所はモデルの空間
//      （xrCreateRenderModelSpaceEXT。原点 = glTF の原点）をそのまま測る。どの手かは
//      xrGetRenderModelPoseTopLevelUserPathEXT。ノードの姿勢は xrGetRenderModelStateEXT（親の
//      ノードの座標、glTF のノードの local を置き換える）。
//   2. XR_FB_render_model（Meta）… /model_fb/controller/left|right の性質を見て、鍵が出たら
//      xrLoadRenderModelFB で GLB。動くノードは無い。置き場所は握りの姿勢（grip）。
//   3. XR_MSFT_controller_model（WMR。EXT に置き換えられた古い拡張）… 手ごとに
//      xrGetControllerModelKeyMSFT → GLB とノード（名前 + 親の名前）→ 毎フレームのノードの姿勢。
//      置き場所は握りの姿勢（grip）。
// FB と MSFT の「モデルの原点 = 握りの姿勢」は仕様の本文で確かめられていない（実機で確かめる）。
//
// すべて描画のループのスレッド（Session::beginFrame の中）から呼ぶ。GLB の読み込み（FB の
// xrLoadRenderModelFB は遅いことがある）もそこで 1 モデルにつき 1 回だけ = 出てきた瞬間に
// 1 フレーム遅れることがある。
#include "openxr/OpenXrSession.h"

#include <openxr/openxr.h>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace wizengine::openxr {

class RenderModels {
public:
    RenderModels() = default;
    ~RenderModels() = default;
    RenderModels(const RenderModels&) = delete;
    RenderModels& operator=(const RenderModels&) = delete;

    // ランタイムが提供する拡張（offered）から使う物を選び、enabled に足す（xrCreateInstance の前）。
    static void chooseExtensions(const std::function<bool(const char*)>& offered,
                                 std::vector<const char*>& enabled);
    // インスタンスができた後: 有効にできた拡張から方式を決め、関数を引く（FB はシステムの対応も）。
    void init(XrInstance instance, XrSystemId system,
              const std::function<bool(const char*)>& enabledExtension);
    // アクションセットを付けた後（left / right = /user/hand/left|right）。
    void start(XrSession session, XrPath left, XrPath right);
    // xrPollEvent で受けたイベント（EXT のモデルの入れ替わり）。
    void onEvent(const XrEventDataBuffer& ev);
    // xrSyncActions と手の姿勢を測った後に毎フレーム（base = 参照空間、time = 表示時刻）。
    void update(XrSpace base, XrTime time, const std::array<HandPose, 2>& hands);
    void models(ControllerModel out[2]) const;
    // モデルと空間のハンドルを返す（xrDestroySession の前）。
    void endSession();

    const char* sourceName() const;

private:
    enum class Source { None, Ext, Fb, Msft };

    // XR_EXT_render_model のモデル 1 つ（ID ごと）。
    struct ExtModel {
        XrRenderModelIdEXT id = XR_NULL_RENDER_MODEL_ID_EXT;
        XrRenderModelEXT handle = XR_NULL_HANDLE;
        XrSpace space = XR_NULL_HANDLE;
        XrUuidEXT cacheId{};
        std::string cacheKey;  // cacheId の 16 進（読んだ GLB の鍵）
        std::uint32_t nodeCount = 0;
        std::shared_ptr<const std::vector<std::uint8_t>> glb;
        std::vector<std::string> nodeNames;
        bool failed = false;           // 読めない（もう試さない）
        bool stateErrorReported = false;  // 部品の姿勢の取得失敗はモデルごとに一度だけ記録
        std::uint64_t retryFrame = 0;  // 資産がまだ無い: この番号のフレームで試し直す
        std::vector<XrRenderModelNodeStateEXT> states;
    };
    // FB / MSFT の手 1 本ぶん。
    struct HandModel {
        std::string key;  // 今の GLB の鍵（空 = 無い）
        std::shared_ptr<const std::vector<std::uint8_t>> glb;
        std::vector<std::string> nodeNames, nodeParents;
        std::uint64_t msftKey = 0;           // XrControllerModelKeyMSFT
        std::uint64_t nextPoll = 0;          // FB: 次に性質を見るフレーム
        bool failedKeyValid = false;         // この鍵は読めなかった（同じ鍵では試し直さない）
        std::string failedKey;
        std::vector<XrControllerModelNodeStateMSFT> msftStates;
    };

    void extEnumerate();
    bool extLoadAsset(ExtModel& m);
    void extUpdate(XrSpace base, XrTime time);
    void fbUpdate(const std::array<HandPose, 2>& hands);
    void msftUpdate(const std::array<HandPose, 2>& hands);
    void destroyExtModel(ExtModel& m);
    std::string resultText(XrResult r) const;

    Source source_ = Source::None;
    XrInstance instance_ = XR_NULL_HANDLE;
    XrSession session_ = XR_NULL_HANDLE;
    XrPath hands_[2] = {XR_NULL_PATH, XR_NULL_PATH};
    std::uint64_t frame_ = 0;
    std::array<ControllerModel, 2> out_{};

    // EXT
    PFN_xrCreateRenderModelEXT createRenderModel_ = nullptr;
    PFN_xrDestroyRenderModelEXT destroyRenderModel_ = nullptr;
    PFN_xrGetRenderModelPropertiesEXT getRenderModelProperties_ = nullptr;
    PFN_xrCreateRenderModelSpaceEXT createRenderModelSpace_ = nullptr;
    PFN_xrCreateRenderModelAssetEXT createRenderModelAsset_ = nullptr;
    PFN_xrDestroyRenderModelAssetEXT destroyRenderModelAsset_ = nullptr;
    PFN_xrGetRenderModelAssetDataEXT getRenderModelAssetData_ = nullptr;
    PFN_xrGetRenderModelAssetPropertiesEXT getRenderModelAssetProperties_ = nullptr;
    PFN_xrGetRenderModelStateEXT getRenderModelState_ = nullptr;
    PFN_xrEnumerateInteractionRenderModelIdsEXT enumerateInteractionIds_ = nullptr;
    PFN_xrGetRenderModelPoseTopLevelUserPathEXT getPoseTopLevelUserPath_ = nullptr;
    std::vector<ExtModel> ext_;
    bool extDirty_ = true;  // 数え上げ直す（開始時とモデルが入れ替わったイベント）
    // 読んだ GLB とノード名（cacheId ごと。数え上げ直しても読み直さない）。
    struct ExtAsset {
        std::shared_ptr<const std::vector<std::uint8_t>> glb;
        std::vector<std::string> nodeNames;
    };
    std::map<std::string, ExtAsset> extAssets_;

    // FB
    PFN_xrEnumerateRenderModelPathsFB fbEnumeratePaths_ = nullptr;
    PFN_xrGetRenderModelPropertiesFB fbGetProperties_ = nullptr;
    PFN_xrLoadRenderModelFB fbLoad_ = nullptr;
    XrPath fbPaths_[2] = {XR_NULL_PATH, XR_NULL_PATH};

    // MSFT
    PFN_xrGetControllerModelKeyMSFT msftGetKey_ = nullptr;
    PFN_xrLoadControllerModelMSFT msftLoad_ = nullptr;
    PFN_xrGetControllerModelPropertiesMSFT msftGetProperties_ = nullptr;
    PFN_xrGetControllerModelStateMSFT msftGetState_ = nullptr;

    std::array<HandModel, 2> handModels_{};
};

}  // namespace wizengine::openxr
