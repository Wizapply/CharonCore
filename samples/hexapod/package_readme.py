"""配布版の README.txt の文面（tools/package/package_app.py が呼ぶ）。仮定の数字は hexgeom.py から取る。"""
import hexgeom as g

TEXT = """{title} {version}

■ 起動
  1. zip をすべて展開し、フォルダごと「ドキュメント」など書き込める場所に置きます
     （zip の中から直接は動きません。Program Files には置かないでください）。
  2. {name}.exe をダブルクリックします。
     操作の窓と、ヘキサポッドが映る窓の 2 つが開きます（初回は十数秒かかることがあります）。
     「Windows によって PC が保護されました」と出たときは、「詳細情報」→「実行」を押してください。

■ CSV の動きを再生する（操作の窓）
  1. 「CSV を選ぶ…」で CSV を選びます（見本は samples フォルダ）。
  2. 「スタート」    先頭の姿勢へ移ってから再生します
     「ストップ」    なめらかに止まります（スタートで続きから）
     「リセット」    先頭へ戻ります
  操作の窓を閉じると、シミュレータも終わります。

  見本
    hexapod_axes.csv    ヒーブ → ロール → ピッチ → ヨー → 同時（62 秒）
    hexapod_ride.csv    乗り物のような動き（64 秒）
    hexapod_sample.csv  全部の軸の揺れと、回転盤の 1 回転（24 秒）

■ CSV の形式（1 行目が見出し。ほかの列は読み飛ばします）
  Time (s)                                    時刻（秒）。増えていくこと
  DOF_1 Extension (in) 〜 DOF_6 Extension (in)  シリンダ 6 本の伸び（インチ）。0 = ホームポジション、
                                              8.75 = 安全可動域の上限
  Yaw (deg)                                   回転盤の角度（度）。+ = 上から見て右回り

■ 画面の操作（ヘキサポッドの窓）
  Ctrl + 左ドラッグ  視点を回す      ホイール  寄る / 引く      Ctrl + 右ドラッグ  視点をずらす
  F11                全画面
  始めの窓の大きさは、simulator\\config.json の "window" の "width" と "height" で変えられます
  （-1 = 画面サイズ）。
  「制御盤を開く」を押すと、ブラウザに制御盤が開きます。手動・正弦などの動かし方や、姿勢・ストローク・力の
  表示はそこにあります。CSV に戻すときは「動かし方」を「CSV 再生」にします。

■ 必要なもの
  Windows 10 / 11（64 bit）、Vulkan に対応したグラフィックスと最新のドライバー。
  ほかのソフトのインストールは要りません。

■ 計算の前提（仮定した値）
  次の値は設計値が無いため仮に置いたものです。力や、速い動きへの追従を見るときはご注意ください。
{assumptions}
  これは動きを確かめるためのソフトです。実機の安全の確認には使わないでください。

■ 困ったとき
  - 窓が出ない・すぐ終わる: グラフィックスのドライバーを更新してください。
    simulator\\log.txt に記録が残ります（お問い合わせのときに一緒にお送りください）。
  - このソフトはこの PC の中だけで動き、外部とは通信しません。

■ ライセンス
  licenses フォルダをご覧ください。
"""


def text(**values):
    assumptions = "\n".join("  - " + s for s in (
        f"質量: シリンダ 1 本 {g.M_CYL_HOUSING + g.M_CYL_MOTOR + g.M_ROD:.0f} kg、プラットフォーム {g.M_PLATFORM:.0f} kg、回転盤 {g.M_TABLE:.0f} kg",
        f"シリンダの上限: 速さ {g.V_MAX} m/s、加速度 {g.A_MAX:.0f} m/s2",
        f"回転盤の上限: {g.TABLE_RPM:.0f} rpm、角加速度 {g.TABLE_ACC} rad/s2",
        "前後の向き、CSV の「伸び 0 = ホームポジション」、部品の細かい形"))
    return TEXT.format(assumptions=assumptions, **values)
