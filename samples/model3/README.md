# テスラ Model 3 Performance 相当の電気自動車（assets/scenes/model3.xml）

電池 → インバータ → 前後 2 つのモーター → 減速機（1 段固定）→ オープンデフ → ドライブシャフト →
車輪 → タイヤ → 路面の「走る車」。公式のデータではなく、公表の諸元と仮定から組んだ模型。

| ファイル | 中身 |
|---|---|
| `gen.py` | 寸法・質量・ばね・電気の数値の唯一の定義と、シーン文書の生成。サスペンションの運動学と設計は `../rz34/gen.py` を写しとして読み、寸法を差し替えて使う（rz34 の側は変わらない）|
| `meshes.py` | 部品のメッシュ（`assets/models/model3/*.glb`）。足回りは `../rz34/meshes.py` の関数、車体・電池・駆動ユニットはここ |
| `driver.txt` | 制御器 driver（ペダル = ワンペダル、自動運転、セレクタ、ステアリング）|
| `powertrain.txt` | 制御器 powertrain（電池の限界・前後の配分・スリップ制御・回生・電力量）|
| `chassis.txt` | 制御器 chassis（タイヤ・ブレーキ・ABS・横滑り防止・空転側のブレーキ・スタビライザ・空気抵抗・計測）|
| `../../assets/formulas/lib/edrive.fml` | 電池・モーター・駆動ユニットの関数ファイル（`use "lib/edrive"`、他の車でも使える）|
| `../../assets/formulas/lib/tire.fml` | タイヤとブレーキ（rz34 と共用） |
| `../../assets/formulas/lib/vehicle.fml` | 運転の操作・スリップ制御・ABS・横滑り防止・空転側のブレーキ・車体の計算（rz34 と model3 で共用） |

## 作り直し

```
pip install manifold3d trimesh numpy scipy networkx
python gen.py --report     # 設計値
python meshes.py           # assets/models/model3/*.glb
python gen.py --write      # assets/scenes/model3.xml
```

`../rz34/gen.py` / `meshes.py` の足回りの作りを変えると、こちらも作り直したときに変わる。

## 頭の無い試験（バッチ実行、build/ で）

```
Release/CharonCore.exe batch model3 --until 13 --set program=1                     # 全開加速
Release/CharonCore.exe batch model3 --until 8  --set program=1 --set after=1       # 100 km/h からフルブレーキ
Release/CharonCore.exe batch model3 --until 22 --set program=1 --set after=2       # 100 km/h から回生だけで停止
Release/CharonCore.exe batch model3 --until 20 --set program=2 --set cruise_kmh=100   # 電費
Release/CharonCore.exe batch model3 --until 5  --set program=1 --set mu=0.25 --sweep tcs=0,1   # 雪道
Release/CharonCore.exe batch model3 --until 9  --set program=1 --sweep axles=0,1,2 # 前後 / 前だけ / 後だけ
Release/CharonCore.exe batch model3 --until 7.5 --set program=1 --set after=1 --set mu_f=0.9 --set mu_r=0.9   # 摩擦係数 0.9 の加速と制動
```

## 数値の出どころ

* 公表値（諸元表サイト）: ホイールベース 2875 mm、トレッド 1584 / 1570 mm、全長 4720・全幅 1850・全高 1431 mm、
  最低地上高 128 mm、車重 1851 kg（+ 乗員 75 kg）、タイヤ 235/35R20・275/30R20、Cd 0.23、減速比 9.03、
  モーター 前 158 kW・後 303 kW、合計トルク 741 N m、電池 96 直列 46 並列・約 78 kWh・357 V、最高速 262 km/h。
* 導いた値: 後ろのモーターのトルク 522 N m = 合計 741 − 前 219（前は同じ型 3D3 の値）。
* **仮定**: 前後の重量配分 48 : 52、重心高 0.46 m、慣性、ばね・ダンパ・スタビライザ、タイヤの摩擦係数、
  前面投影面積 2.22 m²、電池の内部抵抗と最大電流 1200 A、モーターの損失の係数、ローターの慣性、
  回生の減速度 2 m/s² と上限 85 kW、駆動ユニットの配置（模式的）。

## 決めごと

* タイヤと路面の摩擦は接地面で計算する（`lib/tire`）: つぶれ量から接地面の長さと圧力を出し、食いつく部分は
  静摩擦（制御盤の `mu_f` / `mu_r`）、滑る部分は動摩擦（× `mu_slide` まで下がる）。路面の状態は倍率 `mu`。
  ソフトタイヤのメッシュは見た目で、力はこの式が出す（接地面のずれは式の力から決まる）。
* 物理は 240 Hz × 5 = 1200 Hz。タイヤの過渡スリップは 1 歩進めてから力を出す（半陰的。完全な陽解法では
  10〜20 km/h で車輪が振れ続けた）。
* 空転・ロックの判定は、車体の速さではなく「その車輪が滑らずに転がるときの周速」（`lib/kinematics` の `wheel_speed`）と
  比べる。横滑りの判定は後輪の位置の横滑り角で見る。どちらも全舵の低速で誤って働いて加速しなくなったための決まり。
* モーターのローターの慣性は powertrain の式が持つ。3D のローターは見た目だけで、実際の 0.05 倍の速さで回す。
* 車輪の転がり半径は接地したときの高さ（タイヤの式）なので、実車より約 3% 小さく、モーターの回転数が高めに出る。
