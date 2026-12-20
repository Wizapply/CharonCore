#pragma once
// エンジンの係（SceneComponent）の登録。本体の main（web / window / stream / rtsp / xr）と、
// Android / PC の XR ビューア（xrviewer/）が同じ順番で同じ係を持つように 1 か所にまとめた。
//
// 登録の順番には意味がある（コメントは .cpp）: 物理ステップの順に呼ばれ、制御器は車両より
// 先（運転入力の上書きを同じステップに効かせる）、パーティクルは制御器より後（そのステップの
// 量を読む）、など。係を足すときはここに 1 行。
//
// AI のシーン自動構築（AutoGenComponent）はここに入れない: HTTP のクライアントと config.json の
// ai 節を使うので、本体の main だけが後から足す。
#include "shm/ShmTable.h"

struct PhysicsTuning;
class Scene;
class VehicleComponent;
class ControlComponent;
class ClothComponent;
class SoftTireComponent;
class NodeBeamComponent;
class SharedMemoryComponent;

// 呼び手が /stats などへ計測値を出すための生ポインタ（所有は Scene）。
struct EngineComponents {
    VehicleComponent* vehicle = nullptr;
    ControlComponent* control = nullptr;
    ClothComponent* cloth = nullptr;
    SoftTireComponent* softTire = nullptr;
    NodeBeamComponent* nodeBeam = nullptr;
    SharedMemoryComponent* shm = nullptr;  // 共有メモリ（無効なら null）
};

// tuning は呼び手が持つ（物理のループと共有する）。scene.build() の後に呼ぶ。
// shm を渡すと共有メモリ（config.json の sharedMemory）を作る（null = 作らない。XR ビューア）。
EngineComponents addEngineComponents(Scene& scene, PhysicsTuning& tuning,
                                     const wizengine::shm::ShmOptions* shm = nullptr);
