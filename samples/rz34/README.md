# RZ34 相当の車（assets/scenes/rz34.xml）

フェアレディ Z（RZ34、9AT）相当の「走る車」の見本。エンジン → AT → プロペラシャフト →
終減速とデフ → ドライブシャフト → 車輪 → タイヤ → 路面を全部 Chrono の中でつないである。
構成の説明は生成したシーン文書の先頭のコメントと CLAUDE.md の「RZ34 相当の車」の章。

| ファイル | 中身 |
|---|---|
| `gen.py` | 寸法・質量・ばねの唯一の定義と、シーン文書の生成（V6 の機構と式は `assets/scenes/v6_engine.xml` から読む） |
| `meshes.py` | 部品のメッシュ（`assets/models/rz34/*.glb`）。サスペンションは `samples/double_wishbone/meshes.py` と同じ作り |
| `driver.txt` | 制御器 driver の数式（運転の入力・自動運転・TCS・ステアリング・AT の入力・アイドル補助）|
| `chassis.txt` | 制御器 chassis の数式（タイヤ・ブレーキ・ABS・VDC・ブレーキ LSD・スタビライザ・空気抵抗・計測） |
| `../../assets/formulas/lib/tire.fml` | タイヤとブレーキの関数ファイル（`use "lib/tire"`） |
| `../../assets/formulas/lib/vehicle.fml` | 運転の操作・スリップ制御・ABS・横滑り防止・空転側のブレーキ・車体の計算（rz34 と model3 で共用） |
| `../../assets/formulas/lib/vr30.fml` | エンジンの諸元と吸気・燃焼・ターボ・ECU・動弁（v6_engine.xml と共用） |
| `obd_log.py` | 実車の OBD の値を OBDLink MX+ から読んで CSV に残す（モデルと比べる用）|

タイヤの見た目は車輪の剛体のソフトタイヤ（`<softtire>`、`src/components/SoftTireComponent`）。
ホイールのモデル（meshes.py）にはタイヤを入れない。式の力を `var:tire_<輪>.x/y/z` に書き、ソフトタイヤが
それで接地面をずらす。

## 作り直し

```
pip install manifold3d trimesh numpy scipy networkx
python gen.py --report      # 設計値（重心・ばね・予圧・スタビライザ・キャンバー / トー変化）
python meshes.py            # assets/models/rz34/*.glb
python gen.py --write       # assets/scenes/rz34.xml
```

v6_engine.xml を直したら（機構・燃焼の式）`gen.py --write` で取り込み直す。

## 頭の無い試験（バッチ実行）

```
cd build
Release/CharonCore.exe batch rz34 --until 14 --set program=1                       # 全開加速
Release/CharonCore.exe batch rz34 --until 12 --set program=1 --set launch_stop=1   # 100 km/h からフルブレーキ
Release/CharonCore.exe batch rz34 --until 16 --set program=3 --set cruise_kmh=60 --set steer_cmd=0.25   # 定常円
Release/CharonCore.exe batch rz34 --until 10 --set program=1 --set mu_left=0.25 --sweep blsd=0,1        # μ スプリット
Release/CharonCore.exe batch rz34 --until 7 --set program=1 --set mu_r=0.8         # 後輪の摩擦係数を下げる
```

## 実車の値を記録する

OBDLink MX+ を Windows の Bluetooth 設定でペアリングしてから（`pip install pyserial` が要る）:

```
python obd_log.py --probe                      # 車が対応する項目と今の値を 1 回表示
python obd_log.py --name idle_P --seconds 30   # build/obd/idle_P_<日時>.csv へ 30 秒記録
```

車へ送るのは現在の値の問い合わせ（モード 01）だけ。CSV は制御器の表（`<control><table>`）でそのまま読める。

## 決めごと

* 座標は +Y 上・+X 右・前 = -Z、原点はホイールベースの中央の路面。エンジンは v6_engine.xml の
  座標から平行移動だけ（クランク軸が車の前後）。
* 設計姿勢 = 1G の釣り合い: 前後の重量配分から静止荷重を出し、タイヤのたわみぶん車輪の中心を
  下げ、コイルの予圧を仮想仕事で決める（シミュレートを始めても沈まない）。
* 姿勢から向きのベクトルを組むときは四元数（`body:<名前>.qw qx qy qz`）。オイラー角
  （`rx ry rz`）は車が ±X を向くと特異点で乱れる（タイヤの軸が狂って破綻した）。
* 公表値でない数値（車重、重心、ばね・ダンパ、スタビライザ、タイヤの係数、ブレーキ、LSD）は
  仮定。gen.py の冒頭にまとまっている。
