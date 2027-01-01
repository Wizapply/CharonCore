# オーディオ（`<audiosource>` + `<audiolistener>`。`document/AudioTypes.h` + `scene/SceneAudio.cpp` + `src/audio/` + `WebRtcStreamer`）

Unity の **AudioSource / AudioListener** に相当する音の口。**音はサーバーで作り、映像と
同じ WebRTC の回線で Opus の音声トラックとして送る**（映像と同期させるため。以前は
ブラウザの Web Audio で鳴らしていたが、音は映像のエンコードと伝送を待たずに鳴るので、
絵と揃える手段が無かった）。**Window / OpenXR モードは同じミキサーの音をこのマシンの
音声デバイスへ出す**（下の「Window / OpenXR モードの音」の項）。見本は `assets/scenes/audio.xml`（2D の BGM・回る腕の先の 3D の
エンジン音 = 左右の振れとドップラー・箱の衝突音・タイマーのベル）と
`assets/scenes/v6_engine.xml` の点火音（気筒ごとに燃焼のたびに一発。制御器の
`audio:<名前>.trigger`、上の「制御器」の章の V6 の項）、クリップは
`samples/audio/gen_clips.py` が作った `assets/audio/*.wav`。

```
シーン文書 <audiosource> / <audiolistener>（document/AudioTypes.h、XML は SceneDocument.cpp）
  -> EditorState::audioSources() / audioListener()（版 audioVersion）
  -> Scene（SceneAudio.cpp）: 実行中の指示 audioRt_（Play / Stop の回数・制御器の音量と高さ）
  -> RENDER: カメラごとに Scene::buildAudioFrame（描いた姿勢 renderPoses_ と、描いた視点）
       -> audio::AudioOutput::submit                    （絵を描くのと同じ瞬間の状態）
  -> 音声のスレッド（AudioOutput、10 ms ごと）: audio::AudioMixer がカメラごとに混ぜる
       -> WebRtcStreamer::pushAudio（PTS = いま + 映像の読み戻しの遅れ）
       -> appsrc ! audioconvert ! opusenc ! rtpopuspay ! webrtcbin（映像と同じ回線）
  -> ブラウザ: 映像と同じ MediaStream で受け、映像の要素（#video）が鳴らす（RTCP で同期）
Window / OpenXR モード: ミキサーは 1 つ（耳 = 操作した窓のカメラ / HMD の頭）
       -> streaming::AudioPlayer::push（PTS の付け方は pushAudio と同じ）
       -> appsrc ! queue ! audioconvert ! audioresample ! volume ! autoaudiosink
```

- **AudioSource**（`<worldbody>` の `<audiosource name group body pos clip volume pitch loop
  playonawake mute spatialblend pan mindistance maxdistance rolloff doppler>`、
  `ed::AudioSourceDesc`）: 付け先（body、world = -1）のローカルの点にある音源。group = グループの名前
  （Unity の AudioMixerGroup に当たる。制御器の `audiogroup:<名前>.volume` がまとめて動かす。空 = 属さない）。clip は
  assets/ 相対の音のファイル（.wav はエンジンが自前で読む = `audio::decodeWav`、
  .ogg .mp3 .flac .m4a .aac .opus .webm は GStreamer の decodebin = 
  `streaming/AudioDecode`。`audioClipAllowed` = `assetFileAllowed` + 拡張子）。
  **spatialblend 0 = 2D**（距離・向きに関係なく鳴る。pan で左右のバランス）、**1 = 3D**
  （距離で減衰・リスナーの右向きへの成分で等パワーのパン・ドップラー）、間は Unity と
  同じく混ぜる。減衰は Unity の 2 曲線（logarithmic = min / d で max から先は一定、
  linear = max で 0）。既定は Unity と同じ 2D（文書の既定値）だが、Inspector の「＋」で
  オブジェクトに付けると 3D から始まる（`applyAudioOp`）。最大 256 個。
- **AudioListener**（`<audiolistener body camera pos euler volume doppler soundspeed>`、単一要素）:
  **耳は AudioListener が決める**（Unity と同じ）。**書かない = 各ページのカメラが耳**
  （Unity のカメラに付いた AudioListener。カメラ = ページごとにミキサーが 1 つあるので、
  Camera 1 のページでは Camera 1 の位置で聞こえる。Window モードは操作した窓のカメラ）。
  body を書けばその物の位置・向き（前 = ローカル -Z）で聞く。**camera を書けばそのカメラに
  固定**（`AudioListenerDesc::camera`。Unity で AudioListener を 1 台のカメラに付けた形 =
  どのページ・どの窓でもそのカメラの位置と向きで聞く。pos / euler は使わない）: 文書は
  `camera="cam1"`（`<camera>` の name・`cam<スロット>`・番号のどれでも読み、`cam<スロット>` で
  書く）。無い名前・body との併記（body が勝つ）・`<camera>` の数より大きいスロットは
  warnings。固定先のスロットにカメラが居ない間は書かないときと同じ（`buildAudioFrame` が
  `cameraActive` を見る）、エディタで固定先のカメラを消すと各ページのカメラへ戻す
  （物を消したときと同じ）。volume が全体の音量、doppler と soundspeed がドップラーの
  強さと音速。
- **鳴らし方は 3 通り**（Unity の Play / PlayOneShot / Stop）: ①`playonawake`（シミュ
  レート開始と Reset で鳴る）②イベントのアクション **playAudio / stopAudio**
  （target = オブジェクト、-1 = 付けた相手 / 触れた物。文書の `source` = 音源の名前
  （`NodeDesc::element`）。空 = 対象に付いた音源の全部、名前ありは対象かワールドに
  付いたその名前の音源 = シーン全体のイベントから BGM やベルを鳴らせる）
  ③制御器のアクチュエータ **`audio:<名前>.play`**（0.5 を下から上へまたいだら Play、
  上から下で Stop）・**`.trigger`**（0.5 を下から上へまたいだら一発 Play、下がっても
  止めない = PlayOneShot。燃焼・衝突のような短い音を、信号が立っている時間と関係なく
  最後まで鳴らす）・**`.volume` / `.pitch`**（書いている間だけ文書の値より勝つ =
  エンジン音の高さを回転数で、など。書くのをやめると戻る = `flushAudioWrites`）。
  **loop の音源は鳴っている間に Play しても鳴らし直さない**（毎フレームのノードから
  繋いでも途切れない）、**loop でない音源の Play は重ねて鳴らす**（PlayOneShot。
  1 音源 8 声まで、1 回の update で増やすのは 3 声まで。時刻付きの Play は 8 声まで）。
- **音の頭はシミュレーション時刻へ割り付ける**（`AudioMixer` の冒頭が正）: Play の回数は
  描画のフレームごとにしか届かないので、そのまま鳴らすと音の頭がフレーム（約 16.7 ms）に
  丸まる（6800 rpm の V6 の点火 = 340 回 / 秒では 1 フレームに 5〜6 回が同じ瞬間に重なって
  リズムが消え、重なった振幅で頭打ちもする）。そこで制御器（play / trigger）とイベント
  （playAudio）の Play は**鳴らしたステップの物理の時刻**を持ち（`Scene::audioPlay(i,
  simTime)`、`AudioRuntime::playTimes` = 最近 16 回）、`AudioSourceState::playTimes` で
  ミキサーへ渡る。ミキサーは「シミュレーション時刻 → 出力のサンプル位置」の写像を、
  フレームごとの（simTime, そのとき出し始めるサンプル位置）の組から **α-β フィルタ**で
  推定する（位置と傾き = サンプル / シミュレーション秒。初めは最小二乗と同じ大きな利得から
  定常の 0.1 へ下げる = 実時間の 0.65 倍で回る物理でも数フレームで傾きが合う。時間の速さを
  変えたら傾きをその比で直す、0.15 秒以上ずれたら付け直す、一時停止の間は出力の位置も
  止める）。声は `Voice::startAt`（`rendered_` の数え方）まで黙って待つ。余裕（写した位置から
  何秒後ろへずらすか）は**ジッタバッファ**: Play が届くのはその時刻の絵の少し前〜フレーム +
  ブロック後なので、遅れて届いたぶん + 4 ms へ広げ（10〜100 ms）、約 20 秒で下限へ戻す
  （広げた瞬間だけ間隔が 1 つ伸びる）。時刻付きの音は余裕のぶん映像より遅れる（60 fps で
  約 30 ms = 人が気づく遅れより十分小さい）。時刻の無い Play（playonawake・Inspector
  など）は今までどおり次のブロックから。確認（物理 0.4〜1 倍の実時間・スロー 0.25 倍・
  描画 60 fps ± 揺れ・10 ms のブロックと寝坊を模した単体テスト）: 340 Hz の点火の間隔の
  誤差 rms 0.13〜0.38 ms（最大 1 ms 未満）、写像の傾きは理論値の 0.2% 以内（フレームに
  丸めると rms 10〜14 ms）。
  **衝突音は onCollision（新しく触れたときだけ = Unity の OnCollisionEnter）→ playAudio**
  なので、止まって載っている物・床を滑り続ける物は鳴り続けない（離れて触れ直すと鳴る）。
  見本 `audio.xml` は `<option combine="max">`: 既定の min だと床の反発係数 0（シーンの
  restitution）が勝ち、反発係数 0.6 の球も跳ねずに 1 回しか鳴らなかった。物は回る腕の
  届く範囲（軸から半径 4.15 m・高さ 2 m）の外に置く（ベルの柱が中にあったときは腕が
  毎周ぶつかって止まり、落ちる箱と球は途中で腕に叩かれた。本物の Chrono で、腕の
  角速度が 1 周 = 3 秒ごとに目標 2.09 から −0.25 rad/s まで跳ね返るのを確認）。箱は高さを
  変えて横に並べ、1 つずつ別の時刻（0.47 / 0.80 / 1.12 s）に地面へ着地して鳴る。衝突音の
  mindistance は 6 m（1 m だとカメラの 10 m 先で -20 dB になり BGM に埋もれた）。
- **鳴るのはシミュレート中だけ**（Unity の Play モードと同じ。エディタと一時停止は無音を
  送り続ける = 音声のトラックは途切れない。一時停止は声の位置も止める）。指示は**世代
  （`runGeneration`）ごとの回数**で、開始・停止・Reset で 0 に戻す（`audioSyncLocked`）。
  ミキサーは世代が変わったら全部止めて回数を 0 から数え直す = 開始直後の
  onStart → playAudio も取りこぼさない。設計の版（`audioVersion`）が変わったら今の
  回数から数え直す（番号がずれても前の回数で鳴らさない）。時間の速さ（スロー）は音の
  高さに掛けない（Unity と同じ）。
- **`src/audio/` は Chrono も Filament も GStreamer も知らない**（vehicle/ fluid/ と同じ方針）:
  `AudioFrame`（1 フレームの耳と音源の値型）・`AudioClip`（48 kHz ステレオ int16 に揃えた
  PCM、WAV の読み込み、別スレッドで読む `AudioClipCache` = 音声のスレッドはファイルを
  待たない。まだ読めていなければ loop は読めた時点で、一発の音は 0.5 秒以内に読めたとき
  だけ鳴らす）・`AudioMixer`（1 つの耳の混ぜ合わせ。左右の音量と再生速度はブロックの中で
  直線に動かす = プチプチ鳴らない。1 を超えた分は柔らかく頭打ち）・`AudioOutput`（音声の
  スレッド。開始からの経過 × 48000 に追いつくまで 480 フレーム = 10 ms のブロックを作る
  = 実時間ちょうどの量。0.2 秒より遅れたら飛ばす。1 秒 submit の無いカメラ = 視聴者の
  いないページは回さない）。ドップラーの速度はミキサーが前のフレームとの位置の差を
  シミュレーション時刻で割って出す（音源も耳も。追従カメラなら相対速度 0 = 偽の
  ドップラーが掛からない。音速の半分で頭打ち = 置き直しの跳びを拾わない）。
  **実行中の指示（`audioRt_`）の世代は進むだけ**（`audioSyncLocked`）: RENDER がロックの前に読んだ世代は
  Reset で古くなっていることがあり、古い世代で作り直すと制御器の音量の上書きが消えて、音量 0 で黙らせて
  いた声が 1 フレームまとめて聞こえた（地震の見本で S の瞬間に衝突音が 30 ms 鳴った）。古い世代では
  作り直さず、フレームの世代は中身の世代に合わせる。
- **映像との同期**: 映像の PTS は `appsrc do-timestamp=true` = 絵をエンコーダへ押し込んだ
  時刻 = 描いた時刻 + 読み戻しの遅れ（`Renderer` は非同期の読み戻しで 1〜2 フレーム後に
  届ける）。そこで `Renderer::readbackLatency(view)`（描画を投げてから onFrame までの秒、
  `Capture::submitted` から）を main が `AudioOutput::setVideoLatency` に渡し（ならして
  使う）、`WebRtcStreamer::pushAudio` が音の PTS を「パイプラインの時計の今 + その遅れ」
  から始めて、以後は標本の数で途切れなく進める（40 ms 以上ずれたときだけ付け直す）。
  音の中身は「いま描いた状態」なので、同じ瞬間の絵と音が同じ PTS になる。ブラウザは
  2 本を同じ MediaStream（webrtcbin の sink パッドの `msid`。1.24 は無いが Chrome は
  同じストリームに入れた）で受け、RTCP の送信者報告で揃えて出す。
- **WebRtcStreamer**: ブラウザの offer に Opus（`a=rtpmap:N opus/48000/2`）があり、
  `opusenc` と `rtpopuspay` があるときだけ音声の枝を足す（`appsrc name=asrc` → 
  `opusenc bitrate=128000 frame-size=10` → `rtpopuspay pt=N` → `wb.`）。無ければ映像だけ
  （LOGW）。**offer に映像の種類が無いときは音声を足さない**: 映像の m 行と合わないパッドが
  残ったまま音声の m 行だけが合うと、webrtcbin が `assertion failed: (trans->stream)` で
  プロセスごと落ちる（1.24 で確認）。ブラウザが /stats を読む前に別の種類で繋ぐと起きる。
- **ブラウザ**（`web/app.js` の `connectWebRTC` と `web/audio.js`）: 音声の受信の
  トランシーバ（recvonly）を足し、届いた 2 本を 1 つのストリームにして映像の要素へ
  （繋ぎ直した回線の最初のトラックは前のストリームを置き換える = `videoEl.wizPc`）。
  要素は `muted` で始め（自動再生の制限）、最初のクリック / キーで覚えている設定
  （既定 = 音を出す）に戻す。映像ヘッダーの 🔊（`#vhAudio`）がミュートの切り替え
  （localStorage）。`?popup=1` の窓・PiP は音を出さない（PiP の回線は映像だけを頼む）。
  Inspector の ▶ 試聴だけはこのページの Web Audio（`/camN/clip?file=` を復号して 2D で
  1 回。エディタの道具なので同期とは無関係）。
- **UI**: Inspector の「🔊 オーディオソース」節（`secAudioSrc`。コンポーネント = 音源が付いている物にだけ
  出る、最初の 1 個は「＋ コンポーネントを追加」→ 🔊 オーディオソース。選んだ物に付いた音源の
  カード: 名前・クリップ（▶ 試聴）・音量 / ピッチ・ループ / Play On Awake / ミュート・
  2D ⇄ 3D のスライダー・パン・距離・減衰・ドップラー・付け先のローカル位置・削除）と、
  World タブの「🔊 オーディオ」節（`secAudio`、耳の付け先（カメラ（各ページ）・
  🎥 ○○ に固定・オブジェクト）と音量・ドップラー・音速、
  ワールドに付けた 2D の音の一覧と「＋ 2D サウンドを追加」）。ノードエディタの右クリック
  に「🔊 音を鳴らす / 🔇 音を止める」。コマンドは `edit.audio.add {body, clip, name}` /
  `edit.audio.set {index, キー}`（部分更新、名前は一意）/ `edit.audio.remove {index}` /
  `edit.audiolistener {body, camera, pos, rot, volume, doppler, soundSpeed}`（`present: false` で
  各ページのカメラへ戻す。居ないカメラへの固定は断る）。EditorComponent → Op → 物理スレッド（他の edit.* と同じ配管）。
  `/scene` の `audio`（設計値・耳・assets/ の音のファイルの一覧 = 5 秒ごとに取り直す）。
- **オブジェクトを消すと付いていた音源も消える**（Unity で GameObject を消すと
  AudioSource も消えるのと同じ。ワールドへ移すと原点で鳴り続けて紛らわしい）。耳が
  付いていたらカメラへ戻す。保存は他の付け先と同じく番号を詰めて付け替える。
- **AI のシーン構築**は `<audiosource>` / `<audiolistener>` を書かない（指示文の
  DO NOT WRITE）、履歴の差分は音源の数・名前ごとの変更・耳の変更を 1 行。
- **要る GStreamer の要素**: `opusenc`（gst-plugins-base の opus）・`rtpopuspay`
  （gst-plugins-good）・`decodebin`（WAV 以外のクリップ）。無ければ音声のトラックを
  作らない / そのクリップを読めない（LOGW）だけで、映像は従来どおり。
- **確認**: 文書層は単体テスト（同梱シーンが警告 0 件・`audio.xml` の往復・打ち間違い /
  不正なパス / 範囲の警告・JSON の部分更新とクランプ・`audio:` の信号の解析・ノードの
  種類名）。ミキサーは単体テスト（2D の左右・パン、3D の左右、距離 2 倍で 0.500、
  linear の max で 0、ドップラー 34.3 m/s で周波数 ×1.113（理論 1.111）、一発の音の
  重ね鳴らしと Stop、Reset で loop が鳴り直す・重ならない、エディタで黙る、一時停止で
  声が残る、遅れて読めるクリップ、WAV の読み込みと 22.05 → 48 kHz）。**音声付きの
  WebRTC は GStreamer 1.24（この環境に入れた）の本物の webrtcbin + opusenc とヘッドレス
  Chromium で確認**: 音声と映像の 2 本が 1 つのストリームに届く、実際の index.html /
  app.js で最初のクリックでミュートが外れ 🔊 で切り替わる、映像の種類が合わない offer でも
  落ちない。同期は「白い絵とクリック音を同じ瞬間に出し、2 フレーム遅れて絵を押し込む」
  エンジンと同じ流れで測った: 落ち着いた後の音 − 映像が補正なし 約 28 ms / 補正あり
  約 78 ms（測り方の遅れは補正なしの真値 −66 ms から約 94 ms と見積もれるので、補正ありの
  真値は約 −16 ms = 音が少し早い。人が気づく範囲 −45〜+125 ms の内）。エンジン側
  （SceneAudio / main / Renderer）は Chrono 9.0.0・Filament 1.74 のヘッダで構文検査まで。
- **Window / OpenXR モードの音**（`src/streaming/AudioPlayer.{h,cpp}` + main.cpp）: 2D / 3D の
  混ぜ合わせは web モードと同じミキサー（`AudioMixer` は出力先を知らない）で、出口だけが
  このマシンの音声デバイス。
  * **出口**: `AudioPlayer` = `appsrc（48 kHz ステレオ S16LE）! queue ! audioconvert !
    audioresample ! volume ! <sink>`。sink は config.json の `audio.sink`（GStreamer の sink の
    記述、既定 `autoaudiosink` = OS の既定のデバイス。HMD の音は Quest Link / SteamVR などが
    OS の既定のデバイスを HMD に切り替えるので、そのまま HMD から出る）。PTS は
    `WebRtcStreamer::pushAudio` と同じ付け方（時計の今 + 映像の遅れから始めて標本の数で進め、
    40 ms ずれたら付け直す）で、sink は時計に合わせて出す = デバイスの時計のずれは sink が
    吸収する。音声のスレッドの寝坊ぶんとして appsrc の遅れを 40 ms 申告する（`kPushSlack`。
    これより遅れて着いた標本は sink が捨てる）。デバイスが無い・開けない・途中で消えたら
    音を捨てて、別の sink（既定の autoaudiosink のときだけ。Windows は `directsoundsink`、
    他は pulsesink / alsasink）を試し、一巡したら 3 秒おきに作り直す（映像と物理は止めない）。
    デバイスを開けたかは作った後にバスのエラーで分かるので、1 秒エラー無しで流れたら
    「出せている」と見なして LOGI、警告は sink ごとに 1 回。**実機で、既定のスピーカー
    （Realtek SoundWire）が WASAPI で一時的に開けない状態（`AUDCLNT_E_ENDPOINT_CREATE_FAILED`。
    wasapi2sink も loopback の録音も失敗し、directsoundsink は開けた）を踏んだ**のが切り替えの
    理由（数分後には WASAPI でまた開けた）。
  * **耳は 1 つ = ミキサーも 1 つ**（`AudioOutput(1, …)` のスロット 0。スピーカーが 1 組なので）。
    Window モードの耳は**最後に操作した（キーかボタンを押した）窓のカメラ**（main の
    `audioEar`、最初はいちばん先の窓。耳の窓を閉じたら開いている最初の窓）。耳を替えても
    同じミキサーに別の耳の状態を渡すだけなので、鳴っている音（BGM のループなど）は続く。
    `<audiolistener camera>` で耳を 1 台に決めたシーンは、どの窓を操作してもそのカメラ
    （映像の遅れもそのカメラの窓から。窓が無ければ操作した窓）。
    **耳が替わったフレームは耳の速度を数え直す**（`AudioListenerState::camera` / `attached` =
    どの耳か。ミキサーが前のフレームと比べる）: 位置の跳びを速度にすると、替えた瞬間に
    ドップラーで音の高さが揺れた（6 m 離れたカメラへ替えると 1 kHz が約 0.1 秒 760〜1240 Hz）。
    OpenXR モードの耳は HMD のカメラで、**位置と向きは本当の頭**（`Scene::buildAudioFrame` が
    `Scene::viewBasis` = UI の板と同じ基底を使う。`setHmdHead` の頭が 0.5 s より古ければ
    カメラの基底）= 頭を回すと左右が入れ替わる。`<audiolistener body>` / `camera` を書いたシーンは
    どのモードでもその物 / そのカメラが耳。
  * **映像との同期**: 窓は耳の窓の `Renderer::readbackLatency`（描いてから窓へ押し込むまで）を
    `setVideoLatency` へ、HMD が走っている間は 0（描いた絵がすぐ目に出る）。
  * **設定**: config.json の `audio`（`enabled`・`volume` 0〜2・`muted`・`sink`）。走らせたまま消す / 戻すのは
    イベントの **AppControl の `mute`**（`events.md`。`Scene::setAudioMuted` が耳の音量を 0 にするので、窓・HMD・ブラウザの
    どれでも効く）。`muted` はその最初の値。
  * **確認**（Windows 実機・Window モード・`audio.xml`）: sink をファイル（`audioconvert ! wavenc !
    filesink`）にして 13 秒録り、2D の BGM・3D のエンジン音の左右の振れ（腕の 1 周 = 3 秒
    周期）・着地音・4 秒ごとのベルが入っていること。既定のデバイス（autoaudiosink）へ出して
    WASAPI のループバックで録り、同じ模様が鳴っていて 21 秒間に無音の 10 ms が 0 個
    （途切れなし）、スピーカーから実際に聞こえること。窓へキーを送って（PostMessage の
    WM_KEYDOWN）、音源を右に見るカメラと左に見るカメラの 2 窓で: 操作した窓のカメラへ耳が
    替わって左右が入れ替わる（キーでもクリックでも）・ミュートで無音になりもう一度で戻る・
    ミュート中に替えた耳は戻したときに効いている・`<audiolistener body>` を書いたシーンは
    どの窓を操作してもその物の耳のまま・耳を替えた瞬間も 1 kHz が 1000.0 Hz のまま・
    `<audiolistener camera="back">`（カメラ 1 の name）はどの窓を操作してもカメラ 1 の耳の
    まま・無いスロット / 無い名前 / body との併記は警告して各ページのカメラ（併記は body）。
    web モードで `edit.audiolistener` の camera（固定・無いカメラを断る・物へ付け替え・
    型違い・他のページからは弾く）、`/scene.xml` の `camera="cam1"`、World タブの付け先の
    選択、固定先のカメラを消すと各ページへ戻ること。
    **未確認**: デバイスが消えたときの
    作り直しと別の sink への切り替え（切り替えを足した後は WASAPI が開けたので通っていない）、OpenXR モード（HMD から鳴るか・頭の向きと左右）。
- **未**: AudioMixer のエフェクト（リバーブゾーン・ローパス・グループ）、指向性（cone）と
  spread、HRTF（いまは等パワーのパン = Unity の既定のスペーシャライザ無しと同じ。HMD でも
  上下・前後の定位は出ない）、Unity の
  custom rolloff カーブ、声の総数の上限と優先度、stream / rtsp モードの音声
  （VideoStreamer は映像だけ）、窓ごとの音（耳は 1 つ）、音声デバイスの一覧と選択の UI、録音、クリップの読み直し（ファイルを差し替えたら再起動）、
  物理の衝突から自動で鳴らす（いまはイベントの onCollision → playAudio で組む）。
