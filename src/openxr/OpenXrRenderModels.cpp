// コントローラの見た目をランタイムからもらう係（OpenXrRenderModels.h の冒頭が全体）。
#ifdef WIZ_HAVE_OPENXR

#include "openxr/OpenXrRenderModels.h"

#include "core/Log.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace wizengine::openxr {

namespace {

constexpr const char* kExtRenderModel = "XR_EXT_render_model";
constexpr const char* kExtInteractionRenderModel = "XR_EXT_interaction_render_model";
constexpr const char* kExtUuid = "XR_EXT_uuid";
constexpr const char* kFbRenderModel = "XR_FB_render_model";
constexpr const char* kMsftControllerModel = "XR_MSFT_controller_model";

// XR_EXT_render_model へ渡す「読める glTF の拡張」（Filament の gltfio が読める物。並びは
// 好みの順 = ランタイムはこの一覧の拡張だけを要る資産を返す。無い拡張を要る資産しか無ければ
// XR_ERROR_RENDER_MODEL_GLTF_EXTENSION_REQUIRED_EXT）。
constexpr const char* kGltfExtensions[] = {
    "KHR_texture_basisu",          "KHR_draco_mesh_compression", "KHR_mesh_quantization",
    "KHR_texture_transform",       "KHR_materials_unlit",        "KHR_materials_emissive_strength",
    "KHR_materials_clearcoat",     "KHR_materials_ior",          "KHR_materials_specular",
    "KHR_materials_sheen",         "KHR_materials_transmission", "KHR_materials_volume",
    "KHR_materials_pbrSpecularGlossiness",
};

// FB のコントローラのモデルの道（右 / 左）。
constexpr const char* kFbModelPaths[2] = {"/model_fb/controller/left", "/model_fb/controller/right"};

// 資産がまだ無い（XR_ERROR_RENDER_MODEL_ASSET_UNAVAILABLE_EXT）・FB の鍵が無いときに試し直す間隔
// （フレーム。HMD の 72〜120 Hz で 0.5〜1 秒ほど）。
constexpr std::uint64_t kRetryFrames = 60;

std::string hexOf(const std::uint8_t* p, std::size_t n) {
    std::string s(n * 2, '0');
    static const char* digits = "0123456789abcdef";
    for (std::size_t i = 0; i < n; ++i) {
        s[2 * i] = digits[p[i] >> 4];
        s[2 * i + 1] = digits[p[i] & 15];
    }
    return s;
}

void putPose(const XrPosef& p, double pos[3], double rot[4]) {
    pos[0] = p.position.x;
    pos[1] = p.position.y;
    pos[2] = p.position.z;
    rot[0] = p.orientation.x;
    rot[1] = p.orientation.y;
    rot[2] = p.orientation.z;
    rot[3] = p.orientation.w;
}

}  // namespace

std::string RenderModels::resultText(XrResult r) const {
    char buf[XR_MAX_RESULT_STRING_SIZE] = {0};
    if (instance_ != XR_NULL_HANDLE && xrResultToString(instance_, r, buf) == XR_SUCCESS) return buf;
    return "XrResult " + std::to_string(int(r));
}

const char* RenderModels::sourceName() const {
    switch (source_) {
        case Source::Ext: return "EXT";
        case Source::Fb: return "FB";
        case Source::Msft: return "MSFT";
        default: return "";
    }
}

void RenderModels::chooseExtensions(const std::function<bool(const char*)>& offered,
                                    std::vector<const char*>& enabled) {
    // ランタイムが出している物（実機で「なぜ線の印のままか」を切り分けるため）。
    std::string list;
    for (const char* name : {kExtInteractionRenderModel, kExtRenderModel, kExtUuid, kFbRenderModel,
                             kMsftControllerModel}) {
        if (offered(name)) list += std::string(list.empty() ? "" : ", ") + name;
    }
    LOGI("xr", "controller model extensions offered by the runtime: %s",
         list.empty() ? "none" : list.c_str());
    if (offered(kExtRenderModel) && offered(kExtInteractionRenderModel) && offered(kExtUuid)) {
        enabled.push_back(kExtUuid);
        enabled.push_back(kExtRenderModel);
        enabled.push_back(kExtInteractionRenderModel);
    } else if (offered(kFbRenderModel)) {
        enabled.push_back(kFbRenderModel);
    } else if (offered(kMsftControllerModel)) {
        enabled.push_back(kMsftControllerModel);
    }
}

void RenderModels::init(XrInstance instance, XrSystemId system,
                        const std::function<bool(const char*)>& enabledExtension) {
    instance_ = instance;
    source_ = Source::None;
    auto proc = [&](const char* name, auto& fn) {
        PFN_xrVoidFunction f = nullptr;
        if (XR_FAILED(xrGetInstanceProcAddr(instance, name, &f)) || !f) return false;
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(f);
        return true;
    };
    if (enabledExtension(kExtInteractionRenderModel)) {
        const bool ok = proc("xrCreateRenderModelEXT", createRenderModel_) &&
                        proc("xrDestroyRenderModelEXT", destroyRenderModel_) &&
                        proc("xrGetRenderModelPropertiesEXT", getRenderModelProperties_) &&
                        proc("xrCreateRenderModelSpaceEXT", createRenderModelSpace_) &&
                        proc("xrCreateRenderModelAssetEXT", createRenderModelAsset_) &&
                        proc("xrDestroyRenderModelAssetEXT", destroyRenderModelAsset_) &&
                        proc("xrGetRenderModelAssetDataEXT", getRenderModelAssetData_) &&
                        proc("xrGetRenderModelAssetPropertiesEXT", getRenderModelAssetProperties_) &&
                        proc("xrGetRenderModelStateEXT", getRenderModelState_) &&
                        proc("xrEnumerateInteractionRenderModelIdsEXT", enumerateInteractionIds_) &&
                        proc("xrGetRenderModelPoseTopLevelUserPathEXT", getPoseTopLevelUserPath_);
        if (ok) source_ = Source::Ext;
    } else if (enabledExtension(kFbRenderModel)) {
        // システムがモデルの読み込みに対応しているか（XrSystemRenderModelPropertiesFB）。
        XrSystemRenderModelPropertiesFB rm{XR_TYPE_SYSTEM_RENDER_MODEL_PROPERTIES_FB};
        XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
        sp.next = &rm;
        const bool supported =
            XR_SUCCEEDED(xrGetSystemProperties(instance, system, &sp)) && rm.supportsRenderModelLoading;
        const bool ok = proc("xrEnumerateRenderModelPathsFB", fbEnumeratePaths_) &&
                        proc("xrGetRenderModelPropertiesFB", fbGetProperties_) &&
                        proc("xrLoadRenderModelFB", fbLoad_);
        if (!supported) {
            LOGI("xr", "controller models: XR_FB_render_model is offered but the system does not "
                       "support model loading");
        } else if (ok) {
            source_ = Source::Fb;
        }
    } else if (enabledExtension(kMsftControllerModel)) {
        const bool ok = proc("xrGetControllerModelKeyMSFT", msftGetKey_) &&
                        proc("xrLoadControllerModelMSFT", msftLoad_) &&
                        proc("xrGetControllerModelPropertiesMSFT", msftGetProperties_) &&
                        proc("xrGetControllerModelStateMSFT", msftGetState_);
        if (ok) source_ = Source::Msft;
    }
    if (source_ == Source::None) {
        LOGI("xr", "controller models: no runtime model extension active");
    } else {
        LOGI("xr", "controller models: using %s",
             source_ == Source::Ext  ? "XR_EXT_interaction_render_model"
             : source_ == Source::Fb ? "XR_FB_render_model"
                                     : "XR_MSFT_controller_model");
    }
}

void RenderModels::start(XrSession session, XrPath left, XrPath right) {
    session_ = session;
    hands_[0] = left;
    hands_[1] = right;
    extDirty_ = true;
    if (source_ == Source::Fb) {
        // 道の数え上げは性質を引く前に要る（呼ばないと XR_ERROR_CALL_ORDER_INVALID）。
        uint32_t n = 0;
        if (XR_FAILED(fbEnumeratePaths_(session, 0, &n, nullptr))) n = 0;
        std::vector<XrRenderModelPathInfoFB> paths(n, {XR_TYPE_RENDER_MODEL_PATH_INFO_FB});
        if (n > 0 && XR_FAILED(fbEnumeratePaths_(session, n, &n, paths.data()))) n = 0;
        for (int h = 0; h < 2; ++h) {
            XrPath want = XR_NULL_PATH;
            xrStringToPath(instance_, kFbModelPaths[h], &want);
            for (uint32_t i = 0; i < n; ++i) {
                if (paths[i].path == want) fbPaths_[h] = want;
            }
        }
        LOGI("xr", "controller models (FB): %u model paths, controllers: left %s, right %s", n,
             fbPaths_[0] != XR_NULL_PATH ? "yes" : "no", fbPaths_[1] != XR_NULL_PATH ? "yes" : "no");
    }
}

void RenderModels::onEvent(const XrEventDataBuffer& ev) {
    if (source_ == Source::Ext && ev.type == XR_TYPE_EVENT_DATA_INTERACTION_RENDER_MODELS_CHANGED_EXT) {
        extDirty_ = true;
    }
}

void RenderModels::update(XrSpace base, XrTime time, const std::array<HandPose, 2>& hands) {
    ++frame_;
    for (auto& m : out_) m.visible = false;
    if (session_ == XR_NULL_HANDLE || time == 0) return;
    switch (source_) {
        case Source::Ext: extUpdate(base, time); break;
        case Source::Fb: fbUpdate(hands); break;
        case Source::Msft: msftUpdate(hands); break;
        default: break;
    }
}

void RenderModels::models(ControllerModel out[2]) const {
    out[0] = out_[0];
    out[1] = out_[1];
}

// ---- XR_EXT_render_model + XR_EXT_interaction_render_model ---------------------------

void RenderModels::destroyExtModel(ExtModel& m) {
    if (m.space != XR_NULL_HANDLE) xrDestroySpace(m.space);
    if (m.handle != XR_NULL_HANDLE) destroyRenderModel_(m.handle);
    m.space = XR_NULL_HANDLE;
    m.handle = XR_NULL_HANDLE;
}

void RenderModels::extEnumerate() {
    XrInteractionRenderModelIdsEnumerateInfoEXT info{XR_TYPE_INTERACTION_RENDER_MODEL_IDS_ENUMERATE_INFO_EXT};
    uint32_t n = 0;
    XrResult r = enumerateInteractionIds_(session_, &info, 0, &n, nullptr);
    if (XR_FAILED(r)) return;  // セッションがまだ走っていない等: 次のフレームで試し直す
    std::vector<XrRenderModelIdEXT> ids(n, XR_NULL_RENDER_MODEL_ID_EXT);
    if (n > 0) {
        r = enumerateInteractionIds_(session_, &info, n, &n, ids.data());
        if (XR_FAILED(r)) return;
        ids.resize(n);
    }
    extDirty_ = false;
    // 消えた ID のモデルを返す（残すと「動かないモデル」として残る）。
    for (auto it = ext_.begin(); it != ext_.end();) {
        if (std::find(ids.begin(), ids.end(), it->id) == ids.end()) {
            destroyExtModel(*it);
            it = ext_.erase(it);
        } else {
            ++it;
        }
    }
    for (XrRenderModelIdEXT id : ids) {
        if (std::any_of(ext_.begin(), ext_.end(), [&](const ExtModel& m) { return m.id == id; })) continue;
        ExtModel m;
        m.id = id;
        XrRenderModelCreateInfoEXT ci{XR_TYPE_RENDER_MODEL_CREATE_INFO_EXT};
        ci.renderModelId = id;
        ci.gltfExtensionCount = uint32_t(std::size(kGltfExtensions));
        ci.gltfExtensions = kGltfExtensions;
        r = createRenderModel_(session_, &ci, &m.handle);
        if (XR_FAILED(r)) {
            LOGW("xr", "controller model %llu: xrCreateRenderModelEXT failed: %s",
                 static_cast<unsigned long long>(id), resultText(r).c_str());
            continue;
        }
        XrRenderModelPropertiesGetInfoEXT pgi{XR_TYPE_RENDER_MODEL_PROPERTIES_GET_INFO_EXT};
        XrRenderModelPropertiesEXT props{XR_TYPE_RENDER_MODEL_PROPERTIES_EXT};
        r = getRenderModelProperties_(m.handle, &pgi, &props);
        if (XR_FAILED(r)) {
            LOGW("xr", "controller model %llu: xrGetRenderModelPropertiesEXT failed: %s",
                 static_cast<unsigned long long>(id), resultText(r).c_str());
            destroyExtModel(m);
            continue;
        }
        m.cacheId = props.cacheId;
        m.cacheKey = hexOf(props.cacheId.data, XR_UUID_SIZE_EXT);
        m.nodeCount = props.animatableNodeCount;
        XrRenderModelSpaceCreateInfoEXT sci{XR_TYPE_RENDER_MODEL_SPACE_CREATE_INFO_EXT};
        sci.renderModel = m.handle;
        r = createRenderModelSpace_(session_, &sci, &m.space);
        if (XR_FAILED(r)) {
            LOGW("xr", "controller model %llu: xrCreateRenderModelSpaceEXT failed: %s",
                 static_cast<unsigned long long>(id), resultText(r).c_str());
            destroyExtModel(m);
            continue;
        }
        m.states.assign(m.nodeCount, XrRenderModelNodeStateEXT{});
        ext_.push_back(std::move(m));
    }
    LOGI("xr", "controller models (EXT): %zu interaction render models", ext_.size());
}

bool RenderModels::extLoadAsset(ExtModel& m) {
    if (auto it = extAssets_.find(m.cacheKey); it != extAssets_.end()) {
        m.glb = it->second.glb;
        m.nodeNames = it->second.nodeNames;
        return true;
    }
    // cacheId は、このセッションで性質から取った物だけを渡してよい（前のセッションの物は不可）。
    XrRenderModelAssetCreateInfoEXT aci{XR_TYPE_RENDER_MODEL_ASSET_CREATE_INFO_EXT};
    aci.cacheId = m.cacheId;
    XrRenderModelAssetEXT asset = XR_NULL_HANDLE;
    XrResult r = createRenderModelAsset_(session_, &aci, &asset);
    if (r == XR_ERROR_RENDER_MODEL_ASSET_UNAVAILABLE_EXT) {
        m.retryFrame = frame_ + kRetryFrames;  // まだ無い: 後で試し直す
        return false;
    }
    if (XR_FAILED(r)) {
        LOGW("xr", "controller model %llu: xrCreateRenderModelAssetEXT failed: %s",
             static_cast<unsigned long long>(m.id), resultText(r).c_str());
        m.failed = true;
        return false;
    }
    // ノード名（動くノードの数だけ、状態と同じ並び）。
    std::vector<XrRenderModelAssetNodePropertiesEXT> nodeProps(m.nodeCount);
    XrRenderModelAssetPropertiesGetInfoEXT api{XR_TYPE_RENDER_MODEL_ASSET_PROPERTIES_GET_INFO_EXT};
    XrRenderModelAssetPropertiesEXT ap{XR_TYPE_RENDER_MODEL_ASSET_PROPERTIES_EXT};
    ap.nodePropertyCount = m.nodeCount;
    ap.nodeProperties = nodeProps.empty() ? nullptr : nodeProps.data();
    r = getRenderModelAssetProperties_(asset, &api, &ap);
    // GLB（2 回呼び: 大きさ → 中身）。
    auto glb = std::make_shared<std::vector<std::uint8_t>>();
    XrRenderModelAssetDataGetInfoEXT dgi{XR_TYPE_RENDER_MODEL_ASSET_DATA_GET_INFO_EXT};
    XrRenderModelAssetDataEXT data{XR_TYPE_RENDER_MODEL_ASSET_DATA_EXT};
    if (XR_SUCCEEDED(r)) r = getRenderModelAssetData_(asset, &dgi, &data);
    if (XR_SUCCEEDED(r) && data.bufferCountOutput > 0) {
        glb->resize(data.bufferCountOutput);
        data.bufferCapacityInput = data.bufferCountOutput;
        data.buffer = glb->data();
        r = getRenderModelAssetData_(asset, &dgi, &data);
    }
    destroyRenderModelAsset_(asset);  // 写した後は資産のハンドルは要らない
    if (XR_FAILED(r) || glb->empty()) {
        LOGW("xr", "controller model %llu: reading the glTF asset failed: %s",
             static_cast<unsigned long long>(m.id), resultText(r).c_str());
        m.failed = true;
        return false;
    }
    ExtAsset a;
    a.glb = glb;
    for (const auto& np : nodeProps) {
        a.nodeNames.emplace_back(np.uniqueName, strnlen(np.uniqueName, sizeof(np.uniqueName)));
    }
    extAssets_[m.cacheKey] = a;
    m.glb = a.glb;
    m.nodeNames = a.nodeNames;
    LOGI("xr", "controller model (EXT) %s: %zu bytes, %u animated nodes", m.cacheKey.c_str(), glb->size(),
         m.nodeCount);
    return true;
}

void RenderModels::extUpdate(XrSpace base, XrTime time) {
    if (extDirty_) extEnumerate();
    bool taken[2] = {false, false};
    for (ExtModel& m : ext_) {
        if (m.failed) continue;
        if (!m.glb) {
            if (frame_ < m.retryFrame || !extLoadAsset(m)) continue;
        }
        // どの手のモデルか（姿勢がいちばん結び付いた /user の道。xrSyncActions ごとに変わりうる）。
        XrInteractionRenderModelTopLevelUserPathGetInfoEXT ti{
            XR_TYPE_INTERACTION_RENDER_MODEL_TOP_LEVEL_USER_PATH_GET_INFO_EXT};
        ti.topLevelUserPathCount = 2;
        ti.topLevelUserPaths = hands_;
        XrPath top = XR_NULL_PATH;
        if (XR_FAILED(getPoseTopLevelUserPath_(m.handle, &ti, &top))) continue;
        const int h = top == hands_[0] ? 0 : top == hands_[1] ? 1 : -1;
        if (h < 0 || taken[h]) continue;
        // モデルの空間（原点 = glTF の原点）を目と同じ時刻で。追えていなければ描かない。
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        if (XR_FAILED(xrLocateSpace(m.space, base, time, &loc)) ||
            !(loc.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) ||
            !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT)) {
            continue;
        }
        taken[h] = true;
        ControllerModel& o = out_[std::size_t(h)];
        if (o.key != m.cacheKey) {
            o.key = m.cacheKey;
            o.glb = m.glb;
#ifdef CHARON_STEAM_FRAME
            o.source = "EXT/frame";
            o.steamFrame = true;
#else
            o.source = "EXT";
#endif
            o.nodeNames = m.nodeNames;
            o.nodeParents.assign(m.nodeNames.size(), std::string());
            o.nodes.assign(m.nodeNames.size(), ControllerModelNode{});
        }
        o.visible = true;
        putPose(loc.pose, o.pos, o.rot);
        if (m.nodeCount > 0) {
            XrRenderModelStateGetInfoEXT sgi{XR_TYPE_RENDER_MODEL_STATE_GET_INFO_EXT};
            sgi.displayTime = time;
            XrRenderModelStateEXT st{XR_TYPE_RENDER_MODEL_STATE_EXT};
            st.nodeStateCount = m.nodeCount;
            st.nodeStates = m.states.data();
            const XrResult result = getRenderModelState_(m.handle, &sgi, &st);
            if (XR_SUCCEEDED(result)) {
                for (std::size_t i = 0; i < o.nodes.size() && i < m.states.size(); ++i) {
                    o.nodes[i].visible = m.states[i].isVisible == XR_TRUE;
                    putPose(m.states[i].nodePose, o.nodes[i].pos, o.nodes[i].rot);
                }
            } else if (o.steamFrame) {
                if (!m.stateErrorReported) {
                    LOGW("xr", "controller %s: xrGetRenderModelStateEXT failed: %s",
                         h == 0 ? "left" : "right", resultText(result).c_str());
                    m.stateErrorReported = true;
                }
                // 押し込んだまま残らないよう、描画側で各部品の初期姿勢へ戻す。
                for (auto& node : o.nodes) node.visible = false;
            }
        }
    }
    for (int h = 0; h < 2; ++h) {
        if (!taken[h]) out_[std::size_t(h)].visible = false;
    }
}

// ---- XR_FB_render_model ---------------------------------------------------------------

void RenderModels::fbUpdate(const std::array<HandPose, 2>& hands) {
    for (int h = 0; h < 2; ++h) {
        HandModel& hm = handModels_[std::size_t(h)];
        ControllerModel& o = out_[std::size_t(h)];
        if (fbPaths_[h] == XR_NULL_PATH) continue;
        // 性質（鍵）は時々見る（コントローラをつなぎ替えると鍵が変わる）。
        if (frame_ >= hm.nextPoll) {
            hm.nextPoll = frame_ + kRetryFrames;
            XrRenderModelCapabilitiesRequestFB cap{XR_TYPE_RENDER_MODEL_CAPABILITIES_REQUEST_FB};
            cap.flags = XR_RENDER_MODEL_SUPPORTS_GLTF_2_0_SUBSET_1_BIT_FB |
                        XR_RENDER_MODEL_SUPPORTS_GLTF_2_0_SUBSET_2_BIT_FB;
            XrRenderModelPropertiesFB props{XR_TYPE_RENDER_MODEL_PROPERTIES_FB};
            props.next = &cap;
            const XrResult r = fbGetProperties_(session_, fbPaths_[h], &props);
            std::string key;
            if (r == XR_SUCCESS && props.modelKey != XR_NULL_RENDER_MODEL_KEY_FB) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "fb:%llu:%u:",
                              static_cast<unsigned long long>(props.modelKey), props.modelVersion);
                key = std::string(buf) + std::string(props.modelName, strnlen(props.modelName, sizeof(props.modelName)));
            }
            if (key != hm.key && !(hm.failedKeyValid && key == hm.failedKey)) {
                hm.key.clear();
                hm.glb.reset();
                if (!key.empty()) {
                    // GLB（2 回呼び）。XR_RENDER_MODEL_UNAVAILABLE_FB = 外れた・鍵と合わない = 後で。
                    XrRenderModelLoadInfoFB li{XR_TYPE_RENDER_MODEL_LOAD_INFO_FB};
                    li.modelKey = props.modelKey;
                    XrRenderModelBufferFB buf{XR_TYPE_RENDER_MODEL_BUFFER_FB};
                    XrResult lr = fbLoad_(session_, &li, &buf);
                    auto glb = std::make_shared<std::vector<std::uint8_t>>();
                    if (lr == XR_SUCCESS && buf.bufferCountOutput > 0) {
                        glb->resize(buf.bufferCountOutput);
                        buf.bufferCapacityInput = buf.bufferCountOutput;
                        buf.buffer = glb->data();
                        lr = fbLoad_(session_, &li, &buf);
                    }
                    if (lr == XR_SUCCESS && !glb->empty()) {
                        hm.key = key;
                        hm.glb = glb;
                        LOGI("xr", "controller model (FB) %s '%s': %zu bytes", h == 0 ? "left" : "right",
                             props.modelName, glb->size());
                    } else if (XR_FAILED(lr)) {
                        LOGW("xr", "controller model (FB) %s: xrLoadRenderModelFB failed: %s",
                             h == 0 ? "left" : "right", resultText(lr).c_str());
                        hm.failedKeyValid = true;
                        hm.failedKey = key;
                    }
                }
            }
        }
        if (!hm.glb) continue;
        if (o.key != hm.key) {
            o.key = hm.key;
            o.glb = hm.glb;
            o.source = "FB";
            o.nodeNames.clear();
            o.nodeParents.clear();
            o.nodes.clear();
        }
        // 置き場所 = 握りの姿勢（FB の仕様の本文では未確認）。
        const HandPose& hp = hands[std::size_t(h)];
        o.visible = hp.tracked;
        std::copy(hp.gripPos, hp.gripPos + 3, o.pos);
        std::copy(hp.gripRot, hp.gripRot + 4, o.rot);
    }
}

// ---- XR_MSFT_controller_model ----------------------------------------------------------

void RenderModels::msftUpdate(const std::array<HandPose, 2>& hands) {
    for (int h = 0; h < 2; ++h) {
        HandModel& hm = handModels_[std::size_t(h)];
        ControllerModel& o = out_[std::size_t(h)];
        XrControllerModelKeyStateMSFT ks{XR_TYPE_CONTROLLER_MODEL_KEY_STATE_MSFT};
        if (XR_FAILED(msftGetKey_(session_, hands_[h], &ks))) continue;
        const std::uint64_t key = ks.modelKey;
        if (key != hm.msftKey) {
            hm.msftKey = key;
            hm.key.clear();
            hm.glb.reset();
            hm.nodeNames.clear();
            hm.nodeParents.clear();
            hm.msftStates.clear();
            if (key != XR_NULL_CONTROLLER_MODEL_KEY_MSFT) {
                uint32_t n = 0;
                XrResult r = msftLoad_(session_, key, 0, &n, nullptr);
                auto glb = std::make_shared<std::vector<std::uint8_t>>(n);
                if (XR_SUCCEEDED(r) && n > 0) r = msftLoad_(session_, key, n, &n, glb->data());
                XrControllerModelPropertiesMSFT props{XR_TYPE_CONTROLLER_MODEL_PROPERTIES_MSFT};
                std::vector<XrControllerModelNodePropertiesMSFT> nodes;
                if (XR_SUCCEEDED(r)) r = msftGetProperties_(session_, key, &props);
                if (XR_SUCCEEDED(r) && props.nodeCountOutput > 0) {
                    nodes.assign(props.nodeCountOutput, {XR_TYPE_CONTROLLER_MODEL_NODE_PROPERTIES_MSFT});
                    props.nodeCapacityInput = props.nodeCountOutput;
                    props.nodeProperties = nodes.data();
                    r = msftGetProperties_(session_, key, &props);
                }
                if (XR_SUCCEEDED(r) && !glb->empty()) {
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), "msft:%llu", static_cast<unsigned long long>(key));
                    hm.key = buf;
                    hm.glb = glb;
                    for (const auto& np : nodes) {
                        hm.nodeNames.emplace_back(np.nodeName, strnlen(np.nodeName, sizeof(np.nodeName)));
                        hm.nodeParents.emplace_back(np.parentNodeName,
                                                    strnlen(np.parentNodeName, sizeof(np.parentNodeName)));
                    }
                    hm.msftStates.assign(nodes.size(), {XR_TYPE_CONTROLLER_MODEL_NODE_STATE_MSFT});
                    LOGI("xr", "controller model (MSFT) %s: %zu bytes, %zu animated nodes",
                         h == 0 ? "left" : "right", glb->size(), nodes.size());
                } else {
                    LOGW("xr", "controller model (MSFT) %s: loading failed: %s", h == 0 ? "left" : "right",
                         resultText(r).c_str());
                }
            }
        }
        if (!hm.glb) continue;
        if (o.key != hm.key) {
            o.key = hm.key;
            o.glb = hm.glb;
            o.source = "MSFT";
            o.nodeNames = hm.nodeNames;
            o.nodeParents = hm.nodeParents;
            o.nodes.assign(hm.nodeNames.size(), ControllerModelNode{});
        }
        if (!hm.msftStates.empty()) {
            XrControllerModelStateMSFT st{XR_TYPE_CONTROLLER_MODEL_STATE_MSFT};
            st.nodeCapacityInput = uint32_t(hm.msftStates.size());
            st.nodeStates = hm.msftStates.data();
            if (XR_SUCCEEDED(msftGetState_(session_, hm.msftKey, &st))) {
                for (std::size_t i = 0; i < o.nodes.size() && i < st.nodeCountOutput; ++i) {
                    o.nodes[i].visible = true;
                    putPose(hm.msftStates[i].nodePose, o.nodes[i].pos, o.nodes[i].rot);
                }
            }
        }
        // 置き場所 = 握りの姿勢（MSFT の仕様の本文では未確認）。
        const HandPose& hp = hands[std::size_t(h)];
        o.visible = hp.tracked;
        std::copy(hp.gripPos, hp.gripPos + 3, o.pos);
        std::copy(hp.gripRot, hp.gripRot + 4, o.rot);
    }
}

void RenderModels::endSession() {
    for (ExtModel& m : ext_) destroyExtModel(m);
    ext_.clear();
    extDirty_ = true;
    for (auto& hm : handModels_) hm = HandModel{};
    for (auto& o : out_) o = ControllerModel{};
    fbPaths_[0] = fbPaths_[1] = XR_NULL_PATH;
    session_ = XR_NULL_HANDLE;
}

}  // namespace wizengine::openxr

#endif  // WIZ_HAVE_OPENXR
