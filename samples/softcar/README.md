# ソフトボディ車の雛形（gen_softcar）

エンジンは「車」を知らない。ソフトボディ車は汎用のノード＆ビーム構造（`src/nodebeam/`）の
資産の 1 つで、この道具が寸法と硬さからその最初の形を書き出す。

- `assets/nodebeams/<名前>.xml` … ノード＆ビーム構造（節点・ビーム・車輪・駆動系・flexbody の参照）
- `assets/models/<名前>/body.glb` … 車体の見た目（材質 `paint` は置いた物の色で塗る）
- `assets/models/<名前>/wheels.glb` … タイヤとホイール（車輪に結び付ける）

```powershell
cmake -S samples/softcar -B build-softcar
```

```powershell
cmake --build build-softcar --config Release
```

```powershell
build-softcar/Release/gen_softcar softcar
```

キーで寸法を変えて別の雛形も作れる（例: `gen_softcar truck --length 6 --width 2.2 --height 2.4 --mass 3500 --torque 900`）。
キーの一覧は `gen_softcar.cpp` の冒頭と `SoftCarTypes.h`。

書き出した後の改造はエンジンの中で行う: 車を右クリック →「🕸 構造を編集」でノードを選んでギズモで
動かし、ビームの硬さ・役割ごとの倍率・駆動系の数値を Inspector で変える（雛形を壊さないなら
「⧉ 複製して改造」でこのシーン専用の写しにする）。中身の全部は 📄 XML でも直せる。

中身: `SoftCarBuilder`（網の生成 = ダブルウィッシュボーン・予圧・アッカーマン）、`SoftCarMesh`
（寸法から曲線で作る車体と車輪の見た目）、`gen_softcar.cpp`（汎用の資産と GLB への書き出し）。
