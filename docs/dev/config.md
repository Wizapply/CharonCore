# 起動設定（`config.json` + `src/app/AppConfig.{h,cpp}`）

**実行環境・システムに関わる設定はすべて `config.json`**（リポジトリ直下に
説明付きの見本。ビルドが `build/config.json` へ**無いときだけ**コピーする =
編集したビルド先のコピーは上書きしない）。読むのはカレントディレクトリ
（`assets/` と同じ場所）の `config.json`、`--config <path>` で別のファイル。

| 節 | 中身 |
|---|---|
| `server` | `mode`（web / window / stream / rtsp / xr）・`httpPort`（exe 引数 `--port N` で上書き）・`httpLocalOnly`（true = 127.0.0.1 だけで待ち受ける。LAN から見えず、ファイアウォールの確認も出ない = 配布版で使う）・`streamHost` / `streamPort`・`rtspUrl` |
| `rocky` | `url`（Charon Rocky の住所。既定 `http://127.0.0.1:8100`、空 = 「🧰 ツール」の一覧に出さない）。[rocky-link.md](rocky-link.md) |
| `window` | `fullscreen`（Window モードの窓を全画面で始める。exe 引数 `--fullscreen` / `--windowed` で上書き）・`hideCursor`（全画面で 5 秒動かさないマウスカーソルを消す）・`allCameras`（有効なカメラごとに窓を出す）・`monitors`（カメラ N の窓を出すモニターの番号）・`width` / `height`（始めの窓の中身の大きさ。描画の解像度 `video` とは別。-1 = 画面サイズ、0 = もう片方から縦横比で、両方 0 = 映像と同じ）・`jointLines`（false = ジョイントの線を全シーンで描かない。Window / OpenXR モード。true ならシーンの設定 = World タブの「ジョイント線」に従う） |
| `audio` | `enabled`・`volume`（0〜2）・`muted`・`sink`（Window / OpenXR モードで、このマシンの音声デバイスへ出す音。web モードでは使わない） |
| `video` | `width` / `height`（偶数）・`fps`・`codec`（h264 / h265 / av1 / vp9）・`encoder`・`bitrate`・`gpuConvert` |
| `cpu` | `physicsCores` / `renderCores`（"0-11" 形式）・`physicsThreads` |
| `log` | `level`（debug / info / warn / error。環境変数 `WIZENGINE_LOG` が優先） |
| `sharedMemory` | `enabled`（既定 false）・`name`（英数字と _ - .）・`channels`（1〜65536）・`bodies`（0〜100000）。下の「共有メモリ」の章 |
| `eventCommands` | Windows / Linux 本体の[登録コマンド](events.md#登録コマンドの実行)。シーン名 → コマンド名 → `[実行ファイルの絶対パス, 引数 ...]`。既定 `{}`（無効）。 |
| `scene` | `startupScene`・`startMode`・`maxCameras`・`editorCamera`・`idleWhenUnwatched` |
| `physics` | `backend`（core / multicore / plugin）・`plugin`（外部物理プラグインの DLL / .so）・`multicoreForSoftBodies`・`multicoreMinBodies`・`terrainForcesCore` |
| `ai` | `llm`（url / model / apiKey / temperature / timeoutSec / repairs / maxSceneKB）・`vision`（rounds / width / detail / quality）・`history`・`caFile`・`generatedDir`（AI の記録の置き場）。`meshy` と `maxMeshes` は廃止（残っていても無視し、起動ログに unknown key と出る） |

- **優先順位は「既定値 < config.json < exe 引数」**。既定値の定義はコードに
  1 か所ずつ（`AppConfig.h` の構造体・`scene/SceneSystemConfig.h`・
  `autogen/AiConfig.h`）で、同梱の config.json は同じ値を書いてあるだけ
  （書かないキーは既定値 = 古い config.json のままでも起動する）。exe 引数は
  従来の分（モードとポートの位置引数・`--physics-cores` など・`--max-cameras`・
  `--codec`・`--encoder`）と `--scene NAME`（起動シーン = `scene.startupScene` の上書き。
  拡張子やパスを付けても名前だけを使う）。**API キー**は config.json の apiKey が
  空のときだけ環境変数から補う。
- **Window モード**（`CharonCore window [シーン名]`）: このマシンの窓（GStreamer の
  ビデオシンク）でシミュレーションを見るだけの起動。**エディタは無い**
  （`SceneSystemConfig::editorEnabled = false`、`Scene::editorEnabled()`）: 起動から
  シミュレートで、`mode` でエディタへ戻れず（ステータスで断る）、EditorComponent は
  どのページもエディタカメラでないものとして扱う = `edit.*` は `edit.param.set` の
  値だけが通り、`edit.sim` も受けない。物理の例外はエディタへ戻す代わりに Reset。
  起動シーンは引数（無ければ default。config.json の startupScene / startMode は見ない）。
  **ブラウザからは制御盤だけ**: HTTP の口を 1 つ（`httpPort`、/cam0 に HttpServer 1 個。
  WebRTC は無い）立て、`/` → /cam0/ が `panel.html`（`HttpServer::setIndexPage`）。
  /scene /stats /control /input はカメラ 0 として入る（INPUT スレッドが `controlHttp` を
  drain）。**窓のキー / マウス**: シンクが上流へ流す navigation イベントを appsrc の出口の
  プローブで拾い（`VideoStreamer::setNavigationHandler`、`NavEvent`）、main が
  `Scene::postCommand(その窓のカメラ, …)` に直す。**操作はブラウザ（app.js の映像の上）に合わせる**:
  左ドラッグ = 物を掴む（ブラウザと同じ pick → drag → release。座標は映像のピクセルを
  ブラウザと同じ正規化座標に直す。引き寄せるのはイベントアセット = 既定の pickup）、
  Ctrl + 左ドラッグ = orbit、Ctrl + 右 / 中ドラッグ = pan、Ctrl + ホイール = zoom（窓には
  スクロールするページが無いので Ctrl 無しのホイールも zoom。どれもブラウザと同じ `mouse` の
  生の入力として送り、イベントアセットに受けるトリガーがあればそれ、無ければ組み込みの操作で
  動かす。下の「イベントアセット」の章。ホイールは 1 刻み = 100 px。
  Windows の d3d11 / d3d12 シンクは WM_MOUSEWHEEL の値をそのまま渡す =
  1 刻み 120 なので 120 で割る。割らずに使っていたときは 1 刻みで最小 / 最大まで飛んだ）、何も押していない間は
  hover（14 Hz）、W / S / A / D・Space = drive（変わったときだけ。Ctrl 付きは送らない。
  **キーを離したぶんは修飾キーに関係なく受ける** = Ctrl / Alt を押したまま離しても
  アクセルが入りっぱなしにならない。ブラウザの `driveKey` も同じ）、
  Alt+F = 全画面、Ctrl を離したらカメラのドラッグは終わる。修飾キーは navigation イベントの
  modifier state（GStreamer 1.22 以降、`NavEvent::ctrl / alt`）とキーの押し離しの両方で見る。
  F11 = 全画面の切替。**シーンによらず効くキーは、窓そのものの操作（全画面）と、運転・XR カメラの歩行だけ**。一時停止・
  Reset・速さ・音・カメラ・CSV の読み込みは、シーンのイベントが onKey → appControl などで決める（`events.md`。見本は
  `assets/events/app_keys.xml`）。キー名はシンクで違う（d3d11 / d3d12 は GetKeyNameText の小文字 = "f11" "num +"
  "ctrl"。JIS 配列の + は ";"、US の = の位置は "^" と出る）ので `core/KeyName.h` で揃えてから渡す。窓がフォーカスを
  失ったら、押しているキーは全部離したことにする（ダイアログや Alt+Tab の後に押しっぱなしにならない）。
  **ゲームパッド**は INPUT スレッドが 4 ms ごとに読み（`app/PadInput`）、手前の窓のカメラへ渡す（XR モードは窓が後ろでも）。
  運転・XR の歩行の割り当てはブラウザと同じで、キーと重ねて大きい方を送る（`sendWindowMove`）。
  **窓はカメラごと**（main の `windows` = `CameraWindow`: カメラ番号・ビュー・VideoStreamer・
  窓の入力の状態 `WindowInput`）: 起動時に有効なカメラ（`cameraActive`）ごとに 1 つ、
  カメラ 0 はビュー 0、他は `renderer.addView()`。描画ループは開いている窓ごとにカメラを
  ビューへ当てて `renderFrame(view)` し、その窓へ押し込む（3 窓・1080p で 60 fps を確認）。
  config.json の `window.allCameras = false` ならカメラ 0 だけ。**カメラを書かない文書は
  初期構成の 3 台**（`cameraConfigs()`、ブラウザの一覧と同じ）なので default は 3 窓になる。
  掴み・hover・カメラの操作はその窓のカメラ、運転とシーンのキー（onKey）はどの窓からでも同じ。
  制御盤（ブラウザ）は従来どおりカメラ 0。**窓を閉じるとその窓だけ畳み**（シンクが出す
  エラーを描画ループが `VideoStreamer::pollError` で見て streamer を捨てる）、**最後の窓を
  閉じたら終わる**。
  **窓のタイトルは「Charon Core - <シーン名>」、窓が 2 つ以上なら「 - Camera N」を足す**
  （拡張子は付けない）（`VideoStreamer::WindowOptions::title`）: appsrc へ GST_TAG_TITLE の
  タグを流すが、d3d12videosink はそれに " : CharonCore.exe" を足すので、Windows では描画
  ループの `maintainWindow` が直す。**窓はタイトルで探す**（このプロセスの見えている窓の
  うち、文字列がタイトルそのものか「タイトル : 」で始まるもの。見つけた HWND は覚える）
  ので、窓ごとにタイトルを別々にしてある。イベントでシーンを切り替えたら、描画ループが
  シーン名の変化を見て `VideoStreamer::setTitle`（タグを流し直し、Windows は次の
  `maintainWindow` で書き直す）。
  **出すモニター**: config.json の `window.monitors`（`[カメラ 0, カメラ 1, ...]` の順に
  モニターの番号、0 / 書かない = OS 任せ）。番号は `VideoStreamer::monitors()`
  （EnumDisplayMonitors）で **1 = 主モニター、2.. = 残りを左から（同じ左端なら上から）**、
  起動ログの `monitor N:` に一覧が出る。無い番号は警告して OS 任せ。`maintainWindow` が
  見つけた窓を、大きさはそのまま（作業領域に収まるように縮める）でそのモニターの作業領域の
  中央へ `SetWindowPos`（`SWP_ASYNCWINDOWPOS` = 窓のスレッドを待たない）し、
  `MonitorFromWindow` で着いたのを確かめる（3 フレームに 1 回、20 回で諦める）。
  **全画面はモニターへ着いてから当てる**（`fullscreenPending_`）: シンクの全画面は窓のいる
  モニターに広がるため。モニターも大きさも指定の無い窓は従来どおり PLAYING の前に全画面にする。
  **窓の大きさ**: config.json の `window.width` / `height`（枠を除いた中身）。シンクは窓を
  映像の大きさで作るので、`maintainWindow` がモニターへ動かすのと同じ所で大きさも決める
  （指定のモニター、無ければ窓の出たモニターの作業領域の中央。収まらないぶんは縮める）。
  **-1 = 画面サイズ** = タスクバーを除いた作業領域いっぱい（両方 -1 は Windows では最大化。
  タスクバーも隠すなら `fullscreen`）。決めるのは始めの 1 回だけで、後から人が変えた大きさには触らない。描画の解像度は変わらず、
  シンクが拡大 / 縮小する。このプロセスは DPI を宣言していないので、Windows では**画面の拡大率が
  掛かる**（150 % なら 1280 → 1920 画素）。
  **Linux は X11 で同じことをする**（`src/streaming/X11Window.{h,cpp}`、Xlib のヘッダは
  この .cpp の中だけ = None / Bool などのマクロを他へ漏らさない。CMake が X11 を見つけたら
  `WIZ_HAVE_X11`、XRandR も見つけたら `WIZ_HAVE_XRANDR`。`-DWIZ_WITH_X11=OFF` で外せる）:
  シンクは autovideosink のまま（xvimagesink / ximagesink / glimagesink などから動く物を
  選ぶ）。窓は**シンクがバスに出す `have-window-handle`**（`gst_video_overlay_got_window_handle`
  の要素メッセージ。バスの同期の受け手 `onBusSync` が X の窓 ID を拾う）で知り、無ければ
  タイトル（`_NET_WM_NAME` / `WM_NAME`、根から 4 段まで）で探す。モニターは XRandR 1.5 の
  `XRRGetMonitors`（無ければ画面全体を 1 台）、作業領域は `_NET_WORKAREA` との重なり。
  移動は `USPosition` の size hints + `XMoveResizeWindow`、**全画面は EWMH の
  `_NET_WM_STATE_FULLSCREEN`**（根へ ClientMessage。autovideosink は fullscreen を持たないので
  F11 もこれ）。どちらも窓が map されてから（前に頼むとウィンドウマネージャが捨てる）。
  X11 の接続はシンクとは別に窓ごとに 1 本、描画スレッドだけが使う。Xlib の既定のエラー
  処理は exit するので、消えた窓を触った BadWindow などは黙って捨てる（`XSetErrorHandler`、
  プロセスで一度）。古い X のシンクはホイールを「ボタン 4 / 5 を押した」で送るので、
  main がそれも 1 刻みのホイールにする。**Wayland だけの環境ではモニターの選択も全画面も
  効かない**（アプリから窓の位置を決める口が無い。XWayland = DISPLAY があれば効く）。
  確認: 複数台のモニターでの移動は未確認（この開発機は Windows・1 台。主モニターへの配置・
  遅らせた全画面・無い番号の警告までを確認）。**Linux（X11）側は Linux のビルド環境が無い
  まま書いたので、コンパイルも実行も未確認**。
  **全画面**: シンクは autovideosink に任せず明示で選ぶ（d3d12videosink
  `fullscreen-on-alt-enter=true` → d3d11videosink `fullscreen-toggle-mode=alt-enter+property`
  → autovideosink）= どちらも `fullscreen` プロパティを持つ。初期状態は config.json の
  `window.fullscreen`（PLAYING の前に設定。モニターの指定があれば着いてから）、切替は
  Alt+Enter（シンク自身）と F11（navigation のキー → 窓ごとの `WindowInput::fullscreenToggle`
  → 描画ループがその窓の `toggleFullscreen`）。
  全画面のプロパティが無いシンクでは F11 は何もしない（LOGW）。
  **動かさないマウスカーソルは消す**（config.json の `window.hideCursor`、既定 true。Window /
  OpenXR モード。`src/streaming/CursorHider`）: 全画面のまま 5 秒、基準の点から 10 px 未満しか
  動いていなければ消し、10 px 以上動いたら出してそこから数え直す（小さな揺れでは出さない）。
  描画ループが毎フレーム `VideoStreamer::updateCursor` で見る。全画面かは頼んだかではなく窓の形で
  判定（Alt+Enter はシンクが自分で切り替える）。px は実際の画面の px（プロセスは拡大率を申告して
  いないので、読む間だけスレッドの DPI の扱いを替える）。Windows はシンクの窓の手続きに割り込んで
  WM_SETCURSOR で形を無しにする = 上に開いたファイル選択ダイアログではカーソルが出る。X11 は
  透明なカーソル（コンパイルも未確認）。確認（Windows 実機・150%）: 5 秒で消える・9 px で出ない・
  10 px で出る・F11 で窓に戻すと出る・false で消えない・xr 起動（窓に落ちた状態）でも効く。
- **外部物理プラグイン**（`physics.backend = "plugin"` + `physics.plugin`）: 剛体と接触の計算を
  別の物理エンジンの DLL / .so に任せる（描画・エディタ・イベントは Charon のまま）。約束は
  `src/physics/PhysicsPlugin.h` が唯一の定義（POD 型と素の配列だけの C++ インターフェース +
  `extern "C"` の `wiz_physics_plugin_create`、`kApiVersion` が合わなければプラグインが断る）、
  読み込みと Chrono の型との詰め替えは `physics/PluginWorld.{h,cpp}`。PhysicsWorld はボディの
  操作をここへ中継し、下の Chrono の系は Core で空のまま。約束が持つのは剛体（箱・球・凸包・
  形の無いフレーム + 追加形状）・重力（ボディごとのオン / オフも）・共通の接触材質・転がり抵抗・
  減衰・置き直し・固定・力・速度・接触の報告と、**ジョイント**（v2。`JointDesc` は `JointSpec` と
  同じ意味 = ワールドの anchor / axis、b から見た a が axis まわりに右ねじで正、0 = 張った姿勢、
  モータ・範囲・ばね・破断・反力。v3 で拘束の柔らかさ `linCompliance / rotCompliance / complianceDamping`
  を足した（負 = エンジンの既定）。v4 でモータの力の上限 `motorMaxForce`（負 = 上限なし）、v5 で拘束の遊び `linSlack / rotSlack`（m・rad、負 = 遊びなし）、v6 で重力場 `World::setGravityField`（点へ向かう一定の大きさ / 距離に比例）を足した。v7 でボディごとの接触材質 `World::setBodySurface`（摩擦・反発・転がり抵抗、負 = 共通の値。`<geom friction restitution rolling>` と実行中の `PhysicsWorld::setBodySurface` を中継）と 2 体の合わせ方 `setSurfaceCombine`（`<option combine>`、転がり抵抗はいつも小さいほう）を足した。v8 で面の速度 `World::setBodySurfaceVelocity`（m/s、ボディの座標 = コンベア。文書は `<geom surfvel="x y z">`、JSON は `surface.velocity`。組み込みの物理には無く、1 度警告して無視）を足した。v9 で質量の分布 `World::setBodyMassProperties`（主慣性モーメント kg m^2・重心のずらし m、ボディのローカル。文書は `<geom inertia="ixx iyy izz" com="x y z">`、0 = 自動。ボディの原点 = 読み出す姿勢は動かさない。組み込みの物理は慣性だけ効かせ、com は 1 度警告して無視）を足した。v10 で衝突レイヤ `World::setBodyCollisionLayer`（層 0〜7 と当たらない層のビット。文書の `<geom layer nocollide>` をそのまま渡す。片側が拒めば当たらない。既定でないときだけ呼ぶ）を足した。v11 でボディごとの接触の固さ `World::setBodyContactStiffness`（ヤング率 Pa、負 = エンジンの既定。文書の今までの `<geom young>` を渡す。2 体の合わせ方とばねへの換算はエンジンに任せ、直列を勧める。読み込みでは 0 以上のときだけ、実行中の物性の変更では毎回呼ぶ。組み込みの物理は今までどおり SMC のときだけ効く）を足した。v12 で破断の判定から軸方向の力を除く `breakLateral`、v13 で軸の向きだけ別の柔らかさ `linComplianceAxial / rotComplianceAxial`（負 = linCompliance / rotCompliance と同じ）を足した。v14 でキネマティックのボディ `World::setBodyKinematic`（力・重力・接触では動かず、`setBodyVelocity` の速度で進む。文書は `<body kinematic="true">`（fixed より勝つ）、JSON は `kinematic`、速度は初速 `velocity / angvel` と制御器のアクチュエータ `body:<名前>.vx vy vz wx wy wz`（書いた成分だけ毎ステップ置き換える）。組み込みの物理は「固定 + step の前に速度 x dt だけ置き直す」近似で、Core は固定の物の速度を接触に入れないので摩擦で運べない（Multicore は動く床として見る））を足した。v15 で自在継手の十字軸 2 本のモータ `motorTarget2`（`<joint type="universal" motor="speed|position" target="1 本目 2 本目">`、deg/s・deg。十字軸はフレーム（Z を axis へ最短で回したもの）の X と Y。組み込みの物理には無く、1 度警告して自由なまま）、v16 で距離ジョイントの端点（`hasAnchor2` なら anchor / anchor2）と距離の範囲（「距離 - 長さ」m、上限 0 で縄）を足した。v17 で三角メッシュのボディ `World::addTriangleMesh`（`<geom type="mesh" collision="trimesh">` の頂点・三角形をそのまま渡す。プラグインが断れば凸包 + 固定へ倒す。前は凸包で代用し、固定も落ちていた）を足した。v18 で直動 + 自在継手のジョイント `JointKind::SlideUniversal`（`type="slideuniversal"`、並進は body1 の軸に沿い、range は m）を足した。v19 で球ジョイントのコーン制限 `coneAngle1 / coneAngle2`（`<joint type="ball" cone="度 度">`、フレームの X へ・Y へ倒れる向きの半角）と、ball の range = axis まわりのねじれの幅を足した。v20 でジョイントの摩擦 `friction / coneFriction`（`<joint friction="係数" conefriction="係数">`。自由な向きの摩擦の上限 = 係数 x |反力|、回転は m を含むトルクの上限。組み込みの物理には無く、1 度警告して無視）を足した。v21 で凸包の部品を複数持つボディ `World::addConvexParts`（`<geom type="mesh" parts="true">`、JSON は `hullParts`。glTF のプリミティブごとの点の凸包を部品にした 1 つの動くボディ = 凸分解した形。質量を部品の体積で分け、重心・慣性は部品の和。ボディの原点 = pose。組み込みの物理は凸包と同じく原点を重心へ寄せて hullCenter を返す。読めない・断られたら凸包 1 つへ倒す）を足した。v22 でボディを休ませる / 戻す `World::setBodyEnabled`（休ませた物は動かず何とも当たらず、姿勢は残る。戻すと元の固定 / 動くの状態・速度 0 で次の step から当たる。`disableBody`（片道の削除）とは別で `bodyActive` は true のまま。文書は `<body enabled="false">`（休ませて始める）、JSON は `enabled`、実行中は制御器のアクチュエータ `body:<名前>.enabled`（0.5 をまたいだときだけ）。開始・Reset で文書の値へ戻す。組み込みの物理は「固定 + 当たり判定を切る」（Multicore は固定だけ）。シミュレート中は休ませた物を描かない（`Scene::snapshot` の latestHidden_、エディタでは描く））を足した。v23 で摩擦モデル `World::setBodyFrictionModel`（`FrictionModel` = 円錐 / 箱（接平面の 2 軸それぞれで μN まで）/ 法線力に合わせる箱・解き方の希望・上限に使う法線力の固定（N、接触点ぜんぶで）・箱の 1 本目の軸（ボディの座標）。2 体の片方だけが持てばその値、両方なら番号の小さいほう。文書は `<geom frictionmodel="cone|box|scaledbox" frictionsolve="direct|iterative|split" frictionnormal frictiondir>`、JSON は `surface.frictionModel` など。既定でないときだけ呼び、実行中の物性の変更では毎回呼ぶ。組み込みの物理には無く、1 度警告して無視）を足した。v24 で接触点の間引き `World::setBodyContactReduction`（ボディの全部の形・全部の相手の接触点をまとめて 1 組として間引く。bins = 位置と法線を区切る 1 軸あたりの数、0 = 間引かない。小さな形をたくさん並べたボディを軽くする。文書は `<geom contactreduce="5">`、JSON は `surface.contactReduce`。0 でないときだけ呼び、実行中の物性の変更では毎回呼ぶ。組み込みの物理には無く、1 度警告して無視）を足した。v25 でジョイントを実行中に外す / 戻す `World::setJointEnabled`（外している間は拘束もばね・モータの力も掛けず反力 0、破断も見ない。戻すと張ったときのつなぎ方のまま効く。破断とは別の状態で `jointBroken` は false、破断したものは戻らない。文書は `<joint enabled="false">`（外して始める）、JSON は `enabled`、実行中は制御器のアクチュエータ `joint:<名前>.enabled`（0.5 をまたいだときだけ。モータが無くてよい）。開始・Reset で文書の値へ戻す（`Scene::buildJoints`）。組み込みの物理は破断と同じリンクの無効化 `SetDisabled`（荷重の Bushing は変えず警告））を足した。v26 で線分の当たり `World::rayCast`（始点・単位の向き・長さ m → 一番近い当たりの距離・点・始点の側を向く法線・ボディ番号。step の間に呼ぶ。物理には影響しない。制御器の `ray:<名前>` が読んだときに呼ぶ。組み込みの物理は Chrono の衝突系の `RayHit`。テレインは当てない）を足した。種類ごとにプラグインが受けるか決め、受けない種類は v27 で曲線に沿うジョイント（`JointKind::Spline`。`JointDesc` の `points` / `pointCount`（呼び出しの間だけ有効）・`tension`・`twistLocked`。文書は `<joint type="spline" points tension twist>`）を足した。v28 で折れ線に沿う面の速度（`World::setBodySurfacePath(id, 点, 個数, 速さ)`。点はボディの座標、接触点に一番近い線分の向き x 速さ。文書は `<geom surfpath="x y z ..." surfspeed>`、JSON は `surface.path` / `surface.pathSpeed`）を足した。v29 で向きで違う摩擦（`FrictionModel` の `secondaryFriction`（2 本目の軸の摩擦係数、合わせ方の後の μ の代わり）・`slipViscosity` / `slipViscosity2`（1 本目 / 2 本目の軸の滑りの柔らかさ = 接触点 1 つが受ける摩擦力 1 N あたりの滑りの速さ m/(N s)）。文書は `<geom friction2 slipvisc slipvisc2>`、JSON は `surface.friction2` など）と任意の機能の宣言 `World::supports(Feature)`（持たない機能は false を返して無視してよい。Charon は文書がそれを使うとき 1 度警告する）を足した。組み込みの物理には無く、摩擦モデルと同じく 1 度警告して無視。v30 で 2 体の接触を実行中に切る / 戻す `World::setPairContactEnabled`（切った組は次の step から当たらず、その刻みに見つかった接触点も捨てる = ソルバにその組の接触が無い。他の相手との接触はそのまま。順番は問わない。制御器のアクチュエータ `contact:<名前>:<名前>.enabled`（world = 地面、0.5 をまたいだときだけ）。開始・Reset で切った組を全部戻す（`Scene::restoreAuthoredPoses` → `PhysicsWorld::enableAllPairContacts`）。組み込みの物理は Bullet の narrowphase のコールバックで捨てる（Multicore は 1 度警告して無視））を足した。
  kInvalidJoint = そのジョイントだけ張らない）。ソフトボディ・ケーブル・テレイン・流体・
  シャフト網・モーダルは作らずに断る。読めない・作れないときは LOGW を出して
  Core で走る。**商用エンジンの実装はこのリポジトリに入れない**（利用規約で API の公開が
  禁じられているものがある。プラグインは別の非公開リポジトリで作る）。
- **SceneConfig.h との分担**: 「どのマシンで・どう動かすか」で変わる値が
  config.json、物理の手触り（摩擦・減衰・反復回数・スリープ）やライトの初期
  構成・掴みのばねといった**エンジンの既定値**は従来どおり `SceneConfig.h`
  （コンパイル時）。Scene は実行環境の値を `SceneSystemConfig`（コンストラクタで
  受けて `sys_` に持つ）として受け取る。`PhysicsBackend` は Chrono 抜きで読める
  `physics/PhysicsBackend.h` に分けた。
- **読み方はシーン文書と同じ約束**: コメント（`//` と `/* */`）可、UTF-8 の BOM
  可。知らないキー（打ち間違い）・型違い・範囲外・不正な列挙値は**警告して
  既定値 / 丸めた値**で続ける（起動ログの `config: ...` に全件）。`_` か `$`
  で始まるキーは注記として読み飛ばす。**JSON として壊れているときだけ起動を
  止める**（行と列付き。壊れた設定で黙って既定値のまま動くと、どの値が
  効いているのか分からなくなるため）。`--config` で指定したファイルが無いときも
  止める。カレントに config.json が無いのは既定値で起動（ログに 1 行）。
- **値を足すとき**: 構造体にメンバ（既定値付き）→ `parseAppConfig` に 1 行
  （`r.str / r.integer / r.number / r.boolean`、範囲と許す値を書く。読んだパスが
  「知っているキー」になる）→ 同梱の config.json に説明付きで 1 行。
