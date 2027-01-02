// Charon web UI logic. Served from web/app.js as a classic script at
// the end of <body>: top-level functions stay global (the inline
// onclick= handlers in index.html rely on that), and the DOM is fully
// parsed by the time it runs. Edit + reload, no rebuild needed.
  // Identifies this browser tab to the server's single-viewer session.
  const token = (crypto.randomUUID && crypto.randomUUID()) ||
                (Date.now() + '-' + Math.random().toString(16).slice(2));
  const statusEl = document.getElementById('link');  // connection line under the stats
  const loadingEl = document.getElementById('loading');
  const loadingMsg = loadingEl.querySelector('span');
  const errorEl = document.getElementById('error');
  const videoEl = document.getElementById('video');
  const hitEl = document.getElementById('hit');
  let heartbeat = null;
  let owner = false;
  // GET パラメータ ?mode=edit（editor でも可）で開いたページは、接続確立後に
  // 一度だけエディタモードへ切り替える。一度きりなのは、その後ユーザーが
  // シミュレートへ切り替えたあとの再接続で勝手にエディタへ戻さないため。
  // （モード切替自体はどのカメラのページからでも許可されている。）
  const wantEditorOnLoad = ['edit', 'editor'].includes(
      new URLSearchParams(location.search).get('mode'));
  // ?popup=1 は「カメラのプレビュー窓」として開かれたページ（Inspector の
  // 👁）。映像だけにして、サイドバー・アセットパネル・モード切替は出さない
  // - 編集の道具は元のページにあり、こちらは見るための窓なので。
  if (new URLSearchParams(location.search).get('popup') === '1') {
    document.body.classList.add('popup');
  }
  let editorModeRequested = false;
  let blockedTries = 0;
  let statsTimer = null;
  let camLinksDone = false;
  // Watchdog knobs: how many one-second ticks without a decoded frame before
  // reconnecting, and how many reconnects have happened (drives the backoff).
  const STALL_TICKS_BEFORE_RETRY = 3;
  let retryCount = 0;
  // Previous byte counter, for the kbps figure.
  let lastBytes = -1, lastBytesAt = 0;
  // Every failure path funnels through here, so a page opened before the
  // server is listening keeps trying instead of stopping at one message.
  function scheduleReconnect(why) {
    const wait = Math.min(500 * Math.pow(2, retryCount++), 8000);
    statusEl.textContent = why + ' - retrying in ' +
                           Math.round(wait / 100) / 10 + 's';
    setTimeout(startWebRTC, wait);
  }

  // Blocked viewers see the error box in place of the video; the controls below
  // stay exactly as they are.
  function setBlocked(blocked) {
    errorEl.classList.toggle('show', blocked);
    videoEl.style.display = blocked ? 'none' : 'block';
    // The loading overlay ("connecting..." + spinner) is an opaque layer over
    // the whole stage, normally dismissed by the first decoded video frame -
    // which a blocked viewer never gets. Without this line the error box
    // renders UNDER the overlay and is invisible (latent since the
    // single-viewer UI was added).
    if (blocked) loadingEl.classList.add('done');
  }

  // Only the browser that owns the session may drive the scene; the others
  // show greyed-out controls. エディタの操作ボタン類も同じ扱い（見ている
  // だけのブラウザがシーンを書き換えられては困る）。
  function setControlsEnabled(on) {
    document.querySelectorAll(
        '#sidebar button.wide, #paneEditor button, ' +
        '#secWorld button, #secRender button')
      .forEach((b) => { b.disabled = !on; });
  }
  setControlsEnabled(false);

  // クリック直後に表示を切り替え、他のカメラからの操作も統計の更新時に反映する。
  let playPaused = false;
  function setPlayLabel(paused) {
    playPaused = !!paused;
    const b = document.getElementById('btnPlay');
    // ボタンの高さが変わらないように \ufe0e で記号をテキスト表示にする。
    b.textContent = playPaused ? '\u25b6\ufe0e プレイ' : '\u23f8\ufe0e ポーズ';
  }
  // ---- 時間の速さ（スローモーション）-------------------------------------
  // サーバーは 0.01〜64 の任意の値を受ける（timescale {scale}。1 より大きい = 速送り。
  // 間に合わなければ間に合うぶんだけ）と最速（timescale {max: true}）。選択肢は
  // この刻みだけ。物理の刻み（dt）は変えないので、結果は速さによらず同じ。
  const TIME_SCALES = ['max', 16, 4, 2, 1, 0.5, 0.25, 0.1, 0.05, 0.02, 0.01];
  function timeScaleLabel(v) {
    if (v === 'max') return '最速';
    return (v >= 0.1 ? +v.toFixed(2) : +v.toFixed(3)) + 'x';
  }
  (function buildTimeScaleSelect() {
    const sel = document.getElementById('speedSel');
    sel.innerHTML = TIME_SCALES.map((v) =>
      '<option value="' + v + '">' + timeScaleLabel(v) + '</option>').join('');
    sel.value = '1';
  })();
  function showTimeScale(v, turbo) {
    const sel = document.getElementById('speedSel');
    document.getElementById('speedRow').classList.toggle('slow', !turbo && v < 0.999);
    document.getElementById('speedRow').classList.toggle('fast', !!turbo || v > 1.001);
    if (document.activeElement === sel) return;  // 選んでいる最中は触らない
    if (turbo) { sel.value = 'max'; return; }
    let opt = Array.from(sel.options).find((o) => Math.abs(+o.value - v) < 1e-6);
    if (!opt) {  // 選択肢に無い値（手で /input を叩いた等）もそのまま見せる
      sel.querySelectorAll('option.custom').forEach((o) => o.remove());
      opt = document.createElement('option');
      opt.className = 'custom';
      opt.value = String(v);
      opt.textContent = timeScaleLabel(v);
      sel.appendChild(opt);
    }
    sel.value = opt.value;
  }
  function setTimeScale(v) {
    if (v === 'max') {
      send('timescale', { max: true });
      showTimeScale(1, true);
      return;
    }
    const scale = Math.min(64, Math.max(0.01, +v || 1));
    send('timescale', { scale: scale });
    showTimeScale(scale);
  }
  // 一時停止して物理を n ステップだけ進める / 今の走行の始めから t 秒まで最速で回して止める。
  function stepPhysics(n) { send('step', { count: n || 1 }); }
  async function runToTime() {
    const cur = document.getElementById('simTime').textContent.replace(/[^0-9.]/g, '');
    const t = await uiPrompt('何秒まで進めて一時停止しますか？（今の走行の始めからの時刻）',
                             String(Math.ceil((+cur || 0) + 10)), { title: '時刻まで進める' });
    if (t === null) return;
    const v = +t;
    if (!(v >= 0)) { await uiAlert('0 以上の数を入れてください'); return; }
    send('runto', { time: v });
  }
  function togglePause() {
    send('pause');
    setPlayLabel(!playPaused);
  }
  // ---- Stream format (resolution / fps / bitrate) --------------------------
  // The server stores the requested format and applies it to the NEXT WebRTC
  // session, so apply = send the command, then reload: the reload releases
  // this session (beacon) and negotiates a fresh one in the new format.
  let streamUiReady = false;
  let versionsShown = false;
  function strKbpsLabel() {
    const kb = document.getElementById('strKbps');
    document.getElementById('strKbpsVal').textContent =
      (kb.value / 1000).toFixed(1) + ' Mbps';
  }
  function applyStream() {
    const [w, h] = document.getElementById('strRes').value.split('x')
      .map(Number);
    send('stream', {
      w: w, h: h,
      fps: parseInt(document.getElementById('strFps').value, 10),
      kbps: parseInt(document.getElementById('strKbps').value, 10),
    });
    // Give the command a moment to land, then restart cleanly.
    setTimeout(() => location.reload(), 400);
  }

  // keepalive: ページを離れる途中（pagehide）でも打ち切られずに届ける。
  // 戻り値は送信が終わる（失敗も含む）と解決する Promise（順に送りたい側が待つ）。
  // timeoutMs: 指定すればその時間で打ち切って失敗として扱う（待つ側が止まらない）。
  function send(cmd, args, keepalive, timeoutMs) {
    if (!owner) return Promise.resolve();
    const msg = Object.assign({ cmd: cmd }, args || {});
    const ctl = timeoutMs ? new AbortController() : null;
    const timer = ctl ? setTimeout(() => ctl.abort(), timeoutMs) : null;
    return fetch('input', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(msg),
      keepalive: !!keepalive,
      signal: ctl ? ctl.signal : undefined
    }).catch(() => {}).finally(() => clearTimeout(timer));
  }
  // ---- Input: one code path for mouse, touch and pen ---------------------
  // Pointer Events give the same handlers for every device, so the gestures
  // below are described once and work with a mouse or a finger.
  //
  //   MOUSE                              TOUCH
  //   left drag        = grab object     one finger on an object = grab it
  //   Ctrl + left drag = orbit           one finger on empty space = orbit
  //                                      (the server decides which)
  //   Ctrl + right/mid = pan             two fingers drag = pan
  //   Ctrl + wheel     = zoom            pinch = zoom
  //
  // カメラのドラッグとホイールは「マウスの生の入力」（`mouse` = ボタン・修飾キー・
  // 移動量 px / ホイールは 1 刻み 100 px の縦の移動）として送るだけで、何に使うかは
  // サーバーが決める: エディタとエディタカメラは組み込みの操作、シミュレート中の他のカメラは
  // シーンのイベントアセット（OnMouseDrag / OnWheel。付いていなければ動かない）。
  // 2 本指は右ドラッグ、ピンチはホイールとして送る。
  //
  // "Did I hit an object?" is decided by the SERVER: a press always sends a
  // pick, and while the drag continues the server either pulls the object it
  // picked - シミュレート中に実際に引き寄せるのはシーンのイベントアセット
  // （既定の "pickup"）で、外せば掴んでも動かない - or, if the press hit
  // nothing, orbits the camera instead. Deciding
  // in the browser would need a round trip first, which swallows the start of
  // the gesture - very noticeable on touch.
  // ピンチの指の間隔の変化（px）→ ホイールの px（以前の 0.004 / px のズームと同じ手触り:
  // ホイール 100 px = 0.12）。
  const PINCH_WHEEL_PER_PX = 0.004 / 0.0012;

  let grabbing = false;
  // Pointer position in normalised device coords, sent while holding an
  // object. Absolute rather than deltas: the server puts the target exactly on
  // this ray, so the object cannot drift away from the pointer.
  let grabNdc = null;
  // Whether the current grab came from a finger. The server only falls back to
  // orbiting when it did; with a mouse the camera stays on Ctrl+drag.
  let grabIsTouch = false;

  // カメラのドラッグのボタン（0 = 左、1 = 中、2 = 右、null = ドラッグしていない）と、
  // 押したときの修飾キー。
  let dragButton = null;
  let dragMods = { ctrl: false, shift: false, alt: false };
  let wheelMods = { ctrl: false, shift: false, alt: false };
  let accX = 0, accY = 0, accWheel = 0;

  // Live touch points, keyed by pointerId, so two-finger gestures can be
  // measured without guessing which finger moved.
  const touches = new Map();
  let pinchDist = 0;            // distance between two fingers, last frame
  let pinchMid = null;          // midpoint, for two-finger pan

  function toNdc(clientX, clientY) {
    const r = hitEl.getBoundingClientRect();
    return { x: ((clientX - r.left) / r.width) * 2 - 1,
             y: 1 - ((clientY - r.top) / r.height) * 2 };
  }
  // 「画面の外」の座標。サーバーは [-1, 1] の外を「何にも当たらない」として
  // 扱うので、ギズモのハイライトや筆の輪を消す合図に使う。
  const NDC_OFFSCREEN = { x: 9.0, y: 9.0 };
  function twoFingerState() {
    const [a, b] = [...touches.values()];
    return { dist: Math.hypot(a.x - b.x, a.y - b.y),
             mid: { x: (a.x + b.x) / 2, y: (a.y + b.y) / 2 } };
  }

  hitEl.addEventListener('pointerdown', (e) => {
    if (!owner) return;
    hitEl.setPointerCapture?.(e.pointerId);

    if (e.pointerType === 'touch') {
      touches.set(e.pointerId, { x: e.clientX, y: e.clientY });
      // 筆が取った指（terrain-brush.js の capture が先に印を付ける）は掴まない。
      if (touches.size === 1 && brushPointerId !== e.pointerId) {
        // Try to grab whatever is under the finger. If the server reports no
        // selection, pointermove turns this into an orbit.
        grabIsTouch = true;
        grabNdc = toNdc(e.clientX, e.clientY);
        // touch = 指の掴み（OnGrab の入力の種類。既定では pickup_touch が引く）。
        send('pick', { x: grabNdc.x, y: grabNdc.y, touch: true });
        send('drag', { x: grabNdc.x, y: grabNdc.y, touch: true });
        grabbing = true;
      } else if (touches.size === 2) {
        // Second finger: this is a camera gesture, not a grab.
        if (grabbing) { grabbing = false; send('release'); showGizmoReadout(null); }
        // 筆も終えて輪を消す（2 本指の間は筆を使わない）。
        if (brushToolActive()) { endBrushStroke(); clearHover(); }
        dragButton = 2;  // 2 本指 = 右ドラッグ（既定では平行移動）
        dragMods = { ctrl: false, shift: false, alt: false };
        const st = twoFingerState();
        pinchDist = st.dist;
        pinchMid = st.mid;
      }
      e.preventDefault();
      return;
    }

    // Mouse / pen.
    if (!e.ctrlKey) {
      // XR カメラ（xr.js）: Ctrl 無しの右ドラッグ = 見回す。サーバーは XR カメラの
      // ドラッグをボタンによらず見回しにする。
      if (e.button === 2 && myXrCam()) {
        dragButton = 2;
        dragMods = { ctrl: false, shift: e.shiftKey, alt: e.altKey };
        e.preventDefault();
        return;
      }
      if (e.button === 0) {
        grabIsTouch = false;
        grabNdc = toNdc(e.clientX, e.clientY);
        send('pick', grabNdc);
        send('drag', grabNdc);
        grabbing = true;
        e.preventDefault();
      }
      return;
    }
    if (e.button !== 0 && e.button !== 1 && e.button !== 2) return;
    dragButton = e.button;
    dragMods = { ctrl: e.ctrlKey, shift: e.shiftKey, alt: e.altKey };
    e.preventDefault();
  });

  hitEl.addEventListener('pointermove', (e) => {
    if (e.pointerType === 'touch') {
      const t = touches.get(e.pointerId);
      if (!t) return;
      const dx = e.clientX - t.x, dy = e.clientY - t.y;
      t.x = e.clientX; t.y = e.clientY;

      if (touches.size >= 2) {
        const st = twoFingerState();
        accWheel += (pinchDist - st.dist) * PINCH_WHEEL_PER_PX;  // pinch = wheel
        if (pinchMid) {
          accX += st.mid.x - pinchMid.x;                       // drag = pan
          accY += st.mid.y - pinchMid.y;
        }
        pinchDist = st.dist;
        pinchMid = st.mid;
        e.preventDefault();
        return;
      }

      if (grabbing) grabNdc = toNdc(e.clientX, e.clientY);
      if (dragButton !== null) { accX += dx; accY += dy; }
      e.preventDefault();
      return;
    }

    // ギズモのハイライト用に、いつでも最新のカーソル位置を控えておく
    // （送るかどうかは下のタイマーが決める）。
    hoverNdc = toNdc(e.clientX, e.clientY);
    if (grabbing) { grabNdc = hoverNdc; return; }
    if (dragButton === null) return;
    accX += e.movementX;
    accY += e.movementY;
  });

  function endPointer(e) {
    if (e && e.pointerType === 'touch') {
      touches.delete(e.pointerId);
      if (touches.size === 1) {          // back to one finger: stop the pan
        dragButton = null;
        pinchMid = null;
      }
      if (touches.size > 0) return;      // other fingers still down
    }
    dragButton = null;
    pinchMid = null;
    if (grabbing) {
      grabbing = false;
      send('release');
      showGizmoReadout(null);
    }
  }
  hitEl.addEventListener('pointerup', endPointer);
  hitEl.addEventListener('pointercancel', endPointer);
  // 離れている間の指の up は届かないので、指の一覧も空にする。
  window.addEventListener('blur', () => { touches.clear(); endPointer(null); });
  window.addEventListener('keyup', (e) => {
    // Ctrl を離したらカメラのドラッグは終わる（XR カメラの Ctrl 無しの見回しは除く）。
    if (e.key === 'Control' && !(dragButton === 2 && !dragMods.ctrl && myXrCam())) {
      endPointer(null);
    }
  });
  // Right-drag must not open the context menu over the video, and a long press
  // must not pop up the touch callout.
  // 右クリック: 選択中のオブジェクトのメニュー（プレハブを編集）。Ctrl 付きは
  // カメラ操作（パン）なのでメニューを出さない。
  hitEl.addEventListener('contextmenu', (e) => {
    e.preventDefault();
    if (e.ctrlKey || !owner || !sceneData || sceneData.mode !== 'editor' ||
        !isEditorCam()) return;
    showContextMenu(e, objectMenuItems(myCameraSelection()));
  });

  hitEl.addEventListener('wheel', (e) => {
    if (!e.ctrlKey) return;  // plain wheel scrolls the page as usual
    e.preventDefault();      // Ctrl+wheel would otherwise zoom the page
    // 1 刻み = 100 px に揃える（deltaMode 1 = 行は 1 刻み 3 行、2 = ページは 1 刻み）。
    const px = e.deltaMode === 1 ? e.deltaY * (100 / 3)
             : e.deltaMode === 2 ? e.deltaY * 100 : e.deltaY;
    accWheel += px;
    wheelMods = { ctrl: e.ctrlKey, shift: e.shiftKey, alt: e.altKey };
  }, { passive: false });

  // ギズモで動かした量。サーバーが drag の応答に載せてくる（ギズモを掴んでいないドラッグの
  // 応答は "ok" だけ）。応答は前後しうるので、新しい番号のものだけを使う。
  let dragSeq = 0, dragShownSeq = 0;
  async function noteDragReply(seq, r) {
    if (!r || !(r.headers.get('Content-Type') || '').includes('json')) return;
    const g = (await r.json().catch(() => ({}))).gizmo;
    if (!g || !grabbing || seq < dragShownSeq) return;
    dragShownSeq = seq;
    showGizmoReadout(g);
  }
  function showGizmoReadout(g) {
    const el = document.getElementById('gizmoReadout');
    if (!el) return;  // キャッシュされた古い index.html
    el.hidden = !g;
    if (!g) return;
    const signed = (v, digits) => {
      const s = v.toFixed(digits);
      return Number(s) === 0 ? (0).toFixed(digits) : v > 0 ? '+' + s : s;
    };
    const lines = [...g.axes].map((a) => {
      const i = 'xyz'.indexOf(a);
      const text = g.mode === 'rotate' ? signed(g.deg, 1) + '°'
                 : g.mode === 'scale' ? g.size[i].toFixed(3) + ' m'
                 : signed(g.d[i], 3) + ' m';
      return '<b class="' + a + '">' + a.toUpperCase() + '</b>' + text;
    });
    if (g.pos) lines.push('<small>位置 ' + g.pos.map((v) => signed(v, 3).replace('+', '')).join(', ') + '</small>');
    el.innerHTML = lines.join('<br>');
    // カーソルの右下。端では反対側へ出す。
    const w = hitEl.clientWidth, h = hitEl.clientHeight;
    const x = (grabNdc.x + 1) / 2 * w, y = (1 - grabNdc.y) / 2 * h;
    const bw = el.offsetWidth, bh = el.offsetHeight;
    const left = x + 22 + bw > w ? x - 14 - bw : x + 22;
    const top = y + 22 + bh > h ? y - 14 - bh : y + 22;
    el.style.left = Math.max(0, Math.min(w - bw, left)) + 'px';
    el.style.top = Math.max(0, Math.min(h - bh, top)) + 'px';
  }

  setInterval(() => {
    if (grabbing && grabNdc) {
      const seq = ++dragSeq;
      send('drag', grabIsTouch
        ? { x: grabNdc.x, y: grabNdc.y, touch: true }
        : grabNdc).then((r) => noteDragReply(seq, r));
    }
    if (dragButton !== null && (accX !== 0 || accY !== 0)) {
      send('mouse', { type: 'drag', button: dragButton, ...dragMods,
                      dx: accX, dy: accY });
      accX = 0; accY = 0;
    }
    if (accWheel !== 0) {
      send('mouse', { type: 'wheel', ...wheelMods, dx: 0, dy: accWheel });
      accWheel = 0;
    }
  }, 16);  // ~60 Hz - drag latency is very visible on the grabbed object

  // パネルとフルスクリーンは常時。W / E / R / X（ギズモ）はエディタモード中
  // だけで、入力欄にフォーカスがあるときは無効 - 数値を打っている最中に
  // モードが変わらないようにするため。それ以外の操作は誤爆を避けて
  // サイドバーのボタンかマウス操作に寄せてある。
  document.addEventListener('keydown', (e) => {
    if (e.repeat) return;
    const el = document.activeElement;
    // 文字を打つ欄にフォーカスがある間は Tab をブラウザの欄移動に任せる（打って
    // いる途中でサイドバーが閉じないように）。チェックボックス・色などクリック
    // しただけでフォーカスが乗る欄では、今までどおりサイドバーの開閉。
    const typing = !!el && (el.tagName === 'TEXTAREA' || el.isContentEditable ||
      (el.tagName === 'INPUT' &&
       !['checkbox', 'radio', 'button', 'range', 'color'].includes(el.type)));
    if (e.key === 'Tab' && !e.ctrlKey && !e.altKey && !e.shiftKey && !typing) {
      e.preventDefault();
      toggleSidebar();
      return;
    }
    if ((e.key === 'f' || e.key === 'F') && e.altKey) {
      e.preventDefault();
      toggleFullscreen();
      return;
    }
    if (e.ctrlKey || e.altKey || e.metaKey) return;
    if (focusInField()) return;
    // ノードエディタは画面全体を覆うので、✕ のほかに Esc でも閉じられる
    // ようにしておく（モード不問 - シミュレート中も開けるため）。
    if (e.key === 'Escape' && nodeEdOpen) {
      e.preventDefault();
      closeNodeEditor();
      return;
    }
    if (e.key === 'Escape' && xmlEdOpen) {
      e.preventDefault();
      closeXmlEditor();
      return;
    }
    if (e.key === 'Escape' && nodeBeamEdit() && owner && isEditorCam()) {
      e.preventDefault();
      closeNodeBeamEdit();
      return;
    }
    if (e.key === 'Escape' && prefabEdit() && owner && isEditorCam()) {
      e.preventDefault();
      closePrefabEdit();
      return;
    }
    if (!owner || !sceneData || sceneData.mode !== 'editor') return;
    if (!isEditorCam()) return;  // ギズモが出ないページで切り替えても意味がない
    if (e.key === 'Delete' || e.key === 'Backspace') {
      // モーダル（ノードエディタ等）が開いている間は、裏のシーンを消さない。
      const modal = ['nodeEd', 'xmlEd', 'fxEd'].some((id) => {
        const el = document.getElementById(id);
        return el && !el.hidden;
      });
      if (modal) return;
      e.preventDefault();
      deleteSelection();
      return;
    }
    if (brushToolActive()) return;  // 筆の間はギズモを掴めない
    const key = e.key.toLowerCase();
    if (key === 'w') { e.preventDefault(); setGizmoMode('translate'); }
    else if (key === 'e') { e.preventDefault(); setGizmoMode('rotate'); }
    else if (key === 'r') { e.preventDefault(); setGizmoMode('scale'); }
    else if (e.key === 'End') { e.preventDefault(); dropSelection(); }
    else if (key === 'x') {
      e.preventDefault();
      const box = document.getElementById('gzSnap');
      box.checked = !box.checked;
      applyGizmo();
    }
  });

  // ---- 運転（車両があるシーンの WASD / ゲームパッド）---------------------
  // シミュレート中だけ。W / S = 前後のペダル、A / D = ハンドル、Space =
  // ハンドブレーキ。押している間の状態を "drive" として 50ms ごとに送る
  // （変化が無くても 250ms に 1 回は送って、取りこぼしを直す）。エディタ
  // モードでは W / E / R がギズモの切替なので触らない。
  //
  // ゲームパッド（Xbox / PlayStation / 汎用 HID）は W3C Gamepad API
  // （navigator.getGamepads）。イベントではなくポーリングの API なので、
  // 同じ 50ms のティックで読む。サーバーの "drive" は最初から 0〜1 の実数
  // （VehicleModel が clamp）なので、トリガーとスティックのアナログ値を
  // そのまま送れる = サーバー側の変更は要らない。キーボードと同時に使えて、
  // 各値は「大きい方」を採る。
  //   標準マッピング（mapping === "standard"、Xbox 系はほぼこれ）:
  //     RT (buttons[7]) = アクセル、LT (buttons[6]) = ブレーキ、
  //     左スティック X (axes[0]) または十字キー左右 (buttons[14/15]) = ハンドル、
  //     A (buttons[0]) = ハンドブレーキ。
  //   mapping が空の HID パッドは配置が機種ごとに違うので、同じ番号で読んだ
  //   うえで「右スティック Y / 第 2 軸をペダルにする」機種向けに axes[1] の
  //   前後も受ける（上 = アクセル、下 = ブレーキ）。細かい割り当てが要る
  //   機種は下の GAMEPAD_MAP を書き換える。
  const driveKeys = { w: false, s: false, a: false, d: false, space: false };
  let driveDirty = false;
  let driveIdleTicks = 0;
  let driveLast = null;            // 最後に送った値（アナログの差分判定用）
  function driveKey(e, down) {
    // 離したキーは条件によらず下ろす（xr.js と同じ）。Ctrl を押したまま・入力欄に
    // 移ってから・エディタへ切り替えてから離すと、下の関所で捨てられて
    // 「押したまま」が残り、アクセルを送り続けた。
    if (!down) {
      const up = e.key === ' ' ? 'space' : String(e.key || '').toLowerCase();
      if (driveKeys[up]) { driveKeys[up] = false; driveDirty = true; }
      return;
    }
    if (e.ctrlKey || e.altKey || e.metaKey) return;
    if (focusInField()) return;
    if (!owner || !sceneData || sceneData.mode === 'editor') return;
    if (nodeEdOpen || xmlEdOpen) return;
    if (down && xrWalking()) return;  // XR カメラのページは歩く（xr.js）
    const key = e.key === ' ' ? 'space' : e.key.toLowerCase();
    if (!(key in driveKeys)) return;
    e.preventDefault();
    if (driveKeys[key] !== down) {
      driveKeys[key] = down;
      driveDirty = true;
    }
  }
  document.addEventListener('keydown', (e) => driveKey(e, true));
  document.addEventListener('keyup', (e) => driveKey(e, false));

  // 運転・XR の歩行と同じキーでも送る。使い方はシーンのイベント（onKey）が決める。
  bindControlKeys(() => owner && sceneData && sceneData.mode === 'simulate' &&
    !focusInField() && !nodeEdOpen && !xmlEdOpen);
  bindPads(() => owner && sceneData && sceneData.mode === 'simulate' && !nodeEdOpen && !xmlEdOpen);
  window.addEventListener('blur', () => {
    for (const k in driveKeys) {
      if (driveKeys[k]) { driveKeys[k] = false; driveDirty = true; }
    }
  });

  // ゲームパッドのボタン / 軸の番号（標準マッピング）。
  const GAMEPAD_MAP = {
    throttle: 7,      // RT（アナログ。value が 0〜1）
    brake: 6,         // LT
    handbrake: 0,     // A（PlayStation は ×）
    steerAxis: 0,     // 左スティック X（左 = -1）
    dpadLeft: 14,
    dpadRight: 15,
    pedalAxis: 1,     // 非標準パッド向け: 第 2 軸の上下をペダルに
    deadzone: 0.12,   // スティックの遊び。中立で車がふらつかないため
  };
  let gamepadName = '';            // 接続中のパッド名（オーバーレイに出す）
  const gamepadsSeen = new Set();  // 一度でも読めた index（Chrome は押すまで現れない）
  function padButton(gp, i) {
    const b = gp.buttons[i];
    if (!b) return 0;
    // value はアナログ（トリガー）なら 0〜1、デジタルなら pressed で 0/1。
    return typeof b.value === 'number' ? b.value : (b.pressed ? 1 : 0);
  }
  function padAxis(gp, i) {
    const v = gp.axes[i];
    if (typeof v !== 'number' || !isFinite(v)) return 0;
    const dz = GAMEPAD_MAP.deadzone;
    if (Math.abs(v) < dz) return 0;
    // 遊びの外を 0〜1 に伸ばし直す（遊びの縁で値が飛ばないように）。
    return Math.sign(v) * (Math.abs(v) - dz) / (1 - dz);
  }
  // 接続中のパッドを全部読んで、キーボードと同じ {throttle, brake, steer,
  // handbrake} に畳む。パッドが無ければ null。
  function readGamepads() {
    if (!navigator.getGamepads) return null;
    let pads;
    try { pads = navigator.getGamepads(); } catch (_) { return null; }
    let out = null;
    let name = '';
    for (const gp of pads || []) {
      if (!gp || !gp.connected) continue;
      gamepadsSeen.add(gp.index);
      if (!name) name = gp.id;
      const standard = gp.mapping === 'standard';
      let throttle = padButton(gp, GAMEPAD_MAP.throttle);
      let brake = padButton(gp, GAMEPAD_MAP.brake);
      if (!standard) {
        // 第 2 軸でペダルを切る機種（上 = 前進）。標準パッドではこの軸は
        // 左スティック Y なので使わない（走りながら視点を動かすような
        // 誤入力になる）。
        const pedal = -padAxis(gp, GAMEPAD_MAP.pedalAxis);
        if (pedal > 0) throttle = Math.max(throttle, pedal);
        else brake = Math.max(brake, -pedal);
      }
      // 画面と同じ向きに: スティック左 (-1) = ハンドル左 = steer +1（A キーと同じ）。
      let steer = -padAxis(gp, GAMEPAD_MAP.steerAxis);
      steer += padButton(gp, GAMEPAD_MAP.dpadLeft) - padButton(gp, GAMEPAD_MAP.dpadRight);
      steer = Math.max(-1, Math.min(1, steer));
      const handbrake = padButton(gp, GAMEPAD_MAP.handbrake);
      if (!out) out = { throttle: 0, brake: 0, steer: 0, handbrake: 0 };
      out.throttle = Math.max(out.throttle, throttle);
      out.brake = Math.max(out.brake, brake);
      if (Math.abs(steer) > Math.abs(out.steer)) out.steer = steer;
      out.handbrake = Math.max(out.handbrake, handbrake);
    }
    if (name !== gamepadName) {
      gamepadName = name;
      console.log(name ? 'gamepad: ' + name : 'gamepad: disconnected');
    }
    return out;
  }
  // 接続 / 切断のイベントは名前の更新だけ（値は毎ティック読む）。
  window.addEventListener('gamepadconnected', (e) => {
    gamepadName = e.gamepad.id;
    console.log('gamepad connected: ' + e.gamepad.id +
                ' (mapping: ' + (e.gamepad.mapping || 'none') + ')');
  });
  window.addEventListener('gamepaddisconnected', () => { readGamepads(); });

  setInterval(() => {
    // 運転できる状態でないときはパッドを読まない（エディタ中・他人のページ・
    // モーダルが開いている間）。最後に送った値が 0 でなければ 0 を 1 回送って
    // 車を止める - パッドを握ったままエディタに切り替えても走り続けない。
    const canDrive = owner && sceneData && sceneData.mode !== 'editor' &&
                     !nodeEdOpen && !xmlEdOpen && !xrWalking();
    const pad = canDrive ? readGamepads() : null;
    const cur = {
      throttle: driveKeys.w ? 1 : 0,
      brake: driveKeys.s ? 1 : 0,
      steer: (driveKeys.a ? 1 : 0) - (driveKeys.d ? 1 : 0),
      handbrake: driveKeys.space ? 1 : 0,
    };
    if (pad) {
      cur.throttle = Math.max(cur.throttle, pad.throttle);
      cur.brake = Math.max(cur.brake, pad.brake);
      if (Math.abs(pad.steer) > Math.abs(cur.steer)) cur.steer = pad.steer;
      cur.handbrake = Math.max(cur.handbrake, pad.handbrake);
    }
    // 送る値は小数 2 桁に丸める（毎ティックの微小なノイズで JSON を送り
    // 続けないため。VehicleModel 側は pedalRate / steerRate でなめらかに追う）。
    for (const k in cur) cur[k] = Math.round(cur[k] * 100) / 100;
    const any = cur.throttle || cur.brake || cur.steer || cur.handbrake;
    const changed = driveDirty || !driveLast ||
        cur.throttle !== driveLast.throttle || cur.brake !== driveLast.brake ||
        cur.steer !== driveLast.steer || cur.handbrake !== driveLast.handbrake;
    driveIdleTicks = any ? 0 : driveIdleTicks + 1;
    if (!changed && (!any || driveIdleTicks % 5 !== 0)) return;
    driveDirty = false;
    driveLast = cur;
    if (!owner) return;
    send('drive', cur);
  }, 50);
  // Software cursor over the stage (windowed and fullscreen alike): follows
  // the mouse via transform (cheap, no layout). pointer-events:none keeps it
  // from stealing clicks from the hit layer underneath. Outside the stage the
  // normal OS cursor is used, so it is hidden there.
  const cursorEl = document.getElementById('cursor');
  const stageEl = document.getElementById('stage');
  window.addEventListener('pointermove', (e) => {
    if (e.pointerType === 'touch') {  // a finger is its own cursor
      cursorEl.classList.remove('show');
      return;
    }
    const under = document.elementFromPoint(e.clientX, e.clientY);
    // ノードエディタの上は普通のフォーム操作なので OS カーソルに任せる
    // （style.css 側で cursor:none も外している）。
    const overNodeEd = under && under.closest && under.closest('#nodeEd');
    const overStage = !overNodeEd &&
        (document.fullscreenElement || stageEl.contains(under));
    if (!overStage) {
      cursorEl.classList.remove('show');
      return;
    }
    cursorEl.style.transform =
      'translate(' + e.clientX + 'px,' + e.clientY + 'px)';
    cursorEl.classList.toggle('cross', e.ctrlKey);
    cursorEl.classList.add('show');
  });
  // Ctrl toggles camera mode - reflect it in the cursor immediately, not
  // only on the next mouse move.
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Control') cursorEl.classList.add('cross');
  });
  document.addEventListener('keyup', (e) => {
    if (e.key === 'Control') cursorEl.classList.remove('cross');
  });
  window.addEventListener('blur', () => cursorEl.classList.remove('cross'));
  stageEl.addEventListener('pointerleave', () => {
    if (!document.fullscreenElement) cursorEl.classList.remove('show');
  });
  // 映像（#hit）から出たら（その上のツールバーへ出たときも）ギズモの
  // ハイライトか筆の輪を消す。どのハンドルにも当たらない座標を 1 回送るだけで
  // よい（専用のコマンドを増やすほどの話ではない）。押している間はポインタを
  // 捕まえているので来ない。
  hitEl.addEventListener('pointerleave', () => { if (hoverNdc) clearHover(); });

  document.addEventListener('fullscreenchange', () => {
    cursorEl.classList.remove('show');  // reset when entering/leaving
  });

  // Fullscreen on the video area only, so the controls below stay out of the
  // way. Esc leaves it (handled by the browser).
  function toggleFullscreen() {
    const stage = document.getElementById('stage');
    if (document.fullscreenElement) {
      document.exitFullscreen();
    } else if (stage.requestFullscreen) {
      stage.requestFullscreen().catch(() => {});
    }
  }


  function startHeartbeat() {
    if (heartbeat) return;
    heartbeat = setInterval(() => {
      fetch('viewer/ping', { method: 'POST', body: token })
        .then((r) => { if (r.status === 409) loseSession(); })
        .catch(() => {});
    }, 2000);
  }

  function loseSession() {
    owner = false;
    clearInterval(heartbeat);
    heartbeat = null;
    if (statsTimer) { clearInterval(statsTimer); statsTimer = null; }
    setBlocked(true);
    setControlsEnabled(false);
    statusEl.textContent = 'disconnected';
    setTimeout(startWebRTC, 2000);
  }

  async function startWebRTC() {
    try {
      await connectWebRTC();
    } catch (e) {
      // Thrown before the watchdog exists - typically the server is not
      // listening yet (browser opened during startup) or ICE setup failed.
      scheduleReconnect('cannot reach the server');
    }
  }

  async function connectWebRTC() {
    const pc = new RTCPeerConnection();
    const tx = pc.addTransceiver('video', { direction: 'recvonly' });
    // 音声: サーバーがシミュレート中の音（オーディオソース）を作り、同じ回線の Opus の
    // トラックで送る。映像と同じ MediaStream に入るので、ブラウザが RTCP で揃えて出す
    // （映像と音が同期する）。鳴らすのは映像の要素（audio.js の 🔊 でミュート解除）。
    pc.addTransceiver('audio', { direction: 'recvonly' });
    // Offer only the codec the server is actually encoding. Leaving the full
    // list in place lets the browser answer with a different payload than
    // webrtcbin is sending, which shows up as a black picture.
    try {
      const caps = RTCRtpReceiver.getCapabilities('video');
      if (caps && tx.setCodecPreferences) {
        const want = 'video/' + (window.WIZ_CODEC || 'H264');
        let picked = caps.codecs.filter(
          (c) => c.mimeType.toUpperCase() === want.toUpperCase());
        // H264 appears in several variants; the server answers the
        // packetization-mode=1 ones, so prefer those in the offer.
        const pm1 = picked.filter(
          (c) => (c.sdpFmtpLine || '').includes('packetization-mode=1'));
        if (pm1.length) picked = pm1;
        if (picked.length) tx.setCodecPreferences(picked);
      }
    } catch (e) { /* older browsers: leave the default order */ }
    pc.ontrack = (e) => {
      // 映像と音の 2 本が届く。同じ MediaStream ならそのまま、別なら 1 本にまとめる
      // （要素に入れるストリームは 1 つ = 音も映像の要素が鳴らす）。
      const stream = e.streams[0] || new MediaStream([e.track]);
      // 繋ぎ直した回線の最初のトラックは前の回線のストリームを置き換える。
      if (!videoEl.srcObject || videoEl.wizPc !== pc) {
        videoEl.srcObject = stream;
        videoEl.wizPc = pc;
      } else if (videoEl.srcObject !== stream &&
                 !videoEl.srcObject.getTracks().includes(e.track)) {
        videoEl.srcObject.addTrack(e.track);
      }
      // autoplay is not guaranteed even when muted (a backgrounded tab, a
      // stricter policy, or a stream attached before the element was ready),
      // and a paused element shows black while the stats happily report a
      // healthy connection. Ask explicitly and retry from the watchdog.
      videoEl.play().catch(() => {});
    };
    pc.oniceconnectionstatechange = () => { statusEl.textContent = pc.iceConnectionState; };

    const offer = await pc.createOffer();
    await pc.setLocalDescription(offer);
    // Wait for ICE gathering, but not forever: on a machine that just booted
    // the network stack can leave gathering pending, and waiting here would
    // hang the page silently. The candidates collected so far are enough for
    // a local connection.
    await new Promise((resolve) => {
      if (pc.iceGatheringState === 'complete') return resolve();
      const done = () => {
        if (pc.iceGatheringState === 'complete') { clearTimeout(t); resolve(); }
      };
      const t = setTimeout(resolve, 2000);
      pc.addEventListener('icegatheringstatechange', done);
    });

    try {
      const resp = await fetch('whep', {
        method: 'POST',
        headers: { 'Content-Type': 'application/sdp', 'X-Viewer-Token': token },
        body: pc.localDescription.sdp
      });
      if (resp.status === 409) {
        pc.close();
        setBlocked(true);
        setControlsEnabled(false);
        statusEl.textContent = 'blocked (another viewer)';
        // Retry fast the first time: after a reload the previous session is
        // released a moment later, so this reconnects almost immediately.
        setTimeout(startWebRTC, blockedTries++ === 0 ? 400 : 2000);
        return;
      }
      if (!resp.ok) {
        pc.close();
        scheduleReconnect('signaling failed (' + resp.status + ')');
        return;
      }
      const answer = await resp.text();
      await pc.setRemoteDescription({ type: 'answer', sdp: answer });
      owner = true;
      blockedTries = 0;
      setBlocked(false);
      setControlsEnabled(true);
      startHeartbeat();
      // ?mode=edit で開かれたページ: 操作権を得た最初の接続でエディタへ。
      if (wantEditorOnLoad && !editorModeRequested) {
        editorModeRequested = true;
        send('mode', { mode: 'editor' });
      }

      // Report what the decoder actually does with the incoming stream. If
      // bytes arrive but framesDecoded stays 0, the browser is dropping the
      // stream (usually a codec/profile mismatch) rather than not receiving it.
      // One timer only - reconnects must not stack them up.
      if (statsTimer) clearInterval(statsTimer);

      // Watchdog. A stream can fail to start for several reasons that all look
      // the same to the user (black video): the first keyframe is lost during
      // the handshake, ICE never completes, or the server was still starting
      // up when we connected. Rather than test for each cause, watch the one
      // thing that matters - are frames being decoded? - and reconnect
      // whenever progress stops. Retries continue with a backoff instead of
      // giving up after one attempt, which is what left the picture black
      // right after a machine or browser start.
      let lastDecoded = -1;
      let stallTicks = 0;
      lastBytes = -1;
      statsTimer = setInterval(async () => {
        let decoded = 0, bytes = 0, dropped = 0, sawVideo = false;
        try {
          const report = await pc.getStats();
          report.forEach((r) => {
            if (r.type === 'inbound-rtp' && r.kind === 'video') {
              sawVideo = true;
              decoded = r.framesDecoded || 0;
              bytes = r.bytesReceived || 0;
              dropped = r.framesDropped || 0;
            }
          });
        } catch (e) { /* connection going away; the checks below handle it */ }

        // What the <video> element itself is doing: frames can decode while
        // the element stays paused or never sizes itself, which looks exactly
        // like a dead stream to the user.
        const painting = videoEl.videoWidth > 0 && !videoEl.paused;
        // The overlay clears on the first painted frame and comes back if the
        // picture is lost, so it doubles as the reconnecting indicator - but
        // it must stay hidden while the blocked-viewer error box is up, or it
        // covers the box again (a blocked viewer never decodes a frame).
        loadingEl.classList.toggle(
            'done',
            (painting && decoded > 0) || errorEl.classList.contains('show'));
        loadingMsg.textContent = sawVideo
          ? (decoded > 0 ? 'starting video…' : 'waiting for the first frame…')
          : 'connecting…';

        // Throughput from the byte counter's own delta, so it reflects what is
        // arriving now rather than the session average.
        const nowMs = performance.now();
        let kbps = 0;
        if (lastBytes >= 0 && nowMs > lastBytesAt) {
          kbps = ((bytes - lastBytes) * 8) / (nowMs - lastBytesAt);  // b/ms = kb/s
        }
        lastBytes = bytes;
        lastBytesAt = nowMs;

        statusEl.innerHTML = sawVideo
          ? (pc.iceConnectionState + ' | <b>' + kbps.toFixed(0) + '</b> kbps' +
             ' | video <b>' + videoEl.videoWidth + 'x' + videoEl.videoHeight +
             '</b>' + (videoEl.paused ? ' (paused)' : '') +
             (dropped ? ' | dropped <b>' + dropped + '</b>' : ''))
          : (pc.iceConnectionState + ' | waiting for video...' +
             (videoEl.srcObject ? '' : ' (no track yet)'));

        // Frames are arriving but nothing is on screen: nudge playback rather
        // than tearing the session down - reconnecting would not help.
        if (decoded > 0 && !painting) {
          if (videoEl.paused) videoEl.play().catch(() => {});
          if (videoEl.srcObject && videoEl.videoWidth === 0) {
            // Re-attaching makes the element pick the stream up again after a
            // suspended tab or a mid-negotiation attach.
            const src = videoEl.srcObject;
            videoEl.srcObject = null;
            videoEl.srcObject = src;
            videoEl.play().catch(() => {});
          }
        }

        const dead = pc.iceConnectionState === 'failed' ||
                     pc.iceConnectionState === 'closed';
        const progressing = decoded > lastDecoded;
        if (progressing && decoded > 0) retryCount = 0;  // stream is healthy
        lastDecoded = decoded;

        // No decoded frames since the last tick counts as a stall - whether
        // that is "never started" or "froze after a while".
        if (!dead && progressing) { stallTicks = 0; return; }
        if (dead || ++stallTicks >= STALL_TICKS_BEFORE_RETRY) {
          clearInterval(statsTimer);
          statsTimer = null;
          try { pc.close(); } catch (e) {}
          owner = false;
          setControlsEnabled(false);
          scheduleReconnect('no picture');
        }
      }, 1000);
    } catch (err) {
      scheduleReconnect('connection error');
    }
  }

  // Live physics tuning: solver cost is roughly substeps x iterations.
  let curIter = 0;
  function bumpIter(delta) {
    const next = Math.max(10, Math.min(2000, curIter + delta));
    // 次の /stats（0.5 秒ごと）を待たずに進める。続けて押したぶんが全部効く。
    curIter = next;
    document.getElementById('iterVal').textContent = next;
    send('solver', { iterations: next });
  }

  // Performance overlay: physics thread rate vs render thread rate.
  function fmt(v, digits) { return (v || 0).toFixed(digits === undefined ? 1 : digits); }
  setInterval(() => {
    fetch('stats').then((r) => r.json()).then((s) => {
      if (s.cameraCount !== undefined && !camLinksDone) {
        // カメラ名は映像ヘッダーに出す（サイドバー側はバージョン表記のみ）。
        document.getElementById('vhCam').textContent =
          (s.editorCam !== undefined && s.camera === s.editorCam)
            ? 'Editor Camera'
            : 'camera ' + s.camera + ' of ' + s.cameraCount;
        camLinksDone = true;
      }
      curIter = s.iterations;
      if (s.paused !== undefined) setPlayLabel(s.paused);
      if (s.timeScale !== undefined) showTimeScale(s.timeScale, s.turbo);
      {
        const rt = document.getElementById('runToBtn');
        if (rt) {
          const on = s.runUntil !== undefined && s.runUntil >= 0;
          rt.classList.toggle('on', on);
          const lbl = rt.querySelector('.lbl');
          const u = +s.runUntil;
          if (lbl) lbl.textContent = on ? (u < 100 ? u.toFixed(1) : u.toFixed(0)) + 's まで' : '時刻まで';
          rt.title = on ? 't = ' + u.toFixed(2) + ' s まで最速で回しています（一時停止で取り消し）'
                        : '今の走行の始めからの時刻まで最速で回して一時停止';
        }
      }
      if (s.versions && !versionsShown) {
        versionsShown = true;
        const v = s.versions;
        // サイドバーのバージョン表記。正はソースコード（productName /
        // engineVersion / engineCodename）で、ここは受け取って埋めるだけ。
        // コードネームがあれば版番号の後ろに添える（"Version 1.0.0 (WizEngine)"）。
        const PRODUCT = 'Charon';
        const code = v['Codename'] ? ' (' + v['Codename'] + ')' : '';
        if (v[PRODUCT]) {
          document.getElementById('appVer').textContent =
            'Version ' + v[PRODUCT] + code;
        }
        let html = '<div class="vTitle">' + PRODUCT + ' ' + (v[PRODUCT] || '') +
                   code + '</div>';
        for (const name of Object.keys(v)) {
          // 自分の版とコードネームは見出しに出したので、ライブラリの一覧
          // には並べない。
          if (name === PRODUCT || name === 'Codename') continue;
          html += '<div class="vLib"><span>' + name + '</span><span>' +
                  v[name] + '</span></div>';
        }
        document.getElementById('versions').innerHTML = html;
      }
      if (s.streamW !== undefined && !streamUiReady) {
        streamUiReady = true;
        const res = document.getElementById('strRes');
        const wanted = s.streamW + 'x' + s.streamH;
        // Add the server's current format as an option if the presets miss it.
        if (![...res.options].some((o) => o.value === wanted)) {
          const o = document.createElement('option');
          o.value = wanted;
          o.textContent = s.streamW + ' \u00d7 ' + s.streamH;
          res.insertBefore(o, res.firstChild);
        }
        res.value = wanted;
        document.getElementById('strFps').value = String(s.streamFps);
        const kb = document.getElementById('strKbps');
        kb.value = Math.min(Math.max(s.streamKbps, kb.min), kb.max);
        strKbpsLabel();
      }
      if (s.simTime !== undefined) {
        const t = s.simTime;
        const label = t >= 60
          ? Math.floor(t / 60) + ':' +
            String(Math.floor(t % 60)).padStart(2, '0') + '.' +
            String(Math.floor((t % 1) * 10))
          : t.toFixed(2) + ' s';
        document.getElementById('simTime').textContent = 't = ' + label;
      }
      lastStats = s;  // Inspector のソフトボディ車の節が損傷の数字を読む
      document.getElementById('iterVal').textContent = s.iterations;
      document.getElementById('subVal').textContent = s.substeps;
      document.getElementById('hzVal').textContent = s.physicsTarget;
      document.getElementById('envVal').textContent = fmt(s.envelope * 1000, 1) + 'mm';
      document.getElementById('recVal').textContent = fmt(s.recovery, 2);
      // エディタ中は物理を回していないので、遅い扱いにしない。
      const editing = s.mode === 'editor';
      // 遅れの判定は時間の速さに対して（0.1x で回しているのは遅れではない）。
      const scale = s.timeScale !== undefined ? s.timeScale : 1;
      const fastRun = s.turbo || (s.runUntil !== undefined && s.runUntil >= 0);
      const slowPhysics = !editing && !fastRun && s.realtime < 0.95 * scale;
      const slowRender = s.renderFps < s.targetFps * 0.9;
      document.getElementById('perf').innerHTML =
        '<span>mode <b>' + (editing ? '✎ editor' : '▶ simulate') + '</b></span>' +
        '<span>joints <b>' + (s.joints || 0) + '</b></span>' +
        '<span class="' + (slowPhysics ? 'warn' : '') + '">physics <b>' +
          fmt(s.physicsHz) + ' Hz</b> (' + fmt(s.physicsMs, 2) + ' ms, x' +
          s.substeps + ' substeps)</span>' +
        '<span class="' + (slowPhysics ? 'warn' : '') + '">speed <b>' +
          fmt(s.realtime, s.realtime < 0.095 ? 3 : 2) + 'x</b>' +
          (fastRun ? ' / 最速' : Math.abs(scale - 1) > 0.001 ? ' / ' + timeScaleLabel(scale) : '') + '</span>' +
        '<span class="' + (slowRender ? 'warn' : '') + '">render <b>' +
          fmt(s.renderFps) + ' fps</b> (' + fmt(s.renderMs, 2) + ' ms)</span>' +
        '<span>solver <b>' + fmt(s.solverMs, 2) + ' ms</b></span>' +
        '<span>collision <b>' + fmt(s.collisionMs, 2) + ' ms</b></span>' +
        '<span>frame <b>' + fmt(s.frameMs, 2) + ' ms</b></span>' +
        '<span>bodies <b>' + s.bodies + '</b> (asleep <b>' + s.asleep + '</b>)</span>' +
        '<span>target <b>' + s.physicsTarget + ' Hz / ' + s.targetFps + ' fps</b></span>' +
        '<span>engine <b>' + s.engine + (s.contact ? ' / ' + s.contact : '') + '</b></span>' +
        '<span>codec <b>' + s.codec + '</b></span>' +
        (s.vehicle
          ? '<span>car <b>' + fmt(s.vehicle.speed * 3.6) + ' km/h</b> ' +
            fmt(s.vehicle.rpm) + ' rpm gear <b>' +
            (s.vehicle.gear < 0 ? 'R' : (s.vehicle.gear === 0 ? 'N' : s.vehicle.gear)) +
            '</b> clutch ' + fmt(s.vehicle.clutch, 2) +
            // ノード＆ビーム構造なら損傷（構造のビームのうちへこんだ / ちぎれた割合）。
            (s.nodebeam ? ' damage <b>' + Math.round(s.nodebeam.damage * 100) + '%</b>' +
                          (s.nodebeam.wheels < s.nodebeam.wheelCount
                            ? ' wheels ' + s.nodebeam.wheels + '/' + s.nodebeam.wheelCount : '') : '') +
            (gamepadName
              ? ' 🎮 ' + gamepadName.replace(/\s*\(.*$/, '')   // "(Vendor: … Product: …)" を落とす
                           .replace(/&/g, '&amp;').replace(/</g, '&lt;')
              : ' (WASD / Space)') + '</span>'
          : '');
    }).catch(() => {});
  }, 500);

  // Release the session immediately on reload/close so the next page (or the
  // same one after F5) can take over without waiting for the timeout.
  window.addEventListener('pagehide', () => {
    if (owner) navigator.sendBeacon('viewer/leave', token);
  });

  // Ask the server which codec it encodes, then negotiate for exactly that.
  fetch('stats')
    .then((r) => r.json())
    .then((s) => { window.WIZ_CODEC = s.codec; })
    .catch(() => {})
    .finally(() => startWebRTC());

  // ---- Sidebar: hierarchy, cameras, inspector -----------------------------
  // Polls /scene, which reports the cameras (with their highlight colours and
  // what each holds) and the objects with their positions. Clicking an object
  // selects it for THIS page's camera, exactly like clicking it in the view.
  let sceneData = null;
  let objFilter = '';
  // Phones start with the panel closed: the video matters more on a small
  // screen, and the panel is one tap away.
  let sidebarOpen = window.matchMedia('(min-width: 901px)').matches;
  document.getElementById('sidebar').classList.toggle('hidden', !sidebarOpen);

  // ---- Resizable panel ---------------------------------------------------
  // Two splitters: one between the panel and the view (width), one under the
  // hierarchy list (height). Both write a CSS variable, so nothing else in the
  // layout needs to know a drag happened. Pointer events again, so a finger
  // works as well as a mouse.
  const SB_MIN = 170, SB_MAX = 560;
  // A section still has to show its header (and, for Objects, the filter box),
  // so the floor leaves room for those plus a row or two.
  const SECTION_MIN = 64;

  function readSize(name, fallback) {
    const v = parseFloat(
      getComputedStyle(document.documentElement).getPropertyValue(name));
    return Number.isFinite(v) ? v : fallback;
  }
  function setSize(name, px) {
    document.documentElement.style.setProperty(name, px + 'px');
  }
  const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));

  function makeSplitter(el, opts) {
    let start = 0, startSize = 0;
    el.addEventListener('pointerdown', (e) => {
      if (e.button !== 0) return;
      e.preventDefault();
      el.setPointerCapture(e.pointerId);
      el.classList.add('dragging');
      document.body.classList.add(opts.vertical ? 'resizing-col' : 'resizing-row');
      start = opts.vertical ? e.clientX : e.clientY;
      // 画面幅で制限されているときも、現在見えている境界から動かす。
      startSize = opts.currentSize ? opts.currentSize() : readSize(opts.varName, opts.fallback);
    });
    el.addEventListener('pointermove', (e) => {
      if (!el.hasPointerCapture(e.pointerId)) return;
      // invert: 右側に置いたパネル（AI アシスタント）は左へ引くほど広がる。
      const delta = ((opts.vertical ? e.clientX : e.clientY) - start) * (opts.invert ? -1 : 1);
      setSize(opts.varName, clamp(startSize + delta, opts.min, opts.max()));
    });
    const stop = (e) => {
      if (e && el.hasPointerCapture(e.pointerId)) {
        el.releasePointerCapture(e.pointerId);
      }
      el.classList.remove('dragging');
      document.body.classList.remove('resizing-col', 'resizing-row');
      try {
        localStorage.setItem(opts.varName, readSize(opts.varName, opts.fallback));
      } catch (err) { /* private mode: sizes just won't persist */ }
    };
    el.addEventListener('pointerup', stop);
    el.addEventListener('pointercancel', stop);

    // Restore the size chosen last time.
    try {
      const saved = parseFloat(localStorage.getItem(opts.varName));
      if (Number.isFinite(saved)) {
        setSize(opts.varName, clamp(saved, opts.min, opts.max()));
      }
    } catch (err) { /* ignore */ }
  }

  makeSplitter(document.getElementById('sbResize'), {
    vertical: true, varName: '--sb-width', fallback: 250,
    min: SB_MIN, max: () => Math.min(SB_MAX, window.innerWidth - 240)
  });
  {
    const tree = document.getElementById('assetTree');
    makeSplitter(document.getElementById('assetTreeResize'), {
      vertical: true, varName: '--asset-tree-width', fallback: 174, min: 100,
      currentSize: () => tree.getBoundingClientRect().width,
      // 復元時はパネルが非表示。表示中は右にタイルとつまみの分を確保する。
      max: () => {
        const width = tree.parentElement.clientWidth;
        return width ? Math.max(100, width - 124) : Infinity;
      }
    });
  }
  // One splitter per section: dragging a grip resizes the section directly
  // above it. The sections below simply move, and the last one takes whatever
  // room is left, so no drag can push content out of the panel.
  const SECTION_DEFAULTS = { cameras: 96, objects: 260, events: 132, inspector: 96 };
  for (const grip of document.querySelectorAll('.rowResize[data-resize]')) {
    const name = grip.dataset.resize;
    makeSplitter(grip, {
      vertical: false,
      varName: '--' + name + '-height',
      fallback: SECTION_DEFAULTS[name],
      min: SECTION_MIN,
      // Never let one section grow past the panel itself.
      max: () => Math.max(SECTION_MIN, window.innerHeight - 200)
    });
  }

  // ---- Collapsible sections ---------------------------------------------
  // Inspector と World の設定を開閉する。既存の hidden は選択とモードの切替専用。
  function expandSettings(section, expanded) {
    section.classList.toggle('settingsClosed', !expanded);
    section.querySelector(':scope > .sbSecHead').setAttribute('aria-expanded', String(expanded));
  }
  for (const head of document.querySelectorAll('#paneEditor .sbSecHead, #panePhysics .sbSecHead')) {
    const section = head.parentElement;
    if (section.id === 'secObj') continue;
    const toggle = document.createElement('button');
    toggle.type = 'button';
    toggle.className = 'sbSecHead';
    toggle.append(...head.childNodes);
    head.replaceWith(toggle);
    toggle.onclick = () => expandSettings(section, section.classList.contains('settingsClosed'));
    expandSettings(section, true);
  }
  // Each section remembers whether it was open, so the panel comes back the
  // way it was left.
  function toggleSection(name, force) {
    const sec = document.querySelector('.sbSec[data-sec="' + name + '"]');
    if (!sec) return;
    const collapsed = (force === undefined) ? !sec.classList.contains('collapsed')
                                            : force;
    sec.classList.toggle('collapsed', collapsed);
    try { localStorage.setItem('sec:' + name, collapsed ? '1' : '0'); }
    catch (e) { /* private mode: just don't persist */ }
  }
  for (const sec of document.querySelectorAll('.sbSec[data-sec]')) {
    const name = sec.dataset.sec;
    try {
      if (localStorage.getItem('sec:' + name) === '1') toggleSection(name, true);
    } catch (e) { /* ignore */ }
  }

  // 下部アセットパネルの折りたたみ。サイドバーのセクションと同じ流儀で、
  // 状態は localStorage に記憶する（キーも sec: に揃える）。
  function toggleAssets(force) {
    const panel = document.getElementById('assets');
    const collapsed = (force === undefined)
      ? !panel.classList.contains('collapsed')
      : force;
    panel.classList.toggle('collapsed', collapsed);
    try { localStorage.setItem('sec:assets', collapsed ? '1' : '0'); }
    catch (e) { /* private mode: just don't persist */ }
  }
  try {
    if (localStorage.getItem('sec:assets') === '1') toggleAssets(true);
  } catch (e) { /* ignore */ }

  // アセットパネルの高さは textarea と同じ右下のつまみ（CSS の
  // resize:vertical）。ドラッグの結果はブラウザが inline style に書くだけ
  // なので、ResizeObserver で拾って localStorage に覚え、次回復元する。
  {
    const list = document.getElementById('assetList');
    try {
      const h = parseFloat(localStorage.getItem('assets-height'));
      if (Number.isFinite(h) && h >= 56) list.style.height = h + 'px';
    } catch (e) { /* ignore */ }
    if (window.ResizeObserver) {
      new ResizeObserver(() => {
        const h = Math.round(list.getBoundingClientRect().height);
        if (h < 56) return;  // 非表示（0px）や折りたたみ中は覚えない
        try { localStorage.setItem('assets-height', String(h)); }
        catch (e) { /* private mode: sizes just won't persist */ }
      }).observe(list);
    }
  }

  // アセットパネルのホイール。一覧（.asList）は overflow:auto +
  // overscroll-behavior:contain なので、マウスを載せただけでホイールを
  // 食い、タイルが溢れていなくてもページがスクロールできなくなっていた。
  // そこで「クリックしてアクティブにした間だけ一覧がホイールを受け、
  // それ以外はページのスクロールへ回す」にする。アクティブはパネルの中を
  // 押すと立ち、外を押すと下りる（枠色で分かる。CSS の #assets.active）。
  // ホイールそのものは JS で扱わない: 非アクティブ中は CSS が一覧を
  // overflow:hidden にするので、ブラウザが自分でページへ流す（＝OS と
  // ブラウザのなめらかスクロール・1 ノッチの量がそのまま効く。JS の
  // scrollBy で動かすとアニメーションが無く、カクつく）。
  {
    const panel = document.getElementById('assets');
    const setActive = (on) => panel.classList.toggle('active', on);
    panel.addEventListener('pointerdown', () => setActive(true));
    document.addEventListener('pointerdown', (e) => {
      if (!panel.contains(e.target)) setActive(false);
    }, true);
  }

  // ---- Events ------------------------------------------------------------
  // A short log of what happened in the scene: who grabbed or released what,
  // and cameras being taken or freed. Derived from the /scene poll rather than
  // pushed by the server, so it costs nothing extra.
  const MAX_EVENTS = 60;
  const events = [];
  let prevSel = null, prevBusy = null;

  function logEvent(msg) {
    const now = new Date();
    const t = String(now.getHours()).padStart(2, '0') + ':' +
              String(now.getMinutes()).padStart(2, '0') + ':' +
              String(now.getSeconds()).padStart(2, '0');
    events.unshift({ t, msg });          // newest first
    if (events.length > MAX_EVENTS) events.pop();
    renderEvents();
  }
  function clearEvents() {
    events.length = 0;
    renderEvents();
  }
  function renderEvents() {
    const el = document.getElementById('evtList');
    if (!el) return;
    el.innerHTML = events.map(e =>
      '<div class="evt"><span class="t">' + e.t + '</span>' +
      '<span class="m">' + e.msg + '</span></div>').join('');
  }

  function noteSceneChanges(s) {
    if (!s || !s.cameras) return;
    const sel = s.cameras.map(c => c.selected);
    const busy = (s.busy || []).slice();
    const label = (i) => cameraName(i) + (i === s.camera ? ' (this)' : '');

    if (prevSel) {
      for (let i = 0; i < sel.length; i++) {
        if (sel[i] === prevSel[i]) continue;
        logEvent(sel[i] >= 0
          ? label(i) + ' grabbed object ' + sel[i]
          : label(i) + ' released object ' + prevSel[i]);
      }
    }
    if (prevBusy) {
      for (let i = 0; i < busy.length; i++) {
        if (busy[i] === prevBusy[i]) continue;
        logEvent(label(i) + (busy[i] ? ' opened by a viewer' : ' closed'));
      }
    }
    prevSel = sel;
    prevBusy = busy;
  }

  // Tabs are just show/hide - all panes stay in the DOM so their controls
  // keep updating from the stats poll even while hidden.
  const TABS = { scene: 'paneScene', editor: 'paneEditor', physics: 'panePhysics' };
  const TAB_BUTTONS = { scene: 'tabScene', editor: 'tabEditor', physics: 'tabPhysics' };
  function showTab(name) {
    for (const key of Object.keys(TABS)) {
      document.getElementById(TABS[key]).hidden = (key !== name);
      document.getElementById(TAB_BUTTONS[key])
              .classList.toggle('active', key === name);
    }
  }

  function toggleSidebar() {
    sidebarOpen = !sidebarOpen;
    document.getElementById('sidebar').classList.toggle('hidden', !sidebarOpen);
  }

  const hierarchyKey = text => text.normalize('NFKC').toLowerCase();
  document.getElementById('objFilter').addEventListener('input', (e) => {
    objFilter = hierarchyKey(e.target.value.trim());
    renderHierarchy();
    document.getElementById('objList').scrollTop = 0;
  });

  function selectObject(index) {
    // Clicking the already-selected entry clears it.
    const mine = myCameraSelection();
    send('select', { index: (mine === index) ? -1 : index });
  }

  function myCameraSelection() {
    if (!sceneData || !sceneData.cameras) return -1;
    const me = sceneData.cameras[sceneData.camera];
    return me ? me.selected : -1;
  }

  function renderCameras() {
    if (!sceneData || !sceneData.cameras) return;
    const el = document.getElementById('camList');
    // Every camera lives on the SAME port under its own path ("/cam0/",
    // "/cam1/", ...); the server sends the list.
    const eSel = myEditorSel();
    el.innerHTML = '';
    for (const c of sceneData.cameras) {
      if (c.active === false) continue;  // 「削除」されたスロットは出さない
      const isMe = c.index === sceneData.camera;
      // Only one viewer per camera, so "in use" tells you whether switching
      // there would be refused.
      const busy = sceneData.busy && sceneData.busy[c.index];
      const state = isMe ? 'viewing' : (busy ? 'in use' : 'free');
      const row = document.createElement('div');
      const edSel = eSel.kind === 'camera' && eSel.index === c.index;
      row.className = 'item' + (isMe ? ' sel' : '') + (edSel ? ' edsel' : '');
      row.dataset.cam = c.index;  // 右クリックのメニューが引く
      row.innerHTML =
        '<span class="dot" style="background:' + c.color + '"></span>' +
        '<span>' + (c.xr ? '🥽 ' : '') + cameraName(c.index) +
        (isMe ? ' (this)' : '') + '</span>' +
        '<span class="sub' + (busy && !isMe ? ' busy' : '') + '">' +
        state + '</span>';
      // 行クリックの意味はモードで変わる（Unity のヒエラルキーと同じ感覚）:
      //   * エディタモード×Editor Camera のページ … **選択**。ビューに
      //     ギズモが出て移動 / 回転できる（もう一度クリックで解除）。ページ
      //     移動はダブルクリック、映像の確認は目アイコン（別ウィンドウ）。
      //   * それ以外（シミュレート中・他のカメラのページ）… 従来どおり
      //     そのカメラのページへ移動。
      // 数値での編集は Inspector のカメラ節、削除は右クリックか Inspector、
      // 追加は見出しの ＋。
      if (!isMe) {
        const canEditHere =
          owner && sceneData.mode === 'editor' && isEditorCam();
        if (canEditHere) {
          row.title = 'クリックで選択（ギズモで移動 / 回転）／' +
                      'ダブルクリックでこのカメラのページへ';
          row.onclick = () => selectCamera(c.index);
          row.ondblclick = () => { location.href = camPath(c.index); };
          const eye = document.createElement('span');
          eye.className = 'camEdit eye';
          eye.innerHTML = EYE_SVG;
          eye.title = 'このカメラの映像を別ウィンドウで表示' +
                      (busy ? '（いま別のブラウザが視聴中です）' : '');
          eye.onclick = (e) => {
            e.stopPropagation();
            openCamPopup(c.index);
          };
          row.appendChild(eye);
        } else {
          row.title = 'Switch to this camera';
          // Same tab: leaving this page also releases the viewer session, so
          // the camera we came from frees up immediately.
          row.onclick = () => { location.href = camPath(c.index); };
        }
      }
      el.appendChild(row);
    }
    // 見出し横の ＋（追加）。エディタモード×Editor Camera のページでだけ
    // 出す。削除は行の右クリックか、選択して Inspector の「選択カメラ」節から。
    const hdr = document.getElementById('camAddDel');
    const editing = owner && sceneData.mode === 'editor' && isEditorCam();
    hdr.hidden = !editing;
    if (!hdr.hidden) {
      const anyFree = sceneData.cameras.some((c) => c.active === false);
      const add = document.getElementById('camAdd');
      add.disabled = !anyFree;
      add.title = anyFree ? 'カメラを追加'
                          : 'カメラは上限です（' + sceneData.cameras.length +
                            ' - 起動引数 --max-cameras で変更）';
    }
  }

  // ---- プレハブ編集モード（Unity のプレハブモード）--------------------------
  // オブジェクトを右クリック →「プレハブを編集」で入る。サーバーが
  // prefabEdit = {index, name, parts:[...]} を返している間がその状態で、
  // ビューではそのオブジェクトの部品だけが選べ、Inspector は部品の一覧に
  // 変わる。◀ 戻る（edit.prefab.close）で通常へ。
  function prefabEdit() {
    return (sceneData && sceneData.prefabEdit) ? sceneData.prefabEdit : null;
  }
  function openPrefabEdit(index) { send('edit.prefab.open', { index: index }); }
  function closePrefabEdit() { send('edit.prefab.close'); }
  function selectPart(i) {
    const e = myEditorSel();
    send('select.part', { index: (e.kind === 'part' && e.index === i) ? -1 : i });
  }
  function selectedPart() {
    const pe = prefabEdit();
    const e = myEditorSel();
    if (!pe || e.kind !== 'part') return null;
    return (pe.parts || [])[e.index] || null;
  }
  function addPart() {
    const kind = document.getElementById('edPartKind').value;
    const args = { type: kind, size: { x: 0.3, y: 0.3, z: 0.3 } };
    if (kind === 'mesh') {
      const m = (sceneData.meshes || [])[0];
      if (m) args.mesh = m.name;
      args.size = { x: 1, y: 1, z: 1 };
    }
    // 選択中の部品があれば、その隣に（同じソケット・少し上）。
    const cur = selectedPart();
    if (cur) {
      args.socket = cur.socket || '';
      args.position = { x: cur.position.x, y: cur.position.y + 0.2, z: cur.position.z };
    }
    send('edit.part.add', args);
  }
  function applyPartField(key, value) {
    const e = myEditorSel();
    if (e.kind !== 'part') return;
    const patch = { part: e.index };
    patch[key] = value;
    send('edit.part.set', patch);
  }
  function applyPartVec(kind) {
    const e = myEditorSel();
    if (e.kind !== 'part') return;
    const pre = { position: 'edPP', rotation: 'edPR', size: 'edPS' }[kind];
    const v = {};
    for (const ax of ['X', 'Y', 'Z']) {
      v[ax.toLowerCase()] = parseFloat(document.getElementById(pre + ax).value) || 0;
    }
    const patch = { part: e.index };
    patch[kind] = v;
    send('edit.part.set', patch);
  }
  function removeSelectedPart() {
    const e = myEditorSel();
    if (e.kind !== 'part') return;
    send('edit.part.remove', { part: e.index });
  }
  function removePartAt(i) { send('edit.part.remove', { part: i }); }
  // オブジェクトの右クリックメニュー（階層一覧とビューで共通）。
  function objectMenuItems(index) {
    if (nodeBeamEdit()) return nodeBeamEditMenuItems();  // nodebeam.js
    const pe = prefabEdit();
    if (pe) {
      const part = selectedPart();
      return [
        { head: '🧩 ' + pe.name },
        part && { label: '🗑 部品「' + (part.name || '?') + '」を削除', danger: true,
                  onClick: removeSelectedPart },
        { label: '◀ プレハブの編集を終了', onClick: closePrefabEdit },
      ];
    }
    if (index === undefined || index === null || index < 0) return [];
    const o = (sceneData.objects || []).find((x) => x.index === index);
    if (!o) return [];
    const label = o.name ? o.name : ('#' + o.index);
    return [
      { head: label },
      o.nodebeam && { label: '🕸 構造を編集', hint: o.nodebeam,
                      onClick: () => openNodeBeamEdit(index) },
      o.nodebeam && { label: 'ノード＆ビーム構造を外す', hint: o.nodebeam,
                      onClick: () => send('edit.nodebeam.detach', { index: index }) },
      { label: '🧩 プレハブを編集', hint: o.prefab || '（新規作成）',
        onClick: () => openPrefabEdit(index) },
      o.prefab && { label: 'プレハブを外す', hint: o.prefab,
                    onClick: () => send('edit.prefab.detach', { index: index }) },
      { sep: true },
      { label: o.index === myCameraSelection() ? '選択を解除' : '選択',
        onClick: () => selectObject(index) },
      { label: '⧉ 複製', onClick: () => send('edit.duplicate', { index: index }) },
      { label: '⤓ 真下の面に置く', hint: 'End', onClick: () => dropSelection(index) },
      // AI の依頼文にこの物を @名前 で入れて 🤖 を開く（autogen.js）。
      typeof aiMentionObject === 'function' &&
        { label: '🤖 AI の依頼で名指し', onClick: () => aiMentionObject(index) },
      { sep: true },
      { label: '🗑 削除', hint: 'Delete', danger: true,
        onClick: () => send('edit.remove', { index: index }) },
    ];
  }
  // Delete / Backspace キー: 選んでいるものを消す（Unity のシーンビューと同じ）。
  // 対象は選択の種類で決める - プレハブ編集中は部品、ライト / カメラ / 地面 /
  // テレインを選んでいればそれ、無ければオブジェクト。地面・テレイン・カメラは
  // 右クリックの削除と同じく確認を挟む（関数側が confirm する）。
  // 呼び手（keydown）がエディタモード × エディタカメラのページに絞ってある。
  function deleteSelection() {
    if (nodeBeamEdit()) { removeSelectedNode(); return; }  // nodebeam.js
    if (prefabEdit()) { removeSelectedPart(); return; }
    const s = myEditorSel();
    if (s.kind === 'light') { removeLight(); return; }
    if (s.kind === 'camera') { removeCamera(); return; }
    if (s.kind === 'ground') { removeGround(); return; }
    if (s.kind === 'terrain') { removeTerrainFromScene(); return; }
    if (s.kind === 'water') { removeWater(); return; }
    if (s.kind === 'fluid') {
      // 箱を選んでいればその箱（最後の 1 つなら流体ごと）、全体なら流体ごと。
      const n = ((sceneData.fluid && sceneData.fluid.blocks) || []).length;
      if (s.sub >= 0 && n > 1) removeFluidBlock(); else removeFluid();
      return;
    }
    if (s.kind === 'canvas') { removeUiSelection(); return; }  // ui.js
    const index = myCameraSelection();
    if (index >= 0) send('edit.remove', { index: index });
  }
  let prefabListKey = '';
  function renderPrefabEditor() {
    const pe = prefabEdit();
    const editing = !!sceneData && sceneData.mode === 'editor' && isEditorCam();
    const on = !!pe && editing;
    document.getElementById('secPrefab').hidden = !on;
    const banner = document.getElementById('vhPrefab');
    banner.hidden = !on;
    // World 節と描画節は World タブにあるので、ここでは触らない
    // （secObj / secJoint は renderEditor が毎回決め直す）。
    if (!on) {
      prefabListKey = '';
      return;
    }
    // 通常の節は隠す（Unity のプレハブモードと同じく、中身だけを見せる）。
    document.getElementById('secObj').hidden = true;
    document.getElementById('secGround').hidden = true;
    document.getElementById('secTerrain').hidden = true;
    document.getElementById('secWater').hidden = true;
    document.getElementById('secFluid').hidden = true;
    document.getElementById('secUi').hidden = true;
    document.getElementById('secJoint').hidden = true;
    document.getElementById('secCable').hidden = true;
    document.getElementById('secAudioSrc').hidden = true;
    document.getElementById('secAddComp').hidden = true;
    document.getElementById('vhPrefabName').textContent =
      '🧩 ' + pe.name + '（' + (pe.objectName || ('#' + pe.index)) + '）';
    document.getElementById('edPrefabInfo').textContent =
      (pe.parts || []).length + ' 部品。ビューでクリックして選択、ギズモで移動 / 回転 / 拡縮。';

    const e = myEditorSel();
    const selIdx = e.kind === 'part' ? e.index : -1;
    const meshes = (sceneData.meshes || []).map((m) => m.name);
    const key = JSON.stringify(pe) + '@' + selIdx + '@' + meshes.join(',');
    const list = document.getElementById('edPartList');
    const propsEl = document.getElementById('edPartProps');
    if (key !== prefabListKey &&
        !(propsEl.contains(document.activeElement) && document.activeElement !== document.body)) {
      prefabListKey = key;
      const KI = { box: '📦', sphere: '⚪', cylinder: '🛞', mesh: '🧊' };
      list.innerHTML = (pe.parts || []).length
        ? pe.parts.map((p, i) =>
            '<div class="ndItem' + (i === selIdx ? ' sel' : '') + '" data-part="' + i +
            '"><span class="link" onclick="selectPart(' + i + ')">' +
            (KI[p.type] || '📦') + ' ' + ndEsc(p.name || (p.type + ' ' + i)) + '</span>' +
            '<span class="sub">' + [p.socket ? ndEsc(p.socket) : '',
                                    p.collide ? '当たり判定' : '',
                                    p.visible === false ? '非表示' : ''].filter(Boolean).join(' · ') +
            '</span>' +
            '<span class="x" title="部品を削除" onclick="removePartAt(' + i + ')">✕</span>' +
            '</div>').join('')
        : '<div class="edHint">部品がありません。「＋ 部品」で追加してください。</div>';
    }
    const part = selectedPart();
    propsEl.hidden = !part;
    if (!part) return;
    setField('edPartName', part.name || '');
    setField('edPartType', part.type);
    document.getElementById('edPartMeshRow').hidden = part.type !== 'mesh';
    document.getElementById('edPartAnimRow').hidden = part.type !== 'mesh';
    setField('edPartAnim', part.anim || '');
    const meshSel = document.getElementById('edPartMesh');
    if (meshSel !== document.activeElement) {
      let found = false;
      meshSel.innerHTML = meshes.map((m) => {
        if (m === part.mesh) found = true;
        return '<option value="' + ndEsc(m) + '"' + (m === part.mesh ? ' selected' : '') +
               '>' + ndEsc(m) + '</option>';
      }).join('') + (found ? '' : '<option value="' + ndEsc(part.mesh || '') +
                                  '" selected>' + (part.mesh ? '? ' + ndEsc(part.mesh)
                                                              : '(メッシュを選ぶ)') +
                                  '</option>');
    }
    const sockSel = document.getElementById('edPartSocket');
    if (sockSel !== document.activeElement) {
      let opts = '<option value=""' + (!part.socket ? ' selected' : '') + '>(車体に固定)</option>';
      let found = !part.socket;
      for (const wn of (pe.wheels || [])) {
        const v = 'wheel:' + wn;
        if (v === part.socket) found = true;
        opts += '<option value="' + ndEsc(v) + '"' + (v === part.socket ? ' selected' : '') +
                '>車輪 ' + ndEsc(wn) + '</option>';
      }
      if (!found) opts += '<option value="' + ndEsc(part.socket) + '" selected>? ' +
                          ndEsc(part.socket) + '</option>';
      sockSel.innerHTML = opts;
    }
    setField('edPPX', part.position.x.toFixed(3));
    setField('edPPY', part.position.y.toFixed(3));
    setField('edPPZ', part.position.z.toFixed(3));
    setField('edPRX', part.rotation.x.toFixed(1));
    setField('edPRY', part.rotation.y.toFixed(1));
    setField('edPRZ', part.rotation.z.toFixed(1));
    setField('edPSX', part.size.x.toFixed(3));
    setField('edPSY', part.size.y.toFixed(3));
    setField('edPSZ', part.size.z.toFixed(3));
    setField('edPartColor', part.color);
    // 当たり判定は車体に固定の箱 / 球だけ（他は欄を無効に）。
    const canCollide = !part.socket && (part.type === 'box' || part.type === 'sphere');
    setField('edPartCollide', !!part.collide);
    document.getElementById('edPartCollide').disabled = !canCollide;
    setField('edPartVisible', part.visible !== false);
  }

  function renderHierarchy() {
    if (!sceneData || !sceneData.objects) return;
    const all = sceneData.objects;
    // HTML に変換する前の表示名を検索する。未命名なら一覧と同じ「形 + 番号」。
    const KIND = { box: 'Box', sphere: 'Sphere', model: 'Model', none: 'Prefab' };
    const labelOf = o => o.name || ((KIND[o.shape] || 'Object') + ' ' + o.index);
    const matches = label => hierarchyKey(label).includes(objFilter);
    const rows = objFilter
      ? all.filter(o => String(o.index).includes(objFilter) || matches(labelOf(o)))
      : all;
    // 番号検索の対象は従来どおり物体。文字列なら同じ一覧のライトや UI も含める。
    const textSearch = objFilter !== '' && !/^\d+$/.test(objFilter);
    let hits = rows.length;
    const includeExtra = label => {
      if (!objFilter) return true;
      if (!matches(label)) return false;
      hits++;
      return true;
    };

    const mine = myCameraSelection();
    const colorOf = (i) => {
      const c = sceneData.cameras[i];
      return c ? c.color : '#888';
    };
    // Cap the DOM: 512+ rows rebuilt twice a second is wasteful, and a list
    // that long is unreadable anyway - filter to narrow it down.
    const shown = rows.slice(0, 200);
    let html = '';
    // Lights first: part of the scene like everything else. エディタモード中の
    // Editor Camera ページではクリックでエディタ選択（Inspector とギズモの
    // 対象）になる。The dot shows the light's colour; the sub line its
    // kind and intensity (lux for sun, lumens otherwise).
    if (sceneData.lights && (!objFilter || textSearch)) {
      const kindName = { sun: 'Sun', point: 'Point', spot: 'Spot' };
      const kindIcon = { sun: '☀', point: '💡', spot: '🔦' };
      const fmtI = (v) => v >= 1000 ? Math.round(v / 1000) + 'k' : Math.round(v);
      const canPick = owner && sceneData.mode === 'editor' && isEditorCam();
      const eSel = myEditorSel();
      for (const l of sceneData.lights) {
        const edSel = eSel.kind === 'light' && eSel.index === l.index;
        const name = l.name || ('Light ' + l.index);
        if (!includeExtra(name)) continue;
        const label = ndEsc(name);
        const unit = l.kind === 'sun' ? 'lx' : 'lm';
        html += '<div class="item' + (edSel ? ' edsel' : '') + '"' +
                (canPick
                  ? ' data-pick="light" data-light="' + l.index + '"' +
                    ' title="クリックで選択（位置・向き・色を編集）"'
                  : ' style="cursor:default"') +
                '><span class="dot" style="background:' + l.color + '"></span>' +
                '<span>' + (kindIcon[l.kind] || '💡') + ' ' + label + '</span>' +
                '<span class="sub">' + (kindName[l.kind] || l.kind) +
                (l.shadows ? '·影' : '') + ' · ' +
                fmtI(l.intensity) + ' ' + unit + '</span></div>';
      }
    }
    // 地面とテレイン: シーンに 1 つずつのオブジェクト（XML の <ground> /
    // <terrain>）。ライトと同じくエディタモード中の Editor Camera ページでは
    // クリックでエディタ選択（Inspector にその欄が出る）、右クリックで削除。
    // 削除した地面・外したテレインは行ごと出さない（足すのはアセットパネル）。
    if (!objFilter || textSearch) {
      const canPick = owner && sceneData.mode === 'editor' && isEditorCam();
      const eSel = myEditorSel();
      // 選んでいる間は丸をこのページのカメラの色にする（オブジェクトの行が
      // 選択中に掴んだカメラの色になるのと同じ見え方）。
      const myColor = colorOf(sceneData.camera);
      const row = (kind, icon, label, sub, title) => sceneItemRow({
        kind: kind, icon: icon, label: label, sub: sub, title: title,
        selected: eSel.kind === kind, canPick: canPick, color: myColor });
      const g = sceneData.ground;
      if (g && g.enabled !== false && includeExtra('Ground')) {
        html += row('ground', '▭', 'Ground', '±' + round2(g.size) + ' m',
                    'クリックで選択（床の広さ・テクスチャ・材質を編集）');
      }
      if (sceneData.hasTerrain && sceneData.terrain) {
        const cur = currentTerrain();
        const name = 'Terrain' + (cur.name ? ' ' + cur.name : '');
        if (includeExtra(name)) html += row('terrain', '⛰&#xFE0E;',
                    ndEsc(name) + (cur.dirty ? ' *' : ''),
                    cur.missing ? 'ファイルなし' : round2(sceneData.terrain.size) + ' m',
                    'クリックで選択（大きさ・起伏・表面を編集）');
      }
      // 水面と流体粒子（XML の <water> / <fluid>。シーンに 1 つずつ）。流体粒子は下に
      // 水の箱（<block>）の行を字下げで並べ、箱ごとに選んでギズモで動かせる。
      const w = sceneData.water;
      if (w && includeExtra('Water')) {
        html += row('water', '🌊', 'Water',
                    round2(w.sizeX * 2) + '×' + round2(w.sizeZ * 2) + ' m',
                    'クリックで選択（位置・広さ・波・見た目を編集）');
      }
      const f = sceneData.fluid;
      if (f) {
        const blocks = f.blocks || [];
        if (includeExtra('Fluid')) html += sceneItemRow({
          kind: 'fluid', icon: '💧', label: 'Fluid', sub: blocks.length + ' 箱',
          title: 'クリックで選択（粒子の設定。ギズモで全部の箱を動かす）',
          selected: eSel.kind === 'fluid' && !(eSel.sub >= 0), canPick: canPick,
          color: myColor });
        blocks.forEach((b, i) => {
          const label = 'Block ' + (i + 1);
          if (!includeExtra(label)) return;
          html += sceneItemRow({
            kind: 'fluidblock', icon: '▫', label,
            sub: round2(b.size.x * 2) + '×' + round2(b.size.y * 2) + '×' +
                 round2(b.size.z * 2) + ' m',
            title: 'クリックで選択（ギズモで移動 / 拡縮）', depth: 1,
            attrs: ' data-block="' + i + '"',
            selected: eSel.kind === 'fluid' && eSel.sub === i, canPick: canPick,
            color: myColor });
        });
      }
      // UI の Canvas と要素（XML の <canvas>。行は ui.js）。プレハブ編集中は選べない
      // （選べるのは部品だけ。サーバーの select.ui も捨てる）。
      html += uiHierarchyRows(canPick && !prefabEdit(), myColor, includeExtra);
    }
    document.getElementById('objCount').textContent = textSearch ? hits + ' 件' :
      rows.length + (rows.length !== all.length ? ' / ' + all.length : '');
    if (objFilter && !hits) html = '<div class="edHint">一致する項目がありません。</div>';
    for (const o of shown) {
      const isMine = o.index === mine;
      const dot = (o.heldBy >= 0)
        ? '<span class="dot" style="background:' + colorOf(o.heldBy) + '"></span>'
        : '<span class="dot"></span>';
      // イベントアセットが付いている物には ⚡（何本付いているかを title に）。
      const ev = (o.events && o.events.length)
        ? '<span class="ndFire" title="イベント: ' + ndEsc(o.events.join(', ')) +
          '">⚡' + o.events.length + '</span>' : '';
      // プレハブ付き（🧩）と車両（🚗）の目印。右クリックのメニュー用に
      // data-index も付ける（プレハブの編集の入口）。
      const tag = (o.vehicle ? '<span class="tag" title="車両">🚗</span>' : '') +
        (o.soft ? '<span class="tag" title="ソフトボディ">🫧</span>' : '') +
        (o.nodebeam ? '<span class="tag" title="ノード＆ビーム構造: ' + ndEsc(o.nodebeam) + '">🕸</span>' : '') +
        (o.prefab ? '<span class="tag" title="プレハブ: ' + ndEsc(o.prefab) + '">🧩</span>' : '');
      html += '<div class="item' + (isMine ? ' sel' : '') + '" data-index="' + o.index +
              '" data-pick="object">' + dot +
              '<span>' + ndEsc(labelOf(o)) + (o.fixed ? ' ⚓' : '') + tag + '</span>' + ev +
              '<span class="sub" title="重さ · 今の速さ（速さはシミュレート中だけ）">' + bodyStatText(o) + '</span></div>';
    }
    if (rows.length > shown.length) {
      html += '<div class="item" style="cursor:default;opacity:.5">… ' +
              (rows.length - shown.length) + ' more (use the filter)</div>';
    }
    // 中身が前回と同じなら DOM を触らない。毎回 innerHTML で作り直すと、
    // 押してから離すまでの間に行が差し替わったクリックが消え（「選択
    // されない」）、ホバーの表示もちらつく。エディタ中は中身がほぼ変わら
    // ないので、ほとんどのポーリングで何もしない。
    if (html !== objListHtml) {
      objListHtml = html;
      document.getElementById('objList').innerHTML = html;
    }
  }
  let objListHtml = null;  // 前回 #objList に入れた HTML（null = 次で必ず書く）

  // 階層一覧の「シーンの物」の行（地面・テレイン・UI の Canvas と要素）。r.kind は
  // data-pick と data-scene-item（クリックと右クリックの振り分け）。selected の行は
  // edsel で光らせ、丸をこのページのカメラの色（r.color）にする。canPick でない
  // ページではクリックできない見た目にする。r.attrs は行に足す属性の文字列、
  // r.depth は字下げの段（UI の要素の親子。0 / 省略 = 字下げなし）。
  function sceneItemRow(r) {
    const styles = [];
    if (!r.canPick) styles.push('cursor:default');
    if (r.depth) styles.push('--depth:' + r.depth);
    return '<div class="item' + (r.selected ? ' edsel' : '') + (r.depth ? ' depth' : '') +
      '" data-scene-item="' + r.kind + '"' + (r.attrs || '') +
      (r.canPick ? ' data-pick="' + r.kind + '" title="' + r.title + '"' : '') +
      (styles.length ? ' style="' + styles.join(';') + '"' : '') +
      '><span class="dot"' +
      (r.selected ? ' style="background:' + r.color + '"' : '') +
      '></span><span>' + r.icon + ' ' + r.label + '</span>' +
      '<span class="sub">' + r.sub + '</span></div>';
  }

  // 階層一覧の行の選択（ライト / 地面 / テレイン / オブジェクト）。行ごとの
  // onclick ではなく一覧で 1 つ受ける: マウスとペンは**押した瞬間**に選ぶ
  // （押してから離すまでの間に行が作り直されても取りこぼさない）。タッチは
  // 押しただけではスクロールの始まりか分からないので、タップ（click）で選ぶ。
  // 選んだ行はすぐ光らせ、送信が済んだら 500ms を待たずに /scene を取り直す。
  let objPickByDown = false;
  function pickHierarchyRow(row) {
    const kind = row.dataset.pick;
    const list = document.getElementById('objList');
    let on = true;  // false = もう一度押して解除
    if (kind === 'object') {
      const index = parseInt(row.dataset.index, 10);
      on = myCameraSelection() !== index;
      selectObject(index);
    } else if (kind === 'light') {
      const index = parseInt(row.dataset.light, 10);
      const s = myEditorSel();
      on = !(s.kind === 'light' && s.index === index);
      selectLight(index);
    } else if (kind === 'canvas') {
      on = pickUiRow(row);  // ui.js
    } else if (kind === 'fluidblock') {
      const block = parseInt(row.dataset.block, 10);
      const s = myEditorSel();
      on = !(s.kind === 'fluid' && s.sub === block);
      selectFluidBlock(block);
    } else if (kind === 'fluid') {
      const s = myEditorSel();
      on = !(s.kind === 'fluid' && !(s.sub >= 0));
      selectSceneItem('fluid', true);
    } else {
      on = myEditorSel().kind !== kind;
      selectSceneItem(kind, true);
    }
    // 先に見た目だけ変える（オブジェクト選択とエディタ選択は排他なので
    // 両方の印を消す）。サーバーの答えは次のポーリングで上書きされる -
    // キャッシュを捨てて、同じ HTML でも必ず書き直させる。
    for (const el of list.querySelectorAll('.item.sel, .item.edsel')) {
      el.classList.remove('sel', 'edsel');
    }
    for (const dot of list.querySelectorAll('[data-scene-item] .dot')) {
      dot.style.background = '';
    }
    if (on) {
      row.classList.add(kind === 'object' ? 'sel' : 'edsel');
      const dot = row.querySelector('.dot');
      if (dot && kind !== 'object' && kind !== 'light') {
        const me = sceneData && sceneData.cameras && sceneData.cameras[sceneData.camera];
        dot.style.background = me ? me.color : '';
      }
    }
    objListHtml = null;
    setTimeout(pollScene, 120);
  }
  document.getElementById('objList').addEventListener('pointerdown', (e) => {
    objPickByDown = false;
    if (e.button !== 0 || e.pointerType === 'touch') return;
    const row = e.target.closest ? e.target.closest('[data-pick]') : null;
    if (!row) return;
    objPickByDown = true;
    pickHierarchyRow(row);
  });
  document.getElementById('objList').addEventListener('click', (e) => {
    if (objPickByDown) { objPickByDown = false; return; }  // 押したときに選び済み
    const row = e.target.closest ? e.target.closest('[data-pick]') : null;
    if (row) pickHierarchyRow(row);
  });

  // 選択中のオブジェクトの設計値。サーバが選択ぶんだけ丸ごと送ってくれる
  // （objects[] は番号が飛ぶことがあるので、配列の位置では引けない）。
  function renderInspector() {
    const el = document.getElementById('inspector');
    const o = (sceneData && sceneData.selected) ? sceneData.selected : null;
    if (!o) {
      el.textContent = 'nothing selected';
      return;
    }
    const drawn = (o.shape === 'model'
      ? ('Model (' + ndEsc(o.mesh || '?') + ')')
      : (o.shape === 'sphere' ? 'Sphere'
         : (o.shape === 'none' ? 'Prefab (' + ndEsc(o.prefab || 'no geom') + ')' : 'Box'))) +
      ((o.soft && o.soft.enabled) ? ' · soft ' + (o.softParticles || 0) + 'p' : '');
    const size = (o.shape === 'box' || o.shape === 'none')
      ? [o.size.x, o.size.y, o.size.z].map((v) => v.toFixed(2)).join(' × ')
      : ('⌀ ' + o.size.x.toFixed(2));
    const px = (o.px !== undefined) ? o.px : o.position.x;
    const py = (o.py !== undefined) ? o.py : o.position.y;
    const pz = (o.pz !== undefined) ? o.pz : o.position.z;
    el.innerHTML =
      '<div><span class="k">object</span> #' + o.index +
      (o.name ? ' — ' + ndEsc(o.name) : '') + '</div>' +
      '<div><span class="k">drawn as</span> ' + drawn + '</div>' +
      '<div><span class="k">position</span> ' +
      px.toFixed(2) + ', ' + py.toFixed(2) + ', ' + pz.toFixed(2) + '</div>' +
      '<div><span class="k">size</span> ' + size + '</div>' +
      '<div><span class="k">mass</span> ' + o.mass.toFixed(3) + ' kg' +
      (o.fixed ? ' (fixed)' : '') + '</div>' +
      '<div><span class="k">collision</span> ' + ndEsc(o.collision) + '</div>';
  }

  // ---- Editor タブ ---------------------------------------------------------
  // サーバ（/scene）が唯一の正。ここでは「送る」と「映す」だけをやる。
  // 入力欄はポーリングのたびに上書きされるが、編集中の欄（フォーカスが
  // 当たっている欄）だけは触らない - でないと数字を打っている途中で
  // 消えてしまう。
  let jointPartner = -1;      // ジョイントの相手 B。-1 = 地面

  function setField(id, value) {
    const el = document.getElementById(id);
    if (!el || el === document.activeElement) return;
    if (el.type === 'checkbox') el.checked = !!value;
    else el.value = value;
  }
  function num(id, fallback) {
    const v = parseFloat(document.getElementById(id).value);
    return Number.isFinite(v) ? v : fallback;
  }
  // 欄の下限・上限（data-limit="<名前>" の欄の min、data-limit-max="<名前>" の
  // 欄の max）を /scene の limits から入れる。範囲の持ち主はサーバー
  // （ed::kRoughnessMin・terrain::kBrush* など）で、HTML に数字を写さない。
  // ポーリングのたびに欄ごとに比べ、値が違うときだけ書く（同じ値で属性を
  // 書き換えない）。
  function applyFieldLimits() {
    const limits = sceneData && sceneData.limits;
    if (!limits) return;
    for (const [sel, key, attr] of [['[data-limit]', 'limit', 'min'],
                                    ['[data-limit-max]', 'limitMax', 'max']]) {
      for (const el of document.querySelectorAll(sel)) {
        const v = limits[el.dataset[key]];
        if (!Number.isFinite(v)) continue;
        if (el[attr] !== String(v)) el[attr] = String(v);
      }
    }
  }
  // フォームの欄（input / select / textarea）にフォーカスがあるか。キーの
  // ショートカットは、欄に打っている間は効かせない。
  function focusInField() {
    const el = document.activeElement;
    return !!el && (el.tagName === 'INPUT' || el.tagName === 'SELECT' ||
                    el.tagName === 'TEXTAREA');
  }
  // このブラウザの localStorage に JSON で覚える / 読む。プライベートモード
  // 等で使えない・壊れた値のときは、覚えない / null（呼び手は既定のまま）。
  function storeJson(key, value) {
    try { localStorage.setItem(key, JSON.stringify(value)); }
    catch (e) { /* 覚えないだけ */ }
  }
  function loadStoredJson(key) {
    try { return JSON.parse(localStorage.getItem(key) || 'null'); }
    catch (e) { return null; }
  }
  // 欄の表（キー → 欄の id）から、数の入っている欄だけを {キー: 値} に集める
  // （空の欄のキーは入れない = 送ればサーバーの既定値）。
  function readFields(map) {
    const out = {};
    for (const key in map) {
      const v = num(map[key], NaN);
      if (Number.isFinite(v)) out[key] = v;
    }
    return out;
  }
  // storeJson で覚えた {キー: 値} のうち、数のものだけを欄の表の欄へ戻す。
  function restoreFields(storeKey, map) {
    fillFields(loadStoredJson(storeKey), map);
  }
  // {キー: 値}（null 可）のうち、数のものだけを欄の表の欄へ入れる（readFields の逆）。
  function fillFields(saved, map) {
    if (!saved) return;
    for (const key in map) {
      if (Number.isFinite(saved[key])) setField(map[key], saved[key]);
    }
  }
  const round2 = (v) => Math.round((v || 0) * 1000) / 1000;
  // 階層一覧の物の右の列: 重さと今の速さ。固定した物は動かないので「固定」だけ。
  // 速さはシミュレート中だけ出す（エディタでは物が止まっている）。
  // ノード＆ビーム構造は土台の剛体が固定なだけで構造は動くので、何も出さない。
  function bodyStatText(o) {
    if (o.nodebeam) return '';
    if (o.fixed) return '固定';
    if (typeof o.mass !== 'number') return '';
    const m = o.mass;
    const mass = (m >= 100 ? m.toFixed(0) : m >= 10 ? m.toFixed(1)
                  : m >= 0.1 ? m.toFixed(2) : m.toFixed(4)) + ' kg';
    return sceneData.mode === 'simulate'
      ? mass + ' · ' + (o.speed || 0).toFixed(2) + ' m/s' : mass;
  }
  // アセット名（イベント・計算式・プレハブ・テレイン）の正規化。サーバーの
  // 名前の規則（core/SafeName.h: 英数字と _ -、kSafeNameMaxLength 文字）と同じ。
  const ASSET_NAME_MAX = 64;
  function cleanAssetName(s) {
    return String(s).replace(/[^A-Za-z0-9_-]/g, '').slice(0, ASSET_NAME_MAX);
  }
  // 新規作成時に入力名を黙って削ったり、空になったまま終了したりしない。
  function validNewAssetName(name, win = window) {
    if (name === null) return false;
    if (name && name === cleanAssetName(name)) return true;
    uiAlert('名前は半角英数字と _ - を使って1～' + ASSET_NAME_MAX + '文字で入力してください。', {win});
    return false;
  }

  // モードが変わるなら筆はすぐ下ろす（次のポーリングで mode が変わるまで
  // 映像のクリックを取らない）。いまのモードのボタンでは道具を外さない。
  function setMode(mode) {
    send('mode', { mode: mode });
    if (sceneData && sceneData.mode !== mode) setBrushTool('none');
  }
  // 映像ヘッダーのトグルスイッチ: 今と反対のモードへ。
  function toggleMode() {
    if (!sceneData) return;
    setMode(sceneData.mode === 'editor' ? 'simulate' : 'editor');
  }

  // ---- ギズモ --------------------------------------------------------------
  // 見た目と当たり判定はサーバー側（3D の線として描かれる）。ここでやるのは
  // 設定を送ることと、掴んでいないときのカーソル位置を知らせることだけ。
  function applyGizmo(patch) {
    const g = (sceneData && sceneData.gizmo) || {};
    send('edit.gizmo', Object.assign({
      mode: g.mode || 'translate',
      space: g.space || 'world',
      snap: document.getElementById('gzSnap').checked,
      snapGrid: document.getElementById('gzSnapGrid').checked,
      moveStep: num('gzMoveStep', 0.25),
      rotateStep: num('gzRotStep', 15),
      scaleStep: num('gzScaleStep', 0.1),
      grid: document.getElementById('gzGrid').checked,
      gridStep: num('gzGridStep', 1),
      icons: document.getElementById('gzIcons').checked,
      jointLines: document.getElementById('gzJointLines').checked,
      centers: document.getElementById('gzCenters').checked,
      contacts: document.getElementById('gzContacts').checked,
      colliders: document.getElementById('gzColliders').checked
    }, patch || {}));
  }
  function setGizmoMode(mode) { applyGizmo({ mode: mode }); }
  // 選んでいる物を真下の面（ほかの物・地面・テレイン）に載せる。載せる物が無ければ -1。
  function droppable() {
    if (nodeBeamEdit() || prefabEdit() || myEditorSel().kind !== 'none') return -1;
    const sel = myCameraSelection();
    return sel === undefined || sel === null ? -1 : sel;
  }
  function dropSelection(index) {
    const i = index === undefined ? droppable() : index;
    if (i >= 0) send('edit.drop', { index: i });
  }
  function setGizmoSpace(space) { applyGizmo({ space: space }); }
  function toggleGizmoSpace() {
    const g = (sceneData && sceneData.gizmo) || {};
    setGizmoSpace(g.space === 'local' ? 'world' : 'local');
  }
  // ギズモ設定（スナップ・刻み）は普段は隠し、ツールバーの ⚙ で
  // Inspector に開く。Inspector を「選択しているオブジェクトの内容」だけに
  // しておくため。ブラウザ内の見た目の話なのでサーバーには送らない。
  let gizmoSettingsOpen = false;
  function toggleGizmoSettings() {
    gizmoSettingsOpen = !gizmoSettingsOpen;
    if (gizmoSettingsOpen) showTab('editor');  // 隠れたタブの中で開いても気づけない
    if (gizmoSettingsOpen) expandSettings(document.getElementById('secGizmo'), true);
    renderEditor();
  }

  // どのハンドルを掴めるかは押してみるまで分からない、では使いづらいので、
  // 選択中はカーソル位置を控えめな間隔で送ってサーバーに光らせてもらう。
  // ドラッグ中は drag が同じ情報を運ぶので送らない。ギズモはエディタカメラ
  // にしか出ないので、エディタ中に送るのもそのページだけ（シミュレート中のボタンは下）。
  // hoverNdc は映像の上の最後のポインタ位置（映像の外・ウィンドウを離れた
  // 間は null）で、テレインの筆（terrain-brush.js）も同じ値を読む。
  const HOVER_MS = 70;
  let hoverNdc = null;
  window.addEventListener('blur', () => { hoverNdc = null; });
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) hoverNdc = null;  // 裏のタブで送り続けない
  });
  // 位置を忘れて、ギズモのハイライトか筆の輪（筆を使っている間）を消す。
  function clearHover() {
    hoverNdc = null;
    if (brushToolActive()) sendBrushHover();
    else send('hover', NDC_OFFSCREEN);
  }
  // シミュレート中は、このページに押せる UI（ボタン）があれば（サーバーが /scene の
  // uiClickable で送る = そのカメラに出ている overlay の Canvas にボタンがある）、どのカメラの
  // ページからでもカーソルの位置を送る（サーバーがボタンの上の見た目にする）。同じ位置は送り直さないが、物を
  // 掴んだ後・モードの切替や Reset で見た目が消えた後のために、1 秒ごとには送り直す。
  const SIM_HOVER_RESEND_MS = 1000;
  let simHoverSent = null;  // { x, y, at }
  function sendSimHover() {
    if (!sceneData || !sceneData.uiClickable) { simHoverSent = null; return; }
    const at = hoverNdc || NDC_OFFSCREEN;
    const now = Date.now();
    const same = simHoverSent && simHoverSent.x === at.x && simHoverSent.y === at.y;
    if (same && now - simHoverSent.at < SIM_HOVER_RESEND_MS) return;
    simHoverSent = { x: at.x, y: at.y, at: now };
    send('hover', at);
  }
  setInterval(() => {
    if (!owner || grabbing || dragButton !== null) return;
    if (!sceneData) return;
    if (sceneData.mode !== 'editor') { sendSimHover(); return; }
    if (!isEditorCam()) return;
    // 筆の道具を選んでいる間はギズモを掴めないので光らせず、筆の輪を送る
    // （terrain-brush.js）。
    if (brushToolActive()) { if (hoverNdc) sendBrushHover(); return; }
    // ギズモが出ている対象（オブジェクト / ライト / カメラ / 部品 / 地面 /
    // テレイン）があるときだけ。
    const hasTarget = sceneData.selected ||
        (sceneData.editorSel && sceneData.editorSel.kind !== 'none');
    if (!hasTarget || !hoverNdc) return;
    send('hover', hoverNdc);
  }, HOVER_MS);

  // アセットパネルの mesh タイル（配列番号 → いまの一覧から名前を引く）。
  function addMeshAsset(i) {
    const m = ((sceneData && sceneData.meshes) || [])[i];
    if (m) addObject('model', m.name, false, splatPlacement(m.file));
  }
  // ガウシアンスプラッティング（.ply）か。サーバーは拡張子で見分ける
  // （splat::isSplatFileName）。
  function isSplatFile(file) { return /\.ply$/i.test(file || ''); }
  // スプラットを置くときの既定: 固定・当たり判定なし（スキャンした物 / 部屋は見た目
  // だけで置くのが普通。剛体にしたければ Inspector の「当たり判定」で凸包に）。
  // 回転 X 180° = 学習に使う COLMAP の座標（Y が下）を Y 上へ起こす。エンジン用に
  // Y 上で作った .ply は置いた後に回転 X を 0 に戻す。
  function splatPlacement(file) {
    return isSplatFile(file)
      ? { fixed: true, collision: 'none', rotation: { x: 180, y: 0, z: 0 } } : null;
  }
  // 大きさ・色は送らない = サーバーの既定（edit.add: 0.5 m、BodyDesc の色）で
  // 置き、置いた後に Inspector で決める。
  function addObject(shape, mesh, soft, extra) {
    const msg = Object.assign({ shape: shape, mass: 1.0 }, extra || {});
    // glTF モデルの配置（アセットパネルの mesh タイル）。size は当たり判定の
    // 大きさで、見た目の大きさは文書の <mesh scale> が決める。
    if (mesh) msg.mesh = mesh;
    // ソフトボディ（🫧 タイル）: 既定の格子設定で作る。数値は Inspector で。
    if (soft) msg.soft = { enabled: true };
    send('edit.add', msg);
  }

  // 最後に受けた /stats（Inspector の節が計測値を読む）。
  let lastStats = null;

  // 触った項目だけを送る（edit.set は部分更新）。全部まとめて送ると、
  // シミュレート中に質量だけ変えたつもりが「0.5 秒前に表示していた位置」へ
  // 物体を引き戻してしまう - 位置の欄はポーリングで更新されているため。
  function applyEdit(patch) {
    const sel = mySelectedDesc();
    if (!sel) return;
    send('edit.set', Object.assign({ index: sel.index }, patch));
  }
  function applyPos() {
    applyEdit({ position: { x: num('edPX', 0), y: num('edPY', 0),
                            z: num('edPZ', 0) } });
  }
  function applyRot() {
    applyEdit({ rotation: { x: num('edRX', 0), y: num('edRY', 0),
                            z: num('edRZ', 0) } });
  }
  function applySize() {
    const sel = mySelectedDesc();
    if (!sel) return;
    const sx = num('edSX', 0.5);
    // 球は直径ひとつ。X の欄だけを見て 3 成分に配る。
    applyEdit({ size: (sel.shape === 'box' || sel.shape === 'none')
      ? { x: sx, y: num('edSY', 0.5), z: num('edSZ', 0.5) }
      : { x: sx, y: sx, z: sx } });
  }
  function applyMass() { applyEdit({ mass: num('edMass', 1) }); }

  const stField = id => document.getElementById('st' + id);
  function strengthControls(st) {
    const grade = stField('Grade').value;
    const changed = grade ? !st ||
      (grade === 'custom' ? stField('Name').value.trim() : grade) !== st.grade ||
      stField('Load').value !== st.load || +stField('Yield').value !== st.yieldMPa ||
      (!stField('AreaRow').hidden && +stField('Area').value !== st.areaMM2) ||
      (!stField('ModRow').hidden && +stField('Mod').value !== st.modulusMM3) : !!st;
    const badge = stField('Badge');
    badge.textContent = changed ? '未適用' : st?.grade || '未設定';
    badge.classList.toggle('on', !!st && !changed);
    badge.classList.toggle('warn', changed);
    stField('Apply').disabled = !st && !grade;
    stField('Apply').textContent = st && !grade ? '材質・断面を解除' : '材質・断面を適用';
  }
  document.getElementById('strengthFields').addEventListener('input', () => {
    strengthControls(mySelectedDesc()?.strength);
  });
  function chooseGrade() {
    const preset = stField('Grade').selectedOptions[0].dataset.y;
    stField('Yield').value = preset || '';
    showSection(false);
  }
  function showSection(changed) {
    const grade = stField('Grade').value;
    const load = stField('Load').value;
    const torsion = load === 'torsion' || load === 'axialTorsion';
    stField('Params').hidden = !grade;
    stField('NameRow').hidden = grade !== 'custom';
    stField('AreaRow').hidden = !load.startsWith('axial');
    stField('ModRow').hidden = load === 'axial';
    const label = torsion ? '極断面係数 Zp' : '断面係数 Z';
    if (changed && stField('ModLabel').textContent !== label) stField('Mod').value = '';
    stField('ModLabel').textContent = label;
  }
  function applyStrength() {
    let grade = stField('Grade').value;
    if (!grade) return applyEdit({ strength: null });
    if (grade === 'custom') grade = stField('Name').value.trim();
    if (!grade || /[<>&"']/.test(grade) || new TextEncoder().encode(grade).length > 64) {
      stField('Name').setCustomValidity('材質名を64バイト以内で入力してください（記号 < > & " \' は使用不可）');
      stField('Name').reportValidity();
      stField('Name').setCustomValidity('');
      return;
    }
    for (const id of ['Yield', 'Area', 'Mod']) {
      const field = stField(id);
      if (!field.parentElement.hidden && !field.reportValidity()) return;
    }
    applyEdit({strength: {grade, load: stField('Load').value,
      yieldMPa: stField('Yield').valueAsNumber,
      areaMM2: stField('AreaRow').hidden ? 0 : stField('Area').valueAsNumber,
      modulusMM3: stField('ModRow').hidden ? 0 : stField('Mod').valueAsNumber}});
  }
  function renderStrength(sel, joints, editing) {
    const panel = document.getElementById('strengthPanel');
    const st = sel && sel.strength;
    const key = JSON.stringify([sel && sel.index, st, editing, sceneData.sceneFile]);
    // 適用前の入力をポーリングで消さない。
    if (panel.dataset.source !== key) {
      panel.dataset.source = key;
      const grade = st ? st.grade : '';
      const select = stField('Grade');
      select.value = Array.from(select.options).some(o => o.value === grade) ? grade : 'custom';
      stField('Name').value = select.value === 'custom' ? grade : '';
      stField('Yield').value = st ? st.yieldMPa : '';
      stField('Load').value = st ? st.load : 'axial';
      stField('Area').value = st && st.areaMM2 || '';
      stField('Mod').value = st && st.modulusMM3 || '';
      showSection(false);
    }
    document.getElementById('strengthFields').hidden = !editing || !owner;
    strengthControls(st);
    const lines = [];
    const readings = [];
    if (st) {
      const label = Array.from(stField('Load').options).find(o => o.value === st.load)?.textContent;
      lines.push(`適用中：${st.grade} · ${st.yieldMPa} MPa · ${label}`);
      if (!joints.length) lines.push('接続ジョイントなし');
      else if (editing) lines.push('シミュレート中に相当応力と安全率を表示');
      else for (const j of joints) {
        const r = j.a === sel.index ? j.strengthA : j.strengthB;
        const name = `#${j.index} ${j.name || ''}`;
        const card = document.createElement('div');
        card.className = 'stressResults';
        card.textContent = name;
        readings.push(card);
        if (!r) { card.append(j.broken ? ' · 切断' : ' · 計測不可'); continue; }
        const limit = r.equivalentMPa >= st.yieldMPa;
        const factor = r.equivalentMPa === 0 ? '—（荷重ゼロ）' : r.safetyFactor?.toPrecision(4) ?? '範囲外';
        for (const [title, value] of [['相当応力', `${r.equivalentMPa.toPrecision(4)} MPa`], ['安全率', factor]]) {
          const row = document.createElement('div'), number = document.createElement('b');
          number.textContent = value;
          row.append(title, number);
          card.append(row);
        }
        if (limit) {
          const warning = document.createElement('strong');
          warning.className = 'warn';
          warning.textContent = '降伏強さ以上です';
          card.append(warning);
        }
      }
    } else if (!editing) lines.push('編集モードで材質と断面を設定してください。');
    stField('Result').replaceChildren(lines.join('\n'), ...readings);
  }
  // メッシュ（glTF / スプラット）の当たり判定の形。none = 見た目だけ。
  function applyCollision() {
    applyEdit({ collision: document.getElementById('edCollision').value });
  }
  function applyFixed() {
    applyEdit({ fixed: document.getElementById('edFixed').checked });
  }
  function applyGrabbable() {
    applyEdit({ grabbable: document.getElementById('edGrabbable').checked });
  }
  // 物性（空欄 = -1 = シーン設定に従う）。
  function applySurface() {
    const opt = (id) => {
      const v = parseFloat(document.getElementById(id).value);
      return Number.isFinite(v) ? v : -1;
    };
    applyEdit({ surface: {
      friction: opt('edSurfFric'),
      restitution: opt('edSurfRest'),
      rolling: opt('edSurfRoll'),
      cohesion: Math.max(0, num('edSurfCoh', 0)),
      young: opt('edSurfYoung'),
      poisson: opt('edSurfPoisson')
    } });
  }
  // 定常荷重（ChLoad）。Core 専用: 値を入れるとサーバーが Core へ切り替える。
  function applyLoads() {
    applyEdit({
      force: { x: num('edFX', 0), y: num('edFY', 0), z: num('edFZ', 0) },
      torque: { x: num('edTX', 0), y: num('edTY', 0), z: num('edTZ', 0) }
    });
  }
  function applyLayer() {
    const nc = [];
    document.querySelectorAll('#edNoCollide input[type=checkbox]').forEach((cb) => {
      if (cb.checked) nc.push(parseInt(cb.value, 10));
    });
    applyEdit({ layer: parseInt(document.getElementById('edLayer').value, 10) || 0,
                nocollide: nc });
  }
  function applyBodyGravity() {
    applyEdit({ gravity: document.getElementById('edGravityOn').checked });
  }
  function applyVelocity() {
    applyEdit({
      velocity: { x: num('edVX', 0), y: num('edVY', 0), z: num('edVZ', 0) },
      angularVelocity: { x: num('edWX', 0), y: num('edWY', 0), z: num('edWZ', 0) }
    });
  }
  // 「当てないレイヤ」のチェック 8 個は最初の 1 回だけ作る。
  function ensureNoCollideBoxes() {
    const host = document.getElementById('edNoCollide');
    if (!host || host.children.length) return;
    let h = '';
    for (let i = 0; i < 8; i++) {
      h += '<label title="レイヤ ' + i + '"><input type="checkbox" value="' + i +
           '" onchange="applyLayer()">' + i + '</label>';
    }
    host.innerHTML = h;
  }
  function applyColor() {
    applyEdit({ color: document.getElementById('edColor').value });
  }
  // 材質（PBR）。送られたキーだけ変わるので、まとめて 1 回で送る。
  function applyMaterial() {
    applyEdit({ material: {
      roughness: num('edRough', 0.75),
      metallic: num('edMetal', 0),
      reflectance: num('edReflect', 0.5),
      clearcoat: num('edCoat', 0),
      emissive: num('edEmissive', 0)
    } });
  }
  function applyName() {
    applyEdit({ name: document.getElementById('edName').value });
  }

  function mySelectedDesc() {
    return (sceneData && sceneData.selected) ? sceneData.selected : null;
  }

  // ---- ライト / カメラ（エディタモード×Editor Camera 専用）-----------------
  // 選択はサーバー（EditorState）が持ち、/scene の editorSel・selectedLight・
  // selectedCamera で返ってくる。ビューのアイコンをクリックしても同じ選択に
  // なる（あちらは pick がサーバー側で判定）。
  function camPath(i) {
    return (sceneData && sceneData.paths && sceneData.paths[i])
      ? sceneData.paths[i] : ('/cam' + i + '/');
  }
  function myEditorSel() {
    return (sceneData && sceneData.editorSel)
      ? sceneData.editorSel : { kind: 'none', index: -1 };
  }
  // 地面 / テレイン（シーンに 1 つずつ）。toggle = 選んでいたら解除。
  // 流体粒子（kind = 'fluid'）は流体全体を選ぶ（箱を選ぶのは selectFluidBlock）。
  function selectSceneItem(kind, toggle) {
    const s = myEditorSel();
    const same = s.kind === kind && !(kind === 'fluid' && s.sub >= 0);
    send('select.' + kind, { index: (toggle && same) ? -1 : 0 });
  }
  // 流体粒子の水の箱を選ぶ（もう一度で解除）。
  function selectFluidBlock(block) {
    const s = myEditorSel();
    if (s.kind === 'fluid' && s.sub === block) send('select.fluid', { index: -1 });
    else send('select.fluid', { index: 0, block: block });
  }
  function selectTerrain() { selectSceneItem('terrain', false); }
  function selectLight(index) {
    const s = myEditorSel();
    send('select.light',
         { index: (s.kind === 'light' && s.index === index) ? -1 : index });
  }
  function selectCamera(index) {
    const s = myEditorSel();
    send('select.camera',
         { index: (s.kind === 'camera' && s.index === index) ? -1 : index });
  }

  function addLight(kind) { send('edit.light.add', { kind: kind }); }
  function applyLightEdit(patch) {
    const l = sceneData && sceneData.selectedLight;
    if (!l) return;
    send('edit.light.set', Object.assign({ index: l.index }, patch));
  }
  function applyLightName() {
    applyLightEdit({ name: document.getElementById('ltName').value });
  }
  function applyLightPos() {
    applyLightEdit({ position: { x: num('ltPX', 0), y: num('ltPY', 3),
                                 z: num('ltPZ', 0) } });
  }
  function applyLightRot() {
    applyLightEdit({ rotation: { x: num('ltRX', 0), y: num('ltRY', 0),
                                 z: num('ltRZ', 0) } });
  }
  function applyLightColor() {
    applyLightEdit({ color: document.getElementById('ltColor').value });
  }
  function applyLightIntensity() {
    applyLightEdit({ intensity: num('ltIntensity', 300000) });
  }
  function applyLightFalloff() {
    applyLightEdit({ falloff: num('ltFalloff', 25) });
  }
  function applyLightCone() {
    applyLightEdit({ spotInnerDeg: num('ltInner', 25),
                     spotOuterDeg: num('ltOuter', 35) });
  }
  function removeLightAt(index) { send('edit.light.remove', { index: index }); }
  function removeLight() {  // Inspector の 🗑・Delete キー（選択中のライト）
    const l = sceneData && sceneData.selectedLight;
    if (l) removeLightAt(l.index);
  }

  function applyCamEdit(patch) {
    const c = sceneData && sceneData.selectedCamera;
    if (!c) return;
    send('edit.camera.set', Object.assign({ index: c.index }, patch));
  }
  function applyCamPos() {
    applyCamEdit({ position: { x: num('cmPX', 0), y: num('cmPY', 2),
                               z: num('cmPZ', 0) } });
  }
  function applyCamRot() {
    applyCamEdit({ rotation: { x: num('cmRX', 0), y: num('cmRY', 0), z: 0 } });
  }
  async function removeCameraAt(index) {
    if (!(await uiConfirm(cameraName(index) + ' を一覧から削除します。よろしいですか？',
                          { title: 'カメラの削除', ok: '削除', danger: true }))) return;
    send('edit.camera.remove', { index: index });
  }
  function removeCamera() {  // Inspector の削除ボタン（選択中のカメラ）
    const c = sceneData && sceneData.selectedCamera;
    if (c) removeCameraAt(c.index);
  }
  function openCamPage() {
    const c = sceneData && sceneData.selectedCamera;
    if (c) location.href = camPath(c.index);
  }
  function previewCamera() {  // 選択カメラ節の 👁（一覧の 👁 と同じ）
    const c = sceneData && sceneData.selectedCamera;
    if (c) openCamPopup(c.index);
  }

  // ---- カメラのプレビュー（別ウィンドウ）------------------------------------
  // 編集中のカメラが何を映しているかは、そのカメラのページを小さく開くのが
  // 一番確実（映像はカメラごとに別の WebRTC 受け口があり、視聴は 1 カメラ
  // 1 ブラウザ）。?popup=1 のページはサイドバーとアセットパネルを畳んで
  // 映像だけにする。**シミュレートへ切り替えると閉じる** - 編集のための窓
  // なので、走らせる段になったら残さない。
  // 目のアイコン。👁 の絵文字はフォントによって出ない・灰色に沈むので、
  // インライン SVG で描く（currentColor なので色は .camEdit に従う）。
  const EYE_SVG =
    '<svg viewBox="0 0 24 24" width="14" height="14" fill="none" ' +
    'stroke="currentColor" stroke-width="2" stroke-linejoin="round" ' +
    'aria-label="preview">' +
    '<path d="M1.5 12S5.5 5 12 5s10.5 7 10.5 7-4 7-10.5 7S1.5 12 1.5 12z"/>' +
    '<circle cx="12" cy="12" r="3.2"/></svg>';
  const camPopups = new Map();   // カメラ番号 -> window（フォールバック経路）

  // 入口。アドレスバーの無い小窓 = Document Picture-in-Picture
  // (Chrome / Edge 116+) を優先し、無いブラウザは従来のポップアップへ。
  // 通常のポップアップ（window.open）からアドレスバーを消すことは
  // ブラウザの仕様上できない（なりすまし対策で URL 表示が強制される）。
  function openCamPopup(index) {
    if (window.documentPictureInPicture) {
      openCamPip(index);   // クリック（ユーザー操作）から呼ばれる前提
      return;
    }
    openCamWindow(index);
  }

  function openCamWindow(index) {
    const open = camPopups.get(index);
    if (open && !open.closed) { open.focus(); return; }
    const w = window.open(camPath(index) + '?popup=1', 'wizcam' + index,
                          'popup=yes,width=880,height=560');
    if (!w) {
      uiAlert('ポップアップがブロックされました。このサイトのポップアップを' +
              '許可してください。');
      return;
    }
    camPopups.set(index, w);
  }

  // ---- Document PiP（アドレスバー無し・常時前面）---------------------------
  // 小窓の中にページは開かず、**このページが** そのカメラの WHEP へ 2 本目の
  // 接続を張り、video 要素だけを PiP ウィンドウへ入れる。視聴セッションは
  // カメラごとに独立（トークンも別）なので、編集中のこのページの映像とは
  // 干渉しない。PiP はブラウザ全体で同時 1 窓なので、こちらも 1 台ぶんだけ
  // 持つ（別のカメラを開いたら前の窓を閉じて張り替える）。
  let pip = null;  // {win, index, token, pc, ping, retry}

  function closeCamPip() {
    if (!pip) return;
    const p = pip;
    pip = null;   // 先に外す: close() が pagehide を呼び戻すため
    clearInterval(p.ping);
    clearTimeout(p.retry);
    try { if (p.pc) p.pc.close(); } catch (e) { /* 既に閉じている */ }
    // 視聴セッションをすぐ返す（放置しても 6 秒の無応答で解放はされる）。
    try { navigator.sendBeacon(camPath(p.index) + 'viewer/leave', p.token); }
    catch (e) { /* ページごと閉じる途中 */ }
    try { if (!p.win.closed) p.win.close(); } catch (e) { /* 同上 */ }
  }

  async function openCamPip(index) {
    if (pip && pip.index === index && !pip.win.closed) return;  // もう出ている
    closeCamPip();
    let win;
    try {
      win = await documentPictureInPicture.requestWindow(
          { width: 640, height: 380 });
    } catch (e) {
      // ユーザー操作の判定切れなど。従来のポップアップへ落とす。
      openCamWindow(index);
      return;
    }
    const doc = win.document;
    const style = doc.createElement('style');
    style.textContent =
      'body{margin:0;background:#000;overflow:hidden;' +
      'font:12px system-ui,sans-serif;color:#cfd3da}' +
      'video{width:100vw;height:100vh;object-fit:contain;background:#000}' +
      '#st{position:fixed;left:8px;top:6px;text-shadow:0 1px 3px #000}';
    doc.head.appendChild(style);
    const v = doc.createElement('video');
    v.autoplay = true;
    v.muted = true;
    v.playsInline = true;
    const st = doc.createElement('div');
    st.id = 'st';
    st.textContent = cameraName(index) + ' - connecting…';
    doc.body.appendChild(v);
    doc.body.appendChild(st);

    const myToken = (crypto.randomUUID && crypto.randomUUID()) ||
        (Date.now() + '-' + Math.random().toString(16).slice(2));
    pip = { win: win, index: index, token: myToken, pc: null, ping: null,
            retry: null };
    // ✕ で閉じたら接続も畳む（開いた元のページが消えるときはブラウザが
    // PiP 窓ごと閉じる）。
    win.addEventListener('pagehide', () => {
      if (pip && pip.win === win) closeCamPip();
    });
    pipConnect(v, st);
  }

  // 2 本目の WHEP 接続。connectWebRTC と同じ握手だが、対象はカメラ index の
  // 受け口で、失敗はページ全体ではなくこの小窓の中だけの話にする。
  async function pipConnect(v, st) {
    const p = pip;
    if (!p || p.win.closed) return;
    const again = (msg, delayMs) => {   // 小窓が開いている限り静かに再試行
      st.textContent = cameraName(p.index) + ' - ' + msg;
      clearTimeout(p.retry);
      p.retry = setTimeout(() => pipConnect(v, st), delayMs);
    };
    try {
      const pc = new RTCPeerConnection();
      p.pc = pc;
      const tx = pc.addTransceiver('video', { direction: 'recvonly' });
      try {
        // 提示コーデックはサーバーの実際のエンコードに絞る（本体と同じ理由）。
        const caps = RTCRtpReceiver.getCapabilities('video');
        if (caps && tx.setCodecPreferences) {
          const want = 'video/' + (window.WIZ_CODEC || 'H264');
          let picked = caps.codecs.filter(
            (c) => c.mimeType.toUpperCase() === want.toUpperCase());
          const pm1 = picked.filter(
            (c) => (c.sdpFmtpLine || '').includes('packetization-mode=1'));
          if (pm1.length) picked = pm1;
          if (picked.length) tx.setCodecPreferences(picked);
        }
      } catch (e) { /* 古いブラウザ: 既定の並びのまま */ }
      pc.ontrack = (e) => {
        v.srcObject = e.streams[0];
        v.play().catch(() => {});
        st.textContent = '';
      };
      const offer = await pc.createOffer();
      await pc.setLocalDescription(offer);
      await new Promise((resolve) => {   // ICE は 2 秒で見切る（本体と同じ）
        if (pc.iceGatheringState === 'complete') return resolve();
        const done = () => {
          if (pc.iceGatheringState === 'complete') {
            clearTimeout(t);
            resolve();
          }
        };
        const t = setTimeout(resolve, 2000);
        pc.addEventListener('icegatheringstatechange', done);
      });
      if (!pip || pip !== p || p.win.closed) { pc.close(); return; }
      const resp = await fetch(camPath(p.index) + 'whep', {
        method: 'POST',
        headers: { 'Content-Type': 'application/sdp',
                   'X-Viewer-Token': p.token },
        body: pc.localDescription.sdp
      });
      if (resp.status === 409) {   // そのカメラは誰かが視聴中
        pc.close();
        return again('別のブラウザが視聴中です。再試行します…', 2000);
      }
      if (!resp.ok) {
        pc.close();
        return again('接続に失敗 (' + resp.status + ')。再試行します…', 3000);
      }
      const answer = await resp.text();
      await pc.setRemoteDescription({ type: 'answer', sdp: answer });
      // 視聴セッションの維持（本体と同じ 2 秒間隔。切れると 6 秒で解放）。
      clearInterval(p.ping);
      p.ping = setInterval(() => {
        fetch(camPath(p.index) + 'viewer/ping',
              { method: 'POST', body: p.token }).catch(() => {});
      }, 2000);
    } catch (e) {
      again('接続に失敗。再試行します…', 3000);
    }
  }

  function closeCamPopups() {
    closeCamPip();
    for (const w of camPopups.values()) {
      try { if (w && !w.closed) w.close(); } catch (e) { /* 既に閉じている */ }
    }
    camPopups.clear();
  }
  // 開いた元のページが消えるときも閉じる（残すとそのカメラの視聴権を
  // 握ったままになる）。
  window.addEventListener('pagehide', closeCamPopups);

  // 相手 B（ジョイントとケーブルの節の選択肢。-1 = 地面）。
  function setJointPartnerFrom(v) {
    const n = parseInt(v, 10);
    jointPartner = Number.isInteger(n) ? n : -1;
    renderEditor();
  }
  // 相手 B の選択肢（地面 + 選んでいる物以外の物）。中身が変わったときだけ組み直し、
  // 開いている（フォーカス中の）選択肢は触らない。
  let jointPartnerKey = '';
  function renderJointPartnerSelects(sel) {
    const objs = (sceneData.objects || []).filter((o) => !sel || o.index !== sel.index);
    if (!objs.some((o) => o.index === jointPartner)) jointPartner = -1;
    const name = (o) => ndEsc(o.name ? o.name : ((o.shape || 'object') + ' ' + o.index)) +
      ' (#' + o.index + ')';
    const key = JSON.stringify(objs.map((o) => [o.index, name(o)])) + '@' + jointPartner;
    for (const id of ['edJointBSel', 'cbPartnerSel']) {
      const el = document.getElementById(id);
      if (!el || el === document.activeElement) continue;
      if (el.dataset.key !== key) {
        el.dataset.key = key;
        el.innerHTML = '<option value="-1">地面（固定点）</option>' + objs.map((o) =>
          '<option value="' + o.index + '">' + name(o) + '</option>').join('');
      }
      el.value = String(jointPartner);
    }
  }
  // ジョイントの節を開いている物（「＋ コンポーネントを追加」→ 🔗 ジョイント。-1 = どれも）。
  // 関わるジョイントが無い物でも、この物を選んでいる間は節を出す。
  let jointFormFor = -1;
  // ケーブルの節を開いている物（「＋ コンポーネントを追加」→ 🧵 ケーブル。ジョイントと同じ扱い）。
  let cableFormFor = -1;
  function openCableComponent(index) {
    cableFormFor = index;
    renderEditor();
    const sec = document.getElementById('secCable');
    expandSettings(sec, true);
    if (sec) sec.scrollIntoView({ block: 'start', behavior: 'smooth' });
  }
  function openJointComponent(index) {
    jointFormFor = index;
    renderEditor();
    const sec = document.getElementById('secJoint');
    expandSettings(sec, true);
    if (sec) sec.scrollIntoView({ block: 'start', behavior: 'smooth' });
  }

  // ジョイント節の追加設定（可動範囲・モータ・ばね・破断・歯車比・ピッチ）。
  // 「作る」と一覧の ✎（既存のジョイントへ書き込む）で同じ値を使う。
  function jointFormValues() {
    return {
      kind: document.getElementById('edJointKind').value,
      limited: document.getElementById('jtLimited').checked,
      limitLo: num('jtLimitLo', -45),
      limitHi: num('jtLimitHi', 45),
      motor: document.getElementById('jtMotor').value,
      motorTarget: num('jtMotorTarget', 0),
      stiffness: num('jtStiff', 0),
      damping: num('jtDamp', 0),
      distance: num('jtDistance', 0),
      breakForce: num('jtBreak', 0),
      ratio: num('jtRatio', 1),
      epicyclic: document.getElementById('jtEpicyclic').checked,
      pitch: num('jtPitch', 0.01),
      rotStiffness: num('jtRotStiff', 0),
      rotDamping: num('jtRotDamp', 0)
    };
  }
  // 種類に合う行だけ見せる（hinge / slide にしかモータは付かない、など。
  // サーバー側も同じ規則で弾くが、出しておくと迷わせる）。
  function renderJointForm() {
    const kind = document.getElementById('edJointKind').value;
    const motor = document.getElementById('jtMotor').value;
    const show = (id, on) => { document.getElementById(id).hidden = !on; };
    const motorable = kind === 'revolute' || kind === 'prismatic';
    const limitable = (kind === 'revolute' || kind === 'prismatic' ||
                       kind === 'cylindrical' || kind === 'slideUniversal') &&
                      !(motorable && motor !== 'none');
    show('jtRowLimit', limitable);
    show('jtRowMotor', motorable);
    show('jtRowSpring', kind === 'spring' || motorable || kind === 'bushing');
    show('jtRowRot', kind === 'bushing');
    show('jtRowDistance', kind === 'distance' || kind === 'spring');
    show('jtRowBreak', kind !== 'spring' && kind !== 'bushing');
    show('jtRowRatio', kind === 'gear');
    show('jtRowPitch', kind === 'screw');
    show('edJointAxis', kind !== 'distance' && kind !== 'spring' && kind !== 'spherical' &&
                        kind !== 'fixed');
  }
  function createJoint() {
    const sel = mySelectedDesc();
    if (!sel) return;
    const axis = document.getElementById('edJointAxis').value;
    send('edit.joint.add', Object.assign(jointFormValues(), {
      a: sel.index,
      b: jointPartner,
      ax: axis === 'x' ? 1 : 0,
      ay: axis === 'y' ? 1 : 0,
      az: axis === 'z' ? 1 : 0
    }));
  }
  function removeJoint(index) { send('edit.joint.remove', { index: index }); }
  // 一覧の ✎: いまのフォームの値（種類も含む）をそのジョイントへ書き込む。
  // 端点と軸の位置はそのまま。
  function applyJointSettings(index) {
    send('edit.joint.set', Object.assign({ index: index }, jointFormValues()));
  }
  // 一覧の行をクリックしたら、そのジョイントの値をフォームへ読み込む
  // （見て・直して ✎、の流れ）。
  function loadJointToForm(index) {
    const j = (sceneData.joints || []).find((x) => x.index === index);
    if (!j) return;
    setField('edJointKind', j.kind);
    setField('jtLimited', j.limited);
    setField('jtLimitLo', j.limitLo);
    setField('jtLimitHi', j.limitHi);
    setField('jtMotor', j.motor || 'none');
    setField('jtMotorTarget', j.motorTarget);
    setField('jtStiff', j.stiffness);
    setField('jtDamp', j.damping);
    setField('jtDistance', j.distance);
    setField('jtBreak', j.breakForce);
    setField('jtRatio', j.ratio);
    setField('jtEpicyclic', !!j.epicyclic);
    setField('jtPitch', j.pitch);
    setField('jtRotStiff', j.rotStiffness || 0);
    setField('jtRotDamp', j.rotDamping || 0);
    renderJointForm();
  }

  // ---- ケーブル（FEA）------------------------------------------------------
  // A は選択中、B はジョイント節の「相手 B」（地面 = 固定点）。free なら B 側
  // を自由端（-2）にして垂らす。端の位置はサーバーが留め先の中心に決める。
  function createCable(free) {
    const sel = mySelectedDesc();
    if (!sel) return;
    send('edit.cable.add', {
      a: sel.index,
      b: free ? -2 : jointPartner,
      segments: Math.round(num('cbSegments', 16)),
      diameter: num('cbDiameter', 0.02),
      young: num('cbYoung', 1e7),
      density: num('cbDensity', 1000),
      damping: num('cbDamping', 0.01),
      collide: document.getElementById('cbCollide').checked
    });
  }
  function removeCable(index) { send('edit.cable.remove', { index: index }); }
  // ---- アセットの取込（アップロード）----------------------------------------
  // アセットパネルの「📥 アセットを取込」とパネルへのドロップ。ファイルの中身を
  // そのまま POST upload?name=… で送り、サーバー（scene/AssetUpload）が種類を見て
  // assets/ の下へ置く（モデル → models/、テクスチャ → textures/ …）。置いた後に
  // する事は種類ごと: モデルはこのシーンに置く（グローバルのタイルのダブルクリックと
  // 同じ placeLibraryMesh）、URDF などは今のシーンに足す（edit.import）、それ以外は
  // 一覧に出るだけ。同じ名前があれば上書きを聞く。1 ファイルずつ順に送る（モデルの
  // 配置の順を崩さない・大きなファイルを並べて送らない）。
  const UPLOAD_KIND_LABEL = {
    model: 'モデル', texture: 'テクスチャ', hdr: '環境光', audio: '音', font: 'フォント',
    robot: 'ロボット', scene: 'シーン', event: 'イベント', formula: '計算式',
    prefab: 'プレハブ', ui: 'UI', table: '表（CSV）'
  };
  let uploadBusy = false;
  function pickAssetFiles() {
    const input = document.getElementById('assetUpload');
    if (input) input.click();
  }
  async function uploadAssetFiles(fileList) {
    const files = Array.from(fileList || []);
    if (!files.length) return;
    if (!owner) { showAssetStatus('取込: まだ接続していません'); return; }
    if (uploadBusy) { showAssetStatus('取込: 前のアップロードが終わるまでお待ちください'); return; }
    uploadBusy = true;
    let done = 0;
    try {
      for (let i = 0; i < files.length; ++i) {
        const f = files[i];
        showAssetStatus('取込中 (' + (i + 1) + '/' + files.length + '): ' + f.name +
                        ' ' + (f.size / 1048576).toFixed(1) + ' MB');
        const r = await uploadOneAsset(f);
        if (r) { ++done; afterAssetUpload(r); }
      }
    } finally {
      uploadBusy = false;
    }
    if (files.length > 1) showAssetStatus('取込: ' + done + ' / ' + files.length + ' 件');
  }
  async function uploadOneAsset(file, overwrite) {
    let res, reply = {};
    try {
      res = await fetch('upload?name=' + encodeURIComponent(file.name) +
                        (overwrite ? '&overwrite=1' : ''), {
        method: 'POST',
        headers: { 'Content-Type': 'application/octet-stream' },
        body: file
      });
      reply = await res.json().catch(() => ({}));
    } catch (e) {
      showAssetStatus('取込できません: ' + file.name + '（送信に失敗しました）');
      return null;
    }
    if (res.status === 409 && reply.exists && !overwrite) {
      if (!(await uiConfirm('assets/' + reply.file + ' は既にあります。上書きしますか？\n' +
                            '（読み込み済みのモデル・画像は再起動まで前の中身のままです）',
                            { title: 'アセットの取込', ok: '上書き' }))) {
        showAssetStatus('取込: ' + file.name + ' は取り込みませんでした');
        return null;
      }
      return uploadOneAsset(file, true);
    }
    if (!res.ok || !reply.ok) {
      showAssetStatus('取込できません: ' + (reply.error || (file.name + '（HTTP ' + res.status + '）')));
      return null;
    }
    return reply;
  }
  function afterAssetUpload(r) {
    const label = UPLOAD_KIND_LABEL[r.kind] || r.kind;
    const where = 'assets/' + r.file;
    if (r.kind === 'model') {
      placeLibraryMesh(r.file);
      showAssetStatus('取込: ' + label + ' ' + where + ' を置きました');
    } else if (r.kind === 'robot') {
      send('edit.import', { file: r.file });  // 結果（体の数など）はサーバーのステータスに出る
      showAssetStatus('取込: ' + where + ' をシーンに足しています…');
    } else if (r.kind === 'scene') {
      showAssetStatus('取込: シーン「' + r.name + '」（ダブルクリックで読込）');
    } else if (LIB_DIR[r.kind]) {
      const hint = ['event', 'formula', 'nodebeam'].includes(r.kind)
        ? 'ダブルクリックで中身を見る ／ 右クリックでこのシーンで使う' : 'ダブルクリックでこのシーンで使う';
      showAssetStatus('取込: グローバルの' + label + '「' + r.name + '」（' + hint + '）');
    } else {
      showAssetStatus('取込: ' + label + ' ' + where);
    }
  }
  // パネルへのドラッグ & ドロップ。ファイルを運んでいる間だけ枠を光らせる
  // （タイルの並べ替えなど、ファイル以外のドラッグには反応しない）。
  (function () {
    const panel = document.getElementById('assets');
    if (!panel) return;
    const hasFiles = (e) => e.dataTransfer && Array.from(e.dataTransfer.types || []).includes('Files');
    let depth = 0;
    panel.addEventListener('dragenter', (e) => {
      if (!hasFiles(e)) return;
      e.preventDefault();
      ++depth;
      panel.classList.add('dropping');
    });
    panel.addEventListener('dragover', (e) => {
      if (!hasFiles(e)) return;
      e.preventDefault();
      e.dataTransfer.dropEffect = 'copy';
    });
    panel.addEventListener('dragleave', (e) => {
      if (!hasFiles(e)) return;
      if (--depth <= 0) { depth = 0; panel.classList.remove('dropping'); }
    });
    panel.addEventListener('drop', (e) => {
      if (!hasFiles(e)) return;
      e.preventDefault();
      depth = 0;
      panel.classList.remove('dropping');
      uploadAssetFiles(e.dataTransfer.files);
    });
  })();

  // シミュレート設定（World タブ）。物理レートはここでは送らない - Rate
  // セクション（rate コマンド）が受け持ち、サーバー側で保存値にも映る。
  function applySim() {
    send('edit.sim', {
      gravity: num('edGravity', -9.81),
      gravityX: num('edGravityX', 0),
      gravityZ: num('edGravityZ', 0),
      friction: num('edFriction', 0.6),
      restitution: num('edRestitution', 0),
      linearDamping: num('edLinDamp', 0.15),
      angularDamping: num('edAngDamp', 0.6),
      // 空気: チェックを外すと密度 0・気象条件も切る（= 空気抵抗なし）。
      airDensity: document.getElementById('edAir').checked ? num('edAirDensity', 1.225) : 0,
      airAtmosphere: document.getElementById('edAir').checked &&
        document.getElementById('edAirMode').value === 'atmosphere',
      airTemperature: num('edAirTemp', 15),
      airHumidity: num('edAirHum', 0),
      airPressure: num('edAirPres', 1013.25) * 100,  // 欄は hPa、サーバーは Pa
      airAltitude: num('edAirAlt', 0),
      wind: { x: num('edWindX', 0), y: num('edWindY', 0), z: num('edWindZ', 0) },
      airDrag: num('edAirDrag', 1),
      airLift: num('edAirLift', 1),
      airMagnus: num('edAirMagnus', 1),
      sleeping: document.getElementById('edSleeping').checked,
      integrator: document.getElementById('edIntegrator').value,
      solver: document.getElementById('edSolver').value,
      combine: document.getElementById('edCombine').value,
      contact: document.getElementById('edContact').value,
      young: num('edSmcYoung', 2e7),
      poisson: num('edSmcPoisson', 0.3),
      modal: Math.round(num('edModal', 0))
    });
  }
  // 空気抵抗の on / off。on は欄の密度（0 なら大気 1.225 kg/m³）、off は密度 0。
  function toggleAir() {
    const on = document.getElementById('edAir').checked;
    const d = document.getElementById('edAirDensity');
    if (on && !(parseFloat(d.value) > 0)) d.value = 1.225;
    document.getElementById('edAirRows').hidden = !on;
    applySim();
  }
  // 密度の決め方で見せる欄を切り替える（気象条件の欄は直接入力でも残す = 制御器の
  // air:temperature などの土台になるので、見えないだけで値は送る）。
  function showAirMode(mode) {
    document.getElementById('edRowAirDensity').hidden = mode === 'atmosphere';
    document.getElementById('edAirCond').hidden = mode !== 'atmosphere';
  }
  function applyCustomRate() {
    const hz = Math.round(num('hzCustom', 60));
    if (hz >= 10 && hz <= 240) send('rate', { hz: hz });
  }

  // ---- World（地面・環境光）--------------------------------------------
  // 触った欄も含めて節の値を丸ごと送る（部分更新はサーバー側が現在値へ
  // 重ねるので、こちらは見えている値をそのまま渡せばよい）。
  function applyGround() {
    send('edit.ground', {
      size: num('edGroundSize', 10),
      visual: num('edGroundVisual', 8),
      texture: document.getElementById('edGroundTex').value.trim(),
      tile: num('edGroundTile', 2),
      color: document.getElementById('edGroundColor').value,
      roughness: num('edGroundRough', 0.9),
      metallic: num('edGroundMetal', 0),
      pos: { x: num('edGPX', 0), y: num('edGPY', 0), z: num('edGPZ', 0) },
      rot: { x: num('edGRX', 0), y: num('edGRY', 0), z: num('edGRZ', 0) }
    });
  }
  // 地面を削除（見える地面も物理の床も外す。XML には enabled="false"）。
  async function removeGround() {
    if (!(await uiConfirm('地面を削除します（見える地面と物理の床が無くなります）。\n' +
                          'アセットパネルの Ground で戻せます。',
                          { title: '地面の削除', ok: '削除', danger: true }))) {
      return;
    }
    send('edit.ground', { enabled: false });
  }
  // アセットパネルの Ground タイル: 無ければ戻し（サーバーが選択にする）、
  // あれば選ぶ。
  function addGround() {
    const g = sceneData && sceneData.ground;
    if (g && g.enabled !== false) selectSceneItem('ground', false);
    else send('edit.ground', { enabled: true });
  }
  function applyEnvironment() {
    send('edit.environment', {
      hdr: document.getElementById('edEnvHdr').value.trim(),
      intensity: num('edEnvIntensity', 30000),
      skybox: document.getElementById('edEnvSkybox').checked,
      sky: document.getElementById('edEnvSky').value.trim(),
      skyIntensity: num('edEnvSkyIntensity', 0)
    });
  }
  // 描画設定（XML の <visual>）。欄の値をまとめて送る＝サーバー側は部分更新
  // なので、他の値を消さずに済む。
  function applyRender() {
    const pick = (id) => document.getElementById(id).value;
    const on = (id) => document.getElementById(id).checked;
    send('edit.render', {
      shadow: pick('rnShadow'),
      shadowMap: parseInt(pick('rnShadowMap'), 10),
      cascades: num('rnCascades', 1),
      contactShadows: on('rnContact'),
      msaa: parseInt(pick('rnMsaa'), 10),
      fxaa: on('rnFxaa'),
      taa: on('rnTaa'),
      ssao: on('rnSsao'),
      ssaoIntensity: num('rnSsaoI', 1),
      bloom: num('rnBloom', 0),
      ssr: on('rnSsr'),
      vignette: num('rnVignette', 0),
      dof: num('rnDof', 0),
      dofBlur: num('rnDofBlur', 1),
      aperture: num('rnAperture', 16),
      shutter: num('rnShutter', 125),
      sensitivity: num('rnIso', 100),
      tonemap: pick('rnTonemap'),
      contrast: num('rnContrast', 1),
      saturation: num('rnSaturation', 1),
      temperature: num('rnTemperature', 0),
      tint: num('rnTint', 0)
    });
  }
  // プリセットは名前だけ送る（中身の定義はサーバーが持つ = UI とずれない）。
  function applyRenderPreset(name) { send('edit.render', { preset: name }); }

  // ---- 水面と流体粒子（シーンに 1 つずつのオブジェクト。XML の <water> / <fluid>）---
  // Objects 一覧の「Water」「Fluid」行で選ぶと Inspector の secWater / secFluid 節が出る
  // （地面・テレインと同じ）。送るのは欄の値をまとめた部分更新（サーバーの
  // waterFromJson / fluidFromJson）。外すのは "present": false。
  function vec3Of(px, py, pz, fx, fy, fz) {
    return { x: num(px, fx), y: num(py, fy), z: num(pz, fz) };
  }
  function applyWater() {
    send('edit.water', {
      pos: vec3Of('wtPX', 'wtPY', 'wtPZ', 0, 0, 0),
      sizeX: num('wtSX', 10),
      sizeZ: num('wtSZ', 10),
      density: num('wtDensity', 1000),
      drag: num('wtDrag', 1),
      linearDrag: num('wtLin', 2),
      angularDrag: num('wtAng', 1),
      flow: vec3Of('wtFX', 'wtFY', 'wtFZ', 0, 0, 0),
      wave: num('wtWave', 0),
      period: num('wtPeriod', 4),
      heading: num('wtHeading', 0),
      wind: num('wtWind', 0),
      spread: num('wtSpread', 45),
      waves: num('wtWaves', 12),
      seed: num('wtSeed', 1),
      choppy: num('wtChoppy', 1),
      foam: num('wtFoam', 0.4),
      color: document.getElementById('wtColor').value,
      roughness: num('wtRough', 0.05),
      clarity: num('wtClarity', 4),
      ior: num('wtIor', 1.33),
      ripple: num('wtRipple', 0.5)
    });
  }
  async function removeWater() {
    if (!(await uiConfirm('水面を削除します（浮力・抗力が掛からなくなります）。\n' +
                          'アセットパネルの Water で戻せます。',
                          { title: '水面の削除', ok: '削除', danger: true }))) {
      return;
    }
    send('edit.water', { present: false });
  }
  // 選んでいる水の箱の番号（流体全体を選んでいれば -1）。
  function selectedFluidBlock() {
    const s = myEditorSel();
    const n = ((sceneData && sceneData.fluid && sceneData.fluid.blocks) || []).length;
    return (s.kind === 'fluid' && s.sub >= 0 && s.sub < n) ? s.sub : -1;
  }
  function applyFluid() {
    const f = sceneData && sceneData.fluid;
    // 箱は配列ごと送る（選んでいる箱だけ欄の値に差し替え、他はそのまま返す）。
    const blocks = (f && f.blocks ? f.blocks.slice() : []);
    const bi = selectedFluidBlock();
    if (bi >= 0) {
      blocks[bi] = {
        pos: vec3Of('flBPX', 'flBPY', 'flBPZ', 0, 0.5, 0),
        size: vec3Of('flBSX', 'flBSY', 'flBSZ', 0.2, 0.2, 0.2),
        velocity: vec3Of('flBVX', 'flBVY', 'flBVZ', 0, 0, 0)
      };
    }
    send('edit.fluid', {
      spacing: num('flSpacing', 0.04),
      density: num('flDensity', 1000),
      viscosity: num('flVisc', 0),
      pressure: num('flPressure', 0.01),
      max: num('flMax', 40000),
      surface: document.getElementById('flSurface').checked,
      clarity: num('flClarity', 0.3),
      ior: num('flIor', 1.33),
      color: document.getElementById('flColor').value,
      roughness: num('flRough', 0.15),
      blocks: blocks
    });
  }
  async function removeFluid() {
    if (!(await uiConfirm('流体粒子を削除します（水の箱も全部消えます）。\n' +
                          'アセットパネルの Fluid で戻せます。',
                          { title: '流体粒子の削除', ok: '削除', danger: true }))) {
      return;
    }
    send('edit.fluid', { present: false });
  }
  // 水の箱を足す（サーバーが選んでいる箱か最後の箱の写しを +X の隣に置き、選択にする）。
  function addFluidBlock() {
    const bi = selectedFluidBlock();
    send('edit.fluid', bi >= 0 ? { addBlock: true, from: bi } : { addBlock: true });
  }
  function removeFluidBlock(index) {
    const bi = (index === undefined) ? selectedFluidBlock() : index;
    if (bi < 0) return;
    send('edit.fluid', { removeBlock: bi });
  }
  // アセットパネルのタイル: 無ければ置き（サーバーが選択にする）、あれば選ぶ。
  function addWater() {
    if (sceneData && sceneData.water) selectSceneItem('water', false);
    else send('edit.water', {});
    showTab('editor');
  }
  function addFluid() {
    if (sceneData && sceneData.fluid) selectSceneItem('fluid', false);
    else send('edit.fluid', {});
    showTab('editor');
  }
  // /scene の water / fluid / fluidStatus を Inspector の欄へ（フォーカス中の欄は setField が
  // 触らない）。節の表示 / 非表示は renderEditor が選択で決める。
  let fluidBlockListKey = '';
  function renderFluidSection() {
    const w = sceneData.water, f = sceneData.fluid;
    if (w) {
      setField('wtPX', round2(w.pos.x)); setField('wtPY', round2(w.pos.y));
      setField('wtPZ', round2(w.pos.z));
      setField('wtSX', round2(w.sizeX)); setField('wtSZ', round2(w.sizeZ));
      setField('wtDensity', round2(w.density));
      setField('wtDrag', round2(w.drag));
      setField('wtLin', round2(w.linearDrag));
      setField('wtAng', round2(w.angularDrag));
      setField('wtFX', round2(w.flow.x)); setField('wtFY', round2(w.flow.y));
      setField('wtFZ', round2(w.flow.z));
      setField('wtWave', round2(w.wave));
      setField('wtPeriod', round2(w.period));
      setField('wtHeading', round2(w.heading));
      setField('wtWind', round2(w.wind));
      setField('wtSpread', round2(w.spread));
      setField('wtWaves', w.waves);
      setField('wtSeed', w.seed);
      setField('wtChoppy', round2(w.choppy));
      setField('wtFoam', round2(w.foam));
      setField('wtColor', w.color);
      setField('wtRough', round2(w.roughness));
      setField('wtClarity', round2(w.clarity));
      setField('wtIor', round2(w.ior));
      setField('wtRipple', round2(w.ripple));
    }
    if (f) {
      setField('flSpacing', f.spacing);
      setField('flDensity', round2(f.density));
      setField('flVisc', round2(f.viscosity));
      setField('flPressure', f.pressure);
      setField('flMax', f.max);
      setField('flSurface', f.surface !== false);
      setField('flClarity', round2(f.clarity));
      setField('flIor', round2(f.ior));
      setField('flColor', f.color);
      setField('flRough', round2(f.roughness));
      // 水の箱の一覧（クリックで選ぶ = ビューのギズモで動かせる。✕ で消す）。
      const blocks = f.blocks || [];
      const bi = selectedFluidBlock();
      const key = JSON.stringify(blocks) + '@' + bi;
      if (key !== fluidBlockListKey) {
        fluidBlockListKey = key;
        document.getElementById('flBlockList').innerHTML = blocks.length
          ? blocks.map((b, i) =>
              '<div class="ndItem' + (i === bi ? ' sel' : '') + '">' +
              '<span class="link" onclick="selectFluidBlock(' + i + ')">▫ Block ' + (i + 1) +
              '</span><span class="sub">' + round2(b.pos.x) + ', ' + round2(b.pos.y) + ', ' +
              round2(b.pos.z) + '</span>' +
              (blocks.length > 1
                ? '<span class="x" title="この箱を削除" onclick="removeFluidBlock(' + i +
                  ')">✕</span>' : '') +
              '</div>').join('')
          : '<div class="edHint">箱がありません（粒子は作られません）。「＋ 箱を足す」で置いてください。</div>';
      }
      document.getElementById('flBlockFields').hidden = bi < 0;
      if (bi >= 0) {
        const b = blocks[bi];
        setField('flBPX', round2(b.pos.x)); setField('flBPY', round2(b.pos.y));
        setField('flBPZ', round2(b.pos.z));
        setField('flBSX', round2(b.size.x)); setField('flBSY', round2(b.size.y));
        setField('flBSZ', round2(b.size.z));
        setField('flBVX', round2(b.velocity.x)); setField('flBVY', round2(b.velocity.y));
        setField('flBVZ', round2(b.velocity.z));
        document.getElementById('flBlockLabel').textContent = '水の箱 ' + (bi + 1);
      }
      const st = sceneData.fluidStatus || {};
      let line = '';
      if (st.particles > 0) {
        line = '粒子 ' + st.particles + ' 個で動いています' +
               (st.truncated ? '（上限で ' + st.requested + ' 個から打ち切り）' : '');
      } else if (st.error) {
        line = '作れませんでした: ' + st.error;
      } else if (!(sceneData.features && sceneData.features.fluid)) {
        line = 'このビルドには Chrono::Multicore が無いので粒子は作れません（-DWIZ_USE_MULTICORE=ON）';
      } else {
        line = 'シミュレート開始で粒子を作ります';
      }
      document.getElementById('flStatus').textContent = line;
    }
  }

  // 保存は今のシーンの名前（新規シーン・読込で決まる）へ。無題ならここで聞く。
  function cleanSceneName(s) {
    return String(s || '').trim().replace(/[^A-Za-z0-9_-]/g, '');
  }
  async function saveScene() {
    let name = (sceneData && sceneData.sceneFile) || '';
    if (!name) {
      const raw = await uiPrompt('シーンの名前（英数字と _ -）', 'my_scene', { title: 'シーンの保存' });
      if (raw === null) return;
      name = cleanSceneName(raw);
      if (!name) return;
      if (sceneFileExists(name) &&
          !(await uiConfirm('シーン「' + name + '」は既にあります。上書きしますか？',
                            { title: 'シーンの保存', ok: '上書き' }))) {
        return;
      }
    }
    send('edit.save', { name: name });
  }
  function sceneFileExists(name) {
    return ((sceneData && sceneData.files) || []).includes(name);
  }
  // 新規シーン: 名前を決めて空のシーンから始める（ファイルは 💾 保存で書く）。
  async function newScene() {
    const raw = await uiPrompt('新しいシーンの名前（英数字と _ -）。今のシーンは閉じます' +
                               '（保存していない変更は失われます）。', 'new_scene',
                               { title: '新規シーン' });
    if (raw === null) return;
    const name = cleanSceneName(raw);
    if (!name) {
      await uiAlert('名前は英数字と _ - で付けてください。');
      return;
    }
    if (sceneFileExists(name) &&
        !(await uiConfirm('シーン「' + name + '」は既にあります。このまま保存すると上書きします。続けますか？',
                          { title: '新規シーン', ok: '続ける' }))) {
      return;
    }
    discardTerrain();
    send('edit.new', { name: name });
  }
  // 読込はアセットパネルのタイルのダブルクリック（assetLoad）が受け持つ。
  // シーンの中身は MuJoCo 風の XML が正（assets/scenes/<名前>.xml）。保存
  // しなくても、いま組んでいる中身は /scene.xml で読める。
  function openSceneXml() { window.open('scene.xml', '_blank'); }

  // ---- シーン XML エディタ（モーダル）------------------------------------
  // /scene.xml のテキストをそのまま編集し、「✓ 適用」で edit.xml として
  // 送る。検証と適用はサーバー側（壊れた XML は適用されず、理由が status に
  // 出る）ので、ここは取得・送信・表示だけ。適用結果はモーダル右上に
  // status をミラーして見せる（送信は非同期でレスポンスに結果が無いため）。
  // 同じモーダルで UI の Canvas の中身（要素とアニメ、<ui name> の書式）も直す
  // （openUiXmlEditor。xmlEdCanvas = その Canvas の番号、-1 = シーン全体）。テキストは
  // /scene の ui.selected.xml（選んでいる Canvas の中身）、適用は edit.ui.xml。
  let xmlEdOpen = false;
  let xmlEdCanvas = -1;
  let xmlEdWaiting = false;  // UI の中身がまだ届いていない（選んだ直後。ポーリングで入れる）
  function toggleXmlEditor() { xmlEdOpen ? closeXmlEditor() : openXmlEditor(); }
  function openXmlEditor() { showXmlEditor(-1); }
  function openUiXmlEditor(canvas) { showXmlEditor(canvas); }
  function showXmlEditor(canvas) {
    xmlEdOpen = true;
    xmlEdCanvas = canvas;
    xmlEdWaiting = false;
    const ui = canvas >= 0;
    document.getElementById('xmTitle').textContent = ui ? 'UI の中身の XML' : 'シーン XML';
    document.getElementById('xmOpenTab').hidden = ui;
    document.getElementById('xmHintScene').hidden = ui;
    document.getElementById('xmHintUi').hidden = !ui;
    document.getElementById('xmStatus').textContent = '';
    document.getElementById('xmText').value = '';
    document.getElementById('xmlEd').hidden = false;
    reloadXml();
  }
  function closeXmlEditor() {
    xmlEdOpen = false;
    document.getElementById('xmlEd').hidden = true;
  }
  // 開くとき・↻ のとき。UI の中身は開いたときの Canvas（xmlEdCanvas）で読む: 選択が
  // 別の物に変わっていれば、その Canvas を選び直してから届くのを待つ。
  function reloadXml() {
    const box = document.getElementById('xmText');
    if (xmlEdCanvas >= 0) {
      const u = uiData();
      const sel = u ? u.selected : null;
      const selectedHere = sel && sel.canvas === xmlEdCanvas && sel.element < 0;
      if (!selectedHere) selectUi(xmlEdCanvas, -1);
      fillUiXml();
      return;
    }
    fetch('scene.xml')
      .then((r) => r.text())
      .then((t) => { box.value = t; })
      .catch(() => { box.value = ''; });
  }
  // UI の中身を欄へ入れる（選んでいる Canvas の中身 = サーバーが選択に付けて送る）。まだ
  // 届いていなければ次のポーリングで入れる（選んですぐ開くため）。Canvas が消えた・この
  // ページから選べない（選び直しが通らない）ときは、待たずに理由を出す。
  function fillUiXml() {
    const box = document.getElementById('xmText');
    const u = uiData();
    const sel = u ? u.selected : null;
    const alive = !!(u && (u.canvases || []).some((c) => c.index === xmlEdCanvas));
    const here = !!(sel && sel.canvas === xmlEdCanvas && sel.element < 0);
    const refusal = here ? '' : uiSelectRefusal();
    xmlEdWaiting = alive && !here && !refusal;
    if (alive && here) box.value = sel.xml || '';
    const status = !alive ? 'この Canvas はもうありません'
      : (refusal || (xmlEdWaiting ? '読み込み中...' : ''));
    document.getElementById('xmStatus').textContent = status;
  }
  function applyXml() {
    const text = document.getElementById('xmText').value;
    if (xmlEdCanvas >= 0) {
      send('edit.ui.xml', { canvas: xmlEdCanvas, text: text });
    } else {
      discardTerrain();
      send('edit.xml', { text: text });
    }
    document.getElementById('xmStatus').textContent = '適用中...';
  }

  const JOINT_LABEL = {
    revolute: 'ちょうつがい', spherical: 'ボール', fixed: '固定',
    prismatic: '直動', distance: '距離', universal: '自在継手',
    cylindrical: '円筒', planar: '平面', pointLine: '点‐線', pointPlane: '点‐面',
    gear: '歯車', screw: 'ねじ', spring: 'ばね', bushing: 'ブッシュ',
    slideUniversal: '直動 + 自在継手', spline: '曲線に沿う', rope: '縄（点列）'
  };
  // ビューに引く線と同じ色。どの線がどの行かを目で追えるようにする。
  const JOINT_COLOR = {
    revolute: '#ff8c26', spherical: '#f273d9', fixed: '#f2d933',
    prismatic: '#59e6e6', distance: '#99f266', universal: '#f24d4d',
    cylindrical: '#4d99f2', planar: '#b3b3f2', pointLine: '#f2f299',
    pointPlane: '#99f2f2', gear: '#d9d9d9', screw: '#bf8c59', spring: '#66f299',
    bushing: '#f29966', slideUniversal: '#a666f2', spline: '#66ccf2', rope: '#f2d98c'
  };

  // このページのカメラがエディタカメラか。違うページでは Inspector タブを
  // 隠す（シーンを書き換える操作はサーバー側でも同じ判定で弾かれる。
  // モード切替だけはどのページからでも可）。
  function isEditorCam() {
    if (!sceneData) return false;
    const e = (sceneData.editorCam !== undefined) ? sceneData.editorCam : 0;
    return sceneData.camera === e;
  }

  // カメラの表示名。エディタカメラは番号ではなく役割で呼ぶ（一覧・イベント・
  // ラベルの全部で同じ名前になるよう、ここ 1 か所で決める）。
  function cameraName(i) {
    const e = (sceneData && sceneData.editorCam !== undefined)
      ? sceneData.editorCam : 0;
    return i === e ? 'Editor Camera' : ('Camera ' + i);
  }

  function renderEditor() {
    if (!sceneData) return;
    const editing = sceneData.mode === 'editor';
    const editorHere = isEditorCam();

    document.getElementById('tabEditor').style.display =
      editorHere ? '' : 'none';
    if (!editorHere && !document.getElementById('paneEditor').hidden) {
      showTab('scene');  // 隠したタブを開いたままにしない
    }
    // シーン全体の設定（World・描画）は World タブにあるが、送るのは
    // edit.environment / edit.render / edit.event.* = エディタカメラの
    // ページ専用の操作（サーバーが他のページからのぶんを弾く）。押しても
    // 効かない欄は出さない - Inspector にあった頃と同じ見え方。
    document.getElementById('secView').hidden = !editorHere;
    document.getElementById('secWorld').hidden = !editorHere;
    document.getElementById('secRender').hidden = !editorHere;

    // モード切替はどのカメラのページからでもできる（サーバー側も同じ扱い）。
    // Editor Camera は「編集できる」カメラなだけで、モードを握ってはいない。
    // 切替は映像ヘッダーのトグルスイッチ 1 個だけ（aria-checked = シミュレート中）。
    const vMode = document.getElementById('vhMode');
    vMode.classList.toggle('sim', !editing);
    vMode.setAttribute('aria-checked', editing ? 'false' : 'true');
    vMode.disabled = !owner;
    document.getElementById('speedSel').disabled = !owner;
    let modeTitle;
    if (editing) {
      modeTitle ='いまはエディタ: クリックで設計した状態からシミュレートする';
    } else {
      modeTitle = 'いまはシミュレート: クリックでエディタへ戻る（物理を止めて' +
        '配置・設計する）';
      if (!editorHere) {
        const eCamIdx =
          (sceneData.editorCam !== undefined) ? sceneData.editorCam : 0;
        modeTitle += '\nEditor Camera = /cam' + eCamIdx + '/ のページへ移ります';
      }
    }
    vMode.title = modeTitle;

    // ヘッダーのシーンタイトル。保存名がまだ無いシーンは「(無題)」。
    // ブラウザのタイトル（タブ）にも同じ名前を出す: 「シーン名 - Charon」。
    const sceneTitle = sceneData.sceneFile || '(無題のシーン)';
    document.getElementById('vhTitle').textContent = sceneTitle;
    const docTitle = sceneTitle + ' - Charon';
    if (document.title !== docTitle) document.title = docTitle;

    // エディタ中は時間が進まないので、Play / Reset ボタンとタイムスタンプは
    // 使わない。無効化ではなく行ごと非表示にする。
    const playback = document.getElementById('playback');
    playback.hidden = false;
    playback.classList.toggle('editing', editing);  // 制御盤のボタンだけ残す
    document.getElementById('btnPlay').disabled = editing || !owner;

    // ギズモ。モード切替は映像左上のツールバー（Unity のシーンビューと同じ
    // 場所）。ギズモが出るページ = エディタモード中の Editor Camera でだけ
    // 表示し、現在のモードをボタンの点灯で示す。
    const bar = document.getElementById('gizmoBar');
    bar.hidden = !(editing && editorHere);
    bar.querySelectorAll('button').forEach((b) => { b.disabled = !owner; });
    // ライト / カメラを選んでいるあいだ、拡縮に意味は無い（サーバー側は
    // 移動として扱う）。ボタンも無効にして分かるようにしておく。
    // 水面と流体の箱は拡縮できる（水面は広さ、箱は大きさ）が、回転は持たない。
    {
      const eSel = myEditorSel();
      const fluidish = eSel.kind === 'water' || eSel.kind === 'fluid';
      const scalable = eSel.kind === 'none' || eSel.kind === 'water' ||
                       (eSel.kind === 'fluid' && eSel.sub >= 0);
      const scaleBtn = document.getElementById('gzScale');
      scaleBtn.disabled = !owner || !scalable;
      scaleBtn.title = !scalable
        ? 'この対象（ライト / カメラ / 地面 / テレイン / 流体全体）は拡縮できません' : '拡縮 (R)';
      const rotBtn = document.getElementById('gzRot');
      rotBtn.disabled = !owner || fluidish;
      document.getElementById('gzDrop').disabled = !owner || droppable() < 0;
      rotBtn.title = fluidish ? '水面と流体の箱は回転できません（軸に沿った箱）' : '回転 (E)';
    }
    const gz = sceneData.gizmo;
    if (gz) {
      document.getElementById('gzMove').classList
              .toggle('on', gz.mode === 'translate');
      document.getElementById('gzRot').classList
              .toggle('on', gz.mode === 'rotate');
      document.getElementById('gzScale').classList
              .toggle('on', gz.mode === 'scale');
      // World/Local は 1 個のトグルボタン。今の状態を表示し、押すと反対へ。
      document.getElementById('gzSpace').textContent =
        gz.space === 'local' ? '📦 Local' : '🌐 World';
      setField('gzSnap', gz.snap);
      setField('gzSnapGrid', gz.snapGrid);
      setField('gzMoveStep', gz.moveStep);
      setField('gzRotStep', gz.rotateStep);
      setField('gzScaleStep', gz.scaleStep);
      setField('gzGrid', gz.grid);
      setField('gzGridStep', gz.gridStep);
      setField('gzIcons', gz.icons !== false);
      setField('gzJointLines', gz.jointLines !== false);
      setField('gzCenters', gz.centers);
      setField('gzContacts', gz.contacts);
      setField('gzColliders', gz.colliders);
    }
    // 地面（secGround 節）と環境光（World 節）。入力欄は「フォーカス中は
    // 触らない」の既定どおり setField 経由で。
    if (sceneData.ground) {
      const g = sceneData.ground;
      setField('edGroundSize', round2(g.size));
      setField('edGroundVisual', round2(g.visual));
      setField('edGroundTex', g.texture);
      setField('edGroundTile', round2(g.tile));
      setField('edGroundColor', g.color);
      setField('edGroundRough', round2(g.roughness));
      setField('edGroundMetal', round2(g.metallic));
      const gp = g.pos || { x: 0, y: 0, z: 0 };
      const gr = g.rot || { x: 0, y: 0, z: 0 };
      setField('edGPX', round2(gp.x)); setField('edGPY', round2(gp.y)); setField('edGPZ', round2(gp.z));
      setField('edGRX', round2(gr.x)); setField('edGRY', round2(gr.y)); setField('edGRZ', round2(gr.z));
    }
    if (sceneData.environment) {
      setField('edEnvHdr', sceneData.environment.hdr);
      setField('edEnvIntensity', Math.round(sceneData.environment.intensity));
      setField('edEnvSkybox', sceneData.environment.skybox);
      setField('edEnvSky', sceneData.environment.sky || '');
      setField('edEnvSkyIntensity', Math.round(sceneData.environment.skyIntensity || 0));
    }
    // テレイン（secTerrain 節）。hasTerrain / terrain が無い古いサーバーでも落ちない。
    renderTerrainSection();
    renderTerrainBar();  // 筆のツールバー（terrain-brush.js）
    // 描画設定（<visual>）。select も setField で入る（フォーカス中の欄は
    // 触らない、は入力欄と同じ扱い）。
    if (sceneData.render) {
      const r = sceneData.render;
      setField('rnShadow', r.shadow);
      setField('rnShadowMap', String(r.shadowMap));
      setField('rnCascades', r.cascades);
      setField('rnContact', r.contactShadows);
      setField('rnMsaa', String(r.msaa));
      setField('rnFxaa', r.fxaa);
      setField('rnTaa', r.taa);
      setField('rnSsao', r.ssao);
      setField('rnSsaoI', round2(r.ssaoIntensity));
      setField('rnBloom', round2(r.bloom));
      setField('rnSsr', r.ssr);
      setField('rnVignette', round2(r.vignette));
      setField('rnDof', round2(r.dof));
      setField('rnDofBlur', round2(r.dofBlur));
      setField('rnAperture', round2(r.aperture));
      setField('rnShutter', round2(r.shutter));
      setField('rnIso', Math.round(r.sensitivity));
      setField('rnTonemap', r.tonemap);
      setField('rnContrast', round2(r.contrast));
      setField('rnSaturation', round2(r.saturation));
      setField('rnTemperature', round2(r.temperature));
      setField('rnTint', round2(r.tint));
    }
    // 水面と流体粒子（Inspector の secWater / secFluid 節）。
    renderFluidSection();
    // オーディオ（Inspector の secAudioSrc 節・World タブの secAudio 節。audio.js）。
    if (typeof renderAudioSections === 'function') renderAudioSections();
    // ギズモ設定の節はツールバーの ⚙ で開閉（エディタモード中だけ意味がある）。
    document.getElementById('gzSettings')
            .classList.toggle('on', gizmoSettingsOpen);
    document.getElementById('secGizmo').hidden =
      !(gizmoSettingsOpen && editing);
    // ノードエディタの開閉状態をツールバーの ⚡ に映す。
    document.getElementById('gzNodes').classList.toggle('on', nodeEdOpen);

    // 選択中のオブジェクト / ライト / カメラ。同時に立つのは 1 つだけ
    // （サーバー側で排他している）。Inspector は選んでいるものの内容だけを
    // 出すので、種類ごとに節を丸ごと入れ替える。
    const sel = mySelectedDesc();
    const lightSel = (editing && sceneData.selectedLight)
      ? sceneData.selectedLight : null;
    const camSel = (editing && sceneData.selectedCamera)
      ? sceneData.selectedCamera : null;
    // 地面 / テレイン（サーバーは無いものを選んでいたら none を返す）。
    const eKind = editing ? myEditorSel().kind : 'none';
    const groundSel = eKind === 'ground';
    const terrainSel = eKind === 'terrain';
    const uiSel = eKind === 'canvas';
    const waterSel = eKind === 'water' && !!sceneData.water;
    const fluidSel = eKind === 'fluid' && !!sceneData.fluid;
    document.getElementById('secObj').hidden =
      !!lightSel || !!camSel || groundSel || terrainSel || uiSel || waterSel || fluidSel;
    document.getElementById('secWater').hidden = !waterSel;
    document.getElementById('secFluid').hidden = !fluidSel;
    document.getElementById('secLight').hidden = !lightSel;
    document.getElementById('secCam').hidden = !camSel;
    document.getElementById('secGround').hidden = !groundSel;
    document.getElementById('secTerrain').hidden = !terrainSel;
    renderUiInspector(uiSel);  // secUi 節（ui-inspector.js）

    if (lightSel) {
      const K = { sun: '☀ Sun（平行光）', point: '💡 Point', spot: '🔦 Spot' };
      document.getElementById('ltKind').textContent =
        (K[lightSel.kind] || lightSel.kind) + ' — #' + lightSel.index +
        (lightSel.shadows ? ' ・影あり' : '');
      setField('ltName', lightSel.name || '');
      setField('ltPX', round2(lightSel.position.x));
      setField('ltPY', round2(lightSel.position.y));
      setField('ltPZ', round2(lightSel.position.z));
      setField('ltRX', round2(lightSel.rotation.x));
      setField('ltRY', round2(lightSel.rotation.y));
      setField('ltRZ', round2(lightSel.rotation.z));
      setField('ltColor', lightSel.color);
      setField('ltIntensity', Math.round(lightSel.intensity));
      setField('ltFalloff', round2(lightSel.falloff));
      setField('ltInner', round2(lightSel.spotInnerDeg));
      setField('ltOuter', round2(lightSel.spotOuterDeg));
      document.getElementById('ltIntLabel').textContent =
        lightSel.kind === 'sun' ? '強さ (lx)' : '強さ (lm)';
      // Sun に減衰は無く、Point に向きは無い。円錐は Spot だけ。
      document.getElementById('ltFalloffRow').hidden = lightSel.kind === 'sun';
      document.getElementById('ltRotRow').hidden = lightSel.kind === 'point';
      document.getElementById('ltConeRow').hidden = lightSel.kind !== 'spot';
    }
    if (camSel) {
      document.getElementById('cmLabel').textContent =
        cameraName(camSel.index) + ' — ' + camPath(camSel.index);
      setField('cmPX', round2(camSel.position.x));
      setField('cmPY', round2(camSel.position.y));
      setField('cmPZ', round2(camSel.position.z));
      setField('cmRX', round2(camSel.rotation.x));
      setField('cmRY', round2(camSel.rotation.y));
    }
    renderXrInspector(camSel);  // XR カメラの欄（xr.js）

    document.getElementById('edNoSel').hidden = !!sel;
    document.getElementById('edProps').hidden = !sel;
    document.getElementById('objectId').textContent = sel ? '#' + sel.index : '';
    document.getElementById('objectEventCount').textContent = (sel?.events || []).length;
    if (sel) {
      const sphere = sel.shape !== 'box' && sel.shape !== 'none';
      setField('edName', sel.name || '');
      // 位置は「置いた場所」ではなく今の実際の位置を出す（シミュレート中に
      // 見て分かるほうが役に立つ。編集すればその場所が新しい置き場所になる）。
      setField('edPX', round2(sel.px !== undefined ? sel.px : sel.position.x));
      setField('edPY', round2(sel.py !== undefined ? sel.py : sel.position.y));
      setField('edPZ', round2(sel.pz !== undefined ? sel.pz : sel.position.z));
      setField('edRX', round2(sel.rotation.x));
      setField('edRY', round2(sel.rotation.y));
      setField('edRZ', round2(sel.rotation.z));
      setField('edSX', round2(sel.size.x));
      setField('edSY', round2(sel.size.y));
      setField('edSZ', round2(sel.size.z));
      setField('edMass', round2(sel.mass));
      setField('edFixed', sel.fixed);
      setField('edGrabbable', sel.grabbable !== false);
      // 当たり判定の形はメッシュ（glTF / スプラット）だけが選べる。
      const meshShape = sel.shape === 'model';
      document.getElementById('edRowCollision').hidden = !meshShape;
      if (meshShape) setField('edCollision', sel.collision || 'model');
      setField('edColor', sel.color);
      // 物性・レイヤ・重力・初速。負 = シーン設定なので空欄で見せる。
      ensureNoCollideBoxes();
      const sf = sel.surface || {};
      const optField = (id, v) => setField(id, (v !== undefined && v >= 0) ? round2(v) : '');
      optField('edSurfFric', sf.friction);
      optField('edSurfRest', sf.restitution);
      optField('edSurfRoll', sf.rolling);
      setField('edSurfCoh', round2(sf.cohesion || 0));
      optField('edSurfYoung', sf.young);
      optField('edSurfPoisson', sf.poisson);
      // SMC の欄は接触モデルが smc のときだけ（NSC では無視される）。
      document.getElementById('edRowSmc').hidden =
        !(sceneData.sim && sceneData.sim.contact === 'smc');
      const fo = sel.force || { x: 0, y: 0, z: 0 };
      const tq = sel.torque || { x: 0, y: 0, z: 0 };
      setField('edFX', round2(fo.x)); setField('edFY', round2(fo.y)); setField('edFZ', round2(fo.z));
      setField('edTX', round2(tq.x)); setField('edTY', round2(tq.y)); setField('edTZ', round2(tq.z));
      setField('edLayer', String(sel.layer || 0));
      const nc = sel.nocollide || [];
      document.querySelectorAll('#edNoCollide input[type=checkbox]').forEach((cb) => {
        if (cb !== document.activeElement) cb.checked = nc.indexOf(parseInt(cb.value, 10)) >= 0;
      });
      setField('edGravityOn', sel.gravity !== false);
      const vel = sel.velocity || { x: 0, y: 0, z: 0 };
      const ang = sel.angularVelocity || { x: 0, y: 0, z: 0 };
      setField('edVX', round2(vel.x)); setField('edVY', round2(vel.y)); setField('edVZ', round2(vel.z));
      setField('edWX', round2(ang.x)); setField('edWY', round2(ang.y)); setField('edWZ', round2(ang.z));
      if (sel.material) {
        setField('edRough', round2(sel.material.roughness));
        setField('edMetal', round2(sel.material.metallic));
        setField('edReflect', round2(sel.material.reflectance));
        setField('edCoat', round2(sel.material.clearcoat));
        setField('edEmissive', round2(sel.material.emissive));
      }
      document.getElementById('edSizeLabel').textContent =
        sphere ? '直径' : 'スケール';
      document.getElementById('edSizeRow').title = sphere
        ? '直径 (m) — X の欄のみ有効' : '大きさ (m)。倍率ではなく実寸';
      document.getElementById('edSY').disabled = sphere;
      document.getElementById('edSZ').disabled = sphere;
    }

    // シミュレートへ戻したら、編集のための窓（カメラのプレビュー）は閉じる。
    if (!editing) closeCamPopups();

    // イベント節（Inspector と World タブの World 節）。オブジェクトと
    // World は「付いているアセット」、ライト / カメラはそれを対象にしている
    // ノードの一覧（付け先になれない）。
    renderEventAttachments('edWorldEvents', 'edWorldEventPick', worldEvents(), -1);
    if (sel) {
      renderEventAttachments('edObjEvents', 'edObjEventPick', sel.events || [],
                             sel.index);
    }
    renderVehicleSection(sel);
    renderSoftSection(sel);
    renderNodeBeamObject(sel);  // nodebeam.js（付いている構造の名前と「🕸 構造を編集」）
    renderPrefabEditor();
    renderNodeBeamEditor();     // nodebeam.js（構造編集モードの Inspector）
    if (lightSel) renderNodesFor('light', lightSel.index, 'edLightEvents');
    if (camSel) renderNodesFor('camera', camSel.index, 'edCamEvents');

    renderJointPartnerSelects(sel);

    // ジョイントはコンポーネント: 節は選んでいる物が関わるジョイントがあるか、「＋ コンポーネントを
    // 追加」→ 🔗 ジョイントで開いたときだけ出す。一覧はその選択が関わるものに絞る（どのジョイントにも
    // 地面でない体が必ずあるので、どれかを選べば必ず一覧に届く）。
    const joints = (sceneData.joints || []).filter(
      (j) => sel && (j.a === sel.index || j.b === sel.index));
    renderStrength(sel, joints, editing);
    solidView.update(sel, editing);
    document.getElementById('secJoint').hidden =
      !sel || (joints.length === 0 && jointFormFor !== sel.index);
    // コンポーネントの追加（オブジェクトを選んでいる間だけ。プレハブ / 構造の編集中は出さない）。
    document.getElementById('secAddComp').hidden = !sel || !!prefabEdit() || !!nodeBeamEdit();
    if (sel) renderJointForm();
    document.getElementById('edJointList').innerHTML = joints.length
      ? joints.map((j) => {
          const a = j.a < 0 ? '地面' : '#' + j.a;
          const b = j.b < 0 ? '地面' : '#' + j.b;
          // 付いている設定の要約（可動範囲・モータ・ばね・破断）と、
          // シミュレート中の計測値（反力・反トルク）。
          const tags = [];
          if (j.limited) tags.push('範囲 ' + round2(j.limitLo) + '…' + round2(j.limitHi));
          if (j.motor && j.motor !== 'none') tags.push('モータ ' + j.motor + ' ' + round2(j.motorTarget));
          if (j.stiffness) tags.push('k ' + round2(j.stiffness));
          if (j.rotStiffness) tags.push('回転 k ' + round2(j.rotStiffness));
          if (j.breakForce) tags.push('破断 ' + round2(j.breakForce) + ' N');
          let stat = '';
          if (j.broken) stat = ' <b class="warn">切断</b>';
          else if (!editing && j.force !== undefined) {
            stat = ' <span class="val">' + round2(j.force) + ' N / ' +
                   round2(j.torque) + ' N·m</span>';
          }
          return '<div class="jointItem" onclick="loadJointToForm(' + j.index + ')" ' +
            'title="クリックで値をフォームへ">' +
            '<span class="dot" style="background:' +
              (JOINT_COLOR[j.kind] || '#888') + '"></span>' +
            '<span>' + (JOINT_LABEL[j.kind] || j.kind) + ' ' + a + ' ↔ ' + b +
            (tags.length ? ' <small>(' + tags.join(', ') + ')</small>' : '') + stat +
            '</span>' +
            '<span class="x" title="フォームの設定をこのジョイントへ書き込む" ' +
            'onclick="event.stopPropagation();applyJointSettings(' + j.index + ')">✎</span>' +
            '<span class="x" title="削除" onclick="event.stopPropagation();removeJoint(' +
            j.index + ')">✕</span></div>';
        }).join('')
      : '<div class="edHint">このオブジェクトのジョイントはまだありません。下で相手 B と種類を選んで' +
        '「＋ 選択中と B を繋ぐ」。</div>';

    // ケーブル（FEA）もコンポーネント: 選択中が関わるケーブルがあるか、「＋ コンポーネントを追加」→
    // 🧵 ケーブルで開いたときだけ節を出す。一覧は選択中が関わるものだけ。シミュレート中は張力。
    const cables = (sceneData.cables || []).filter(
      (c) => sel && (c.a === sel.index || c.b === sel.index));
    document.getElementById('secCable').hidden =
      !sel || (cables.length === 0 && cableFormFor !== sel.index);
    document.getElementById('edCableList').innerHTML = cables.length
      ? cables.map((c) => {
          const end = (v) => v === -2 ? '自由端' : (v < 0 ? '固定点' : '#' + v);
          const stat = (!editing && c.tension !== undefined && c.tension > 0)
            ? ' <span class="val">' + round2(c.tension) + ' N</span>' : '';
          return '<div class="jointItem"><span class="dot" style="background:#d9bf73"></span>' +
            '<span>ケーブル ' + end(c.a) + ' ↔ ' + end(c.b) +
            ' <small>(' + c.segments + ' 分割, E ' + Number(c.young).toExponential(1) +
            ')</small>' + stat + '</span>' +
            '<span class="x" title="削除" onclick="event.stopPropagation();removeCable(' +
            c.index + ')">✕</span></div>';
        }).join('')
      : '<div class="edHint">このオブジェクトのケーブルはまだありません。下で相手 B を選んで' +
        '「＋ 選択中と B を繋ぐ」か「＋ 垂らす」。</div>';

    // シミュレート設定（World タブへ移設済み。全カメラで見える・変えられる）。
    const s = sceneData.sim;
    if (s) {
      setField('edGravity', round2(s.gravity));
      setField('edGravityX', round2(s.gravityX || 0));
      setField('edGravityZ', round2(s.gravityZ || 0));
      setField('edIntegrator', s.integrator || 'euler');
      setField('edSolver', s.solver || 'bb');
      setField('edCombine', s.combine || 'min');
      setField('edContact', s.contact || 'nsc');
      setField('edSmcYoung', s.young !== undefined ? s.young : 2e7);
      setField('edSmcPoisson', s.poisson !== undefined ? round2(s.poisson) : 0.3);
      setField('edModal', s.modal || 0);
      document.getElementById('edRowSmcDefaults').hidden = s.contact !== 'smc';
      // いまの系（バックエンド / 接触）と Core を要した理由。
      const eng = document.getElementById('edEngine');
      eng.textContent = sceneData.engineNote || (sceneData.engine || '-');
      // ビルドに無いモジュールの選択肢は選べなくする。
      const f = sceneData.features || {};
      const dis = (id, value, ok) => {
        const o = document.querySelector('#' + id + ' option[value=' + value + ']');
        if (o) o.disabled = !ok;
      };
      dis('edSolver', 'pardiso', !!f.pardiso);
      dis('edSolver', 'mumps', !!f.mumps);
      dis('edSolver', 'sparselu', f.directSolvers !== false);
      dis('edSolver', 'sparseqr', f.directSolvers !== false);
      const ml = document.getElementById('edModalList');
      const modal = sceneData.modal || [];
      ml.hidden = !(s.modal > 0);
      if (s.modal > 0) {
        ml.textContent = modal.length
          ? '固有振動数 (Hz): ' + modal.map((v) => round2(v)).join(', ')
          : (f.modal ? 'シミュレート開始時に計算します（Core）'
                     : 'このビルドには Chrono::Modal がありません');
      }
      setField('edFriction', round2(s.friction));
      setField('edRestitution', round2(s.restitution));
      setField('edLinDamp', round2(s.linearDamping));
      setField('edAngDamp', round2(s.angularDamping));
      {
        const airOn = (s.airDensity || 0) > 0 || !!s.airAtmosphere;
        setField('edAir', airOn);
        if ((s.airDensity || 0) > 0) setField('edAirDensity', round2(s.airDensity));
        const mode = s.airAtmosphere ? 'atmosphere' : 'direct';
        setField('edAirMode', mode);
        showAirMode(document.getElementById('edAirMode').value);
        setField('edAirTemp', round2(s.airTemperature !== undefined ? s.airTemperature : 15));
        setField('edAirHum', round2(s.airHumidity || 0));
        setField('edAirPres', round2((s.airPressure !== undefined ? s.airPressure : 101325) / 100));
        setField('edAirAlt', round2(s.airAltitude || 0));
        // いまの空気（サーバーが解いた値 = 気象条件から出した密度・スクリプトの上書き込み）。
        const a = sceneData.air;
        const info = document.getElementById('edAirInfo');
        if (a && airOn) {
          let t = '実際の密度 ' + a.density.toFixed(4) + ' kg/m³';
          if (a.fromConditions) {
            t += '（' + round2(a.temperature) + ' ℃・' + round2(a.humidity) + ' %・その場の気圧 ' +
              (a.localPressure / 100).toFixed(1) + ' hPa）';
          }
          if (a.scripted) t += ' ・制御器が上書き中';
          info.textContent = t;
        } else {
          info.textContent = '';
        }
        const w = s.wind || {};
        setField('edWindX', round2(w.x || 0));
        setField('edWindY', round2(w.y || 0));
        setField('edWindZ', round2(w.z || 0));
        setField('edAirDrag', round2(s.airDrag !== undefined ? s.airDrag : 1));
        setField('edAirLift', round2(s.airLift !== undefined ? s.airLift : 1));
        setField('edAirMagnus', round2(s.airMagnus !== undefined ? s.airMagnus : 1));
        document.getElementById('edAirRows').hidden = !airOn;
      }
      setField('edSleeping', s.sleeping);
      setField('hzCustom', s.hz);
    }

    // 💾 保存の行き先を見出しに（無題なら押したときに名前を聞く）。
    {
      const b = document.getElementById('asSave');
      if (b) {
        b.title = sceneData.sceneFile
          ? 'assets/scenes/' + sceneData.sceneFile + '.xml へ保存（上書き）'
          : '名前を付けて assets/scenes/ へ保存';
      }
    }
  }

  // ---- 下部アセットリスト ---------------------------------------------------
  // Unity の Project ビュー相当。プリミティブ（Box / 球）はクリックでカメラ
  // 正面に配置、保存済みシーンはダブルクリックで読込（現在の配置が置き換わる
  // ので confirm を挟む）。エディタモード中の Editor Camera ページ専用。
  let assetListKey = '';
  function renderAssets() {
    const panel = document.getElementById('assets');
    const show = !!sceneData && sceneData.mode === 'editor' && isEditorCam();
    panel.hidden = !show;
    document.getElementById('sceneActions').hidden = !show;
    if (!show) {
      assetListKey = '';
      panel.classList.remove('active');  // 隠れたパネルにホイールを渡さない
      cancelTerrainRename();             // 隠れた入力欄に名前を残さない
      return;
    }
    if (terrainRenameActive()) return;  // テレインの名前を打っている間は組み直さない
    const created = revealNewAsset();

    const files = sceneData.files || [];
    const meshes = sceneData.meshes || [];
    const events = eventAssets();
    const formulas = formulaAssets();
    const prefabs = (sceneData.prefabs && sceneData.prefabs.assets) || [];
    const lib = sceneData.library || {};
    const libFormulas = lib.formulas || [], libPrefabs = lib.prefabs || [];
    const libMeshes = lib.meshes || [];
    currentAsset();  // ndAsset を今ある一覧に合わせる（タイルの選択表示用）
    currentFormula();
    const BADGE = '<span class="asBadge">🌐</span>';
    // タイルの操作（置く・使う・開く）は**ダブルクリック**。シングルクリックは
    // タイルを選んで強調するだけ（パネルの上で何気なく押して物が増えないように）。
    // 呼び手は従来どおり onclick= で書き、ここで ondblclick= に直す（説明の
    // 「クリック」も「ダブルクリック」に。右クリックはそのまま）。
    const tile = (attrs, title, ico, name, kind, cls, scope) =>
      '<div class="asItem' + (cls ? ' ' + cls : '') + '" ' +
      (scope ? 'data-scope="' + scope + '" ' : '') +
      attrs.replace(/\bonclick=/g, 'ondblclick=') + ' title="' +
      ndEsc(title.replace(/(.?)クリック/g, (m, pre) =>
        (pre === '右' || pre === 'ル') ? m : pre + 'ダブルクリック')) +
      '"><span class="ico">' + ico + '</span><span class="name">' +
      name + '</span><span class="kind">' + kind + '</span>' +
      (scope ? '<span class="asScope">' + (scope === 'local' ? 'ローカル' : 'グローバル') + '</span>' : '') +
      '</div>';
    const uiTiles = uiAssetTiles(tile, BADGE);  // 宣言した UI と共用 UI（ui.js）
    const nbTiles = nodeBeamTiles(tile, BADGE);  // ノード＆ビーム構造（nodebeam.js）
    const key = files.join('|') + '@' + (sceneData.sceneFile || '') + '#' +
      meshes.map((m) => m.name + '=' + m.file).join('|') + '%' +
      events.map((e) => e.name + ':' + (e.nodes || []).length + ':' + (e.file || '') +
                        (e.dirty ? '*' : '')).join('|') + '!' + eventLibrary().join('|') +
      '&' + ndAsset + '$' +
      formulas.map((f) => f.name + ':' + (f.nodes || []).length + ':' + (f.file || '')).join('|') +
      '&' + ndFormula + ndKind + '^' +
      prefabs.map((p) => p.name + ':' + p.parts + ':' + (p.file || '')).join('|') + '~' +
      libFormulas.join('|') + '~' + libPrefabs.join('|') + '~' + libMeshes.join('|') + '~' +
      terrainTilesKey() + '~' + uiTiles.key + '~' + nbTiles.key + '~' + assetFolderKey();
    if (key === assetListKey) return;  // 変化が無ければ DOM を組み直さない
    assetListKey = key;

    // 3 つの区分に分けて並べる:
    //   🧱 作成       … 組み込み（プリミティブ・ライト・地面など。クリックで置く）
    //   📍 ローカル    … このシーンだけの物（中身がシーンの XML に入る）
    //   🌐 グローバル  … 全シーン共通の物（中身が assets/ のファイル。このシーンで
    //                    使っている物は濃く、まだ使っていない物は薄く出す）
    // 名前はサーバー側で英数字と _ - に正規化済み（シーン・イベント・計算式・
    // プレハブ）なので属性へ埋めてよい。メッシュとテレインは XML 由来なので
    // エスケープし、onclick へは配列番号か data 属性で渡す。

    // ---- 🧱 作成（組み込み）------------------------------------------------
    let create =
      tile('onclick="addObject(\'box\')"', 'クリックでカメラ正面に配置', '📦', 'Box', 'primitive') +
      tile('onclick="addObject(\'sphere\')"', 'クリックでカメラ正面に配置', '⚪', 'Sphere', 'primitive') +
      // ソフトボディ（質点ばね）。箱 / 球の格子で、置いた直後から柔らかい。
      tile('onclick="addObject(\'box\', null, true)"', '柔らかい箱を配置（粒子の格子 + ばね）',
           '🫧', 'Soft Box', 'soft body') +
      tile('onclick="addObject(\'sphere\', null, true)"', '柔らかい球を配置（粒子の格子 + ばね）',
           '🫧', 'Soft Ball', 'soft body') +
      // ライト。追加するとそのまま選択されるので、ギズモ / Inspector で調整できる。
      tile('onclick="addLight(\'point\')"', '点光源を追加（全方向に光る）', '💡', 'Point Light', 'light') +
      tile('onclick="addLight(\'spot\')"', 'スポットライトを追加（円錐に光る）', '🔦', 'Spot Light', 'light') +
      tile('onclick="addLight(\'sun\')"', '平行光を追加（太陽。位置は光に影響しない）',
           '☀&#xFE0E;', 'Sun', 'light') +
      // 地面とテレイン（シーンに 1 つずつのオブジェクト）。
      tile('onclick="addGround()"', '地面（y = 0 の床）。削除していれば戻し、あれば選択',
           '▭', 'Ground', 'ground') +
      tile('onclick="newTerrain()"', '新しいテレイン（平ら・既定の大きさ）を作ってシーンに置く。名前を聞きます',
           '⛰&#xFE0E;', 'Terrain', 'new terrain') +
      // 水面と流体粒子（シーンに 1 つずつのオブジェクト）。無ければ置き、あれば選ぶ。
      tile('onclick="addWater()"', '水面を置く（浮力・抗力・波）。あれば選択',
           '🌊', 'Water', 'water') +
      tile('onclick="addFluid()"', '流体粒子を置く（Chrono::Multicore が粒子で解く水）。あれば選択',
           '💧', 'Fluid', 'fluid') +
      // UI の Canvas（映像の上に重ねる。中の要素は一覧の右クリックか Inspector で足す）。
      tile('onclick="uiAddCanvas()"', 'UI の Canvas を追加（映像の上に重ねる）。要素は Inspector か右クリックで足します',
           '🖼&#xFE0E;', 'Canvas', 'ui') +
      tile('onclick="uiAddCanvas(\'world\')"', 'UI の板を空間に立てる（エディタカメラの注視点に、カメラの方を向けて）。' +
           '動かす・回すのはギズモ、要素は Inspector か右クリックで足します',
           '🖼&#xFE0E;', 'World Canvas', 'ui');

    // ---- 📍 ローカル（このシーンだけ）----------------------------------------
    let local = '';
    // シーンが宣言しているメッシュ（<asset><mesh/>）。クリックで配置。
    meshes.forEach((m, i) => {
      const splat = isSplatFile(m.file);
      local += tile('data-mesh="' + ndEsc(m.name) + '" onclick="addMeshAsset(' + i + ')"',
                    'クリックでカメラ正面に配置（' + m.file + '）' +
                    (splat ? '\nガウシアンスプラッティング: 固定・当たり判定なしで置きます' : ''),
                    splat ? '💠' : '🧊', ndEsc(m.name), 'mesh', '', 'local');
    });
    // イベントアセット（ノードで組むスクリプト）。クリックでノードエディタ、
    // 右クリックで付ける・グローバルにする・削除。
    const eventTile = (e) => {
      const cur = e.name === ndAsset;
      const global = !!e.file;
      return tile('data-event="' + e.name + '" onclick="openEventAsset(\'' + e.name + '\')"',
        'クリック: ノードエディタで開く（' + (e.nodes || []).length + ' ノード）' +
        (global ? '\nグローバル（' + e.file + '）' +
                  (e.dirty ? '・未保存（シーンの保存で書きます）' : '') : '') +
        ' ／ 右クリック: メニュー',
        '⚡&#xFE0E;' + (global ? BADGE : ''), ndEsc(e.name) + (e.dirty ? ' *' : ''),
        'event', cur ? 'sel' : '', global ? 'global' : 'local');
    };
    const formulaTile = (f) => {
      const cur = ndKind === 'formula' && f.name === ndFormula;
      const global = !!f.file;
      return tile('data-formula="' + f.name + '" onclick="openFormulaAsset(\'' + f.name + '\')"',
        'クリック: ノードエディタで開く（' + (f.nodes || []).length + ' ノード）' +
        (global ? '\nグローバル（' + f.file + '。編集はシーンの保存でファイルに書きます）' : '') +
        ' ／ 右クリック: メニュー',
        '🧮' + (global ? BADGE : ''), ndEsc(f.name),
        typeof isControllerFormula === 'function' && isControllerFormula(f.name)
          ? 'control' : 'formula', cur ? 'sel' : '', global ? 'global' : 'local');
    };
    const prefabTile = (p) => {
      const global = !!p.file;
      return tile('data-prefab="' + p.name + '" onclick="attachPrefabTile(this.dataset.prefab)"',
        p.parts + ' 部品' + (global ? '\nグローバル（' + p.file + '）' : '') +
        '\nクリック: 選択オブジェクトに付ける（未選択ならカメラ正面に置く） ／ 右クリック: メニュー',
        '🧩' + (global ? BADGE : ''), ndEsc(p.name), 'prefab', '', global ? 'global' : 'local');
    };
    // 同じタイルを「このシーン」と種類別の一覧で使う。ファイルと同名でも別々に表示する。
    const localByKind = {
      events: events.filter((a) => !a.file).map(eventTile).join(''),
      formulas: formulas.filter((a) => !a.file).map(formulaTile).join(''),
      prefabs: prefabs.filter((a) => !a.file).map(prefabTile).join(''),
      nodebeams: nbTiles.local,
      ui: uiTiles.local,
    };
    local += Object.values(localByKind).join('');

    // ---- 🌐 グローバル（全シーン共通 = assets/ のファイル）--------------------------
    // 種類ごとに組み、フォルダの見え方（assetfolders.js）がそのフォルダのぶんを並べる
    // （assets/events を開けばイベント、assets/models/v6 を開けばそこのモデル）。
    // このシーンで使っているもの（参照）は濃く、使っていないものは薄く。
    const libTile = (attr, name, ico, kind) =>
      tile(attr + '="' + ndEsc(name) + '" onclick="previewAsset(this)"',
           'グローバル（このシーンではまだ使っていません）\n' +
           'クリック: 中身を見る ／ 右クリック: このシーンで使うなど',
           ico + BADGE, ndEsc(name), kind, 'lib', 'global');
    // kinds = 名前で引く種類（フォルダの名前）ごとの「名前 → タイル」の表。フォルダの見え方は、
    // そのフォルダ（サブフォルダも）にあるファイルの名前でここから引いて並べる。
    const pieces = { create, local, localByKind, tile, kinds: {} };
    let m = new Map();
    const usedEvents = new Set(events.map((e) => e.name));
    for (const e of events) if (e.file) m.set(e.name, eventTile(e));
    for (const n of eventLibrary()) if (!usedEvents.has(n)) m.set(n, libTile('data-evlib', n, '⚡&#xFE0E;', 'event'));
    pieces.kinds.events = m;
    m = new Map();
    const usedFormulas = new Set(formulas.map((f) => f.name));
    for (const f of formulas) if (f.file) m.set(f.name, formulaTile(f));
    for (const n of libFormulas) if (!usedFormulas.has(n)) m.set(n, libTile('data-flib', n, '🧮', 'formula'));
    pieces.kinds.formulas = m;
    m = new Map();
    const usedPrefabs = new Set(prefabs.map((p) => p.name));
    for (const p of prefabs) if (p.file) m.set(p.name, prefabTile(p));
    // まだ使っていないグローバルのプレハブ（階段 stairs・車 car など）は、このシーンで
    // 使ってから使っているタイルと同じ動き（付ける / 置く）。
    for (const n of libPrefabs) {
      if (usedPrefabs.has(n)) continue;
      m.set(n, tile('data-plib="' + ndEsc(n) + '" onclick="useLibraryPrefab(this.dataset.plib)"',
        'グローバル（assets/prefabs/ の ' + n + '.xml）。このシーンではまだ使っていません\n' +
        'クリック: このシーンで使い、選択オブジェクトに付ける（未選択ならカメラ正面に置く） ／ 右クリック: メニュー',
        '🧩' + BADGE, ndEsc(n), 'prefab', 'lib', 'global'));
    }
    pieces.kinds.prefabs = m;
    pieces.kinds.nodebeams = nbTiles.byName;
    pieces.kinds.ui = uiTiles.byName;
    pieces.kinds.terrains = terrainTileMap();  // ⛰ assets/terrains/**.terrain（terrain-files.js）
    // シーンの一覧は assets/scenes のファイル名そのまま（手で置いたファイルは
    // 正規化されていない）なので、JS の文字列へは埋めず data 属性から読む。
    m = new Map();
    for (const f of files) {
      m.set(f, tile('data-scenefile="' + ndEsc(f) +
                '" ondblclick="assetLoad(this.dataset.scenefile)"', 'ダブルクリックで読込',
                '🗂&#xFE0E;', ndEsc(f), 'scene', f === sceneData.sceneFile ? 'sel' : ''));
    }
    pieces.kinds.scenes = m;
    // assets/ のモデル（.glb / .gltf と、ガウシアンスプラッティングの .ply）。このシーンが
    // まだ宣言していないものは薄く（ダブルクリックでこのシーンに宣言して置く）、宣言して
    // いるものは濃く（ダブルクリックで置く）。ドラッグで別のフォルダへ移せる（data-apath）。
    const declared = new Set(meshes.map((m) => m.file));
    pieces.modelTile = (f) => {
      const base = f.split('/').pop().replace(/\.(glb|gltf|ply)$/i, '');
      const splat = isSplatFile(f);
      const used = declared.has(f);
      return tile('data-mlib="' + ndEsc(f) + '" data-apath="' + ndEsc(f) + '" draggable="true"' +
                  ' onclick="placeLibraryMesh(this.dataset.mlib)"',
                  'assets/' + f + (used ? '（このシーンで宣言済み）' : '') +
                  '\nクリック: ' + (used ? 'カメラ正面に配置' : 'このシーンに宣言してカメラ正面に配置') +
                  (splat ? '\nガウシアンスプラッティング: 固定・当たり判定なしで置きます' : '') +
                  '\nドラッグ: 別のフォルダへ移す',
                  (splat ? '💠' : '🧊') + BADGE, ndEsc(base), 'model', used ? '' : 'lib', 'global');
    };

    // 左のフォルダの木と、右の中身（今のフォルダのぶん）は assetfolders.js が組む。
    const html = assetFolderHtml(pieces);
    document.getElementById('assetList').innerHTML = html;
    if (created) highlightNewAsset(created);
    assetTools.sync();
  }
  // プレハブのタイルのダブルクリック: 選択中のオブジェクトがあればそれに付ける（右クリックの
  // 「＋ 選択オブジェクトに付ける」と同じ edit.prefab.attach）、無ければプレハブだけの物
  // （geom の無い固定のボディ）としてカメラ正面に置く（placePrefab）。
  function attachPrefabTile(name) {
    const sel = sceneData && sceneData.selected;
    if (!sel) { placePrefab(name); return; }
    send('edit.prefab.attach', { index: sel.index, name: name });
  }
  // プレハブだけの物をカメラ正面の地面に置く（一番低い部品が地面に着く高さはサーバーが決める）。
  function placePrefab(name) { return send('edit.add', { prefab: name }); }
  // まだ使っていないグローバルのプレハブ: このシーンで使ってから付ける / 置く。読み込みが
  // 先に届くよう、送り終えてから送る（fetch は並行に飛ぶので逆順に着くことがある）。
  async function useLibraryPrefab(name) {
    await send('edit.lib.import', { kind: 'prefab', name: name });
    attachPrefabTile(name);
  }
  // シングルクリックはタイルを選んで強調するだけ（操作はダブルクリック）。
  document.getElementById('assetList').addEventListener('click', (e) => {
    const t = e.target.closest ? e.target.closest('.asItem') : null;
    if (!t) return;
    for (const o of document.querySelectorAll('#assetList .asItem.pick')) {
      if (o !== t) o.classList.remove('pick');
    }
    t.classList.add('pick');
    assetTools.sync();
  });
  async function assetLoad(name) {
    if (!(await uiConfirm('シーン「' + name + '」を読み込みます。現在の配置は置き換わります。',
                          { title: 'シーンの読込', ok: '読み込む' }))) {
      return;
    }
    discardTerrain();
    send('edit.load', { name: name });
  }

  // アセットパネルの右クリック。イベントアセットの作成・削除・付けるは
  // ここが入口（タイルの上か、何もない所か）。
  document.getElementById('assets').addEventListener('contextmenu', (e) => {
    if (!owner || !sceneData || sceneData.mode !== 'editor' || !isEditorCam()) {
      return;
    }
    const tile = e.target.closest ? e.target.closest('[data-event]') : null;
    const ftile = e.target.closest ? e.target.closest('[data-formula]') : null;
    const ptile = e.target.closest ? e.target.closest('[data-prefab]') : null;
    const ttile = e.target.closest ? e.target.closest('[data-terrain]') : null;
    const ltile = e.target.closest ? e.target.closest('[data-evlib], [data-flib], [data-plib], [data-ulib]') : null;
    const utile = e.target.closest ? e.target.closest('[data-uiasset]') : null;
    const mtile = e.target.closest ? e.target.closest('[data-mlib]') : null;
    const nbtile = e.target.closest ? e.target.closest('[data-nodebeam], [data-nblib]') : null;
    const sel = mySelectedDesc();
    if (nbtile) {
      showContextMenu(e, nodeBeamTileMenuItems(nbtile, sel));  // nodebeam.js
      return;
    }
    if (ltile) {
      const kind = ltile.dataset.evlib !== undefined ? 'event'
                 : ltile.dataset.flib !== undefined ? 'formula'
                 : ltile.dataset.ulib !== undefined ? 'ui' : 'prefab';
      const lname = ltile.dataset.evlib || ltile.dataset.flib || ltile.dataset.plib ||
                    ltile.dataset.ulib;
      showContextMenu(e, [
        { head: '🌐 ' + lname + '（グローバルの' + LIB_LABEL[kind] + '）' },
        kind === 'prefab' && { label: '📍 カメラ正面に置く', hint: 'このシーンで使い、プレハブだけの物として置く',
          onClick: async () => { await send('edit.lib.import', { kind: 'prefab', name: lname });
                                 placePrefab(lname); } },
        kind === 'prefab' && sel && { label: '＋ 選択オブジェクトに付ける', hint: '#' + sel.index,
          onClick: async () => { await send('edit.lib.import', { kind: 'prefab', name: lname });
                                 send('edit.prefab.attach', { index: sel.index, name: lname }); } },
        { label: 'このシーンで使う', hint: '参照として読み込む',
          onClick: () => importLibraryAsset(kind, lname) },
        { sep: true },
        { label: '🗑 グローバルから削除', danger: true,
          hint: 'ごみ箱へ（使っている他のシーンでは読めなくなります）',
          onClick: () => deleteLibraryAsset(kind, lname) },
      ]);
      return;
    }
    if (utile) {
      showContextMenu(e, uiAssetMenuItems(utile.dataset.uiasset));
      return;
    }
    if (mtile) {
      const file = mtile.dataset.mlib;
      showContextMenu(e, [
        { head: '🌐 ' + file },
        { label: 'カメラ正面に配置', hint: 'このシーンに宣言して置く',
          onClick: () => placeLibraryMesh(file) },
        { label: 'このシーンに宣言だけする', hint: 'ローカルのメッシュに並ぶ',
          onClick: () => send('edit.mesh.add', { file: file }) },
        ...assetFileMenuItems(file),  // assetfolders.js（名前の変更）
      ]);
      return;
    }
    if (ttile) {
      showContextMenu(e, terrainMenuItems(ttile.dataset.terrain));
      return;
    }
    if (ptile) {
      const pname = ptile.dataset.prefab;
      const pa = ((sceneData.prefabs && sceneData.prefabs.assets) || []).find((x) => x.name === pname);
      const pfile = (pa && pa.file) || '';
      showContextMenu(e, [
        { head: (pfile ? '🌐 ' : '🧩 ') + pname + (pfile ? '（グローバル）' : '') },
        ...libraryMenuItems('prefab', pname, pfile),
        { sep: true },
        { label: '📍 カメラ正面に置く', hint: 'プレハブだけの物（geom の無い固定のボディ）',
          onClick: () => placePrefab(pname) },
        { label: '＋ 選択オブジェクトに付ける', hint: sel ? ('#' + sel.index) : '未選択',
          disabled: !sel,
          onClick: () => send('edit.prefab.attach', { index: sel.index, name: pname }) },
        sel && { label: '🧩 付けて編集', hint: sel ? ('#' + sel.index) : '',
          onClick: () => { send('edit.prefab.attach', { index: sel.index, name: pname });
                           setTimeout(() => openPrefabEdit(sel.index), 150); } },
        { sep: true },
        { label: '🧩 新しい（空の）プレハブ…', onClick: newPrefabAsset },
        { label: pfile ? '🗑 このシーンから外す' : '🗑 このプレハブを削除', danger: true,
          hint: pfile ? 'グローバルのファイルは残ります' : '',
          onClick: async () => {
            if (await uiConfirm('プレハブ「' + pname + '」を' + (pfile ? 'このシーンから外します' : '削除します') +
                                '。付けてある物は元の見た目に戻ります。',
                                { title: 'プレハブ', ok: pfile ? '外す' : '削除', danger: true })) {
              send('edit.prefab.remove', { name: pname });
            } } },
      ]);
      return;
    }
    if (ftile) {
      const fname = ftile.dataset.formula;
      const fa = formulaAssets().find((x) => x.name === fname);
      const ffile = (fa && fa.file) || '';
      showContextMenu(e, [
        { head: (ffile ? '🌐 ' : '🧮 ') + fname + (ffile ? '（グローバル）' : '') },
        { label: 'ノードエディタで開く', onClick: () => openFormulaAsset(fname) },
        { label: '📝 数式で編集', hint: 'テキストで書き換える',
          onClick: () => openFormulaText(fname) },
        { sep: true },
        // 制御器（control.js）: シミュレート中に物理スレッドで回す。
        ...(typeof controlMenuItems === 'function' ? controlMenuItems(fname) : []),
        { sep: true },
        ...libraryMenuItems('formula', fname, ffile),
        { sep: true },
        { label: '🧮 新しい計算式…', onClick: newFormulaAsset },
        { label: ffile ? '🗑 このシーンから外す' : '🗑 この計算式を削除', danger: true,
          hint: ffile ? 'グローバルのファイルは残ります' : '',
          onClick: () => removeFormulaAsset(fname) },
      ]);
      return;
    }
    if (!tile) {
      showContextMenu(e, [
        { label: '✨ 新しいイベント（ローカル）…', hint: 'このシーン専用',
          onClick: () => newEventAsset(false) },
        { label: '✨ 新しいイベント（グローバル）…', hint: '全シーン共通',
          onClick: () => newEventAsset(true) },
        { label: '🧮 新しい計算式…', onClick: newFormulaAsset },
        { label: '🧩 新しい（空の）プレハブ…', onClick: newPrefabAsset },
        { label: '🕸 新しい（空の）ノード＆ビーム構造…', onClick: newNodeBeamAsset },
        { label: '⛰ 新しいテレイン…', onClick: newTerrain },
      ]);
      return;
    }
    const name = tile.dataset.event;
    const ea = eventAssets().find((x) => x.name === name);
    const shared = !!(ea && ea.file);
    showContextMenu(e, [
      { head: (shared ? '🌐 ' : '⚡ ') + name + (shared ? '（グローバル）' : '') },
      { label: 'ノードエディタで開く', onClick: () => openEventAsset(name) },
      shared
        ? { label: '📍 ローカルにする（このシーン専用）', hint: 'グローバルのファイルは残ります',
            onClick: () => send('edit.event.unshare', { name: name }) }
        : { label: '🌐 グローバルにする（全シーン共通）', hint: 'assets/events/' + name + '.xml',
            onClick: () => shareEventAsset(name) },
      { sep: true },
      { label: '＋ シーン全体に付ける', hint: 'World',
        onClick: () => attachEvent(name, -1) },
      { label: '＋ 選択オブジェクトに付ける',
        hint: sel ? ('#' + sel.index) : '未選択', disabled: !sel,
        onClick: () => attachEvent(name, 'sel') },
      { sep: true },
      { label: '✨ 新しいグローバルのイベント…', onClick: () => newEventAsset(true) },
      { label: '🗑 このシーンから削除', danger: true,
        hint: shared ? 'グローバルのファイルは残ります' : '',
        onClick: () => removeEventAsset(name) },
    ]);
  });

  // 階層一覧の行の右クリック: オブジェクト（プレハブを編集 / 外す / 選択 /
  // 削除）・ライト・地面 / テレイン。
  document.getElementById('objList').addEventListener('contextmenu', (e) => {
    if (!owner || !sceneData || sceneData.mode !== 'editor' || !isEditorCam()) return;
    const item = e.target.closest ? e.target.closest('[data-scene-item]') : null;
    if (item) {
      showContextMenu(e, item.dataset.sceneItem === 'canvas'
        ? uiRowMenuItems(item)  // ui.js
        : sceneItemMenuItems(item.dataset.sceneItem, item));
      return;
    }
    const lrow = e.target.closest ? e.target.closest('[data-light]') : null;
    if (lrow) {
      showContextMenu(e, lightMenuItems(parseInt(lrow.dataset.light, 10)));
      return;
    }
    const row = e.target.closest ? e.target.closest('[data-index]') : null;
    if (!row) return;
    showContextMenu(e, objectMenuItems(parseInt(row.dataset.index, 10)));
  });
  // カメラ一覧の行の右クリック: 選択 / ページへ移動 / 映像 / 削除。
  // エディタモード×Editor Camera のページだけ（削除はシーンの書き換えなので
  // サーバーも他のページからのぶんを弾く）。エディタカメラ自身は消せない。
  document.getElementById('camList').addEventListener('contextmenu', (e) => {
    if (!owner || !sceneData || sceneData.mode !== 'editor' || !isEditorCam()) return;
    const row = e.target.closest ? e.target.closest('[data-cam]') : null;
    if (!row) return;
    const index = parseInt(row.dataset.cam, 10);
    const isEditor = index === sceneData.camera;  // このページ = エディタカメラ
    const eSel = myEditorSel();
    const selected = eSel.kind === 'camera' && eSel.index === index;
    showContextMenu(e, [
      { head: '🎥 ' + cameraName(index) },
      isEditor ? null : { label: selected ? '選択を解除' : '選択',
                          onClick: () => selectCamera(index) },
      isEditor ? null : { label: 'このカメラのページへ',
                          onClick: () => { location.href = camPath(index); } },
      isEditor ? null : { label: '映像を別ウィンドウで表示',
                          onClick: () => openCamPopup(index) },
      { sep: true },
      { label: '🗑 削除', danger: true, disabled: isEditor,
        hint: isEditor ? 'エディタカメラは削除できません' : '',
        onClick: () => removeCameraAt(index) },
    ]);
  });
  // ライトの行の右クリック: 選択 / 削除（オブジェクトの行と同じく確認は
  // 挟まない = Inspector の 🗑 と Delete キーと同じ）。
  function lightMenuItems(index) {
    const l = (sceneData.lights || []).find((x) => x.index === index);
    const eSel = myEditorSel();
    const selected = eSel.kind === 'light' && eSel.index === index;
    return [
      { head: '💡 ' + (l && l.name ? l.name : 'Light ' + index) },
      { label: selected ? '選択を解除' : '選択',
        onClick: () => selectLight(index) },
      { sep: true },
      { label: '🗑 削除', hint: 'Delete', danger: true,
        onClick: () => removeLightAt(index) },
    ];
  }
  // 地面 / テレインの行の右クリック: 選択 / 削除。
  function sceneItemMenuItems(kind, row) {
    const selected = myEditorSel().kind === kind;
    if (kind === 'water') {
      return [
        { head: '🌊 Water' },
        { label: selected ? '選択を解除' : '選択',
          onClick: () => selectSceneItem('water', true) },
        { sep: true },
        { label: '🗑 水面を削除', hint: 'Delete', danger: true, onClick: removeWater },
      ];
    }
    if (kind === 'fluid') {
      return [
        { head: '💧 Fluid' },
        { label: selected && selectedFluidBlock() < 0 ? '選択を解除' : '選択',
          onClick: () => selectSceneItem('fluid', true) },
        { label: '＋ 水の箱を足す', onClick: addFluidBlock },
        { sep: true },
        { label: '🗑 流体粒子を削除', hint: 'Delete', danger: true, onClick: removeFluid },
      ];
    }
    if (kind === 'fluidblock') {
      const i = parseInt(row && row.dataset.block, 10) || 0;
      const n = ((sceneData.fluid && sceneData.fluid.blocks) || []).length;
      return [
        { head: '▫ Block ' + (i + 1) },
        { label: selectedFluidBlock() === i ? '選択を解除' : '選択',
          onClick: () => selectFluidBlock(i) },
        { label: '⧉ 複製', onClick: () => send('edit.fluid', { addBlock: true, from: i }) },
        { sep: true },
        { label: '🗑 この箱を削除', danger: true, disabled: n <= 1,
          onClick: () => removeFluidBlock(i) },
      ];
    }
    if (kind === 'ground') {
      return [
        { head: '▭ Ground' },
        { label: selected ? '選択を解除' : '選択',
          onClick: () => selectSceneItem('ground', true) },
        { sep: true },
        { label: '🗑 地面を削除', danger: true, onClick: removeGround },
      ];
    }
    const cur = currentTerrain();
    return [
      { head: '⛰ Terrain' + (cur.name ? ' ' + cur.name : '') },
      { label: selected ? '選択を解除' : '選択',
        onClick: () => selectSceneItem('terrain', true) },
      { label: '⛰ 新しいテレインに取り替える…', onClick: newTerrain },
      { sep: true },
      { label: '🗑 シーンから外す', hint: 'ファイルは残ります', danger: true,
        onClick: removeTerrainFromScene },
    ];
  }

  // Inspector の「イベント」一覧と、World タブの World 節（シーン全体の
  // イベント）の右クリック（開く / 外す）。行は renderEventAttachments が
  // data-event / data-owner を付けて出す。
  const onEventRowMenu = (e) => {
    if (!owner || !sceneData || sceneData.mode !== 'editor') return;
    const row = e.target.closest ? e.target.closest('[data-event]') : null;
    if (!row) return;
    const name = row.dataset.event;
    const owner_ = row.dataset.owner;  // '-1' = World、数値 = オブジェクト番号
    showContextMenu(e, [
      { head: '⚡ ' + name },
      { label: 'ノードエディタで開く', onClick: () => openEventAsset(name) },
      { label: '✕ ここから外す', danger: true,
        onClick: () => detachEvent(name, parseInt(owner_, 10)) },
    ]);
  };
  document.getElementById('paneEditor').addEventListener('contextmenu', onEventRowMenu);
  document.getElementById('secWorld').addEventListener('contextmenu', onEventRowMenu);

  // ---- ノードエディタ（Node-RED 風のイベント設計）--------------------------
  // グラフの実体はサーバー（/scene の events = {assets:[{name,nodes,wires}],
  // world:[名前]}）。ノードは「イベントアセット」の中にあり、アセットを
  // オブジェクトかシーン全体に**付けて**初めて動く（Unity のスクリプトと
  // 同じ関係）。ここでやるのは描画と、編集コマンド（edit.node.* /
  // edit.wire.* / edit.event.*）の送信だけ。編集コマンドには必ず今のアセット
  // 名（ndAsset）を添える - 同じ id のノードが別のアセットにも居るため。
  // ポーリングが 0.5 秒ごとに上書きしてくるので、ドラッグ中とノード内の
  // 入力にフォーカスがあるあいだは DOM を組み直さない（setField の
  // 「編集中の欄は触らない」と同じ発想）。ノードの座標はキャンバス左上原点の
  // px で、サーバーが保存する。
  const NODE_W = 168;   // ノードの幅。ポート（結線の端点）の X 計算に使う
  const PORT_Y = 16;    // 見出し行にあるポートの Y（ノード上端から）
  const NODE_DEF = {
    onCollision:    { icon: '⚡', label: '衝突したら', trigger: true,  target: 'object' },
    onStart:        { icon: '▶',  label: '開始したら', trigger: true,  target: 'none' },
    onTimer:        { icon: '⏱',  label: 'タイマー',   trigger: true,  target: 'none' },
    onUpdate:       { icon: '🔁', label: '毎フレーム', trigger: true,  target: 'none' },
    onGrab:         { icon: '🖱', label: '掴んでいる間', trigger: true, target: 'object' },
    setColor:       { icon: '🎨', label: '色を変える', trigger: false, target: 'object' },
    impulse:        { icon: '🚀', label: '力を加える', trigger: false, target: 'object' },
    setFixed:       { icon: '📌', label: '固定する',   trigger: false, target: 'object' },
    grabPull:       { icon: '🧲', label: 'カーソルへ引き寄せる', trigger: false, target: 'object' },
    lightColor:     { icon: '💡', label: 'ライトの色', trigger: false, target: 'light' },
    lightIntensity: { icon: '🔆', label: 'ライトの強さ', trigger: false, target: 'light' },
    cameraLookAt:   { icon: '🎥', label: '注視する',   trigger: false, target: 'camera' },
    cameraBehind:   { icon: '🔄', label: '後ろへ回る', trigger: false, target: 'camera' },
    cameraOrbit:    { icon: '📐', label: '距離と仰角', trigger: false, target: 'camera' },
    onJointBreak:   { icon: '💥', label: 'ジョイントが切れたら', trigger: true, target: 'joint' },
    setVelocity:    { icon: '💨', label: '速度を与える', trigger: false, target: 'object' },
    setMotor:       { icon: '⚙️', label: 'モータの目標', trigger: false, target: 'joint' },
    // UI のノード（本文は ui.js の uiNodeBody）。
    onUiClick:      { icon: '🔘', label: 'ボタンが押されたら', trigger: true, target: 'canvas' },
    setUiProp:      { icon: '🖼', label: 'UI の性質を変える', trigger: false, target: 'canvas' },
    // オーディオ（Unity の AudioSource.Play / Stop。音はサーバーが作って映像と同じ回線で送る）。
    playAudio:      { icon: '🔊', label: '音を鳴らす', trigger: false, target: 'object' },
    stopAudio:      { icon: '🔇', label: '音を止める', trigger: false, target: 'object' },
    // glTF のアニメーション（対象に付いたプレハブの glTF の部品）。
    playAnim:       { icon: '🏃', label: 'モーションを流す', trigger: false, target: 'object' },
    onAnimEnd:      { icon: '🏁', label: 'モーションが終わったら', trigger: true, target: 'object' },
    // 手・カーソル・指が触れた（掴みとは別。固定の物でも発火する）。
    onTouch:        { icon: '✋', label: '触れたら', trigger: true, target: 'object' },
    // 見ている人（HMD の頭か、見ているカメラ）との距離。
    onNear:         { icon: '🚶', label: '近づいたら', trigger: true, target: 'object' },
    // キーボードとゲームパッド（Xbox など）。
    onKey:          { icon: '⌨', label: 'キーを押したら', trigger: true, target: 'none' },
    onPad:          { icon: '🎮', label: 'パッドを押したら', trigger: true, target: 'none' },
    // HMD の左右のコントローラのボタン（OpenXR モードと XR ビューア）。
    onHand:         { icon: '🥽', label: 'HMD のボタンを押したら', trigger: true, target: 'none' },
    // 一時停止・Reset・速さ・音・表の CSV・終了。キーなどから繋ぐ（決まったキーは無い）。
    appControl:     { icon: '⏯', label: 'アプリを操作', trigger: false, target: 'none' },
    // 制御器の変数（var:<名前>）。計算式が入力とできごとを知る唯一の口。
    setVar:         { icon: '📦', label: '計算式へ送る', trigger: false, target: 'none' },
    // メッセージ（シミュレートの AI・event.send・計算式の message:<名前> が名前で送る合図）。
    onMessage:      { icon: '📨', label: 'メッセージを受けたら', trigger: true, target: 'none' },
    // マウスの入力（シミュレート中。入力が届いたその場で評価 = 一時停止中も効く）と、
    // その量でカメラを動かすアクション（共通イベント camera_control が使う）。
    onMouseDrag:    { icon: '🖱', label: 'ドラッグしたら', trigger: true, target: 'none' },
    onWheel:        { icon: '🛞', label: 'ホイールを回したら', trigger: true, target: 'none' },
    cameraRotate:   { icon: '🔃', label: 'カメラを回す', trigger: false, target: 'camera' },
    cameraPan:      { icon: '✋', label: 'カメラを平行移動', trigger: false, target: 'camera' },
    cameraZoom:     { icon: '🔍', label: 'カメラを寄せる', trigger: false, target: 'camera' },
    // シーンの切り替え（Unity の SceneManager.LoadScene）。シミュレート中に発火したら
    // assets/scenes/<名前>.xml でシミュレートを始め直す。止めると切り替える前のシーンへ戻る。
    loadScene:      { icon: '🎬', label: 'シーンを切り替える', trigger: false, target: 'none' },
    runCommand:     { icon: '▶', label: '登録コマンドを実行', trigger: false, target: 'none' },
    // OpenXR の HMD の視点を合わせる（今の頭の位置と向き → HMD の XR カメラの足元と正面）。
    xrRecenter:     { icon: '🥽', label: 'XR の視点を合わせる', trigger: false, target: 'none' },
  };
  let nodeEdOpen = false;
  let ndPreview = null;  // 未使用のファイルを表示中だけ。シーンの選択名は変えない。
  let ndGraphKey = '';   // 前回組み立てたグラフ+選択肢のキー（変化検知）
  let ndDrag = null;     // ノード移動中 {id, el, offX, offY, x, y}
  let ndWireDrag = null; // 結線中 {from, x1, y1, x2, y2}
  let ndAsset = '';      // いま編集しているイベントアセット名

  // ---- イベントアセット -----------------------------------------------------
  // 一覧はサーバーが持つ。ndAsset が消えた / まだ決まっていないときは先頭を
  // 選び直す（何も選ばれていない状態のまま編集コマンドを送らないため）。
  function eventAssets() {
    return (sceneData && sceneData.events && sceneData.events.assets) || [];
  }
  function worldEvents() {
    return (sceneData && sceneData.events && sceneData.events.world) || [];
  }
  // ---- 計算式アセット（🧮）-------------------------------------------------
  // ノード式（汎用の計算式。いまの使い手は制御器 = control.js）。イベントと
  // 同じくサーバーが持ち、/scene の formulas = {assets:[{name,nodes,wires,
  // text,fromText}], templates:[{id,label,hint,needs}], controllers, sensors,
  // actuators}。ノードエディタは ⚡ と共用で、ndKind が「いまどちらを見て
  // いるか」。数式のテキストでの編集は control.js の式エディタ（#fxEd）。
  function formulaAssets() {
    return (sceneData && sceneData.formulas && sceneData.formulas.assets) || [];
  }
  function formulaTemplates() {
    return (sceneData && sceneData.formulas && sceneData.formulas.templates) || [];
  }
  let ndKind = 'event';   // 'event' | 'formula'
  let ndFormula = '';     // いま編集している計算式の名前
  function currentFormula() {
    if (ndPreview && ndKind === 'formula') return ndPreview.graph;
    const list = formulaAssets();
    let a = list.find((x) => x.name === ndFormula);
    if (!a && list.length) {
      a = list[0];
      ndFormula = a.name;
    }
    if (!list.length) ndFormula = '';
    return a || null;
  }
  function currentFormulaGraph() {
    return currentFormula() || { name: '', nodes: [], wires: [] };
  }
  function fNodeById(id) {
    return (currentFormulaGraph().nodes || []).find((n) => n.id === id) || null;
  }
  function openFormulaAsset(name) {
    ndKind = 'formula';
    ndFormula = name;
    ndGraphKey = '';
    openNodeEditor();
  }
  // 新しい計算式: 名前だけ聞いて空の計算式を作る（雛形は選ばせない = 新規は
  // いつも空。雛形の中身が要るときは 📝 数式エディタの「雛形の差し込み」から）。
  // host = ダイアログを出す窓（制御盤の窓から呼ぶとき。省略 = このページ）。
  async function newFormulaAsset(host) {
    const W = host && host.document ? host : window;
    const name = await uiPrompt('新しい計算式の名前（英数字と _ -）', 'formula',
                                { title: '新しい計算式', win: W });
    if (!validNewAssetName(name, W)) return;
    if (W === window) watchNewAsset('formula', name);
    ndKind = 'formula';
    ndFormula = name;
    ndGraphKey = '';
    send('edit.formula.add', { name, template: 'empty' });
  }
  async function removeFormulaAsset(name) {
    const target = name || ndFormula;
    if (!target) return;
    if (!(await uiConfirm('計算式「' + target + '」を削除します。' +
                          '制御器として付いていれば外れます。',
                          { title: '計算式の削除', ok: '削除', danger: true }))) {
      return;
    }
    send('edit.formula.remove', { name: target });
    if (target === ndFormula) ndFormula = '';
    ndGraphKey = '';
  }
  async function newPrefabAsset() {
    const name = await uiPrompt('新しいプレハブの名前（英数字と _ -）', 'prefab',
                                { title: '新しいプレハブ' });
    if (!validNewAssetName(name)) return;
    watchNewAsset('prefab', name);
    send('edit.prefab.add', { name });
  }
  // ---- ソフトボディ（Inspector の節）----------------------------------------
  // 設定は edit.set の "soft" キー 1 個にまとめて送る（部分更新なので、触った
  // 欄の値だけが変わる）。サーバー側は変更があれば粒子を作り直す。
  function applySoft() {
    const sel = mySelectedDesc();
    if (!sel) return;
    const cur = sel.soft || {};
    applyEdit({ soft: {
      enabled: true,
      res: Math.round(num('edSoftRes', cur.res || 4)),
      stiffness: num('edSoftStiff', cur.stiffness || 4000),
      damping: num('edSoftDamp', cur.damping !== undefined ? cur.damping : 0.3),
      shear: num('edSoftShear', cur.shear !== undefined ? cur.shear : 1),
      bend: num('edSoftBend', cur.bend !== undefined ? cur.bend : 0.5),
      iterations: Math.round(num('edSoftIter', cur.iterations || 2))
    } });
  }
  // ソフトボディのコンポーネントを外す（剛体に戻す。数値は残るので付け直すと同じ設定）。
  function removeSoftComponent() { applyEdit({ soft: false }); }
  // 付いているときだけ節を出す（ノード＆ビーム構造の物には効かないので出さない）。
  function renderSoftSection(sel) {
    const block = document.getElementById('edSoftBlock');
    if (!block) return;
    const s = (sel && sel.soft) || {};
    const on = !!sel && !!s.enabled && !sel.nodebeam;
    block.hidden = !on;
    if (!on) return;
    setField('edSoftRes', s.res);
    setField('edSoftStiff', round2(s.stiffness));
    setField('edSoftDamp', round2(s.damping));
    setField('edSoftShear', round2(s.shear));
    setField('edSoftBend', round2(s.bend));
    setField('edSoftIter', s.iterations);
    const n = s.res || 0;
    document.getElementById('edSoftHint').textContent =
      (sel.shape === 'sphere' ? '球' : '箱') + 'を ' + n + '×' + n + '×' + n +
      ' = ' + (sel.softParticles || n * n * n) + ' 粒子とばね ' +
      (sel.softSprings || 0) + ' 本で作ります。大きさ・質量は上の欄のまま' +
      '（質量は粒子へ等分）。掴む・力・固定・衝突トリガーは剛体と同じに' +
      '効きます。ジョイントは代表粒子（最初の 1 個）に付きます。';
  }

  // ---- 車輪の部品（Inspector の「車輪」節）---------------------------------
  // 車輪ごとのカード（位置・舵・駆動・ブレーキ・タイヤ）と駆動系の有無。送るのは
  // edit.vehicle.*（サーバーの Scene::applyEdit の「車輪の部品」の節）。
  let vehicleSecKey = '';
  function vehicleSend(cmd, args) {
    const sel = mySelectedDesc();
    if (!sel) return;
    send('edit.vehicle.' + cmd, Object.assign({ index: sel.index }, args || {}));
  }
  function applyVehiclePowertrain(on) { vehicleSend('powertrain', { on: !!on }); }
  async function clearVehicleParts() {
    if (!(await uiConfirm('車輪・スタビ・舵・駆動系を全部外しますか？', { danger: true, ok: '全部外す' }))) return;
    vehicleSend('clear');
  }
  function applyWheel(name, key, value) {
    const v = (typeof value === 'string' && key !== 'group' && key !== 'name')
      ? parseFloat(value) : value;
    if (typeof v === 'number' && !Number.isFinite(v)) return;
    const args = { wheel: name };
    args[key] = v;
    vehicleSend('wheel.set', args);
  }
  function applyWheelPos(name, i) {
    const n = (id) => parseFloat(document.getElementById(id + i).value);
    const p = { x: n('edWhX'), y: n('edWhY'), z: n('edWhZ') };
    if (!Number.isFinite(p.x) || !Number.isFinite(p.y) || !Number.isFinite(p.z)) return;
    vehicleSend('wheel.set', { wheel: name, pos: p });
  }
  async function removeWheel(name) {
    if (!(await uiConfirm('車輪「' + name + '」を外しますか？', { danger: true, ok: '外す' }))) return;
    vehicleSend('wheel.remove', { wheel: name });
  }
  function renderVehicleSection(sel) {
    const box = document.getElementById('edVehicleWheels');
    const hint = document.getElementById('edVehicleHint');
    const block = document.getElementById('edVehicleBlock');
    if (!box) return;
    // 車輪のコンポーネントが付いているとき（車輪か駆動系がある）だけ節を出す。
    const present = !!sel && !sel.nodebeam &&
      ((sel.vehicleWheels || []).length > 0 || !!sel.vehiclePowertrain);
    block.hidden = !present;
    if (!present) { box.innerHTML = ''; vehicleSecKey = ''; return; }
    const wheels = sel.vehicleWheels || [];
    hint.hidden = !wheels.length;
    const key = sel.index + '|' + (sel.vehicle ? 1 : 0) + '|' + (sel.vehiclePowertrain ? 1 : 0) +
      '|' + JSON.stringify(wheels);
    if (key === vehicleSecKey) return;
    // 欄に打っている最中は組み直さない（ボタン・チェックにフォーカスが残っていても組み直す）。
    const act = document.activeElement;
    if (act && box.contains(act) && act.tagName === 'INPUT' && act.type !== 'checkbox') return;
    vehicleSecKey = key;
    const r2 = (v) => Math.round(v * 1000) / 1000;
    const num = (id, v, onch, step, w) =>
      '<input id="' + id + '" class="num" type="number" step="' + step + '" value="' + v + '"' +
      (w ? ' style="max-width:' + w + '"' : '') + ' onchange="' + onch + '">';
    // 部品だけを足す・外す（組み上がった車の設定は持たない）。駆動系は車輪があるときだけ。
    let h = '';
    if (wheels.length || sel.vehiclePowertrain) {
      h += '<div class="edRow"><span>駆動系（エンジン・変速機・デフ）</span>' +
        '<input type="checkbox"' + (sel.vehiclePowertrain ? ' checked' : '') +
        ' title="駆動系のある物は driven の車輪を回し、ブラウザの運転（W/S/A/D）を受ける"' +
        ' onchange="applyVehiclePowertrain(this.checked)"></div>';
    }
    wheels.forEach((w, i) => {
      const nm = ndEsc(w.name);
      const q = "'" + nm + "'";
      h += '<div class="nbBeam">' +
        '<div class="edRow"><span>🛞 ' + nm +
        (w.steer ? ' ・舵' : '') + (w.driven ? ' ・駆動' : '') + '</span>' +
        '<span class="nowrap"><button title="左右反対の位置に写した車輪を足す"' +
        ' onclick="vehicleSend(\'wheel.add\', { from: ' + q + ' })">＋ 反対側</button> ' +
        '<button class="danger" title="この車輪を外す" onclick="removeWheel(' + q + ')">🗑</button></span></div>' +
        '<div class="whGrid">' +
        '<span title="取り付け点（車体ローカル、前 = -Z・右 = +X）">位置 XYZ</span><span class="whXyz">' +
        num('edWhX' + i, r2(w.pos.x), 'applyWheelPos(' + q + ', ' + i + ')', 0.05) +
        num('edWhY' + i, r2(w.pos.y), 'applyWheelPos(' + q + ', ' + i + ')', 0.05) +
        num('edWhZ' + i, r2(w.pos.z), 'applyWheelPos(' + q + ', ' + i + ')', 0.05) + '</span>' +
        '<span>舵角 (°)</span>' + num('edWhS' + i, r2(w.steer), "applyWheel(" + q + ", 'steer', this.value)", 1) +
        '<span>ブレーキ (N·m)</span>' + num('edWhB' + i, Math.round(w.brake), "applyWheel(" + q + ", 'brake', this.value)", 100) +
        '<span>ハンド (N·m)</span>' + num('edWhH' + i, Math.round(w.handbrake), "applyWheel(" + q + ", 'handbrake', this.value)", 100) +
        '<span>半径 (m)</span>' + num('edWhR' + i, r2(w.radius), "applyWheel(" + q + ", 'radius', this.value)", 0.01) +
        '<span>幅 (m)</span>' + num('edWhW' + i, r2(w.width), "applyWheel(" + q + ", 'width', this.value)", 0.01) +
        '<span>デフの組</span><input class="num" type="text" value="' + ndEsc(w.group || '') + '"' +
        ' title="同じ組の駆動輪の間にデフが入る（空 = この車輪だけ）"' +
        " onchange=\"applyWheel(" + q + ", 'group', this.value)\">" +
        '<span>駆動輪</span><input type="checkbox"' + (w.driven ? ' checked' : '') +
        " onchange=\"applyWheel(" + q + ", 'driven', this.checked)\">" +
        '<span>ソフトタイヤ</span><input type="checkbox"' + (w.soft ? ' checked' : '') +
        ' title="タイヤを質点ばねの変形メッシュで描き、径方向ばねをサスと直列に効かせる"' +
        " onchange=\"applyWheel(" + q + ", 'soft', this.checked)\">" +
        (w.soft
          ? '<span title="径方向剛性 (N/m)。潰れ = 荷重 / 剛性（上限は半径の 25%）">剛性 (N/m)</span>' +
            num('edWhK' + i, Math.round(w.stiffness), "applyWheel(" + q + ", 'stiffness', this.value)", 10000) +
            '<span title="基準の空気圧 (Pa、絶対圧)。0 = 空気圧なし">空気圧 (Pa)</span>' +
            num('edWhP' + i, Math.round(w.pressure), "applyWheel(" + q + ", 'pressure', this.value)", 10000)
          : '') +
        '</div></div>';
    });
    h += '<div class="edRow btnRow"><button title="既定値の車輪をもう 1 本、物の下面の中心に足す（位置と値は上で直す）"' +
      ' onclick="vehicleSend(\'wheel.add\')">＋ 車輪をもう 1 本</button>' +
      ((wheels.length || sel.vehiclePowertrain)
        ? '<button class="danger" onclick="clearVehicleParts()">🗑 全部外す</button>' : '') + '</div>';
    box.innerHTML = h;
  }
  // ---- コンポーネントの追加（Inspector の一番下。Unity の Add Component）-------------------
  // 物に付ける部品を選ぶメニュー。付けると、その節が Inspector に出る（付いていない物には
  // 車輪・ソフトボディ・オーディオソースの節を出さない）。付けられない組み合わせは灰色。
  function addComponentMenu(ev) {
    const sel = mySelectedDesc();
    if (!sel) return;
    const nb = !!sel.nodebeam;
    const hasWheels = (sel.vehicleWheels || []).length > 0 || !!sel.vehiclePowertrain;
    const softOk = sel.shape === 'box' || sel.shape === 'sphere';
    const soft = !!(sel.soft && sel.soft.enabled);
    showContextMenu(ev, [
      { head: '＋ コンポーネント' },
      { label: '🛞 車輪', disabled: nb || hasWheels,
        hint: nb ? 'ノード＆ビーム構造の物には付かない' : (hasWheels ? '付いています' : 'レイキャスト式の車輪を 1 本'),
        onClick: () => vehicleSend('wheel.add') },
      { label: '🫧 ソフトボディ', disabled: nb || soft || !softOk,
        hint: soft ? '付いています' : (!softOk ? '箱 / 球だけ' : (nb ? 'ノード＆ビーム構造の物には付かない' : '粒子の格子 + ばね')),
        onClick: () => applyEdit({ soft: true }) },
      { label: '🔊 オーディオソース', hint: '音源（何個でも）',
        onClick: () => audioAddSource(sel.index) },
      { label: '🔗 ジョイント', hint: '他の物・地面とつなぐ（何本でも）',
        onClick: () => openJointComponent(sel.index) },
      { label: '🧵 ケーブル', hint: 'FEA の曲がる紐（Core 専用・何本でも）',
        onClick: () => openCableComponent(sel.index) },
      { label: '🧩 プレハブ（見た目の部品）', disabled: !!sel.prefab,
        hint: sel.prefab ? '付いています（' + sel.prefab + '）' : '空のプレハブを作って編集',
        onClick: () => openPrefabEdit(sel.index) },
    ]);
  }
  function currentAsset() {
    if (ndPreview && ndKind === 'event') return ndPreview.graph;
    const list = eventAssets();
    let a = list.find((x) => x.name === ndAsset);
    if (!a && list.length) {
      a = list[0];
      ndAsset = a.name;
    }
    if (!list.length) ndAsset = '';
    return a || null;
  }
  // 描画用の空グラフ（アセットが 1 つも無いとき）。
  function currentGraph() {
    return currentAsset() || { name: '', nodes: [], wires: [] };
  }
  // 見出しの選択は "e:名前"（イベント）/ "f:名前"（計算式）。
  function ndSelectAsset(value) {
    const v = String(value || '');
    if (v.startsWith('f:')) {
      ndKind = 'formula';
      ndFormula = v.slice(2);
    } else {
      ndKind = 'event';
      ndAsset = v.slice(2);
    }
    ndGraphKey = '';
    renderNodeEditor(true);
  }
  function ndFillAssetSelect() {
    const sel = document.getElementById('ndAssetSel');
    if (ndPreview) {
      document.getElementById('ndTitle').textContent = ndPreview.path + '（読み取り専用）';
      return;
    }
    const ev = eventAssets(), fm = formulaAssets();
    let h = '';
    if (ev.length) {
      h += '<optgroup label="⚡ イベント">' + ev.map((a) =>
        '<option value="e:' + ndEsc(a.name) + '"' +
        (ndKind === 'event' && a.name === ndAsset ? ' selected' : '') + '>' +
        (a.file ? '🔗 ' : '') + ndEsc(a.name) + (a.dirty ? ' *' : '') +
        '</option>').join('') + '</optgroup>';
    }
    if (fm.length) {
      h += '<optgroup label="🧮 計算式">' + fm.map((a) =>
        '<option value="f:' + ndEsc(a.name) + '"' +
        (ndKind === 'formula' && a.name === ndFormula ? ' selected' : '') + '>' +
        ndEsc(a.name) + '</option>').join('') + '</optgroup>';
    }
    sel.innerHTML = h || '<option value="">(アセットがありません)</option>';
    document.getElementById('ndTitle').textContent =
      ndKind === 'formula' ? '🧮 計算式' : '⚡ イベント設計';
    document.getElementById('ndTextBtn').hidden = ndKind !== 'formula' || !ndFormula;
    document.getElementById('ndHintEvent').hidden = ndKind === 'formula';
    document.getElementById('ndHintFormula').hidden = ndKind !== 'formula';
    const fx = ndKind === 'formula' ? currentFormula() : null;
    document.getElementById('ndTextNote').hidden = !(fx && fx.fromText);
  }
  // アセットパネルの ⚡ タイル / Inspector の一覧から開く。
  function openEventAsset(name) {
    ndKind = 'event';
    ndAsset = name;
    ndGraphKey = '';
    openNodeEditor();
  }
  // shared = 共通イベント（イベントライブラリ assets/events/<名前>.xml に作る。
  // 全シーンで使える）。false = このシーン専用（シーンの XML に埋め込む）。
  // ノードエディタの見出しなど引数の無い呼び出しは共通で作る。
  async function newEventAsset(shared) {
    const isShared = shared !== false;
    const name = await uiPrompt((isShared ? '新しい共通イベント' : '新しいイベント（このシーン専用）') +
                                'の名前（英数字と _ -）', 'event', { title: '新しいイベント' });
    if (!validNewAssetName(name)) return;
    if (isShared && eventLibrary().includes(name)) {
      await uiAlert('ライブラリに「' + name + '」があります。読み込むならアセットパネルの' +
                    'そのタイルを右クリックして「このシーンで使う」を選んでください。');
      return;
    }
    watchNewAsset('event', name);
    ndAsset = name;   // 作られたら次のポーリングでこれが選ばれる
    ndGraphKey = '';
    send('edit.event.add', { name, shared: isShared });
  }
  // イベントライブラリ（共通化したイベント）の一覧。
  function eventLibrary() {
    return (sceneData && sceneData.events && sceneData.events.library) || [];
  }
  // 共通化。ライブラリに同じ名前があれば上書きの確認（サーバーも確認無しは断る）。
  async function shareEventAsset(name) {
    const msg = { name: name };
    if (eventLibrary().includes(name)) {
      if (!(await uiConfirm('ライブラリに同じ名前のイベント「' + name + '」があります。\n' +
                            'このシーンの中身で上書きしますか？（それを使っている他のシーンも' +
                            '変わります）', { title: 'グローバルにする', ok: '上書き' }))) {
        return;
      }
      msg.overwrite = true;
    }
    send('edit.event.share', msg);
  }
  function importEventAsset(name) {
    if (!name) return;
    ndAsset = name;   // 読み込まれたら次のポーリングでこれが選ばれる
    ndGraphKey = '';
    send('edit.event.import', { name: name });
  }
  // ---- グローバル（ライブラリ）の計算式・プレハブ・メッシュ ------------------
  // サーバーは edit.lib.share / unshare / import / delete（kind = event / formula /
  // prefab / ui）と edit.mesh.add。イベントは従来の edit.event.* でも同じ。
  const LIB_LABEL = { event: 'イベント', formula: '計算式', prefab: 'プレハブ', ui: 'UI',
                      nodebeam: 'ノード＆ビーム構造' };
  // 置き場（assets/ 相対のフォルダ）。/scene の library のキーも同じ名前。
  const LIB_DIR = { event: 'events', formula: 'formulas', prefab: 'prefabs', ui: 'ui',
                    nodebeam: 'nodebeams' };
  function libraryList(kind) {
    const lib = (sceneData && sceneData.library) || {};
    return kind === 'event' ? eventLibrary() : (lib[LIB_DIR[kind]] || []);
  }
  function importLibraryAsset(kind, name) {
    if (!name) return;
    if (kind === 'event') { importEventAsset(name); return; }
    if (kind === 'formula') { ndKind = 'formula'; ndFormula = name; ndGraphKey = ''; }
    send('edit.lib.import', { kind: kind, name: name });
  }
  // extra = 種類ごとの追加の引数（UI の Canvas から作るときの {canvas} など）。
  async function shareLibraryAsset(kind, name, extra) {
    if (kind === 'event') { shareEventAsset(name); return; }
    const msg = Object.assign({ kind: kind, name: name }, extra || {});
    if (libraryList(kind).includes(name)) {
      if (!(await uiConfirm('グローバルに同じ名前の' + LIB_LABEL[kind] + '「' + name + '」があります。\n' +
                            'このシーンの中身で上書きしますか？（それを使っている他のシーンも変わります）',
                            { title: 'グローバルにする', ok: '上書き' }))) {
        return;
      }
      msg.overwrite = true;
    }
    send('edit.lib.share', msg);
  }
  function unshareLibraryAsset(kind, name) {
    send('edit.lib.unshare', { kind: kind, name: name });
  }
  async function deleteLibraryAsset(kind, name) {
    if (kind === 'event') { deleteLibraryEvent(name); return; }
    if (!(await uiConfirm('グローバルの' + LIB_LABEL[kind] + '「' + name + '」をごみ箱へ移しますか？\n' +
                          'これを使っているシーンは、開くとこの' + LIB_LABEL[kind] + 'が空になります' +
                          '（ファイルを戻せば元に戻ります）',
                          { title: 'グローバルから削除', ok: 'ごみ箱へ', danger: true }))) {
      return;
    }
    send('edit.lib.delete', { kind: kind, name: name });
  }
  // グローバルのメッシュ（assets/ の .glb / .gltf / .ply）を置く: このシーンに宣言してから
  // （同じファイルの宣言があればそれを使う）、その名前で配置する。名前の決め方は
  // サーバーの Scene::addMeshDeclaration と同じ（ファイル名、重なれば _2, _3 …）。
  function placeLibraryMesh(file) {
    const meshes = (sceneData && sceneData.meshes) || [];
    const have = meshes.find((m) => m.file === file);
    const place = splatPlacement(file);
    if (have) { addObject('model', have.name, false, place); return; }
    let base = file.split('/').pop().replace(/\.(glb|gltf|ply)$/i, '').replace(/[^A-Za-z0-9_-]/g, '');
    if (!base) base = 'mesh';
    let name = base;
    for (let n = 2; meshes.some((m) => m.name === name); ++n) name = base + '_' + n;
    // 宣言が先に届くよう、送り終えてから置く（fetch は並行に飛ぶので、続けて
    // 送るとサーバーに逆順で着くことがある = 宣言の無い名前で置かれて球になる）。
    send('edit.mesh.add', { file: file, name: name })
      .then(() => addObject('model', name, false, place));
  }
  // 計算式・プレハブのタイルの右クリックに足す「グローバル / ローカル」の項目。
  function libraryMenuItems(kind, name, file) {
    return file
      ? [{ label: '📍 ローカルにする（このシーン専用）', hint: 'グローバルのファイルは残ります',
           onClick: () => unshareLibraryAsset(kind, name) }]
      : [{ label: '🌐 グローバルにする（全シーン共通）', hint: 'assets/' + LIB_DIR[kind] + '/' + name + '.xml',
           onClick: () => shareLibraryAsset(kind, name) }];
  }
  async function deleteLibraryEvent(name) {
    if (!(await uiConfirm('共通イベント「' + name + '」をごみ箱へ移しますか？\n' +
                          'これを使っているシーンは、開くとこのイベントが空になります' +
                          '（ファイルを戻せば元に戻ります）',
                          { title: 'グローバルから削除', ok: 'ごみ箱へ', danger: true }))) {
      return;
    }
    send('edit.event.libdelete', { name: name });
  }
  // 名前を省くと今編集しているアセット。
  async function removeEventAsset(name) {
    const target = name || (currentAsset() ? currentAsset().name : '');
    if (!target) return;
    const ea = eventAssets().find((x) => x.name === target);
    if (!(await uiConfirm('イベント「' + target +
                          '」をこのシーンから削除します。付けてある先からも外れます。' +
                          (ea && ea.file ? '\n（共通イベントなのでライブラリのファイルは残ります）' : ''),
                          { title: 'イベントの削除', ok: '削除', danger: true }))) {
      return;
    }
    send('edit.event.remove', { name: target });
    if (target === ndAsset) ndAsset = '';
    ndGraphKey = '';
  }
  // 付ける / 外す。target は -1 = シーン全体、数値 = オブジェクト番号、
  // 'sel' = いま選んでいるオブジェクト。
  function attachEventFrom(selectId, target) {
    const el = document.getElementById(selectId);
    if (!el || !el.value) return;
    attachEvent(el.value, target);
  }
  function resolveEventTarget(target) {
    if (target !== 'sel') return target;
    const sel = mySelectedDesc();
    return sel ? sel.index : -1;
  }
  function attachEvent(name, target) {
    send('edit.event.attach', { name: name, target: resolveEventTarget(target) });
  }
  function detachEvent(name, target) {
    send('edit.event.detach', { name: name, target: resolveEventTarget(target) });
  }

  // 名前はユーザーの自由入力なので、innerHTML に混ぜる前に必ず通す。
  const ndEsc = (s) => String(s).replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }[c]));

  function nodeById(id) {
    return (currentGraph().nodes || []).find((n) => n.id === id) || null;
  }

  // ---- 右クリックメニュー ---------------------------------------------------
  // 「置く場所で決まる操作」は置きたい場所で選ぶのが一番短い（ノードの追加は
  // 置きたい座標で、イベントの作成 / 付けるはそのタイルの上で）。見出しに
  // ボタンを並べる方式は種類が増えるほど読めなくなるので、こちらへ移した。
  // items の各要素は {label, hint, onClick, danger, disabled} / {sep:true} /
  // {head:'見出し'}。false を混ぜてよい（条件付きの項目をそのまま書ける）。
  let ctxEl = null;
  function hideContextMenu() {
    if (ctxEl) { ctxEl.remove(); ctxEl = null; }
  }
  function showContextMenu(ev, items) {
    ev.preventDefault();
    ev.stopPropagation();
    hideContextMenu();
    const list = (items || []).filter(Boolean);
    if (!list.length) return;
    const m = document.createElement('div');
    m.id = 'ctxMenu';
    for (const it of list) {
      if (it.sep) {
        const sep = document.createElement('div');
        sep.className = 'ctxSep';
        m.appendChild(sep);
        continue;
      }
      if (it.head) {
        const head = document.createElement('div');
        head.className = 'ctxHead';
        head.textContent = it.head;
        m.appendChild(head);
        continue;
      }
      const row = document.createElement('div');
      row.className = 'ctxItem' + (it.danger ? ' danger' : '') +
                      (it.disabled ? ' off' : '');
      row.innerHTML = '<span>' + ndEsc(it.label) + '</span>' +
        (it.hint ? '<span class="hint">' + ndEsc(it.hint) + '</span>' : '');
      if (!it.disabled && it.onClick) {
        row.onclick = () => { hideContextMenu(); it.onClick(); };
      }
      m.appendChild(row);
    }
    // いったん置いてから測って、画面からはみ出さない位置へ寄せる。
    // フルスクリーン中はその要素の中に置く（外に出すと描画されない）。
    (document.fullscreenElement || document.body).appendChild(m);
    const r = m.getBoundingClientRect();
    m.style.left =
      Math.max(4, Math.min(ev.clientX, window.innerWidth - r.width - 6)) + 'px';
    m.style.top =
      Math.max(4, Math.min(ev.clientY, window.innerHeight - r.height - 6)) + 'px';
    ctxEl = m;
  }
  // 外側を押したら閉じる（capture で拾って、下の要素の操作は邪魔しない）。
  document.addEventListener('pointerdown', (e) => {
    if (ctxEl && !ctxEl.contains(e.target)) hideContextMenu();
  }, true);
  document.addEventListener('keydown', (e) => {
    // 閉じたときは preventDefault（同じ Esc で他の物 = 筆の道具などを下ろさない）。
    if (e.key === 'Escape' && ctxEl) {
      e.preventDefault();
      hideContextMenu();
    }
  });
  window.addEventListener('blur', hideContextMenu);

  // ノード追加メニューの並び（NODE_DEF から見出しとラベルを作る）。
  const NODE_MENU_TRIGGERS = ['onCollision', 'onStart', 'onUpdate', 'onTimer', 'onGrab', 'onTouch',
                              'onNear', 'onKey', 'onPad', 'onHand', 'onJointBreak', 'onAnimEnd', 'onUiClick',
                              'onMessage', 'onMouseDrag', 'onWheel'];
  const NODE_MENU_ACTIONS = ['setColor', 'impulse', 'setVelocity', 'setFixed', 'grabPull',
                             'setMotor', 'lightColor', 'lightIntensity', 'cameraLookAt',
                             'cameraBehind', 'cameraOrbit', 'cameraRotate', 'cameraPan',
                             'cameraZoom', 'setUiProp', 'playAnim', 'playAudio', 'stopAudio', 'setVar',
                             'appControl', 'loadScene', 'runCommand', 'xrRecenter'];
  function nodeMenuItems(x, y) {
    const item = (kind) => {
      const def = NODE_DEF[kind];
      return def && { label: def.icon + ' ' + def.label,
                      onClick: () => ndAddNodeAt(kind, x, y) };
    };
    return [{ head: 'トリガー' }].concat(NODE_MENU_TRIGGERS.map(item),
                                         [{ head: 'アクション' }],
                                         NODE_MENU_ACTIONS.map(item));
  }

  // 「⌨」: 次に押したキーをノードへ入れる（ほかの所を押したらやめる）。
  function ndCaptureKey(btn, id) {
    btn.textContent = '…';
    const done = () => {
      btn.textContent = '⌨';
      window.removeEventListener('keydown', onKey, true);
      window.removeEventListener('pointerdown', done, true);
    };
    const onKey = (e) => {
      if (['Shift', 'Control', 'Alt', 'Meta', 'CapsLock', 'Tab'].includes(e.key)) return;
      e.preventDefault();
      e.stopImmediatePropagation();
      done();
      // 日本語入力が割り込むと key は Process になる。英字と数字は位置の名前（code）から取る。
      const code = /^(?:Key|Digit)([A-Z0-9])$/.exec(e.code || '');
      ndPatch(id, { element: e.code === 'Space' ? 'space' : e.key === 'Process' && code ? code[1] : e.key });
    };
    window.addEventListener('keydown', onKey, true);
    window.addEventListener('pointerdown', done, true);
  }
  function openNodeEditor() { nodeEdOpen = true; renderNodeEditor(true); ndFitView(); }

  // ---- 計算式のノードの値（シミュレート中、ノードエディタで開いている式だけ）--------
  // サーバーの /control/values が返す {ノード id: 値} を各ノードの見出しの札に出す。頼んでいる
  // 間だけ制御器はその式をインタプリタで回す（LuaJIT の局所変数は読めないため。結果は同じ）。
  // 札は DOM を組み直さずに書き換えるだけ（ドラッグ・入力中の邪魔をしない）。
  let fValuesBusy = false;
  function fFormatValue(v) {
    if (v === null || v === undefined) return 'NaN';
    const a = Math.abs(v);
    if (a !== 0 && (a >= 1e5 || a < 1e-3)) return v.toExponential(3);
    return (+v.toPrecision(5)).toString();
  }
  function fClearValues() {
    document.querySelectorAll('#ndNodes .fVal').forEach((e) => e.remove());
  }
  async function fUpdateValues() {
    if (fValuesBusy) return;
    const live = nodeEdOpen && !ndPreview && ndKind === 'formula' && ndFormula && sceneData &&
                 sceneData.mode === 'simulate';
    if (!live) { fClearValues(); return; }
    const running = ((sceneData.control || {}).controllers || []).some((c) => c.formula === ndFormula);
    if (!running) { fClearValues(); return; }
    fValuesBusy = true;
    try {
      const r = await fetch('control/values?formula=' + encodeURIComponent(ndFormula));
      if (!r.ok) return;
      const j = await r.json();
      if (ndPreview || j.formula !== ndFormula) return;
      const vals = j.values || {};
      document.querySelectorAll('#ndNodes .ndNode.fml[data-id]').forEach((el) => {
        const num = +el.dataset.id;
        const ids = (typeof fvActive === 'function' && fvActive()) ? fvValueIds(num) : [num];
        const parts = ids.filter((id) => (String(id) in vals)).map((id) => fFormatValue(vals[id]));
        let badge = el.querySelector(':scope > .ndTitleRow > .fVal');
        if (!parts.length) { if (badge) badge.remove(); return; }
        if (!badge) {
          badge = document.createElement('span');
          badge.className = 'fVal';
          const row = el.querySelector(':scope > .ndTitleRow');
          if (!row) return;
          const del = row.querySelector('.ndDel');
          row.insertBefore(badge, del || null);
        }
        const text = parts.join(' / ');
        if (badge.textContent !== text) badge.textContent = text;
        badge.title = '今の値（t = ' + fFormatValue(j.time || 0) + ' s）';
      });
    } catch (e) { /* 次のティックで */ } finally {
      fValuesBusy = false;
    }
  }
  setInterval(fUpdateValues, 250);
  function closeNodeEditor() {
    if (ndPreview) {
      ndKind = ndPreview.previousKind;
      ndPreview = null;
    }
    nodeEdOpen = false;
    renderNodeEditor();
    renderEditor();
  }
  function toggleNodeEditor() {
    if (nodeEdOpen) { closeNodeEditor(); return; }
    nodeEdOpen = !nodeEdOpen;
    renderNodeEditor(true);
    renderEditor();
  }

  // 新しいノードの置き場所: 既存の数から素朴に格子へ。重ねて置くと同じ場所に
  // 積もって見つけられないため。
  function ndNewPos() {
    const i = (currentGraph().nodes || []).length;
    return { x: 40 + (i % 4) * (NODE_W + 40), y: 40 + Math.floor(i / 4) * 130 };
  }
  // 編集コマンドはすべて「どのアセットへ」を伴う。アセットがまだ 1 つも
  // 無いときは送らない（サーバー側でも名前が無ければ何も起きない）。
  function ndArgs(extra) {
    return Object.assign({ asset: ndAsset }, extra || {});
  }
  // 右クリックした場所に置く（ノードの追加はコンテキストメニューが唯一の
  // 入口。ndNewPos は Inspector の「＋」用の置き場所）。
  function ndAddNodeAt(kind, x, y) {
    if (!currentAsset()) { newEventAsset(); return; }
    send('edit.node.add', ndArgs({ kind: kind,
                                   x: Math.max(0, Math.round(x)),
                                   y: Math.max(0, Math.round(y)) }));
  }
  // Inspector の「＋」: 今のアセットにノードを足す。ライト / カメラを対象に
  // するノードは、対象を送らないとサーバーが「今の選択」で補完する
  // （EditorComponent の node.add）。
  function addInspectorNode(selectId) {
    if (!currentAsset()) { newEventAsset(); return; }
    const kind = document.getElementById(selectId).value;
    send('edit.node.add', ndArgs(Object.assign({ kind: kind }, ndNewPos())));
    openNodeEditor();  // 追加した結果（と配線のしかた）が見える場所へ
  }
  function ndPatch(id, patch) {
    if (ndKind === 'formula') { fPatch(id, patch); return; }
    send('edit.node.set', ndArgs(Object.assign({ id: id }, patch)));
  }
  async function ndRemoveNode(id) {
    if (ndKind === 'formula') {
      if (!(await fEditAllowed())) return;
      send('edit.fnode.remove', { asset: ndFormula, id: id });
      return;
    }
    send('edit.node.remove', ndArgs({ id: id }));
  }
  function ndRemoveWire(from, to) {
    send('edit.wire.remove', ndArgs({ from: from, to: to }));
  }
  // ---- 計算式ノードの語彙（サーバーの formula/Formula.h と同じ並び）--------
  // ins / outs はポートの表示名（順番がポート番号）。param は本文の入力欄。
  const FNODE_DEF = {
    in:        { label: '入力',   ins: [],                outs: ['値'],    group: '入出力', param: 'in' },
    out:       { label: '出力',   ins: ['値'],            outs: [],        group: '入出力', param: 'out' },
    const:     { label: '定数',   ins: [],                outs: ['値'],    group: '入出力', param: 'value' },
    dt:        { label: 'dt',     ins: [],                outs: ['dt'],    group: '入出力' },
    add:       { label: '足す a + b',   ins: ['a', 'b'],  outs: ['値'],    group: '算術' },
    sub:       { label: '引く a − b',   ins: ['a', 'b'],  outs: ['値'],    group: '算術' },
    mul:       { label: '掛ける a × b', ins: ['a', 'b'],  outs: ['値'],    group: '算術' },
    div:       { label: '割る a ÷ b',   ins: ['a', 'b'],  outs: ['値'],    group: '算術' },
    min:       { label: 'min',    ins: ['a', 'b'],        outs: ['値'],    group: '算術' },
    max:       { label: 'max',    ins: ['a', 'b'],        outs: ['値'],    group: '算術' },
    pow:       { label: 'べき x^n', ins: ['x', 'n'],      outs: ['値'],    group: '算術' },
    atan2:     { label: 'atan2',  ins: ['y', 'x'],        outs: ['角'],    group: '算術' },
    gt:        { label: 'a > b',  ins: ['a', 'b'],        outs: ['1/0'],   group: '算術' },
    lt:        { label: 'a < b',  ins: ['a', 'b'],        outs: ['1/0'],   group: '算術' },
    neg:       { label: '符号反転', ins: ['x'],           outs: ['−x'],    group: '関数' },
    abs:       { label: '絶対値', ins: ['x'],             outs: ['|x|'],   group: '関数' },
    sqrt:      { label: '平方根', ins: ['x'],             outs: ['√x'],    group: '関数' },
    sin:       { label: 'sin',    ins: ['x'],             outs: ['値'],    group: '関数' },
    cos:       { label: 'cos',    ins: ['x'],             outs: ['値'],    group: '関数' },
    tan:       { label: 'tan',    ins: ['x'],             outs: ['値'],    group: '関数' },
    atan:      { label: 'atan',   ins: ['x'],             outs: ['値'],    group: '関数' },
    exp:       { label: 'exp',    ins: ['x'],             outs: ['値'],    group: '関数' },
    log:       { label: 'log',    ins: ['x'],             outs: ['値'],    group: '関数' },
    sign:      { label: '符号',   ins: ['x'],             outs: ['±1'],    group: '関数' },
    clamp:     { label: '範囲に収める', ins: ['x', 'lo', 'hi'], outs: ['値'], group: '制御' },
    lerp:      { label: '補間 lerp', ins: ['a', 'b', 't'], outs: ['値'],   group: '制御' },
    select:    { label: '選ぶ',   ins: ['cond', 'a', 'b'], outs: ['値'],   group: '制御' },
    curve:     { label: '折れ線', ins: ['x'],             outs: ['y'],     group: '制御', param: 'curve' },
    lag:       { label: '一次遅れ', ins: ['x', 'tau'],    outs: ['y'],     group: '状態' },
    integrate: { label: '積分',   ins: ['x'],             outs: ['∫x dt'], group: '状態', param: 'range' },
    // 制御ブロック（Simulink の基本ブロック相当。係数は params = 空白区切り、
    // 省略した値はサーバーの既定 = formula/Formula.h の「制御ブロック」）
    time:       { label: '時刻 t',   ins: [],    outs: ['t'],   group: '制御ブロック' },
    gain:       { label: 'ゲイン k·x', ins: ['x'], outs: ['y'],  group: '制御ブロック',
                  param: 'list', plabel: 'k', ph: '1' },
    saturate:   { label: '飽和',      ins: ['x'], outs: ['y'],  group: '制御ブロック',
                  param: 'list', plabel: 'lo hi', ph: '-1 1' },
    deadzone:   { label: '不感帯',    ins: ['x'], outs: ['y'],  group: '制御ブロック',
                  param: 'list', plabel: 'lo hi', ph: '-0.1 0.1' },
    delay:      { label: '単位遅延 z⁻¹', ins: ['x'], outs: ['前回'], group: '制御ブロック',
                  param: 'list', plabel: '初期値', ph: '0' },
    derivative: { label: '微分 dx/dt', ins: ['x'], outs: ['dx/dt'], group: '制御ブロック' },
    ratelimit:  { label: '変化率制限', ins: ['x'], outs: ['y'], group: '制御ブロック',
                  param: 'list', plabel: '上昇 下降 /s', ph: '1 1' },
    pid:        { label: 'PID',       ins: ['e'], outs: ['u'],  group: '制御ブロック',
                  param: 'list', plabel: 'kp ki kd lo hi tf', ph: '1 0 0 0 0 0' },
    floor:      { label: '切り捨て',  ins: ['x'], outs: ['⌊x⌋'], group: '関数' },
    ceil:       { label: '切り上げ',  ins: ['x'], outs: ['⌈x⌉'], group: '関数' },
    round:      { label: '四捨五入',  ins: ['x'], outs: ['値'],  group: '関数' },
    mod:        { label: '剰余 a mod b', ins: ['a', 'b'], outs: ['値'], group: '算術' },
    movavg:     { label: '移動平均',  ins: ['x'], outs: ['平均'], group: '状態',
                  param: 'list', plabel: '回数 n', ph: '8' },
    rand:       { label: '乱数 0..1', ins: [],    outs: ['値'],  group: '状態',
                  param: 'list', plabel: '種', ph: '1' },
    asin:       { label: 'asin',      ins: ['x'], outs: ['値'],  group: '関数' },
    acos:       { label: 'acos',      ins: ['x'], outs: ['値'],  group: '関数' },
    sinh:       { label: 'sinh',      ins: ['x'], outs: ['値'],  group: '関数' },
    cosh:       { label: 'cosh',      ins: ['x'], outs: ['値'],  group: '関数' },
    tanh:       { label: 'tanh',      ins: ['x'], outs: ['値'],  group: '関数' },
    log10:      { label: 'log10',     ins: ['x'], outs: ['値'],  group: '関数' },
    ge:         { label: 'a ≥ b',     ins: ['a', 'b'], outs: ['1/0'], group: '論理' },
    le:         { label: 'a ≤ b',     ins: ['a', 'b'], outs: ['1/0'], group: '論理' },
    eq:         { label: 'a = b',     ins: ['a', 'b'], outs: ['1/0'], group: '論理' },
    ne:         { label: 'a ≠ b',     ins: ['a', 'b'], outs: ['1/0'], group: '論理' },
    and:        { label: 'a かつ b',  ins: ['a', 'b'], outs: ['1/0'], group: '論理' },
    or:         { label: 'a または b', ins: ['a', 'b'], outs: ['1/0'], group: '論理' },
    xor:        { label: '排他的論理和', ins: ['a', 'b'], outs: ['1/0'], group: '論理' },
    not:        { label: '否定',      ins: ['x'], outs: ['1/0'], group: '論理' },
    randn:      { label: '正規乱数',  ins: [],    outs: ['値'],  group: '状態',
                  param: 'list', plabel: '種', ph: '1' },
    tdelay:     { label: '時間遅れ',  ins: ['x', 'T 秒'], outs: ['y'], group: '状態',
                  param: 'list', plabel: '初期値 記録数', ph: '0 1024' },
    // 列の係数を持つブロック（params = 列の長さ + 列の中身 + 数。数式で書く方が読みやすい）
    poly:       { label: '多項式',    ins: ['x'], outs: ['y'],  group: '表と線形系',
                  param: 'list', plabel: 'n c0 … c(n-1)', ph: '3 1 0 0' },
    lookup2:    { label: '2 次元の表', ins: ['x', 'y'], outs: ['z'], group: '表と線形系',
                  param: 'list', plabel: 'nx ny nz xs… ys… z…', ph: '2 2 4 0 1 0 1 0 1 1 2' },
    tf:         { label: '伝達関数 (s)', ins: ['u'], outs: ['y'], group: '表と線形系',
                  param: 'list', plabel: 'nb na b… a…（s の高次から）', ph: '1 2 1 1 1' },
    dtf:        { label: '離散伝達関数 (z⁻¹)', ins: ['u'], outs: ['y'], group: '表と線形系',
                  param: 'list', plabel: 'nb na b… a…（z⁻¹ の昇順）', ph: '2 1 0 1 1' },
    ss:         { label: '状態空間',  ins: ['u'], outs: ['y'], group: '表と線形系',
                  param: 'list', plabel: 'nA nB nC A… B… C… D', ph: '1 1 1 -1 1 1 0' },
  };
  const FNODE_GROUPS = ['入出力', '算術', '論理', '関数', '制御', '状態', '制御ブロック', '表と線形系'];
  const FPORT_Y0 = 40;   // 1 行目のポート中心（ノード上端から）
  const FPORT_DY = 18;   // ポート行の間隔（style.css の .ndPortRow の高さ）
  function fArgs(extra) { return Object.assign({ asset: ndFormula }, extra || {}); }
  // 数式のテキストで書いた計算式（fromText）はテキストが正で、ノードは表示。ノードを
  // 直すとテキスト（コメント・名前付きの定数・関数）が捨てられるので、最初に聞く。
  // 断られたら false（変更を送らない）。位置だけの移動は聞かない（保存されない）。
  // 答えは Promise（ページの中のダイアログで聞くため）= 呼び手は await する。
  const fNodeEditOk = new Set();   // ノードで直すと決めた計算式の名前
  async function fEditAllowed() {
    const f = currentFormula();
    if (!f || !f.fromText || fNodeEditOk.has(f.name)) return true;
    if (!(await uiConfirm('計算式「' + f.name + '」は数式のテキストで書かれています（テキストが正で、' +
                          'ノードは表示です）。\nノードで直すと、数式のテキスト（コメント・名前付きの定数）は' +
                          '捨てられ、ノードから起こし直したテキストになります。\n\nノードで直しますか？' +
                          '（ふだんは見出しの「📝 数式で編集」で直してください）',
                          { title: 'ノードで直す', ok: 'ノードで直す' }))) {
      ndGraphKey = '';
      return false;
    }
    fNodeEditOk.add(f.name);
    return true;
  }
  async function fPatch(id, patch) {
    const moveOnly = Object.keys(patch).every((k) => k === 'x' || k === 'y');
    if (!moveOnly && !(await fEditAllowed())) return;
    send('edit.fnode.set', fArgs(Object.assign({ id: id }, patch)));
  }
  // ノードで組んだ計算式の、ノードの名前とコメント（計算には無関係。数式のテキストに
  // 起こすと、名前は変数の名前・コメントは # コメントになる）。空にすると外す。
  async function fNameNode(n) {
    const v = await uiPrompt('ノードの名前（日本語も可。英数字・かな・漢字と _ だけなら、数式に起こしたとき' +
                             '変数の名前になる）', n.label || '', { title: '名前を付ける' });
    if (v !== null) fPatch(n.id, { label: v });
  }
  async function fNoteNode(n) {
    const v = await uiPrompt('ノードのコメント', fNoteText(n.note), { title: 'コメントを付ける' });
    if (v !== null) fPatch(n.id, { note: v });
  }
  async function fAddNodeAt(type, x, y, name) {
    if (!currentFormula()) { newFormulaAsset(); return; }
    if (!(await fEditAllowed())) return;
    const extra = { type: type, x: Math.max(0, Math.round(x)), y: Math.max(0, Math.round(y)) };
    // 入出力ノードは最初の名前を入れておく（空のままだと 0 を出す）。
    if (type === 'in') extra.name = name || 'time';
    if (type === 'out') extra.name = name || 'scope:y';
    if (type === 'const') extra.params = [1];
    if (type === 'curve') extra.params = [0, 0, 1, 1];
    send('edit.fnode.add', fArgs(extra));
  }
  async function fRemoveWire(from, fromPort, to, port) {
    if (!(await fEditAllowed())) return;
    send('edit.fwire.remove', fArgs({ from: from, fromPort: fromPort, to: to, port: port }));
  }
  // 変数（var:<名前>）のノード。中身は in / out ノード（名前が var:…）で、制御器の
  // 間で共有する値を読む / 書く（サーバーの control/ControlSignals.h の「変数」）。
  // 既にある変数の名前を既定に出す（同じ名前を打ち間違えないように）。
  function fVarNames() {
    const set = new Set();
    for (const f of formulaAssets()) {
      for (const n of f.nodes || []) {
        if ((n.type === 'in' || n.type === 'out') && (n.name || '').startsWith('var:')) {
          set.add(n.name.slice(4));
        }
      }
    }
    for (const a of eventAssets()) {  // イベントのアクション「計算式へ送る」
      for (const n of a.nodes || []) {
        if (n.kind === 'setVar' && n.element) set.add(n.element);
      }
    }
    const live = sceneData && sceneData.control && sceneData.control.vars;
    if (live) Object.keys(live).forEach((k) => set.add(k));
    return Array.from(set).filter((s) => s).sort();
  }
  async function fAddVarNode(write, x, y) {
    const have = fVarNames();
    const name = await uiPrompt((write ? '書く' : '読む') + '変数の名前（英数字と _ -。どの計算式からも同じ名前で読み書きできる）' +
                                (have.length ? '\n今ある変数: ' + have.join(', ') : ''),
                                have[0] || 'x', { title: write ? '変数に書く' : '変数を読む' });
    if (name === null) return;
    const clean = String(name).trim().replace(/[^A-Za-z0-9_-]/g, '');
    if (!clean) return;
    fAddNodeAt(write ? 'out' : 'in', x, y, 'var:' + clean);
  }
  async function fAddParamWriteNode(x, y) {
    const params = typeof controlParams === 'function' ? controlParams() : [];
    if (!params.length) {
      await uiAlert('パラメータがありません。制御盤の「✎ 編集」でパラメータを足してから使ってください。');
      return;
    }
    const name = await uiPrompt('書き換えるパラメータの名前（' + params.map((p) => p.name).join(', ') + '）',
                                params[0].name, { title: 'パラメータを書き換える' });
    if (name === null || !params.some((p) => p.name === name.trim())) return;
    fAddNodeAt('out', x, y, 'param:' + name.trim());
  }
  function fNodeMenuItems(x, y) {
    const items = [];
    for (const g of FNODE_GROUPS) {
      items.push({ head: g });
      for (const k of Object.keys(FNODE_DEF)) {
        const def = FNODE_DEF[k];
        if (def.group !== g) continue;
        items.push({ label: def.label, hint: k,
                     onClick: () => fAddNodeAt(k, x, y) });
      }
      if (g === '入出力') {
        items.push({ label: '📦 変数を読む', hint: 'var:名前',
                     onClick: () => fAddVarNode(false, x, y) });
        items.push({ label: '📦 変数に書く', hint: 'var:名前',
                     onClick: () => fAddVarNode(true, x, y) });
        items.push({ label: '🎛 パラメータを書き換える', hint: 'param:名前',
                     onClick: () => fAddParamWriteNode(x, y) });
      }
    }
    return items;
  }
  // in / out の名前: 自由入力 + 候補（<datalist>）。候補は制御器の信号名
  // （シーンのオブジェクト / ジョイントの名前から組む）。
  function fNameInput(id, cur, isIn) {
    const listId = isIn ? 'fNamesIn' : 'fNamesOut';
    let dl = document.getElementById(listId);
    if (!dl) {
      dl = document.createElement('datalist');
      dl.id = listId;
      document.body.appendChild(dl);
    }
    const names =
      typeof controlSignalSuggestions === 'function' ? controlSignalSuggestions(isIn) : [];
    const html = names.map((n) => '<option value="' + ndEsc(n) + '">').join('');
    if (dl.innerHTML !== html) dl.innerHTML = html;
    return '<input class="txt fName" type="text" list="' + listId + '" value="' + ndEsc(cur) +
           '" placeholder="' + (isIn ? 'joint:arm.angle' : 'joint:arm.target') + '" ' +
           'title="' + (isIn ? 'センサ: time / body:名前.量 / joint:名前.量 / vehicle:名前.量 / param:名前 / var:変数'
                             : 'アクチュエータ: joint:名前.target / body:名前.fx… / vehicle:名前.throttle… / param:名前 / var:変数 / scope:ラベル') +
           '" spellcheck="false" ' +
           'onchange="fPatch(' + id + ',{name:this.value})">';
  }
  function fNodeHtml(n, def) {
    const rows = Math.max(def.ins.length, def.outs.length);
    const io = n.type === 'in' || n.type === 'out';
    // var: の入出力は「変数」として見せる（中身は同じ in / out ノード）。
    const isVar = io && (n.name || '').startsWith('var:');
    const isParamWrite = n.type === 'out' && (n.name || '').startsWith('param:');
    const title = isVar
      ? '📦 変数 ' + n.name.slice(4) + (n.type === 'in' ? ' を読む' : ' に書く')
      : isParamWrite ? '🎛 パラメータ ' + n.name.slice(6) + ' に書く'
      : io ? (n.type === 'in' ? '入力 ' : '出力 ') + (n.name || '?') : (n.label || def.label);
    // 名前（label = 変数の名前）を付けたノードは、名前を見出しに、種類を小さく添える。
    const sub = !n.label ? '' : io ? n.label : def.label;
    const note = fNoteText(n.note);
    let h = '<div class="ndNode fml' + (io ? ' io' : '') + (isVar ? ' var' : '') +
            '" data-id="' + n.id +
            '" style="left:' + n.x + 'px;top:' + n.y + 'px">';
    h += '<div class="ndTitleRow" data-drag="' + n.id + '" title="' +
         ndEsc(title) + (sub ? '（' + ndEsc(sub) + '）' : '') + (note ? '&#10;' + ndEsc(note) : '') +
         '&#10;ダブルクリックで中身を見る ／ ドラッグで移動（' + n.type + ' #' + n.id + (n.line ? '、数式の ' + n.line + ' 行目' : '') + '）">' +
         '<span class="ndName">' + ndEsc(title) +
         (sub ? ' <small>' + ndEsc(sub) + '</small>' : '') + '</span>' +
         '<span class="ndDel" title="ノードを削除" onclick="ndRemoveNode(' + n.id +
         ')">✕</span></div>';
    h += '<div class="ndPorts">';
    for (let i = 0; i < rows; ++i) {
      h += '<div class="ndPortRow"><span class="pl">' + (def.ins[i] || '') +
           '</span><span class="pr">' + (def.outs[i] || '') + '</span></div>';
    }
    h += '</div>';
    const p = n.params || [];
    if (def.param === 'in' || def.param === 'out') {
      // 名前は自由入力 + 候補（制御器のセンサ /
      // アクチュエータ = control.js の controlSignalSuggestions）。
      h += '<div class="ndBody">' + ndRow('名前', fNameInput(n.id, n.name || '',
        def.param === 'in')) + '</div>';
    } else if (def.param === 'list') {
      h += '<div class="ndBody">' + ndRow(def.plabel, '<input class="txt" type="text" value="' +
           ndEsc(p.join(' ')) + '" placeholder="' + ndEsc(def.ph || '') + '" ' +
           'title="空白区切り。省略した値は既定（' + ndEsc(def.ph || '') + '）" ' +
           'onchange="fPatch(' + n.id + ',{params:this.value})">') + '</div>';
    } else if (def.param === 'value') {
      h += '<div class="ndBody">' + ndRow('値', '<input class="num" type="number" step="any" value="' +
           (p.length ? p[0] : 0) + '" onchange="fPatch(' + n.id +
           ',{params:[parseFloat(this.value)||0]})">') + '</div>';
    } else if (def.param === 'curve') {
      h += '<div class="ndBody">' + ndRow('点 x y…', '<input class="txt" type="text" value="' +
           ndEsc(p.join(' ')) + '" title="x y の対を空白区切りで（x 昇順）" ' +
           'onchange="fPatch(' + n.id + ',{params:this.value})">') + '</div>';
    } else if (def.param === 'range') {
      h += '<div class="ndBody">' + ndRow('範囲 lo hi', '<input class="txt" type="text" value="' +
           ndEsc(p.join(' ')) + '" placeholder="(制限なし)" ' +
           'onchange="fPatch(' + n.id + ',{params:this.value})">') + '</div>';
    }
    if (note) h += '<div class="fNote" title="' + ndEsc(note) + '">' + ndEsc(note) + '</div>';
    // ポートの ●。行ごとに左（入力）と右（出力）。
    def.ins.forEach((_, i) => {
      h += '<span class="ndPort fin" data-fin="' + n.id + '" data-port="' + i +
           '" style="top:' + (FPORT_Y0 + i * FPORT_DY - 6) + 'px" title="入力 ' +
           ndEsc(def.ins[i]) + '"></span>';
    });
    def.outs.forEach((_, i) => {
      h += '<span class="ndPort fout" data-fout="' + n.id + '" data-port="' + i +
           '" style="top:' + (FPORT_Y0 + i * FPORT_DY - 6) + 'px" ' +
           'title="出力 ' + ndEsc(def.outs[i]) + ' - ここから入力へドラッグで接続"></span>';
    });
    return h + '</div>';
  }
  // キャンバス（#ndNodes と線の #ndWires）の広さをノードの範囲に合わせる。CSS の
  // 2000 x 1400 は最小。それより外に置いたノードは、線の SVG がはみ出しを切るので
  // 線が描かれなかった（数式から起こした大きな計算式で起きた）。
  const ND_MIN_W = 2000, ND_MIN_H = 1400;
  function ndFitCanvas(nodes) {
    if (ndPreview) {
      for (const el of document.querySelectorAll('#ndNodes .ndBody:not(.fvOpen), #ndNodes .ndDel')) {
        el.inert = true;
      }
    }
    let w = ND_MIN_W, h = ND_MIN_H;
    for (const n of nodes || []) {
      w = Math.max(w, (n.x || 0) + NODE_W + 400);
      h = Math.max(h, (n.y || 0) + 600);
    }
    ndSetCanvasSize(w, h);
  }
  function ndSetCanvasSize(w, h) {
    ndCanvasW = Math.ceil(w);
    ndCanvasH = Math.ceil(h);
    ndApplyView();
  }
  // ---- 拡縮と移動（ホイールで拡縮・中ボタンのドラッグで移動）-------------------
  // キャンバスはスクロールバーの無い作業面で、中身（#ndZoom = ノードと線）を
  // transform: translate(移動) scale(倍率) で動かす（スクロールでは左上より先へ動かせず、
  // 縮めたときにカーソルの下の点が左上へ逃げたため）。ノードと線の座標は拡縮前の値のまま
  // （サーバーへ送る位置も同じ）で、画面の点からキャンバスの座標への換算は canvasPos の
  // 1 か所。ドットの下地はキャンバス自身に描き、大きさと位置を合わせる。倍率と移動は
  // このページだけの表示の状態（どの計算式・イベントでも同じ見え方のまま）。
  const ND_SCALE_MIN = 0.05, ND_SCALE_MAX = 3;
  let ndScale = 1, ndPanX = 0, ndPanY = 0;
  let ndCanvasW = ND_MIN_W, ndCanvasH = ND_MIN_H;   // ノードの範囲から決めた広さ（拡縮前）
  function ndApplyView() {
    for (const id of ['ndNodes', 'ndWires', 'ndZoom']) {
      const el = document.getElementById(id);
      el.style.width = ndCanvasW + 'px';
      el.style.height = ndCanvasH + 'px';
    }
    document.getElementById('ndZoom').style.transform =
      'translate(' + ndPanX + 'px,' + ndPanY + 'px) scale(' + ndScale + ')';
    const canvas = document.getElementById('ndCanvas');
    const dot = 22 * ndScale;
    canvas.style.backgroundSize = dot + 'px ' + dot + 'px';
    canvas.style.backgroundPosition = ndPanX + 'px ' + ndPanY + 'px';
    document.getElementById('ndZoomBtn').textContent = Math.round(ndScale * 100) + '%';
  }
  // 倍率を変える。clientX / clientY（画面の点）がキャンバスの同じ所を指したままになるように
  // 移動を合わせる（省略 = 見えている所の中央）。
  function ndSetScale(scale, clientX, clientY) {
    const canvas = document.getElementById('ndCanvas');
    const r = canvas.getBoundingClientRect();
    const mx = clientX == null ? canvas.clientWidth / 2 : clientX - r.left;
    const my = clientY == null ? canvas.clientHeight / 2 : clientY - r.top;
    const px = (mx - ndPanX) / ndScale, py = (my - ndPanY) / ndScale;
    ndScale = Math.min(ND_SCALE_MAX, Math.max(ND_SCALE_MIN, scale));
    if (Math.abs(ndScale - 1) < 0.02) ndScale = 1;   // 100% の近くは 100% に揃える
    ndPanX = mx - px * ndScale;
    ndPanY = my - py * ndScale;
    ndApplyView();
  }
  // キャンバスの点 (x, y) を見えている所の左上に置く（倍率はそのまま）。
  function ndPanTo(x, y) {
    ndPanX = -x * ndScale;
    ndPanY = -y * ndScale;
    ndApplyView();
  }
  function ndZoomReset() { ndSetScale(1); }
  // 全体を表示: 今あるノードが全部入る倍率（100% まで）と位置にする。
  function ndFitView() {
    const canvas = document.getElementById('ndCanvas');
    const els = document.querySelectorAll('#ndNodes .ndNode');
    if (!els.length) { ndScale = 1; ndPanTo(0, 0); return; }
    let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    for (const el of els) {
      const x = parseFloat(el.style.left) || 0, y = parseFloat(el.style.top) || 0;
      x0 = Math.min(x0, x); y0 = Math.min(y0, y);
      x1 = Math.max(x1, x + el.offsetWidth); y1 = Math.max(y1, y + el.offsetHeight);
    }
    const pad = 40;
    const cw = Math.max(1, canvas.clientWidth - 2 * pad), ch = Math.max(1, canvas.clientHeight - 2 * pad);
    ndScale = Math.min(1, Math.max(ND_SCALE_MIN, Math.min(cw / (x1 - x0), ch / (y1 - y0))));
    ndPanX = pad + (cw - (x1 - x0) * ndScale) / 2 - x0 * ndScale;
    ndPanY = pad + (ch - (y1 - y0) * ndScale) / 2 - y0 * ndScale;
    ndApplyView();
  }
  // ドラッグで端へ寄せたら広げる（縮めるのは次の組み直しのとき）。
  function ndGrowCanvas(x, y) {
    const el = document.getElementById('ndNodes');
    const w = Math.max(el.offsetWidth, x + NODE_W + 400);
    const h = Math.max(el.offsetHeight, y + 600);
    if (w > el.offsetWidth || h > el.offsetHeight) ndSetCanvasSize(w, h);
  }
  function fDrawWires(posOverride) {
    if (fvActive()) { fvDrawWires(posOverride); return; }
    const g = currentFormulaGraph();
    const pt = (id, out, port) => {
      const p = posOverride && posOverride[id];
      const n = fNodeById(id);
      if (!p && !n) return null;
      const x = p ? p.x : n.x, y = p ? p.y : n.y;
      return { x: x + (out ? NODE_W : 0), y: y + FPORT_Y0 + port * FPORT_DY };
    };
    let h = '';
    for (const w of g.wires || []) {
      const p1 = pt(w.from, true, w.fromPort || 0), p2 = pt(w.to, false, w.port || 0);
      if (!p1 || !p2) continue;
      const d = ndWirePath(p1, p2);
      h += '<path class="wire" d="' + d + '"/>' +
           '<path class="wireHit" d="' + d + '" onclick="fRemoveWire(' + w.from + ',' +
           (w.fromPort || 0) + ',' + w.to + ',' + (w.port || 0) +
           ')"><title>クリックで切断</title></path>';
    }
    if (ndWireDrag) {
      h += '<path class="wire drag" d="' +
           ndWirePath({ x: ndWireDrag.x1, y: ndWireDrag.y1 },
                      { x: ndWireDrag.x2, y: ndWireDrag.y2 }) + '"/>';
    }
    document.getElementById('ndWires').innerHTML = h;
  }
  function renderFormulaEditor(force) {
    const g = currentFormulaGraph();
    const key = 'f@' + JSON.stringify(g) + '@' +
      (sceneData.objects || []).map((o) => o.name || '').join(',') + '@' +
      (sceneData.joints || []).map((j) => j.name || '').join(',') + '@' +
      eventAssets().map((a) => a.name).join(',') + '@' +
      formulaAssets().map((a) => a.name).join(',');
    if (!force && key === ndGraphKey) return;
    const canvas = document.getElementById('ndCanvas');
    if (ndDrag || ndWireDrag ||
        (canvas.contains(document.activeElement) &&
         document.activeElement !== document.body)) {
      return;
    }
    ndGraphKey = key;
    ndFillAssetSelect();
    // 関数（def）を使った計算式は階層で見せる（呼び出し = 1 つの箱、web/formulaview.js）。
    if (fvActive()) { fvRenderNodes(); return; }
    fvRenderCrumbs();
    let h = '';
    for (const n of g.nodes || []) {
      const def = FNODE_DEF[n.type];
      if (!def) continue;
      h += fNodeHtml(n, def);
    }
    document.getElementById('ndNodes').innerHTML = h ||
      '<div class="ndEmpty">' + (currentFormula()
        ? 'この計算式にはノードがありません。キャンバスを右クリックして追加してください。'
        : '計算式がありません。右クリックの「新しい計算式…」で作るか、Assets パネルの 🧮 タイルから選んでください。') +
      '</div>';
    ndFitCanvas(g.nodes);
    fDrawWires();
  }
  // vec の 1 成分だけを変える（カメラの距離と仰角は別々の行）。
  // 残りの成分はいまのノードの値のまま送る。
  function ndVecPart(id, ax, value) {
    const n = nodeById(id);
    if (!n) return;
    const v = { x: n.vec.x, y: n.vec.y, z: n.vec.z };
    v[ax] = value;
    ndPatch(id, { vec: v });
  }
  // マウスの入力のトリガーの修飾キー（チェックの並び → "ctrl+shift" のような文字列）。
  function ndKeysChange(id, el) {
    const keys = [];
    for (const c of el.closest('span').querySelectorAll('input[data-key]')) {
      if (c.checked) keys.push(c.dataset.key);
    }
    ndPatch(id, { text: keys.join('+') });
  }
  function ndSourceChange(id, el) {
    const srcs = [];
    for (const c of el.closest('span').querySelectorAll('input[data-src]')) {
      if (c.checked) srcs.push(c.dataset.src);
    }
    // 全部外したら全部（どれでも）に戻す - 何も受けないトリガーは作らせない。
    ndPatch(id, { text: srcs.length === 3 ? '' : srcs.join('|') });
  }
  function ndVecChange(id, el) {
    const row = el.closest('.ndVec');
    const v = {};
    for (const ax of ['x', 'y', 'z']) {
      v[ax] = parseFloat(row.querySelector('[data-vec="' + ax + '"]').value) || 0;
    }
    ndPatch(id, { vec: v });
  }

  // 対象セレクトの選択肢。一覧（objects / lights / cameras）は /scene の
  // ものをそのまま使う。今の値が一覧に無い（消えた直後など）ときも、勝手に
  // 別の値へ飛ばないようダミーの選択肢として残す。
  function ndObjItems() {
    const KIND = { box: 'Box', sphere: 'Sphere', model: 'Model', none: 'Prefab' };
    return (sceneData.objects || []).map((o) => ({
      v: o.index,
      t: o.name ? o.name : (KIND[o.shape] || 'Obj') + ' ' + o.index
    }));
  }
  function ndLightItems() {
    return (sceneData.lights || []).map((l) => ({
      v: l.index, t: l.name ? l.name : 'Light ' + l.index
    }));
  }
  function ndCamItems() {
    return (sceneData.cameras || []).filter((c) => c.active !== false)
      .map((c) => ({ v: c.index, t: cameraName(c.index) }));
  }
  function ndJointItems() {
    return (sceneData.joints || []).map((j) => ({
      v: j.index,
      t: (j.name ? j.name : (JOINT_LABEL[j.kind] || j.kind)) + ' #' + j.index +
         (j.motor && j.motor !== 'none' ? ' (モータ)' : '')
    }));
  }
  function ndSelHtml(id, field, items, cur, head) {
    let found = false;
    let h = '<select class="strSel" onchange="ndPatch(' + id + ',{' + field +
            ':parseInt(this.value,10)})">';
    for (const hv of head || []) {
      if (hv[0] === cur) found = true;
      h += '<option value="' + hv[0] + '"' + (cur === hv[0] ? ' selected' : '') +
           '>' + hv[1] + '</option>';
    }
    for (const it of items) {
      if (it.v === cur) found = true;
      h += '<option value="' + it.v + '"' + (cur === it.v ? ' selected' : '') +
           '>' + ndEsc(it.t) + '</option>';
    }
    if (!found) h += '<option value="' + cur + '" selected>? #' + cur + '</option>';
    return h + '</select>';
  }
  const ndRow = (label, inner) =>
    '<div class="ndRow"><span>' + label + '</span>' + inner + '</div>';

  function ndNodeHtml(n, def) {
    const fired = n.fired
      ? '<span class="ndFire" title="発火回数">⚡' + n.fired + '</span>' : '';
    let h = '<div class="ndNode ' + (def.trigger ? 'trig' : 'act') +
            '" data-id="' + n.id + '" style="left:' + n.x + 'px;top:' + n.y + 'px">';
    h += '<div class="ndTitleRow" data-drag="' + n.id + '" title="ダブルクリックで中身を見る ／ ドラッグで移動">' +
         '<span>' + def.icon + '</span><span class="ndName">' + def.label + '</span>' +
         fired +
         '<span class="ndDel" title="ノードを削除" onclick="ndRemoveNode(' +
         n.id + ')">✕</span></div>';
    h += '<div class="ndBody">';
    if (def.target === 'object') {
      // -1 は「番号を書かない」= このアセットを付けた相手（トリガーが掴んだ
      // 物・触れた物）。アセットを付け回せるのはこの既定があるから。
      h += ndRow('対象', ndSelHtml(n.id, 'target', ndObjItems(), n.target,
                                   [[-1, '(付けた相手)']]));
    } else if (def.target === 'light') {
      h += ndRow('対象', ndSelHtml(n.id, 'target', ndLightItems(), n.target,
                                   [[-1, '(選んでください)']]));
    } else if (def.target === 'camera') {
      // 入力の量で動かすアクションの -1 は「入力が来たページのカメラ」。
      const camInput = ['cameraRotate', 'cameraPan', 'cameraZoom'].includes(n.kind);
      h += ndRow('対象', ndSelHtml(n.id, 'target', ndCamItems(), n.target,
                                   [[-1, camInput ? '(操作したページ)' : '(選んでください)']]));
    } else if (def.target === 'joint') {
      h += ndRow('ジョイント', ndSelHtml(n.id, 'target', ndJointItems(), n.target,
                                         n.kind === 'onJointBreak' ? [[-1, '(どれでも)']]
                                                                   : [[-1, '(選んでください)']]));
    } else if (def.target === 'canvas') {
      h += uiNodeBody(n);  // UI のノード（ui.js）
    }
    if (n.kind === 'onCollision') {
      h += ndRow('相手', ndSelHtml(n.id, 'other', ndObjItems(), n.other,
                                   [[-2, '(何でも)'], [-1, '地面']]));
      // 絞り込み: 最小の接触力と、求める向き（対象から見て相手のある側。
      // 0 0 0 = 問わない。0 1 0 なら「上に何か乗ったら」）。
      h += ndRow('最小の力 N', '<input class="num" type="number" step="1" min="0" value="' +
                 (n.value || 0) + '" title="0 = 何でも" onchange="ndPatch(' + n.id +
                 ',{value:parseFloat(this.value)||0})">');
      const nrm = (ax, val) =>
        '<input class="num" type="number" step="1" min="-1" max="1" value="' + val +
        '" title="向き ' + ax.toUpperCase() + '（対象から相手へ。0 0 0 = 問わない）" data-vec="' + ax +
        '" onchange="ndVecChange(' + n.id + ',this)">';
      h += ndRow('向き', '<span class="ndVec">' + nrm('x', n.vec.x) + nrm('y', n.vec.y) +
                 nrm('z', n.vec.z) + '</span>');
    }
    if (n.kind === 'setVelocity') {
      const vecIn = (ax, val) =>
        '<input class="num" type="number" step="0.5" value="' + val +
        '" title="' + ax.toUpperCase() + ' (m/s)" data-vec="' + ax +
        '" onchange="ndVecChange(' + n.id + ',this)">';
      h += ndRow('v', '<span class="ndVec">' + vecIn('x', n.vec.x) +
                 vecIn('y', n.vec.y) + vecIn('z', n.vec.z) + '</span>');
      h += ndRow('動作', '<select class="strSel" onchange="ndPatch(' + n.id +
                 ',{value:parseFloat(this.value)})">' +
                 '<option value="0"' + (!n.value ? ' selected' : '') + '>上書き</option>' +
                 '<option value="1"' + (n.value ? ' selected' : '') + '>加算</option>' +
                 '</select>');
    }
    if (n.kind === 'setMotor') {
      h += ndRow('目標値', '<input class="num" type="number" step="10" value="' +
                 (n.value || 0) + '" title="単位はジョイントのモータと同じ（deg/s・deg・N·m / m/s・m・N）" ' +
                 'onchange="ndPatch(' + n.id + ',{value:parseFloat(this.value)||0})">');
    }
    // カメラのアクションはどれも「そのステップのカメラへの注文」。毎フレーム
    // から繋げば追い続け、1 回だけならそこで止まる。
    if (n.kind === 'cameraLookAt') {
      h += ndRow('注視', ndSelHtml(n.id, 'other', ndObjItems(), n.other,
                                   [[-1, '(付けた相手)']]));
      h += ndRow('高さ m', '<input class="num" type="number" step="0.1" value="' +
                 (n.value || 0) + '" title="注視点を物の中心からどれだけ上にするか" ' +
                 'onchange="ndPatch(' + n.id + ',{value:parseFloat(this.value)||0})">');
    }
    if (n.kind === 'cameraBehind') {
      h += ndRow('相手', ndSelHtml(n.id, 'other', ndObjItems(), n.other,
                                   [[-1, '(付けた相手)']]));
      h += ndRow('遅れ s', '<input class="num" type="number" step="0.05" min="0" max="5" value="' +
                 n.seconds + '" title="回り込みの時定数（0 = 遅れなし）" ' +
                 'onchange="ndPatch(' + n.id + ',{seconds:Math.max(0,parseFloat(this.value)||0)})">');
      h += ndRow('角度 °', '<input class="num" type="number" step="15" min="-180" max="180" value="' +
                 (n.value || 0) + '" title="真後ろからずらす角度（90 = 右横、180 = 前から）" ' +
                 'onchange="ndPatch(' + n.id + ',{value:parseFloat(this.value)||0})">');
    }
    if (n.kind === 'cameraOrbit') {
      const part = (label, ax, step, title) =>
        ndRow(label, '<input class="num" type="number" step="' + step + '" min="0" value="' +
              n.vec[ax] + '" title="' + title + '" onchange="ndVecPart(' + n.id +
              ',\'' + ax + '\',parseFloat(this.value)||0)">');
      h += part('距離 m', 'x', 0.5, '注視点からの距離（0 = ホイールのズームのまま）');
      h += part('仰角 °', 'y', 1, '見下ろす角度（0 = マウス操作のまま）');
    }
    if (n.kind === 'onTimer') {
      h += ndRow('間隔 s', '<input class="num" type="number" step="0.1" min="0.05" value="' +
                 n.seconds + '" onchange="ndPatch(' + n.id +
                 ',{seconds:parseFloat(this.value)||1})">');
    }
    if (n.kind === 'setColor' || n.kind === 'lightColor') {
      h += ndRow('色', '<input class="col" type="color" value="' + n.color +
                 '" onchange="ndPatch(' + n.id + ',{color:this.value})">');
    }
    if (n.kind === 'impulse') {
      const vecIn = (ax, val) =>
        '<input class="num" type="number" step="0.5" value="' + val +
        '" title="' + ax.toUpperCase() + ' (m/s)" data-vec="' + ax +
        '" onchange="ndVecChange(' + n.id + ',this)">';
      h += ndRow('Δv', '<span class="ndVec">' + vecIn('x', n.vec.x) +
                 vecIn('y', n.vec.y) + vecIn('z', n.vec.z) + '</span>');
    }
    if (n.kind === 'setFixed') {
      h += ndRow('動作', '<select class="strSel" onchange="ndPatch(' + n.id +
                 ',{value:parseFloat(this.value)})">' +
                 '<option value="1"' + (n.value ? ' selected' : '') + '>固定する</option>' +
                 '<option value="0"' + (!n.value ? ' selected' : '') + '>固定を解除</option>' +
                 '</select>');
    }
    if (n.kind === 'lightIntensity') {
      h += ndRow('強さ', '<input class="num" type="number" step="10000" min="0" value="' +
                 n.value + '" onchange="ndPatch(' + n.id +
                 ',{value:parseFloat(this.value)||0})">');
    }
    if (n.kind === 'playAudio' || n.kind === 'stopAudio') {
      // 音源の名前（空 = 対象に付いている音源の全部。名前を選ぶと、対象かワールドに
      // 付いたその名前の音源 = 付け先の無いイベントから BGM を鳴らす、など）。
      const names = [...new Set(((sceneData.audio && sceneData.audio.sources) || [])
                                  .map((a) => a.name).filter(Boolean))];
      let o = '<option value=""' + (!n.element ? ' selected' : '') +
              '>(対象の音源の全部)</option>';
      for (const nm of names) {
        o += '<option value="' + ndEsc(nm) + '"' + (n.element === nm ? ' selected' : '') +
             '>' + ndEsc(nm) + '</option>';
      }
      if (n.element && !names.includes(n.element)) {
        o += '<option value="' + ndEsc(n.element) + '" selected>? ' + ndEsc(n.element) + '</option>';
      }
      h += ndRow('音源', '<select class="strSel" title="鳴らす / 止める音源（Inspector の「オーディオソース」）" ' +
                 'onchange="ndPatch(' + n.id + ',{element:this.value})">' + o + '</select>');
    }
    if (n.kind === 'runCommand') {
      // パスと引数はホストだけが持つ。別の PC で開いたときも未登録の名前は残す。
      const names = sceneData.eventCommands || [];
      let o = '<option value="">' + (names.length ? '(選択)' : '(登録なし)') + '</option>';
      for (const name of names) {
        o += '<option value="' + ndEsc(name) + '"' + (name === n.element ? ' selected' : '') +
             '>' + ndEsc(name) + '</option>';
      }
      if (n.element && !names.includes(n.element)) {
        o += '<option selected value="' + ndEsc(n.element) + '">未登録: ' + ndEsc(n.element) + '</option>';
      }
      h += ndRow('コマンド', '<select class="strSel" title="config.json の eventCommands にこのシーン用のコマンドを登録してください" ' +
                 'onchange="ndPatch(' + n.id + ',{element:this.value})">' + o + '</select>');
    }
    if (n.kind === 'loadScene') {
      // 切り替え先（assets/scenes の保存済みシーン。空 = 今のシーンを読み直して最初から）。
      const files = (sceneData && sceneData.files) || [];
      let o = '<option value=""' + (!n.element ? ' selected' : '') +
              '>(今のシーン)</option>';
      for (const f of files) {
        o += '<option value="' + ndEsc(f) + '"' + (n.element === f ? ' selected' : '') +
             '>' + ndEsc(f) + '</option>';
      }
      if (n.element && !files.includes(n.element)) {
        o += '<option value="' + ndEsc(n.element) + '" selected>? ' + ndEsc(n.element) + '</option>';
      }
      h += ndRow('シーン', '<select class="strSel" title="切り替え先のシーン（assets/scenes）。' +
                 '(今のシーン) = 今のシーンを読み直して最初から。' +
                 'シミュレートを止める・Reset すると、切り替える前のシーンへ戻ります" ' +
                 'onchange="ndPatch(' + n.id + ',{element:this.value})">' + o + '</select>');
      // フェード（暗転）: 使うか・暗くなるまでの秒数（明けるのも同じ）・塗る色。使わない間は
      // 秒数と色を隠す（値はサーバーが覚えている = 付け直すと前の値に戻る）。
      const fadeOn = !!n.value;
      h += ndRow('フェード', '<label class="ndChk" title="画面を暗くしてから切り替え、新しいシーンで' +
                 '明ける（使わない = その場で切り替える）"><input type="checkbox"' +
                 (fadeOn ? ' checked' : '') + ' onchange="ndPatch(' + n.id +
                 ',{value:this.checked?1:0})">使う</label>');
      if (fadeOn) {
        h += ndRow('秒数 s', '<input class="num" type="number" step="0.1" min="0.05" max="10" ' +
                   'value="' + n.seconds + '" title="暗くなるまでの秒数（明けるのも同じ）" ' +
                   'onchange="ndPatch(' + n.id + ',{seconds:parseFloat(this.value)||0.5})">');
        h += ndRow('色', '<input class="col" type="color" value="' + n.color +
                   '" title="画面を塗る色" onchange="ndPatch(' + n.id + ',{color:this.value})">');
      }
    }
    if (n.kind === 'playAnim' || n.kind === 'onAnimEnd') {
      // クリップの名前は glTF に書かれたまま（日本語・空白も可）。
      const play = n.kind === 'playAnim';
      h += ndRow('名前', '<input class="txt" type="text" value="' + ndEsc(n.text || '') +
                 '" placeholder="' + (play ? '(設計のモーションへ戻す)' : '(どれでも)') +
                 '" title="glTF のアニメーションの名前（大文字小文字の違いは区別しない）" ' +
                 'onchange="ndPatch(' + n.id + ',{text:this.value.trim()})">');
      if (play) {
        // 名前が空（戻すだけ）なら、流し方とやり直しは使わない。
        if (n.text) {
          const opt = (v, t) => '<option value="' + v + '"' + (n.prop === v ? ' selected' : '') +
                                '>' + t + '</option>';
          h += ndRow('流し方', '<select class="strSel" onchange="ndPatch(' + n.id +
                     ',{prop:this.value})">' + opt('once', '1 回で戻る') + opt('loop', '繰り返す') +
                     opt('hold', '最後で止まる') + '</select>');
        }
        h += ndRow('つなぎ s', '<input class="num" type="number" step="0.05" min="0" max="5" value="' +
                   n.seconds + '" title="前の動きからなめらかにつなぐ秒数（0 = すぐ切り替える）" ' +
                   'onchange="ndPatch(' + n.id + ',{seconds:Math.max(0,parseFloat(this.value)||0)})">');
        if (n.text) {
          h += ndRow('やり直し', '<label class="ndChk" title="同じ動きを流している最中にもう一度発火したら、' +
                     '最初からやり直す（外す = 流している間は何もしない）"><input type="checkbox"' +
                     (n.value ? ' checked' : '') + ' onchange="ndPatch(' + n.id +
                     ',{value:this.checked?1:0})">する</label>');
        }
      }
    }
    if (n.kind === 'onMessage') {
      // 受ける名前（空 = どの名前でも）。シミュレート中は ▶ でここから送って試せる。
      h += ndRow('名前', '<input class="txt" type="text" maxlength="64" value="' +
                 ndEsc(n.element || '') + '" placeholder="(どの名前でも)" ' +
                 'title="受けるメッセージの名前（英数字と _ -）。計算式の message:名前・シミュレートの AI・event.send が送る" ' +
                 'onchange="ndPatch(' + n.id + ',{element:this.value})">' +
                 // 名前はサーバーが英数字と _ - に揃えて返す（clampNode）= そのまま埋め込める。
                 (n.element ? '<button class="ndMini" title="シミュレート中にこの名前のメッセージを送る" ' +
                              'onclick="sendEventMessage(&quot;' + ndEsc(n.element) +
                              '&quot;)">▶</button>' : ''));
    }
    if (n.kind === 'onTouch') {
      const opt = (v, t) => '<option value="' + v + '"' + (n.prop === v ? ' selected' : '') +
                            '>' + t + '</option>';
      h += ndRow('動き', '<select class="strSel" onchange="ndPatch(' + n.id +
                 ',{prop:this.value})">' + opt('enter', '触れた瞬間') + opt('leave', '離れた瞬間') +
                 opt('stroke', 'なでるごと') + '</select>');
      if (n.prop === 'stroke') {
        h += ndRow('長さ m', '<input class="num" type="number" step="0.05" min="0.02" max="5" value="' +
                   n.value + '" title="触れたままこの長さを動かすごとに発火する" ' +
                   'onchange="ndPatch(' + n.id + ',{value:parseFloat(this.value)||0.15})">');
      }
    }
    if (n.kind === 'onNear') {
      const opt = (v, t) => '<option value="' + v + '"' + (n.prop === v ? ' selected' : '') +
                            '>' + t + '</option>';
      h += ndRow('向き', '<select class="strSel" onchange="ndPatch(' + n.id +
                 ',{prop:this.value})">' + opt('enter', '近づいた') + opt('leave', '離れた') + '</select>');
      h += ndRow('距離 m', '<input class="num" type="number" step="0.1" min="0.1" value="' + n.value +
                 '" title="見ている人（HMD の頭か、見ているカメラ）から対象の中心までの水平の距離。' +
                 '離れたとするのはこの 1.1 倍から" ' +
                 'onchange="ndPatch(' + n.id + ',{value:parseFloat(this.value)||1.5})">');
    }
    if (n.kind === 'onKey' || n.kind === 'onPad' || n.kind === 'onHand') {
      const opt = (cur, v, t) => '<option value="' + v + '"' + (String(cur) === String(v) ? ' selected' : '') +
                                 '>' + t + '</option>';
      // 倒した量・引いた量。0 でない間、毎ステップ動く（「動き」は選べない）。
      const axisGroup = (list) => '<optgroup label="量">' + list.map(([a, t]) => opt(n.element, a, t)).join('') + '</optgroup>';
      const axis = (n.kind === 'onPad' ? PAD_AXES : n.kind === 'onHand' ? HAND_AXES : []).some(([a]) => a === n.element);
      if (n.kind === 'onKey') {
        h += ndRow('キー', '<input class="txt" type="text" maxlength="32" value="' + ndEsc(n.element || '') +
                   '" placeholder="(どのキーでも)" title="キーの名前（space enter escape left a 1 など）。⌨ を押してから' +
                   'キーを押しても入る" onchange="ndPatch(' + n.id + ',{element:this.value})">' +
                   '<button class="ndMini" title="押したキーを入れる" onclick="ndCaptureKey(this,' + n.id + ')">⌨</button>');
      } else if (n.kind === 'onHand') {
        h += ndRow('ボタン', '<select class="strSel" title="機種に無いボタンは押されない" onchange="ndPatch(' + n.id +
                   ',{element:this.value})">' + opt(n.element || '', '', '(どれでも)') +
                   HAND_BUTTONS.map(([b, t]) => opt(n.element, b, t)).join('') + axisGroup(HAND_AXES) + '</select>');
        h += ndRow('手', '<select class="strSel" onchange="ndPatch(' + n.id + ',{text:this.value})">' +
                   opt(n.text || '', '', '(どちらでも)') + opt(n.text, 'left', '左手') +
                   opt(n.text, 'right', '右手') + '</select>');
      } else {
        h += ndRow('ボタン', '<select class="strSel" onchange="ndPatch(' + n.id + ',{element:this.value})">' +
                   opt(n.element || '', '', '(どれでも)') +
                   PAD_BUTTONS.map((b) => opt(n.element, b, PAD_LABELS[b])).join('') + axisGroup(PAD_AXES) + '</select>');
        h += ndRow('パッド', '<select class="strSel" title="2 人で遊ぶときなど、1 台だけを見る" onchange="ndPatch(' +
                   n.id + ',{value:+this.value})">' + opt(n.value, 0, '(どれでも)') +
                   [1, 2, 3, 4].map((i) => opt(n.value, i, i + ' 台目')).join('') + '</select>');
      }
      if (!axis) h += ndRow('動き', '<select class="strSel" onchange="ndPatch(' + n.id + ',{prop:this.value})">' +
                 opt(n.prop, 'press', '押した') + opt(n.prop, 'release', '離した') +
                 opt(n.prop, 'hold', '押している間') + '</select>');
    }
    if (n.kind === 'appControl') {
      const opt = (v, t) => '<option value="' + v + '"' + ((n.prop || '') === v ? ' selected' : '') + '>' + t + '</option>';
      h += ndRow('操作', '<select class="strSel" title="一時停止の間もキー・パッド・HMD のボタンから動く" onchange="ndPatch(' +
                 n.id + ',{prop:this.value})">' + (n.prop ? '' : opt('', '(選んでください)')) +
                 opt('pause', '一時停止 / 再開') + opt('reset', '最初から（Reset）') + opt('slower', '時間を遅く') +
                 opt('faster', '時間を速く') + opt('mute', '音を消す / 戻す') + opt('opentable', '表（CSV）を選ぶ') +
                 opt('quit', 'アプリを終える') + '</select>');
      if (n.prop === 'opentable') {
        const tables = ((sceneData.formulas && sceneData.formulas.tables) || []).map((t) => t.name);
        if (n.element && !tables.includes(n.element)) tables.push(n.element);
        h += ndRow('表', '<select class="strSel" title="窓 / OpenXR モードの Windows だけ" onchange="ndPatch(' + n.id +
                   ',{element:this.value})"><option value="">(開いてから選ぶ)</option>' +
                   tables.map((t) => '<option' + (t === n.element ? ' selected' : '') + '>' + ndEsc(t) + '</option>').join('') +
                   '</select>');
      }
    }
    if (n.kind === 'setVar') {
      const names = typeof fVarNames === 'function' ? fVarNames() : [];
      h += ndRow('名前', '<input class="txt" type="text" maxlength="64" value="' +
                 ndEsc(n.element || '') + '" placeholder="(変数の名前)" title="計算式が var:名前 で読む変数' +
                 '（英数字と _ -。var: は付けない）' +
                 (names.length ? '。今ある変数: ' + ndEsc(names.join(', ')) : '') + '" ' +
                 'onchange="ndPatch(' + n.id + ',{element:this.value.trim().replace(/^var:/,&quot;&quot;)})">');
      h += ndRow('値', '<input class="num" type="number" step="any" value="' + n.value + '" ' +
                 'title="スティックなどの量から繋ぐと、この値 × 量" onchange="ndPatch(' + n.id + ',{value:parseFloat(this.value)||0})">');
      const opt = (v, t) => '<option value="' + v + '"' + ((n.prop || '') === v ? ' selected' : '') + '>' + t + '</option>';
      h += ndRow('送り方', '<select class="strSel" title="動いている間だけ = 押している間（スティックは倒している間）その値、' +
                 'ほかは 0。「押した」から繋ぐと 1 ステップだけの合図。足す = 回数を数える（計算式は increased(var:名前) で' +
                 '瞬間を知る）" onchange="ndPatch(' + n.id + ',{prop:this.value})">' +
                 opt('', '置き換える') + opt('while', '動いている間だけ') + opt('add', '足す') + '</select>');
    }
    if (n.kind === 'onGrab' || n.kind === 'onTouch') {
      // 受ける入力の種類（全部 = どれでも）。既定の pickup はマウスと XR の手、
      // pickup_touch はタッチ（ブラウザの指・スマホの画面モード）。
      const srcs = n.text ? n.text.split('|') : ['mouse', 'touch', 'hand'];
      const src = (k, t) => '<label class="ndChk"><input type="checkbox" data-src="' + k + '"' +
                            (srcs.includes(k) ? ' checked' : '') + ' onchange="ndSourceChange(' +
                            n.id + ',this)">' + t + '</label>';
      h += ndRow('入力', '<span title="' + (n.kind === 'onGrab'
                   ? 'この入力で掴んだときだけ発火する（全部 = どれでも）。手 = XR のコントローラの握りボタン'
                   : 'この入力が触れたときだけ発火する（全部 = どれでも）。マウス・タッチ = 押している間、' +
                     '手 = XR のコントローラを近づけている間') + '">' +
                 src('mouse', 'マウス') + src('touch', 'タッチ') + src('hand', '手') + '</span>');
    }
    if (n.kind === 'onMouseDrag' || n.kind === 'onWheel') {
      // ボタン（ドラッグだけ）と、押していなければならない修飾キー。Ctrl 無しの左ドラッグは
      // 物を掴む方（掴んでいる間）で、ここへは来ない。
      if (n.kind === 'onMouseDrag') {
        const opt = (v, t) => '<option value="' + v + '"' + ((n.element || '') === v ? ' selected' : '') +
                              '>' + t + '</option>';
        h += ndRow('ボタン', '<select class="strSel" onchange="ndPatch(' + n.id +
                   ',{element:this.value})">' + opt('', '(どれでも)') + opt('left', '左') +
                   opt('middle', '中') + opt('right', '右') + '</select>');
      }
      const keys = (n.text || '').split('+');
      const key = (k, t) => '<label class="ndChk"><input type="checkbox" data-key="' + k + '"' +
                            (keys.includes(k) ? ' checked' : '') + ' onchange="ndKeysChange(' +
                            n.id + ',this)">' + t + '</label>';
      h += ndRow('キー', '<span title="押していなければならない修飾キー（無し = 問わない）">' +
                 key('ctrl', 'Ctrl') + key('shift', 'Shift') + key('alt', 'Alt') + '</span>');
    }
    if (n.kind === 'cameraRotate' || n.kind === 'cameraPan' || n.kind === 'cameraZoom') {
      h += ndRow('感度', '<input class="num" type="number" step="0.1" min="-100" max="100" ' +
                 'title="倍率（0 = 1 倍、負 = 向きが逆）" value="' + (n.value || 0) +
                 '" onchange="ndPatch(' + n.id + ',{value:parseFloat(this.value)||0})">');
      // マウスではなくキーやボタンから繋いだときに動く量。
      const v = n.vec || { x: 0, y: 0 };
      const zoom = n.kind === 'cameraZoom';
      const num = (axis, title) => '<input class="num" type="number" step="any" style="width:52px" title="' + title +
        '" value="' + (v[axis] || 0) + '" onchange="ndPatch(' + n.id + ',{vec:{x:' + (axis === 'x' ? 'parseFloat(this.value)||0' : v.x || 0) +
        ',y:' + (axis === 'y' ? 'parseFloat(this.value)||0' : v.y || 0) + ',z:0}})">';
      const unit = (n.kind === 'cameraRotate' ? '度' : zoom ? '刻み' : 'px') +
                   '。キー・パッド・HMD のボタンから繋いだとき、押した 1 回で動く量（「押している間」なら 1 秒あたり）';
      h += ndRow(zoom ? 'キーで' : 'キーで 右 / 上', num('x', (zoom ? '寄る量（負 = 離れる）、' : '右へ（負 = 左）、') + unit) +
                 (zoom ? '' : num('y', '上へ（負 = 下）、' + unit)));
    }
    if (n.kind === 'grabPull') {
      h += ndRow('強さ倍率', '<input class="num" type="number" step="0.1" ' +
                 'min="0.1" max="10" title="1 = 既定のばね（SceneConfig.h）" ' +
                 'value="' + n.value + '" onchange="ndPatch(' + n.id +
                 ',{value:parseFloat(this.value)||1})">');
    }
    h += '</div>';
    // ポート。トリガーは右に出力、アクションは左に入力（Node-RED の向き）。
    h += def.trigger
      ? '<span class="ndPort out" data-out="' + n.id +
        '" title="ここからアクションへドラッグで接続"></span>'
      : '<span class="ndPort in" data-in="' + n.id + '"></span>';
    return h + '</div>';
  }

  // メッセージを送る（イベントの「メッセージを受けたら」へ。シミュレート中だけ効く）。
  function sendEventMessage(name) {
    if (!sceneData || sceneData.mode === 'editor') {
      uiAlert('メッセージはシミュレート中だけ送れます');
      return;
    }
    send('event.send', { name: name });
  }

  function ndWirePath(p1, p2) {
    const dx = Math.max(30, Math.abs(p2.x - p1.x) * 0.5);
    return 'M' + p1.x + ',' + p1.y + ' C' + (p1.x + dx) + ',' + p1.y + ' ' +
           (p2.x - dx) + ',' + p2.y + ' ' + p2.x + ',' + p2.y;
  }

  // 線を引き直す。posOverride があれば（= ドラッグ中）、サーバー座標では
  // なく DOM の現在位置で描く - 動かしている最中も線が付いてくるように。
  function ndDrawWires(posOverride) {
    if (ndKind === 'formula') { fDrawWires(posOverride); return; }
    const g = currentGraph();
    const pt = (id, out) => {
      const p = posOverride && posOverride[id];
      const n = nodeById(id);
      if (!p && !n) return null;
      const x = p ? p.x : n.x, y = p ? p.y : n.y;
      return { x: x + (out ? NODE_W : 0), y: y + PORT_Y };
    };
    let h = '';
    for (const w of g.wires || []) {
      const p1 = pt(w.from, true), p2 = pt(w.to, false);
      if (!p1 || !p2) continue;
      const d = ndWirePath(p1, p2);
      // 見える線 + 太い透明の当たり判定（細線はクリックできない）。
      h += '<path class="wire" d="' + d + '"/>' +
           '<path class="wireHit" d="' + d + '" onclick="ndRemoveWire(' +
           w.from + ',' + w.to + ')"><title>クリックで切断</title></path>';
    }
    if (ndWireDrag) {
      h += '<path class="wire drag" d="' +
           ndWirePath({ x: ndWireDrag.x1, y: ndWireDrag.y1 },
                      { x: ndWireDrag.x2, y: ndWireDrag.y2 }) + '"/>';
    }
    document.getElementById('ndWires').innerHTML = h;
  }
  function ndRedrawLocal() {
    const pos = {};
    for (const el of document.querySelectorAll('#ndNodes .ndNode')) {
      pos[parseInt(el.dataset.id, 10)] =
        { x: parseFloat(el.style.left), y: parseFloat(el.style.top) };
    }
    ndDrawWires(pos);
  }

  function renderNodeEditor(force) {
    const panel = document.getElementById('nodeEd');
    // Editor Camera のページ専用。モードは問わない: シミュレートを回しながら
    // 発火バッジ（⚡n）で動きを確かめる使い方があるため。編集コマンド自体は
    // サーバー側でもエディタカメラ限定で弾かれる。
    const show = nodeEdOpen && !!sceneData && isEditorCam() && owner;
    panel.hidden = !show;
    panel.classList.toggle('preview', !!ndPreview);
    if (!show) { ndGraphKey = ''; return; }
    if (ndKind === 'formula') { renderFormulaEditor(force); return; }

    fvRenderCrumbs();
    const g = currentGraph();
    // グラフか選択肢（名前・数）が変わったときだけ組み直す。操作中
    // （ドラッグ / ノード内の入力にフォーカス）は据え置き - キーを更新しない
    // ので、操作が終わった次のポーリングで最新版に揃う。
    const optKey =
      (sceneData.objects || []).map((o) => o.index + ':' + (o.name || '')).join(',') +
      '|' + (sceneData.lights || []).map((l) => l.index + ':' + (l.name || '')).join(',') +
      '|' + (sceneData.cameras || []).filter((c) => c.active !== false)
              .map((c) => c.index).join(',') + '|' + uiNodeOptKey() + '|' +
      ((sceneData.audio && sceneData.audio.sources) || []).map((a) => a.name).join(',');
    const key = 'e@' + JSON.stringify(g) + '@' + optKey + '@' +
      eventAssets().map((a) => a.name).join(',') + '@' +
      formulaAssets().map((a) => a.name).join(',');
    if (!force && key === ndGraphKey) return;
    const canvas = document.getElementById('ndCanvas');
    if (ndDrag || ndWireDrag ||
        (canvas.contains(document.activeElement) &&
         document.activeElement !== document.body)) {
      return;
    }
    ndGraphKey = key;

    // 見出しのアセット選択（イベントと計算式の両方）。
    ndFillAssetSelect();

    let h = '';
    for (const n of g.nodes || []) {
      const def = NODE_DEF[n.kind];
      if (!def) continue;
      h += ndNodeHtml(n, def);
    }
    document.getElementById('ndNodes').innerHTML = h ||
      '<div class="ndEmpty">' + (currentAsset()
        ? 'このイベントにはノードがありません。キャンバスを右クリックして追加してください。'
        : 'イベントアセットがありません。Assets パネルの右クリックの「新しいイベント…」で作るか、⚡ タイルから選んでください。') +
      '</div>';
    ndFitCanvas(g.nodes);
    ndDrawWires();
  }

  // ノードの移動と結線。pointer events を #ndNodes に委譲で付ける。
  {
    const canvas = document.getElementById('ndCanvas');
    const nodesEl = document.getElementById('ndNodes');
    // 画面の点 → キャンバスの座標（拡縮前。ノードの x / y と同じ物差し）。
    const canvasPos = (e) => {
      const r = canvas.getBoundingClientRect();
      return { x: (e.clientX - r.left - ndPanX) / ndScale,
               y: (e.clientY - r.top - ndPanY) / ndScale };
    };

    // ホイール = カーソルの位置を中心に拡縮（ノードの上でも。1 刻み ≈ 14%）。
    // タッチパッドのピンチ（Ctrl 付きの細かいホイール）も同じ。
    canvas.addEventListener('wheel', (e) => {
      if (!nodeEdOpen) return;
      e.preventDefault();
      let d = e.deltaY;
      if (e.deltaMode === 1) d *= 16;                       // 行単位
      else if (e.deltaMode === 2) d *= canvas.clientHeight; // ページ単位
      const k = e.ctrlKey ? 0.01 : 0.0015;
      ndSetScale(ndScale * Math.exp(-Math.max(-300, Math.min(300, d)) * k), e.clientX, e.clientY);
    }, { passive: false });

    // 移動 = 中ボタンのドラッグ（どこでも）か、何もない所の左ボタンのドラッグ。
    // 掴んだ所がカーソルに付いてくる。
    let ndPan = null;
    canvas.addEventListener('pointerdown', (e) => {
      if (ndDrag || ndWireDrag) return;
      const onItem = e.target.closest && e.target.closest('.ndNode, path.wireHit');
      if (!(e.button === 1 || (e.button === 0 && !onItem))) return;
      ndPan = { id: e.pointerId, x: e.clientX, y: e.clientY, px: ndPanX, py: ndPanY };
      canvas.setPointerCapture(e.pointerId);
      canvas.classList.add('panning');
      e.preventDefault();
      // preventDefault で焦点が動かなくなるので、ノードの欄に入ったままの焦点はここで外す
      // （入ったままだと組み直しが止まる = renderFormulaEditor の約束）。
      const a = document.activeElement;
      if (a && a !== document.body && canvas.contains(a) && typeof a.blur === 'function') a.blur();
    });
    canvas.addEventListener('pointermove', (e) => {
      if (!ndPan || e.pointerId !== ndPan.id) return;
      ndPanX = ndPan.px + (e.clientX - ndPan.x);
      ndPanY = ndPan.py + (e.clientY - ndPan.y);
      ndApplyView();
    });
    const endPan = (e) => {
      if (!ndPan || e.pointerId !== ndPan.id) return;
      ndPan = null;
      canvas.classList.remove('panning');
    };
    canvas.addEventListener('pointerup', endPan);
    canvas.addEventListener('pointercancel', endPan);
    // 中ボタンの既定の動き（Windows の自動スクロール・Linux の貼り付け）を止める。
    canvas.addEventListener('mousedown', (e) => { if (e.button === 1) e.preventDefault(); });
    canvas.addEventListener('auxclick', (e) => { if (e.button === 1) e.preventDefault(); });
    // 関数の箱は formulaview.js で開く。入力欄のダブルクリックは文字選択に残す。
    canvas.addEventListener('dblclick', (e) => {
      if (e.target.closest('input, textarea, select, button, .ndDel, .ndPort, path.wireHit, [data-fvgroup], .fvPin')) return;
      const node = e.target.closest('.ndNode');
      if (node) {
        previewGraphNode(node);
        return;
      }
      ndFitView();
    });

    nodesEl.addEventListener('pointerdown', (e) => {
      if (!owner || ndPreview) return;
      if (e.button !== 0) return;   // ノードの移動・線を引くのは左ボタンだけ（中ボタンは移動）
      const fout = e.target.closest('[data-fout]');
      // 階層で見せている計算式（テキストが正）は線を引いて直さない（📝 数式で直す）。
      if (fout && ndKind === 'formula' && fvActive()) return;
      if (fout) {
        const id = parseInt(fout.dataset.fout, 10);
        const port = parseInt(fout.dataset.port, 10) || 0;
        const n = fNodeById(id);
        if (!n) return;
        const y = n.y + FPORT_Y0 + port * FPORT_DY;
        ndWireDrag = { kind: 'formula', from: id, fromPort: port,
                       x1: n.x + NODE_W, y1: y, x2: n.x + NODE_W, y2: y };
        nodesEl.setPointerCapture(e.pointerId);
        e.preventDefault();
        ndRedrawLocal();
        return;
      }
      const out = e.target.closest('[data-out]');
      if (out) {
        const id = parseInt(out.dataset.out, 10);
        const n = nodeById(id);
        if (!n) return;
        ndWireDrag = { from: id, x1: n.x + NODE_W, y1: n.y + PORT_Y,
                       x2: n.x + NODE_W, y2: n.y + PORT_Y };
        nodesEl.setPointerCapture(e.pointerId);
        e.preventDefault();
        ndRedrawLocal();
        return;
      }
      // 見出し行の ✕ はドラッグの始まりにしない: ここでポインタを
      // キャプチャすると、続く click がキャプチャ先（nodesEl）へ送られて
      // ✕ の onclick が呼ばれなかった（✕ が効かない、の正体）。
      if (e.target.closest('.ndDel')) return;
      const head = e.target.closest('[data-drag]');
      if (head) {
        const el = head.closest('.ndNode');
        const p = canvasPos(e);
        ndDrag = { id: parseInt(head.dataset.drag, 10), el: el,
                   startX: e.clientX, startY: e.clientY,
                   offX: p.x - parseFloat(el.style.left),
                   offY: p.y - parseFloat(el.style.top) };
        // 見出しをダブルクリックしたときの送信先をノード内に保つ。
        head.setPointerCapture(e.pointerId);
        e.preventDefault();
      }
    });
    nodesEl.addEventListener('pointermove', (e) => {
      if (ndDrag) {
        // ダブルクリック中のわずかな揺れで位置編集を送らない。
        if (ndDrag.x === undefined && Math.hypot(e.clientX - ndDrag.startX, e.clientY - ndDrag.startY) < 3) return;
        const p = canvasPos(e);
        ndDrag.x = Math.max(0, Math.round(p.x - ndDrag.offX));
        ndDrag.y = Math.max(0, Math.round(p.y - ndDrag.offY));
        ndDrag.el.style.left = ndDrag.x + 'px';
        ndDrag.el.style.top = ndDrag.y + 'px';
        ndGrowCanvas(ndDrag.x, ndDrag.y);
        ndRedrawLocal();
        return;
      }
      if (ndWireDrag) {
        const p = canvasPos(e);
        ndWireDrag.x2 = p.x;
        ndWireDrag.y2 = p.y;
        ndRedrawLocal();
      }
    });
    const finish = (e) => {
      if (ndDrag) {
        // 動かした結果だけ送る（ドラッグ中はローカルの見た目だけ）。
        if (ndDrag.x !== undefined) {
          if (ndKind === 'formula' && fvActive()) {
            fvMoved(ndDrag.id, ndDrag.x, ndDrag.y);  // 階層の見え方の位置はこのページだけ
          } else if (ndKind === 'formula') {
            fPatch(ndDrag.id, { x: ndDrag.x, y: ndDrag.y });
          } else {
            send('edit.node.set',
                 ndArgs({ id: ndDrag.id, x: ndDrag.x, y: ndDrag.y }));
          }
          ndGraphKey = '';  // 移動したときだけ次のポーリングで描き直す
        }
        ndDrag = null;
        return;
      }
      if (ndWireDrag && ndWireDrag.kind === 'formula') {
        // 入力ポートの ● の上で離す。ノードの上（● 以外）なら、離した高さに
        // 一番近い入力ポートへ。
        const el = document.elementFromPoint(e.clientX, e.clientY);
        const portEl = el && el.closest ? el.closest('[data-fin]') : null;
        let to = null, port = 0;
        if (portEl) {
          to = parseInt(portEl.dataset.fin, 10);
          port = parseInt(portEl.dataset.port, 10) || 0;
        } else {
          const nodeEl = el && el.closest ? el.closest('.ndNode') : null;
          if (nodeEl) {
            const id = parseInt(nodeEl.dataset.id, 10);
            const n = fNodeById(id);
            const def = n ? FNODE_DEF[n.type] : null;
            if (def && def.ins.length) {
              const p = canvasPos(e);
              let best = 0, bd = 1e9;
              def.ins.forEach((_, i) => {
                const d = Math.abs(p.y - (n.y + FPORT_Y0 + i * FPORT_DY));
                if (d < bd) { bd = d; best = i; }
              });
              to = id;
              port = best;
            }
          }
        }
        if (to !== null && to !== ndWireDrag.from) {
          // 答えを待つ間に ndWireDrag は空になるので、送る中身を先に作っておく。
          const wire = fArgs({ from: ndWireDrag.from, fromPort: ndWireDrag.fromPort,
                               to: to, port: port });
          fEditAllowed().then((ok) => { if (ok) send('edit.fwire.add', wire); });
        }
        ndWireDrag = null;
        ndGraphKey = '';
        ndRedrawLocal();
        return;
      }
      if (ndWireDrag) {
        // どのアクションノードの上で離してもよい（in ポートちょうどでなくて
        // 可）。向きの検証はサーバー側にもある。
        const el = document.elementFromPoint(e.clientX, e.clientY);
        const nodeEl = el && el.closest ? el.closest('.ndNode') : null;
        if (nodeEl) {
          const id = parseInt(nodeEl.dataset.id, 10);
          const n = nodeById(id);
          if (n && NODE_DEF[n.kind] && !NODE_DEF[n.kind].trigger &&
              id !== ndWireDrag.from) {
            send('edit.wire.add', ndArgs({ from: ndWireDrag.from, to: id }));
          }
        }
        ndWireDrag = null;
        ndGraphKey = '';
        ndRedrawLocal();
      }
    };
    nodesEl.addEventListener('pointerup', finish);
    nodesEl.addEventListener('pointercancel', () => {
      ndDrag = null;
      ndWireDrag = null;
      ndGraphKey = '';
    });

    // 右クリック: 何もない所ならノードの追加（押した場所に置く）とイベントの
    // 作成 / 削除、ノードの上ならそのノードの削除。ブラウザ既定のメニューは
    // 出さない（キャンバスは作業面なので、こちらのメニューが要る）。
    canvas.addEventListener('contextmenu', (e) => {
      if (ndPreview) { e.preventDefault(); return; }
      if (!owner) return;
      const nodeEl = e.target.closest ? e.target.closest('.ndNode') : null;
      if (nodeEl) {
        const id = parseInt(nodeEl.dataset.id, 10);
        if (ndKind === 'formula' && fvActive()) {
          const it = fvItemFromNum(id);
          if (it && it.type === 'box') {
            showContextMenu(e, [
              { head: (it.group.isSection ? '▦ ' : 'ƒ ') + it.group.func +
                      (it.group.library ? '（標準ライブラリ）' : '（' + it.group.line + ' 行目）') },
              { label: '▸ 中を開く', onClick: () => fvGo(it.group.id) },
              { label: '📝 数式のこの行を開く',
                onClick: () => openFormulaTextAt(ndFormula, fvTextLine(it.group)) },
            ]);
            return;
          }
          if (!it || it.type === 'pin' || it.type === 'pout') {
            e.preventDefault();
            return;
          }
        }
        let head = 'ノード';
        if (ndKind === 'formula') {
          const n = fNodeById(id);
          const def = n ? FNODE_DEF[n.type] : null;
          if (def) head = '🧮 ' + def.label;
        } else {
          const n = nodeById(id);
          const def = n ? NODE_DEF[n.kind] : null;
          if (def) head = def.icon + ' ' + def.label;
        }
        const items = [{ head: head }];
        if (ndKind === 'formula') {
          const n = fNodeById(id), f = currentFormula();
          if (f && f.fromText) {  // テキストの式: 名前とコメントはテキストに書く
            items.push({ label: '📝 数式のこの行を開く' + (n && n.line ? '（' + n.line + ' 行目）' : ''),
                         onClick: () => openFormulaTextAt(ndFormula, (n && n.line) || 0) });
          } else if (n) {
            items.push({ label: '🏷 名前を付ける…', onClick: () => fNameNode(n) });
            items.push({ label: '💬 コメントを付ける…', onClick: () => fNoteNode(n) });
          }
        }
        items.push({ label: '✕ このノードを削除', danger: true, onClick: () => ndRemoveNode(id) });
        showContextMenu(e, items);
        return;
      }
      const p = canvasPos(e);
      if (ndKind === 'formula') {
        const f = currentFormula();
        showContextMenu(e, fNodeMenuItems(p.x, p.y).concat([
          { sep: true },
          { label: '🧮 新しい計算式…', onClick: newFormulaAsset },
          f && { label: '🗑 「' + f.name + '」を削除', danger: true,
                 onClick: () => removeFormulaAsset(f.name) },
        ]));
        return;
      }
      const asset = currentAsset();
      showContextMenu(e, nodeMenuItems(p.x, p.y).concat([
        { sep: true },
        { label: '✨ 新しい共通イベント…', onClick: () => newEventAsset(true) },
        asset && { label: '🗑 「' + asset.name + '」を削除', danger: true,
                   onClick: () => removeEventAsset(asset.name) },
      ]));
    });
  }

  // ---- Inspector のイベント節 -----------------------------------------------
  // オブジェクトと World は「付いているイベントアセット」の一覧（Unity の
  // コンポーネント欄）。付けられるのはこの 2 つだけで、ライトとカメラは
  // 付け先になれないので「そのライト / カメラを対象にしているノード」を
  // 読み取り専用で並べる（どのアセットの中に居るかも出す）。
  const ndListKey = {};   // 一覧ごとの前回の中身（DOM を無駄に組み直さない）

  function renderEventAttachments(listId, pickId, names, target) {
    const list = document.getElementById(listId);
    const pick = document.getElementById(pickId);
    if (!list || !pick) return;
    const assets = eventAssets();
    const attached = names || [];
    const free = assets.filter((a) => attached.indexOf(a.name) < 0);
    const key = attached.join(',') + '@' + assets.map((a) => a.name).join(',') +
                '#' + target;
    if (ndListKey[listId] === key) return;
    // 開いている（フォーカス中の）セレクトは触らない - 選ぼうとしている
    // 最中に中身が入れ替わると選べない。
    if (document.activeElement === pick) return;
    ndListKey[listId] = key;

    list.innerHTML = attached.length
      ? attached.map((name) => {
          const a = assets.find((x) => x.name === name);
          const n = a ? (a.nodes || []).length : 0;
          // data-event / data-owner は右クリックメニューの手がかり。
          return '<div class="ndItem" data-event="' + name + '" data-owner="' +
            (target === 'sel' ? (mySelectedDesc() ? mySelectedDesc().index : -1)
                              : target) + '">' +
            '<span class="link" title="ノードエディタで開く" ' +
            'onclick="openEventAsset(\'' + name + '\')">⚡ ' + ndEsc(name) +
            '</span><span class="sub">' + n + ' ノード</span>' +
            '<span class="x" title="外す" onclick="detachEvent(\'' + name +
            '\',' + (target === 'sel' ? '\'sel\'' : target) + ')">✕</span>' +
            '</div>';
        }).join('')
      : '<div class="edHint">イベントは付いていません。</div>';

    pick.innerHTML = free.length
      ? free.map((a) => '<option value="' + ndEsc(a.name) + '">' +
                        ndEsc(a.name) + '</option>').join('')
      : '<option value="">(付けられるイベントがありません)</option>';
    pick.disabled = free.length === 0;
  }

  // ライト / カメラを対象にしているノードの一覧（読み取り専用）。
  function renderNodesFor(targetKind, index, listId) {
    const el = document.getElementById(listId);
    if (!el) return;
    const rows = [];
    for (const a of eventAssets()) {
      for (const n of a.nodes || []) {
        const def = NODE_DEF[n.kind];
        if (!def || def.target !== targetKind || n.target !== index) continue;
        const wires = (a.wires || [])
          .filter((w) => w.from === n.id || w.to === n.id).length;
        rows.push({ asset: a.name, node: n, def: def, wires: wires });
      }
    }
    el.innerHTML = rows.length
      ? rows.map((r) =>
          '<div class="ndItem">' +
          '<span class="link" title="ノードエディタで開く" onclick="openEventAsset(\'' +
          r.asset + '\')">' + r.def.icon + ' ' + r.def.label + '</span>' +
          (r.node.fired ? '<span class="ndFire" title="発火回数">⚡' +
                          r.node.fired + '</span>' : '') +
          '<span class="sub">' + ndEsc(r.asset) + ' ／ ' + r.wires + ' 接続</span>' +
          '<span class="x" title="ノードを削除" onclick="ndRemoveNodeIn(\'' +
          r.asset + '\',' + r.node.id + ')">✕</span></div>').join('')
      : '<div class="edHint">この対象のノードはまだありません。' +
        'イベントアセットを作って「＋」から追加してください。</div>';
  }
  // 一覧からの削除は、その行が属するアセットに対して送る（今の編集対象とは
  // 限らないため）。
  function ndRemoveNodeIn(asset, id) {
    send('edit.node.remove', { asset: asset, id: id });
  }

  // アセットパネルの見出し（#asStatus）の文。サーバーのステータス（名前の
  // 変更・テレインの保存などの結果）と、ブラウザ側の知らせ（名前に使えない
  // 文字など）の両方を出し、出してから AS_STATUS_MS たったら消す。
  const AS_STATUS_MS = 8000;
  let asStatusText = '';
  let asStatusAt = 0;
  let asStatusSeq = null;  // 最後に見たサーバーの statusSeq（null = まだ見ていない）
  function showAssetStatus(text) {
    asStatusText = text;
    asStatusAt = Date.now();
    renderAssetStatus();
  }
  function renderAssetStatus() {
    const el = document.getElementById('asStatus');
    if (!el) return;  // キャッシュされた古い index.html
    const shown = Date.now() - asStatusAt < AS_STATUS_MS ? asStatusText : '';
    if (el.textContent !== shown) el.textContent = el.title = shown;
  }
  // サーバーのステータスは番号（statusSeq）が変わったときだけ出し直す = 同じ文が
  // 続けて来ても出る。読み込んだ直後の古い文は出さない（最初は番号を覚えるだけ）。
  function noteServerStatus(seq, text) {
    if (asStatusSeq !== null && seq !== asStatusSeq) showAssetStatus(text);
    asStatusSeq = seq;
    renderAssetStatus();
  }

  // シミュレート → エディタに戻ったら、必ず Editor Camera のページへ移る。
  // 編集操作（Inspector・ギズモ・アセットパネル）はそのページでしかできない
  // ので、Camera 1 などで走らせて止めたあとに手で移る手間を省く。判定は
  // ポーリングで見た「前回のモード」との差分なので、どのページ・どの経路
  // （ヘッダーのボタン、他のページからの切替）で戻っても同じ。開いた直後の
  // 1 回目（前回が無い）は移らない = エディタ中に Camera 1 のページを開いて
  // 観察するのは今までどおりできる。プレビュー窓（?popup=1）は見るための
  // 窓なので移らない（元のページが移り、窓はそこで閉じる）。
  let lastSeenMode = null;
  function followEditorCamera(prevMode) {
    if (prevMode !== 'simulate' || sceneData.mode !== 'editor') return false;
    if (document.body.classList.contains('popup') || isEditorCam()) return false;
    const e = (sceneData.editorCam !== undefined) ? sceneData.editorCam : 0;
    location.href = camPath(e);
    return true;
  }

  // 大きな計算式の転送・解析中に次の取得を積むと、通電などのキー入力まで遅れる。
  let scenePolling = false;
  async function pollScene() {
    if (scenePolling) return;
    scenePolling = true;
    try {
      const r = await fetch('scene');
      if (!r.ok) return;
      sceneData = await r.json();
      const prevMode = lastSeenMode;
      lastSeenMode = sceneData.mode;
      if (followEditorCamera(prevMode)) return;  // ページを離れるので描かない
      applyFieldLimits();
      noteSceneChanges(sceneData);
      const status = sceneData.status || '';
      if (xmlEdOpen && xmlEdWaiting) {
        fillUiXml();  // UI の中身を待っている（選び直しは開いたとき・↻ のときだけ）
      } else if (xmlEdOpen) {
        document.getElementById('xmStatus').textContent = status;
      }
      noteServerStatus(sceneData.statusSeq, status);
      renderCameras();
      renderHierarchy();
      renderInspector();
      renderEditor();
      renderAssets();
      renderNodeEditor();
    } catch (e) { /* 次の回で再試行 */ }
    finally { scenePolling = false; }
  }
  // 後ろに読む terrain*.js（renderEditor / renderAssets が使う）の実行を
  // 待ってから回し始める。
  // DOMContentLoaded は body 末尾のスクリプトが全部走ったあとに来る。
  window.addEventListener('DOMContentLoaded', () => {
    setInterval(pollScene, 500);
    pollScene();
  });
