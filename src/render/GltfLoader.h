#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <utils/Entity.h>

#include <math/mat4.h>
#include <math/vec3.h>
#include <math/vec4.h>

namespace filament {
class Engine;
class Scene;
}  // namespace filament

namespace utils {
class NameComponentManager;
}  // namespace utils

namespace filament::gltfio {
class AssetLoader;
class FilamentAsset;
class FilamentInstance;
class MaterialProvider;
}  // namespace filament::gltfio

namespace wizengine {

// Loads glTF (.gltf) and binary glTF (.glb) files into a Filament scene via
// gltfio, which brings the model's own materials and textures with it.
//
// 使い方は「原型 + 実体」の 2 段:
//   loadModel(path)        … ファイルを 1 回だけ読み、モデル番号を返す
//                            （同じパスの 2 回目以降はキャッシュを返す）
//   createInstance(model)  … そのモデルの実体を 1 個。メッシュ・マテリアル・
//                            テクスチャは原型と共有なので、実体は何個でも安い
//   releaseInstance(id)    … gltfio は実体を 1 個だけ壊せないので、スケール 0
//                            に潰して同じモデルの空き番号として再利用に回す
//
// シーン文書の <asset><mesh/> がそのままこの語彙に対応する。gltfio の型は
// この壁の外に漏らさない（Renderer が薄く包んで Scene から使う）。
//
// Built only when CMake found the gltfio libraries (WIZ_HAVE_GLTFIO). Without
// them loadModel() throws AssetError, so a scene that asks for a model still
// fails with a readable message instead of a null crash.
class GltfLoader {
public:
    static constexpr std::size_t kInvalid = static_cast<std::size_t>(-1);

    GltfLoader(filament::Engine& engine, filament::Scene& scene);
    ~GltfLoader();

    GltfLoader(const GltfLoader&) = delete;
    GltfLoader& operator=(const GltfLoader&) = delete;

    // ファイルからモデルの原型を読む（.glb / .gltf は中身で判別）。同じパスは
    // 1 回しか読まない。THROWS AssetError（見つからない・壊れている・glTF
    // 非対応ビルド）- 読む側が投げるので、シーンに足したモデルの検証漏れが
    // 起きない（AssetError.h の方針）。RENDER スレッド。
    std::size_t loadModel(const std::string& path);
    // メモリ上の GLB からモデルの原型を読む（OpenXR のランタイムがくれるコントローラの
    // モデルなど）。key がキャッシュの鍵（同じ鍵は 1 回だけ読む。ファイルのパスと重ならない
    // ように呼び手が印を付ける）。外部のファイルを参照する .gltf は読めない。THROWS AssetError。
    std::size_t loadModelFromMemory(const std::string& key, const std::uint8_t* data,
                                    std::size_t size);

    // モデルのバウンディングボックスの最長辺（モデル自身の単位）。
    // 起動ログに出して、<mesh scale> を決める目安にする。
    float modelSize(std::size_t modelId) const;

    // 実体を 1 個作り、実体番号を返す。release 済みの空きがあればそれを
    // 再利用する。失敗（範囲外・非対応ビルド）は kInvalid。RENDER スレッド。
    // clip はその実体で流すクリップ（clip() の番号。-1 = 静止）。流すなら、そのクリップを正しく
    // 流せる空きだけを再利用し（Playback::touched）、モーフを動かすなら 2 個目からはファイルを
    // 読み直して作る（gltfio はモーフの形を loadResources のときに在る実体にしか渡さない）。
    std::size_t createInstance(std::size_t modelId, int clip = -1);
    // 実体を見えなくして（スケール 0）、同じモデルの空き番号として返す。アニメーションを流して
    // いたら静止の形（ノード・骨・モーフの重み 0）へ戻す。
    void releaseInstance(std::size_t index);

    // アニメーション（クリップ）の番号を名前で引く。同じつづりを優先し、無ければ ASCII の
    // 大文字小文字だけの違いを一致とみなす。無い・長さ 0 なら -1。RENDER スレッド。
    int clip(std::size_t modelId, const std::string& name);
    // クリップの時刻 seconds（長さで繰り返す）の姿勢にする。setInstanceTransform の**後**に呼ぶ
    // （骨の行列は今のワールド変換の逆行列を使う。スケール 0 のままでは作れない）。
    void setInstanceAnimation(std::size_t index, int clip, double seconds);

    // 実体の姿勢と、掴み中のハイライト（モデル自身の色を明るく + エミッシブ）。amount = 0 で
    // モデル自身の色へ戻す。
    void setInstanceTransform(std::size_t index,
                              const filament::math::mat4f& transform);
    void setInstanceTint(std::size_t index, const filament::math::float3& color,
                         float amount);
    // 実体の中のノード（glTF の node の名前。parent が空でなければ親のノードの名前も合わせる）
    // の local の変換を置き換える（コントローラのボタン・スティックを動かす）。relative なら
    // glTF に書かれた元の local に重ねる（元 × local）。見つからなければ false。名前の表と元の
    // local は実体ごとに 1 回だけ取る。
    bool setInstanceNodeTransform(std::size_t index, const std::string& name,
                                  const std::string& parent,
                                  const filament::math::mat4f& local, bool relative = false);

private:
    struct Clip {
        std::string name;
        float duration = 0.0f;  // 秒
        // 動かす「ノード × 位置 / 回転 / 大きさ」（昇順・重複なし）。モーフの重みは weights。
        std::vector<std::uint32_t> tracks;
        bool weights = false;
    };
    struct Model {
        filament::gltfio::FilamentAsset* asset = nullptr;
        std::string path;   // assetPath 解決後（キャッシュの鍵）
        bool fromFile = false;  // path がファイル（false = メモリから読んだ = 読み直せない）
        float size = 0.0f;  // バウンディングボックスの最長辺
        std::vector<std::size_t> freeInstances;  // release 済みの実体番号
        // クリップの一覧。初めて使うときに読む（アニメーションを使わないモデルは何も払わない）。
        bool clipsRead = false;
        std::vector<Clip> clips;
        // モーフを流す 2 個目以降の実体のために読み直したアセット（実体は 1 個ずつ）。
        std::vector<filament::gltfio::FilamentAsset*> copies;
        bool copyFailed = false;  // 読み直せなかった（以後は試さず、モーフの無い実体で流す）
    };
    // アニメーションを流した実体の記録。
    struct Playback {
        int clip = -1;  // 流しているクリップ（-1 = 静止）
        // 流す前の local の変換（ルートを除く全ノード。初めて流す直前に取る）。
        std::vector<std::pair<utils::Entity, filament::math::mat4f>> rest;
        // この実体で一度でも動かしたトラック（Clip::tracks の和）。gltfio は位置・回転・大きさを
        // 別に覚えていて（TrsTransformManager。外から戻す口が無い）、一部だけ動かすクリップを
        // 流すと残りは前のクリップの値になる。だから実体を使い回すのは、次のクリップが touched を
        // 全部上書きするときだけにする。
        std::vector<std::uint32_t> touched;
    };

    filament::Engine& engine_;
    filament::Scene& scene_;
    filament::gltfio::AssetLoader* loader_ = nullptr;
    filament::gltfio::MaterialProvider* materials_ = nullptr;
    std::vector<Model> models_;
    std::vector<filament::gltfio::FilamentInstance*> instances_;
    std::vector<std::size_t> instanceModel_;  // 実体番号 → モデル番号
    // glTF のノード名（setInstanceNodeTransform が引く。AssetLoader に渡すと全部の
    // ノードに名前が付く）。
    utils::NameComponentManager* names_ = nullptr;
    // 実体ごとの「名前 → そのノード（同じ名前が複数あれば全部、深さ優先の順）」。
    std::unordered_map<std::size_t, std::unordered_map<std::string, std::vector<utils::Entity>>>
        nodeNames_;
    // 実体ごとの「ノード → glTF に書かれた元の local」（名前の表を作るときに取る）。
    std::unordered_map<std::size_t, std::unordered_map<std::uint32_t, filament::math::mat4f>>
        nodeRest_;
    // 実体ごとの「材質の元の色」（材質の並びは getMaterialInstances の順）。初めてハイライト
    // する直前に取る。
    struct MaterialColors {
        filament::math::float4 base{1.0f};
        filament::math::float4 emissive{0.0f};
    };
    std::unordered_map<std::size_t, std::vector<MaterialColors>> restColors_;
    std::vector<std::uint8_t> morphReady_;  // 実体番号 → モーフの形を持っているか（無いモデルでも 1）
    std::unordered_map<std::size_t, Playback> playback_;  // 実体番号 → 記録（流したことのある物だけ）

    std::size_t loadFromBytes(const std::string& key, const std::string& gltfPath,
                              const std::uint8_t* data, std::size_t size);
    // アセットを 1 つ読み、シーンに足す（最初の実体 first はスケール 0 で隠す）。THROWS AssetError。
    filament::gltfio::FilamentAsset* loadAsset(const std::string& path,
                                               const std::string& gltfPath,
                                               const std::uint8_t* data, std::size_t size,
                                               filament::gltfio::FilamentInstance*& first);
    std::size_t addInstance(filament::gltfio::FilamentInstance* inst, std::size_t modelId,
                            bool morphReady);
    void readClips(Model& m);
    std::size_t createMorphCopy(std::size_t modelId);
};

}  // namespace wizengine
