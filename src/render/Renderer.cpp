// Renderer の中核: 構築・破棄・ビュー・カメラ・フレームの描画と読み戻し・
// glTF への委譲。
// 他の担当は Renderer*.cpp に分かれている（描画設定・環境光とライト・
// 形状スロット・立方体と球と円柱のメッシュ生成・線・地面）。
// ファイルの一覧と共通の下準備は RendererInternal.h。
#include "render/RendererInternal.h"

#include "render/GltfLoader.h"
#include "render/SplatRenderer.h"

#include <type_traits>
#include <cmath>

using namespace filament;
using namespace filament::math;
using utils::Entity;
using utils::EntityManager;
using namespace render_detail;

namespace wizengine {

const float3 Renderer::kDefaultShapeColor{0.80f, 0.36f, 0.18f};

Renderer::Renderer(int width, int height, const std::string& materialPath,
                   filament::backend::Platform* platform)
    : width_(width), height_(height) {
    // The builder picks a default backend. For headless servers where the
    // default GL context fails, force Vulkan with the env var
    // FILAMENT_BACKEND=vulkan or .backend(Engine::Backend::VULKAN) here.
    //
    // driverHandleArenaSizeMB: the handle arena holds every backend object
    // handle (buffers, textures, render targets, ...). The platform default
    // is not sized for this scene - 512 renderables, three views with their
    // swap chains, and the IBL prefilter's per-mip render targets - so
    // Filament warns ("HandleAllocator arena is full") and falls back to
    // slower heap allocations. Empirically 32 was still not enough on the
    // Vulkan backend (its handle structs are large); 128 MiB is where the
    // warning stops for this scene. The cost is just that much reserved
    // memory - trim it if the scene ever shrinks.
    //
    // perFrameCommandsSizeMB: 1 フレームの描画の命令の入れ物。既定の 2 MiB では
    // テレインの散布物の代役 4096 本（レンダラブル 8192 個）で 1976 KiB / 2048 KiB
    // （約 247 B / 個）まで埋まった。Engine.h は不足を「Debug は停止、それ以外は
    // 未定義の動作」とするので、8 MiB = その 4 倍の余裕を持たせる。
    // perRenderPassArenaSizeMB: 上の命令の入れ物を含む親（既定 3 MiB）。命令の
    // 入れ物 + 1 MiB 以上が必須で、余りの 1 MiB を足して 10 MiB。増えるのは計 7 MiB。
    // ログの "Command Arena" とこの設定名の 1 対 1 はソースが無く未確定（ライブラリの
    // 文字列と Engine.h の図からほぼ確実）。
    Engine::Config engineConfig = {};
    engineConfig.driverHandleArenaSizeMB = 128;
    engineConfig.perFrameCommandsSizeMB = 8;
    engineConfig.perRenderPassArenaSizeMB = 10;
    if (platform) {
        // OpenXR モード: Vulkan の作成を platform（openxr::Session）に任せる。
        engine_ = Engine::Builder()
                      .backend(Engine::Backend::VULKAN)
                      .platform(platform)
                      .config(&engineConfig)
                      .build();
        if (!engine_) {
            throw std::runtime_error("could not create the Vulkan engine for OpenXR");
        }
    } else {
#if defined(__ANDROID__) || defined(CHARON_STEAM_FRAME)
        // Android の画面モード・Steam Frame の --check でも OpenXR と同じ Vulkan を使う。
        engine_ = Engine::Builder()
                      .backend(Engine::Backend::VULKAN)
                      .config(&engineConfig)
                      .build();
        if (!engine_) throw std::runtime_error("could not create the Vulkan engine");
#else
        engine_ = Engine::Builder().config(&engineConfig).build();
#endif
    }

    renderer_ = engine_->createRenderer();
    scene_ = engine_->createScene();
    addView();  // view 0 - always present

    // Solid clear colour (linear RGBA).
    filament::Renderer::ClearOptions clear;
    clear.clear = true;
    clear.clearColor = {0.10f, 0.12f, 0.15f, 1.0f};
    renderer_->setClearOptions(clear);

    // Box material (lit), shared by all box renderables. Scene sets the colour.
    wizengine::requireFile(materialPath, "object material");
    const auto pkg = readFile(assetPath(materialPath));
    if (pkg.empty()) throw AssetError(assetPath(materialPath), "is empty");
    material_ = Material::Builder().package(pkg.data(), pkg.size()).build(*engine_);
    if (!material_) {
        throw AssetError(assetPath(materialPath), "is not a valid .filamat");
    }
    matInstance_ = material_->createInstance();
    matInstance_->setParameter("baseColor", RgbType::LINEAR,
                               kDefaultShapeColor);
    // 材質のパラメータは .mat に既定値が書けないので、インスタンスを作った
    // ところで必ず入れる（入れ忘れると 0 = 鏡のような金属になる）。
    applyMaterialParams(matInstance_, ShapeMaterial{});

    buildCubeMesh();

    // Lit material for the ground (loaded now; the ground geometry is created
    // later in addGround). Boxes and ground are added by the Scene.
    wizengine::requireFile("ground_lit.filamat", "ground material");
    const auto gpkg = readFile(assetPath("ground_lit.filamat"));
    if (gpkg.empty()) {
        throw AssetError(assetPath("ground_lit.filamat"), "is empty");
    }
    groundMaterial_ =
        Material::Builder().package(gpkg.data(), gpkg.size()).build(*engine_);
    if (!groundMaterial_) {
        throw AssetError(assetPath("ground_lit.filamat"),
                         "is not a valid .filamat");
    }
    groundMatInstance_ = groundMaterial_->createInstance();

    // テレインの材質（形は addTerrain まで作らない）。地面と同じく起動時に
    // 読む = 欠けていればビルドの問題として起動時に止まる。パラメータは .mat
    // に既定値が書けないので、ここで白の層の配列・既定のスプラット・白・艶消しを
    // 入れておく。
    wizengine::requireFile("terrain.filamat", "terrain material");
    const auto tpkg = readFile(assetPath("terrain.filamat"));
    if (tpkg.empty()) {
        throw AssetError(assetPath("terrain.filamat"), "is empty");
    }
    terrainMaterial_ =
        Material::Builder().package(tpkg.data(), tpkg.size()).build(*engine_);
    if (!terrainMaterial_) {
        throw AssetError(assetPath("terrain.filamat"), "is not a valid .filamat");
    }
    terrainMatInstance_ = terrainMaterial_->createInstance();
    createTerrainTextures();
    setTerrainSurface(TerrainSurface{});

    // 線と半透明の重ね描きの材質も起動時に読む（最初に使う時ではなく）=
    // 欠けていれば、エディタで初めて線を出したときではなく起動時に止まる。
    loadLineMaterial();
    loadOverlayMaterial();
    loadParticleMaterial();
    loadUiMaterial();  // UI の Canvas（RendererUiMeshes.cpp）
    loadFadeMaterial();  // 画面のフェード（RendererFade.cpp）

    // Direct lights are no longer created here: the scene owns them as
    // editable light descriptors (Scene::LightItem, saved in the scene
    // document) and adds them through addLight() via syncLights. Only the
    // ambient below is built in, so a scene with no lights configured still
    // isn't pitch black.

    // Uniform ambient (constant SH, no environment map) so shadowed areas of
    // the lit ground are a soft gray instead of pure black. Replaced by
    // loadEnvironment() when the scene names an HDR; clearEnvironment() puts
    // it back.
    installFlatAmbient();

    // 描画設定（既定値 = これまでの絵）。ここで一度通しておくと、以後は
    // シーン文書の <visual> が来たときに同じ道を通るだけになる。
    setRenderSettings(settings_);
}

std::size_t Renderer::loadModel(const std::string& path) {
    // .ply はガウシアンスプラッティング（SplatRenderer）、それ以外は glTF。
    if (SplatRenderer::handles(path)) {
        if (!splat_) {
            splat_ = std::make_unique<SplatRenderer>(*engine_, *scene_, kLayerSplatComposite);
            splat_->setRenderSettings(settings_);
        }
        return kSplatIdBit | splat_->loadModel(path);  // throws AssetError on failure
    }
    // Created on first use: an engine that never loads a model pays nothing.
    if (!gltf_) gltf_ = std::make_unique<GltfLoader>(*engine_, *scene_);
    return gltf_->loadModel(path);  // throws AssetError on failure
}

std::size_t Renderer::loadModelFromMemory(const std::string& key, const std::uint8_t* data,
                                          std::size_t size) {
    if (!gltf_) gltf_ = std::make_unique<GltfLoader>(*engine_, *scene_);
    return gltf_->loadModelFromMemory(key, data, size);  // throws AssetError on failure
}

bool Renderer::setModelInstanceNodeTransform(std::size_t index, const std::string& name,
                                             const std::string& parent,
                                             const filament::math::mat4f& local, bool relative) {
    if (isSplatId(index) || !gltf_) return false;
    return gltf_->setInstanceNodeTransform(index, name, parent, local, relative);
}

float Renderer::modelSize(std::size_t modelId) const {
    if (isSplatId(modelId)) return splat_ ? splat_->modelSize(modelId & ~kSplatIdBit) : 0.0f;
    return gltf_ ? gltf_->modelSize(modelId) : 0.0f;
}

int Renderer::modelClip(std::size_t modelId, const std::string& name) {
    if (modelId == kInvalidModel || isSplatId(modelId) || !gltf_) return -1;
    return gltf_->clip(modelId, name);
}

bool Renderer::modelClipMovesMorphs(std::size_t modelId, int clip) {
    if (modelId == kInvalidModel || isSplatId(modelId) || !gltf_) return false;
    return gltf_->clipMovesMorphs(modelId, clip);
}

void Renderer::playModelInstance(std::size_t index, const ClipMotion& motion, double at,
                                 double fade) {
    if (index == kInvalidModel || isSplatId(index) || !gltf_) return;
    gltf_->playInstance(index, motion, at, fade);
}

void Renderer::updateModelInstance(std::size_t index, double now) {
    if (index == kInvalidModel || isSplatId(index) || !gltf_) return;
    gltf_->updateInstance(index, now);
}

std::size_t Renderer::addModelInstance(std::size_t modelId, int clip, bool morphs) {
    if (isSplatId(modelId)) {
        if (!splat_) return kInvalidModel;
        const std::size_t id = splat_->createInstance(modelId & ~kSplatIdBit);
        return id == SplatRenderer::kInvalid ? kInvalidModel : (kSplatIdBit | id);
    }
    if (!gltf_) return kInvalidModel;
    const std::size_t id = gltf_->createInstance(modelId, clip, morphs);
    return id == GltfLoader::kInvalid ? kInvalidModel : id;
}

void Renderer::releaseModelInstance(std::size_t instanceId) {
    if (isSplatId(instanceId)) {
        if (splat_) splat_->releaseInstance(instanceId & ~kSplatIdBit);
        return;
    }
    if (gltf_) gltf_->releaseInstance(instanceId);
}

void Renderer::setModelInstanceTransform(
    std::size_t index, const filament::math::mat4f& transform) {
    if (isSplatId(index)) {
        if (splat_) splat_->setInstanceTransform(index & ~kSplatIdBit, transform);
        return;
    }
    if (gltf_) gltf_->setInstanceTransform(index, transform);
}

void Renderer::setModelInstanceTint(std::size_t index,
                                    const filament::math::float3& color,
                                    float amount) {
    if (isSplatId(index)) {
        if (splat_) splat_->setInstanceTint(index & ~kSplatIdBit, color, amount);
        return;
    }
    if (gltf_) gltf_->setInstanceTint(index, color, amount);
}

float Renderer::verticalFovDegrees() const {
    // 投影に使う定数そのもの（applyProjection と同じ値になる）。
    return float(kFovDegrees);
}

void Renderer::applyProjection(ViewSlot& slot) {
    const double aspect = double(slot.width) / double(slot.height);
    slot.camera->setProjection(kFovDegrees, aspect, slot.nearPlane, kFarPlane,
                               Camera::Fov::VERTICAL);
}

std::size_t Renderer::addView() {
    // views_ が伸びても、読み戻しの最中のバッファ（captures の pixels）は動かさない。
    // vector の伸長は「ムーブが noexcept の型」だけムーブで運ぶ（そうでなければコピー =
    // 元のバッファを解放する）ので、ViewSlot にムーブで例外を出しうるメンバを足さない。
    static_assert(std::is_nothrow_move_constructible<ViewSlot>::value,
                  "ViewSlot must stay nothrow-movable (readback buffers must not move)");
    ViewSlot slot;
    slot.width = width_;
    slot.height = height_;
    // CONFIG_READABLE lets us read the framebuffer back with readPixels().
    // Every view needs its own swap chain because each one is read back and
    // encoded separately.
    slot.swapChain = engine_->createSwapChain(
        uint32_t(slot.width), uint32_t(slot.height), SwapChain::CONFIG_READABLE);

    slot.cameraEntity = EntityManager::get().create();
    slot.camera = engine_->createCamera(slot.cameraEntity);
    applyProjection(slot);
    slot.camera->lookAt({7.0, 5.0, 9.0}, {0.0, 1.0, 0.0}, {0.0, 1.0, 0.0});

    slot.view = engine_->createView();
    slot.view->setScene(scene_);   // all views share one scene
    slot.view->setCamera(slot.camera);
    slot.view->setViewport({0, 0, uint32_t(slot.width), uint32_t(slot.height)});
    // エディタ専用レイヤ（ギズモ）は既定で見せない。見せるビューは
    // setViewEditorLayerVisible で明示的に選ぶ。kLayerUiHidden はどのビューも
    // 見せない（そのビューに出さない板の置き場）。
    slot.view->setVisibleLayers(kLayerEditorOnly | kLayerUiHidden, 0);
    // 描画設定（後処理・露出）は全ビュー共通。あとから作ったビュー
    // （カメラの遅延生成）にもここで当てる - ページを開いた順で絵が
    // 変わらないため。
    applyViewSettings(slot);

    for (auto& cap : slot.captures) {
        cap.pixels.resize(std::size_t(slot.width) * std::size_t(slot.height) * 4);
        cap.ready = std::make_shared<std::atomic<bool>>(false);
    }

    views_.push_back(std::move(slot));
    return views_.size() - 1;
}

void Renderer::setViewEditorLayerVisible(std::size_t viewIndex, bool visible) {
    if (viewIndex >= views_.size()) return;
    views_[viewIndex].view->setVisibleLayers(kLayerEditorOnly,
                                             visible ? kLayerEditorOnly : 0);
}

void Renderer::requestViewResize(std::size_t viewIndex, int width, int height) {
    if (viewIndex >= views_.size() || width <= 0 || height <= 0) return;
    ViewSlot& slot = views_[viewIndex];
    if (width == slot.width && height == slot.height) {
        slot.pendingW = slot.pendingH = 0;  // nothing to do (or cancel)
        return;
    }
    slot.pendingW = width;
    slot.pendingH = height;
}

void Renderer::setCamera(const filament::math::double3& eye,
                         const filament::math::double3& target) {
    setCamera(0, eye, target);
}

void Renderer::setCamera(std::size_t viewIndex,
                         const filament::math::double3& eye,
                         const filament::math::double3& target) {
    if (viewIndex >= views_.size()) return;
    ViewSlot& slot = views_[viewIndex];
    slot.camera->lookAt(eye, target, {0.0, 1.0, 0.0});
    // near は注視点までの距離の 1/10（上限 kNearPlane、下限 kMinNearPlane）。
    // 1 割以上変わったときだけ投影を入れ直す。
    const double d = length(target - eye);
    double nearPlane = d * kNearPerDistance;
    if (nearPlane > kNearPlane) nearPlane = kNearPlane;
    if (nearPlane < kMinNearPlane) nearPlane = kMinNearPlane;
    if (std::abs(nearPlane - slot.nearPlane) > 0.1 * slot.nearPlane) {
        slot.nearPlane = nearPlane;
        if (slot.width > 0 && slot.height > 0) applyProjection(slot);
    }
}

Renderer::~Renderer() {
    if (!engine_) return;
    finishPendingReadbacks();  // no buffer may be freed while the GPU has it
    for (auto& slot : shapes_) {
        if (!slot.used) continue;
        // removeShape と同じ後始末（エンティティ番号も返す）。
        scene_->remove(slot.entity);
        engine_->destroy(slot.entity);
        EntityManager::get().destroy(slot.entity);
        if (slot.mi) engine_->destroy(slot.mi);
        if (slot.vb) engine_->destroy(slot.vb);  // ソフトボディの自前バッファ
        if (slot.ib) engine_->destroy(slot.ib);
    }
    shapes_.clear();
    // addGround の作り直しと同じ後始末。
    if (!groundEntity_.isNull()) {
        scene_->remove(groundEntity_);
        engine_->destroy(groundEntity_);
        EntityManager::get().destroy(groundEntity_);
    }
    // テレイン: レンダラブルを外してから材質・テクスチャを壊す。
    removeTerrain();
    if (terrainMatInstance_) engine_->destroy(terrainMatInstance_);
    if (terrainMaterial_) engine_->destroy(terrainMaterial_);
    if (terrainLayerTextures_) engine_->destroy(terrainLayerTextures_);
    if (terrainNormalTextures_) engine_->destroy(terrainNormalTextures_);
    if (terrainMaskTextures_) engine_->destroy(terrainMaskTextures_);
    if (terrainSplat_) engine_->destroy(terrainSplat_);
    // removeLight と同じ後始末。空席（null）は飛ばす。
    for (auto e : lightEntities_) {
        if (e.isNull()) continue;
        scene_->remove(e);
        engine_->destroy(e);
        EntityManager::get().destroy(e);
    }
    gltf_.reset();  // models must go before the engine
    // スプラット（描画先・ビュー・合成の四角・ワーカースレッド）。主のシーンとビューより先に。
    splat_.reset();
    if (skybox_) {
        scene_->setSkybox(nullptr);
        engine_->destroy(skybox_);
    }
    if (skyTexture_) engine_->destroy(skyTexture_);
    if (colorGrading_) {
        // ビューが参照したまま壊さない（このあと描かないので実害は無いが、
        // 「参照を外してから壊す」を守る方が読んで安心できる）。
        for (auto& slot : views_) slot.view->setColorGrading(nullptr);
        engine_->destroy(colorGrading_);
    }
    // スカイボックス・色作りと同じく、シーンの参照を外してから壊す。
    scene_->setIndirectLight(nullptr);
    engine_->destroy(ibl_);
    if (iblTexture_) engine_->destroy(iblTexture_);
    engine_->destroy(matInstance_);
    for (auto& line : grabLines_) destroyLine(line);
    grabLines_.clear();
    for (auto& line : jointLines_) destroyLine(line);
    jointLines_.clear();
    for (auto& batch : lineBatches_) {
        if (batch.inScene) scene_->remove(batch.entity);
        engine_->destroy(batch.entity);
        EntityManager::get().destroy(batch.entity);
        engine_->destroy(batch.vb);
        engine_->destroy(batch.ib);
        engine_->destroy(batch.mi);
    }
    lineBatches_.clear();
    for (auto& set : lineSets_) {
        if (set.lineCount > 0) {
            destroyRenderable(*engine_, *scene_, set.entity, set.vb, set.ib,
                              set.inScene);
        }
        if (set.mi) engine_->destroy(set.mi);
    }
    lineSets_.clear();
    for (auto& mesh : overlayMeshes_) {
        if (mesh.vertexCount > 0) {
            destroyRenderable(*engine_, *scene_, mesh.entity, mesh.vb, mesh.ib,
                              mesh.inScene);
        }
        if (mesh.mi) engine_->destroy(mesh.mi);
    }
    overlayMeshes_.clear();
    if (overlayMaterial_) engine_->destroy(overlayMaterial_);
    for (auto& mesh : particleMeshes_) {
        bool inScene = true;
        destroyRenderable(*engine_, *scene_, mesh.entity, mesh.vb, mesh.ib, inScene);
        if (mesh.mi) engine_->destroy(mesh.mi);
    }
    particleMeshes_.clear();
    if (particleMaterial_) engine_->destroy(particleMaterial_);
    for (std::size_t i = 0; i < liquidMeshes_.size(); ++i) removeLiquidMesh(i);
    liquidMeshes_.clear();
    if (liquidMaterial_) engine_->destroy(liquidMaterial_);
    for (std::size_t i = 0; i < waterMeshes_.size(); ++i) removeWaterMesh(i);
    waterMeshes_.clear();
    if (waterMaterial_) engine_->destroy(waterMaterial_);
    if (lineMaterial_) engine_->destroy(lineMaterial_);
    for (auto* mi : highlightInstances_) engine_->destroy(mi);
    engine_->destroy(material_);
    engine_->destroy(groundMatInstance_);
    // 地面のテクスチャはマテリアルインスタンスが参照しているので、その後で壊す
    // （RendererGround.cpp の removeGround の注記）。
    engine_->destroy(groundTexture_);
    engine_->destroy(groundMaterial_);
    engine_->destroy(vb_);
    engine_->destroy(groundVb_);
    engine_->destroy(ib_);
    engine_->destroy(groundIb_);
    if (sphereVb_) engine_->destroy(sphereVb_);
    if (sphereIb_) engine_->destroy(sphereIb_);
    if (cylinderVb_) engine_->destroy(cylinderVb_);
    if (cylinderIb_) engine_->destroy(cylinderIb_);
    // UI（Canvas・テクスチャ・材質・UI のビュー）。ビューより先に壊す。
    destroyUi();
    destroySnapshot();  // スクリーンショット用のビュー（作っていれば）
    releaseXrEyes();    // OpenXR の目（main が先に返していなければ）
    destroyScreenDiscs();  // 画面に重ねる円（fade.mat の材質インスタンスを使うので材質より先に）
    destroyFade();      // 画面のフェード（ビューごとの重ね・板・材質）。ビューより先に
    for (auto& slot : views_) {
        engine_->destroyCameraComponent(slot.cameraEntity);
        engine_->destroy(slot.cameraEntity);
        EntityManager::get().destroy(slot.cameraEntity);
        engine_->destroy(slot.view);
    }
    engine_->destroy(scene_);
    engine_->destroy(renderer_);
    for (auto& slot : views_) engine_->destroy(slot.swapChain);
    views_.clear();
    Engine::destroy(&engine_);
}

void Renderer::renderFrame(
    const std::function<void(const uint8_t*, size_t)>& onFrame) {
    renderFrame(0, onFrame);
}

void Renderer::renderFrame(
    std::size_t viewIndex,
    const std::function<void(const uint8_t*, size_t)>& onFrame) {
    if (viewIndex >= views_.size()) return;
    ViewSlot& slot = views_[viewIndex];

    // Deliver the previous frame first, if the GPU has finished with it. Doing
    // this before rendering means the encoder gets work while the new frame is
    // still being drawn.
    // Oldest first, so frames reach the encoder in the order they were drawn.
    while (!slot.pending.empty()) {
        ViewSlot::Capture& done = slot.captures[slot.pending.front()];
        if (!done.ready->load(std::memory_order_acquire)) break;  // still copying
        slot.lastLatency = std::chrono::duration<double>(
                               std::chrono::steady_clock::now() - done.submitted)
                               .count();
        onFrame(done.pixels.data(), done.pixels.size());
        done.ready->store(false, std::memory_order_release);
        done.inFlight = false;
        slot.pending.erase(slot.pending.begin());
    }

    // A requested resize is applied only when no readback is in flight: the
    // GPU may still be copying into the old-size buffers. Until then no new
    // capture is started, so the queue drains within a frame or two.
    const bool resizePending = slot.pendingW != 0;
    if (resizePending && slot.pending.empty()) {
        slot.width = slot.pendingW;
        slot.height = slot.pendingH;
        slot.pendingW = slot.pendingH = 0;
        engine_->destroy(slot.swapChain);
        slot.swapChain = engine_->createSwapChain(
            uint32_t(slot.width), uint32_t(slot.height),
            SwapChain::CONFIG_READABLE);
        slot.view->setViewport(
            {0, 0, uint32_t(slot.width), uint32_t(slot.height)});
        // Same fov/near/far as addView - only the aspect follows the size.
        applyProjection(slot);
        applyUiProjection(slot);  // UI のビュー（あれば）も同じ大きさへ
        for (auto& cap : slot.captures) {
            cap.pixels.assign(
                std::size_t(slot.width) * std::size_t(slot.height) * 4, 0);
            cap.inFlight = false;
            cap.ready->store(false, std::memory_order_release);
        }
        slot.next = 0;
        LOGI("render", "view %zu resized to %dx%d", viewIndex, slot.width,
             slot.height);
    }

    // ガウシアンスプラッティング: このビューの描く順・色・深度のテクスチャを材質へ入れる。
    // Filament は材質のパラメータを beginFrame で GPU へ送るので、その前に済ませる
    // （SplatRenderer.h）。
    const bool splats = splat_ && splat_->prepareView(*slot.view, slot.view, false);
    if (!renderer_->beginFrame(slot.swapChain)) return;
    applyUiVisibility(viewIndex);  // 板の姿勢と可視はビューごと（描く直前に当てる）
    // 深度の前パスとスプラットを別の描画先へ描いておき、主のビューの中の四角で合成する。
    if (splats) splat_->beforeView(*renderer_, *slot.view);
    renderer_->render(slot.view);
    if (splats) splat_->afterView(*slot.view);
    // UI を同じ描画先へ重ねる（半透明のビュー = 主の絵の上に乗る。読み戻しに入る）。
    // 中身が空のビューは描かない。
    const bool hasUi = slot.uiView && slot.uiScene->getRenderableCount() > 0;
    if (hasUi) renderer_->render(slot.uiView);
    // 画面のフェード（シーンの切り替えの暗転）を一番上に。濃さ 0 なら何もしない。
    renderFadeOver(slot);

    // Start a readback into whichever buffer is free. If both are still with
    // the GPU we skip the capture for this frame rather than blocking - the
    // stream drops a frame, which is far better than stalling the CPU.
    ViewSlot::Capture& cap = slot.captures[slot.next];
    if (!cap.inFlight && !slot.pendingW) {
        using namespace filament::backend;
        cap.ready->store(false, std::memory_order_release);
        // The flag is shared with the callback so a late completion after the
        // renderer is gone cannot touch freed memory.
        auto* flag = new std::shared_ptr<std::atomic<bool>>(cap.ready);
        PixelBufferDescriptor pbd(
            cap.pixels.data(), cap.pixels.size(), PixelDataFormat::RGBA,
            PixelDataType::UBYTE,
            [](void* /*buffer*/, size_t /*size*/, void* user) {
                auto* held = static_cast<std::shared_ptr<std::atomic<bool>>*>(user);
                (*held)->store(true, std::memory_order_release);
                delete held;
            },
            flag);

        // Reads the framebuffer back to CPU. On the Vulkan backend the data is
        // top-down, so no flip is applied downstream (see VideoStreamer).
        renderer_->readPixels(0, 0, uint32_t(slot.width),
                              uint32_t(slot.height), std::move(pbd));
        cap.inFlight = true;
        cap.submitted = std::chrono::steady_clock::now();
        slot.pending.push_back(slot.next);
        slot.next = (slot.next + 1) % ViewSlot::kCaptureBuffers;
    }

    // No flushAndWait() here: that call was the stall. The frame is delivered
    // on a later call, once the copy has landed.
    renderer_->endFrame();
}

void Renderer::skipFrame() {
    if (renderer_) renderer_->skipFrame();
}

void Renderer::finishPendingReadbacks() {
    if (!engine_) return;
    engine_->flushAndWait();  // shutdown only: every callback has now fired
    for (auto& slot : views_) {
        for (auto& cap : slot.captures) cap.inFlight = false;
        slot.pending.clear();
    }
}

}  // namespace wizengine
