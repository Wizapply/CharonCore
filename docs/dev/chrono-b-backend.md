# Chrono の B 群（FEA ケーブル・荷重・直接法・SMC・モーダル・取込）と バックエンドの自動切替

Chrono の「中規模」の機能（新モジュールのリンクか設計変更が要るもの。
車両 Chrono::Vehicle は自前実装があるので対象外）。**バックエンドは Scene が
文書の中身から自動で選ぶ**（`Scene::requiredBackend` / `syncBackend` /
`rebuildPhysicsWorld`）: ①Multicore が扱えない機能を使っていれば Core、
②無くてソフトボディがあるかボディが `physics.multicoreMinBodies`（config.json、既定 200、
粒子と collide 部品も数える）以上なら Multicore、③どちらでもなければ
`physics.backend`（既定 **Core**）。値は `SceneSystemConfig`（Scene が持つ `sys_`）。見本は `assets/scenes/flexible.xml`。

- **なぜ Core が既定か**。Core（`ChSystemNSC` + Bullet）は Chrono の全機能が
  そのまま使え（B 群は全部 Core 専用、A 群のばね / トルクモータ / 可動範囲も
  Chrono のリンクをそのまま）、スリープが効き、数十個の剛体なら Multicore より
  速いか同等（Multicore は OpenMP のスレッド起動と Blaze の行列組み立てが
  毎ステップ固定費で乗る）。Multicore が勝つのは接触が大量に立つ場面 =
  ソフトボディ（1 個で最大 512 粒子）と数百個以上の剛体なので、その 2 条件で
  だけ選ぶ。**Core も一部は並列**: `SetNumThreads(solver, collision, FEA)` の
  3 つ全部に `--physics-threads` を渡していて、Bullet の衝突判定・FEA の内力と
  ヤコビアン（ケーブル）・Eigen（admm の内側の直接法）はスレッドを使う。
  NSC の接触ソルバ（bb / apgd）自体は Core では逐次。「互いに干渉しない
  群ごとに別スレッド」（島分割）は Chrono の系を複数持つ設計になり、島は
  動的（あとで落ちてきて触れる）なので今は持たない。
- **規模の判定はオブジェクトの増減では呼ばない**。シミュレート中に系を作り
  直すと全部が設計値の姿勢へ戻るので、ソフトボディを足した・箱が 200 個を
  超えたぶんは**次のシミュレート開始**で Multicore になる（`enterMode`）。
  Core 専用の機能の増減（ケーブル・ブッシュ・荷重・edit.sim）は従来どおり
  その場で切り替える。

- **自動切替の仕組み**。`PhysicsWorld::recreate(backend, contact)` が
  Chrono の系をまるごと作り直す（設定 = 重力・反復回数・許容差・スレッド
  数・スリープ・減衰・合成方式・積分器・ソルバ名は PhysicsWorld が控えて
  いて当て直す）。ボディ番号は全部無効になるので、`Scene::rebuildPhysicsWorld`
  が地面 → 全オブジェクト（設計値から `rebuildBody`）→ シミュレート中なら
  ジョイントとケーブルの順で組み直す。判定（`requiredBackend`）は Core を
  要する理由を英文で集め、`backendNote()`（`/scene` の `engineNote`、
  `/stats` の `engineNote`、World タブの「バックエンド」）に出す。Core を
  要するのは **FEA ケーブル・ブッシュ / 定常荷重（ChLoad）・MINRES と直接法・
  HHT / Newmark・モーダル解析**。呼ぶのはシミュレート開始（`enterMode`）・
  `edit.sim`・読込 / 全消し / 取込・ジョイント / ケーブルの増減・荷重の
  変更。**Multicore がビルドに無ければ常に Core**（`multicoreAvailable`
  を見るので毎回作り直しにはならない）。接触モデル（nsc / smc）も系の種類
  なので同じ口で切り替わる。
- **FEA ケーブル（15）**: `<worldbody>` の `<cable name body1 anchor1 body2
  anchor2 segments diameter young density damping collide rgba>`
  （`CableDesc`。端は名前 / 番号 / world = 固定点 / none = 自由端）。
  `PhysicsWorld::addCable` が `ChBuilderCableANCF` で ANCF 梁を直線に並べ、
  端を `SetFixed` / `ChLinkNodeFrame` で留め、`ChContactSurfaceNodeCloud`
  （半径 = ケーブルの半径）で接触させる。**留め先のボディの内側にある節点は
  接触面に入れない**（`CableSpec::clearA / clearB` = 外接半径 + 節点半径 +
  2 cm。Scene が BodyDesc の大きさから出す）: 端の節点はボディの中心に留まる
  ので、入れるとケーブルが自分の留め先と深くめり込んだ接触を作り、留め先が
  暴れた（実機で確認）。**ジョイントと同じくシミュレート
  開始で作り停止で捨てる**（`Scene::buildCables` / `removeAllCables`、
  `cablePhysIds_`）。節点位置は `snapshot()` が `latestCables_` に積み、
  RENDER の `Scene::syncCables` が **円柱（ShapeMesh::Cylinder）の連なり**で
  描く（エディタ中は設計値の直線）。**ソルバは admm が要る**:
  Chrono の bb は剛性行列があると例外を投げ（実機で確認: "Do NOT use
  Barzilai-Borwein solver if there are stiffness matrices"）、apgd / psor /
  jacobi は Schur 補元で解くので剛性を黙って無視する。ケーブルのある系では
  `applySimSettings` が **admm に置き換える**（`ed::solverHandlesStiffness`。
  admm の内側の直接法は Pardiso / MUMPS があればそれ、無ければ SparseQR）。
  minres と直接法は線形ソルバなので `contact="smc"` のときだけ使える。以前あった
  `pminres` は **Chrono 10 で無くなった**（`Type::PMINRES` を渡すと黙って MINRES =
  接触を解けないソルバになる）ので、文書の `solver="pminres"` は読み込みで admm に
  読み替えて警告する（`ed::currentSolverName`）。編集は
  Inspector の「🧵 ケーブル」節（コンポーネント = 関わるケーブルがある物と、「＋ コンポーネントを追加」で開いた物にだけ出る。edit.cable.add / remove / set、EditorState の
  `cables()`）。オブジェクトを消すと端は固定点（-1）に付け替わる。
- **直接法ソルバと HHT / Newmark（16）**: `<option solver="sparselu|sparseqr|
  pardiso|mumps">` と `integrator="hht|newmark"`。SparseLU / QR は Chrono
  本体（`ChDirectSolverLS.h`）、Pardiso / MUMPS は CMake の `WIZ_WITH_PARDISO`
  / `WIZ_WITH_MUMPS` でモジュールをリンク（無ければ bb に戻して警告）。
  **直接法は片側拘束（NSC の接触・可動範囲）を解けない**ので、`contact="smc"`
  でないときは `setSolver` が bb に戻して警告する（読込も同じ警告）。
  `PhysicsWorld::solverName()` が実際に使っている名前（`/scene` の
  `solverUsed`）。
- **ボディの本当の削除（18）**: Core では `disableBody` が退避のあとに
  `detachBody` = `ChSystem::RemoveBody`（Bullet は Remove を実装している）。
  ChBody のオブジェクトは `bodies_` に残す（番号を詰めない・接触の逆引きが
  壊れない）。Multicore は従来どおり退避だけ。定常荷重は先に荷重コンテナから
  外す（変数が消えた後に荷重が残ると古いオフセットへ書く）。
- **ChLoad（19）**: ブッシュ = `JointKind::Bushing`（`<joint type="bushing"
  stiffness damping rotstiffness rotdamping>`、`ChLoadBodyBodyBushingMate`）と
  定常荷重 = `<geom force="x y z" torque="x y z">`（`BodyDesc::force /
  torque`、`ChLoadBodyForce / ChLoadBodyTorque`）。どちらも `ChLoadContainer`
  経由（ジョイント用 `jointLoads_` とボディ用 `bodyLoads_` を分けてあり、
  停止時はジョイント側だけ `RemoveAllLoads`）。**Multicore は荷重コンテナを
  積分に取り込まない**（TSDA と同じ理由）ので Core 専用 = 自動切替の対象。
  ブッシュの反力は `GetForce / GetTorque`、破断は付かない。
- **モーダル解析（20）**: `<option modal="N">`。シミュレート開始時に
  `PhysicsWorld::modalFrequencies` が M / K / Cq を取り出して
  `ChModalSolverUndamped`（Lanczos）で N 本の固有振動数を求め、ログ・
  ステータス・`/scene` の `modal`（World タブに一覧）に出す。CMake の
  `WIZ_WITH_CHRONO_MODAL`（`chrono_modal/ChModalSolverUndamped.h`、Chrono 10
  の API。Chrono 側は `CH_ENABLE_MODULE_MODAL=ON` と Spectra の
  `spectra_INCLUDE_DIR` が要る）。接触は入らないので、ケーブルのある系で意味を持つ。
- **取込（21）**: `src/physics/ModelImport.{h,cpp}`。`edit.import {file}`
  （assets/ 相対。.urdf / .osim / .adm）を物理スレッドが受け、一時的な
  `ChSystemNSC` に Chrono::Parsers で読ませてから歩いて `SceneDocument` に
  直し、`Scene::appendDocument` で今のシーンに**足す**。当たり形状が箱 / 球
  1 個ならそのまま geom、それ以外は geom の無いフレーム + collide 部品の
  プレハブ（凸包・三角メッシュは外接箱で警告）。リンクは ChLinkLock 系・
  モータ・自在継手・距離・TSDA（可動範囲 `LimitRz / LimitZ` も拾う）。URDF は
  Z-up なので X まわり -90° で Y-up に置く。見た目のメッシュは読まない。CMake の
  `WIZ_WITH_CHRONO_PARSERS`。入口は Assets パネルの「📥 アセットを取込」で .urdf / .osim /
  .adm をアップロードすると、置いた `robots/<名前>` をブラウザが `edit.import` で頼む
  （下の「アセットの取込」の項）。
- **SMC（22）**: `<option contact="nsc|smc" young poisson>` と `<geom young
  poisson>`（`SurfaceDesc::young / poisson`、-1 = シーン設定）。Core は
  `ChSystemSMC`、Multicore は `ChSystemMulticoreSMC`（`use_material_properties`
  で材質から接触剛性を出す）。**材質は `ChContactMaterial` 基底で持ち**
  （`mat_` / `mats_`）、`applySurface` が NSC（転がり・スピン・粘着）と SMC
  （ヤング率・ポアソン比・付着 = cohesion）を dynamic_cast で振り分ける。
  剛い材質ほど小さな dt が要る（rate を上げる）。
- **ビルドの有無は `physicsFeatures()`**（`/scene` の `features`。UI が
  選べない選択肢を灰色にする）。FEA と ChLoad は Chrono 本体なので常にある
  （ヘッダを `__has_include` で見る）。Parsers / Modal / Pardiso / MUMPS は
  CMake オプション（既定 OFF = 素の Chrono で configure が通る）。
- **未検証（実機待ち）**: この B 群は Chrono / Filament の無い環境で書いた
  （文書層は往復テスト、UI は構文検査のみ）。使っている Chrono の API 名は
  **9.0.0 のヘッダ（GitHub のタグ 9.0.0）と照合済み**: `ChBeamSectionCable::
  SetRayleighDamping`、`ChContactSurfaceNodeCloud(material, mesh)` +
  `AddAllNodes(radius)`、`ChLoadBodyBodyBushingMate(a, b, ChFrame, k, c, kr,
  cr)`、`ChLoadContainer::GetLoadList()`（Remove は無いので配列から消す）、
  `ChSystem::RemoveMesh / GetMassMatrix(ChSparseMatrix&)`、
  `ChModalSolveUndamped::Solve(M, K, Cq, V, eig, freq)`、
  `ChCollisionModel::GetShapeInstances`、`ChLinkBase::GetFrame2Abs`、
  `ChSolverSparseLU / QR`（`ChDirectSolverLS.h`）。**MINRES は Chrono 9 では
  線形ソルバ**（`ChIterativeSolverLS.h`。専用ヘッダは無いので
  `SetSolverType(MINRES)` で作る）= NSC の接触を解けないので直接法と同じ
  扱い。それでもコンパイルが止まったら該当ヘッダの名前を見る（A 群と同じ
  手口で直す）。実機での確認は Multicore → Core の切替が起きること、
  ケーブルが垂れること、ブッシュの箱が止まること、荷重の箱が押されることの順。
