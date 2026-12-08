// XR カメラ（一人称のリグ）のブラウザ側。app.js の後に読む classic script
// （sceneData・send・owner・setField などは app.js のグローバル）。
//
// * XR カメラのページでは W / S / A / D = 歩く、Q / E = 回る、Space / C = 上下
//   （fly）、Shift = 走る を xr.move として送る（運転の代わり。物に載っている
//   XR カメラは運転のまま = 車に載って運転する使い方）。押している間は 250 ms
//   ごとに送り直し、ttl 1 s を付ける = タブが閉じても歩き続けない。
// * ゲームパッド: 左スティック = 歩く、右スティック X = 回る、A / B = 上下、
//   左スティック押し込み（L3）= 走る。
// * 見回しは Ctrl 無しの右ドラッグ（app.js の pointerdown）とタッチの 1 本指。
//   サーバーは XR カメラのマウスのドラッグをボタンによらず見回しにする。
// * Inspector の選択カメラ節に XR の欄（secCam の #cmXr）。

  // そのカメラの XR の設定（XR でなければ null）。
  function xrCamOf(i) {
    const c = sceneData && sceneData.cameras && sceneData.cameras[i];
    return (c && c.xr) ? c.xr : null;
  }
  function myXrCam() { return sceneData ? xrCamOf(sceneData.camera) : null; }
  // このページのカメラが歩く XR カメラか（物に載っていれば運転を優先）。
  function xrWalking() {
    const x = myXrCam();
    return !!x && !(x.body >= 0);
  }

  // ---- 移動の入力 ----------------------------------------------------------
  const xrKeys = { w: false, s: false, a: false, d: false, q: false, e: false,
                   c: false, space: false, shift: false };
  let xrLast = null;       // 最後に送った値
  let xrIdleTicks = 0;
  function xrKeyName(e) {
    if (e.key === ' ') return 'space';
    if (e.key === 'Shift') return 'shift';
    return e.key.toLowerCase();
  }
  function xrKey(e, down) {
    const key = xrKeyName(e);
    if (!(key in xrKeys)) return;
    // 離したキーは条件によらず下ろす（押している間にページの状態が変わっても
    // 押しっぱなしにしない）。
    if (!down) {
      if (xrKeys[key]) { xrKeys[key] = false; }
      return;
    }
    if (e.ctrlKey || e.altKey || e.metaKey) return;
    if (focusInField()) return;
    if (!owner || !xrWalking()) return;
    if (typeof nodeEdOpen !== 'undefined' && nodeEdOpen) return;
    if (typeof xmlEdOpen !== 'undefined' && xmlEdOpen) return;
    if (key !== 'shift') e.preventDefault();
    xrKeys[key] = true;
  }
  document.addEventListener('keydown', (e) => xrKey(e, true));
  document.addEventListener('keyup', (e) => xrKey(e, false));
  window.addEventListener('blur', () => {
    for (const k in xrKeys) xrKeys[k] = false;
  });

  // ゲームパッド（標準マッピング）。運転と同じ遊びの扱い（padAxis / padButton は app.js）。
  function xrReadPad() {
    if (!navigator.getGamepads) return null;
    let pads;
    try { pads = navigator.getGamepads(); } catch (_) { return null; }
    let out = null;
    for (const gp of pads || []) {
      if (!gp || !gp.connected) continue;
      if (!out) out = { x: 0, z: 0, y: 0, turn: 0, run: false };
      const big = (a, b) => (Math.abs(b) > Math.abs(a) ? b : a);
      out.x = big(out.x, padAxis(gp, 0));
      out.z = big(out.z, -padAxis(gp, 1));
      out.turn = big(out.turn, padAxis(gp, 2));
      out.y = big(out.y, padButton(gp, 0) - padButton(gp, 1));
      out.run = out.run || padButton(gp, 10) > 0.5;
    }
    return out;
  }

  setInterval(() => {
    const can = owner && xrWalking() &&
        !(typeof nodeEdOpen !== 'undefined' && nodeEdOpen) &&
        !(typeof xmlEdOpen !== 'undefined' && xmlEdOpen);
    const k = xrKeys;
    let cur = { x: 0, z: 0, y: 0, turn: 0, run: false };
    if (can) {
      cur = {
        x: (k.d ? 1 : 0) - (k.a ? 1 : 0),
        z: (k.w ? 1 : 0) - (k.s ? 1 : 0),
        y: (k.space ? 1 : 0) - (k.c ? 1 : 0),
        turn: (k.e ? 1 : 0) - (k.q ? 1 : 0),
        run: k.shift,
      };
      const pad = xrReadPad();
      if (pad) {
        for (const n of ['x', 'z', 'y', 'turn']) {
          if (Math.abs(pad[n]) > Math.abs(cur[n])) cur[n] = pad[n];
        }
        cur.run = cur.run || pad.run;
      }
      for (const n of ['x', 'z', 'y', 'turn']) cur[n] = Math.round(cur[n] * 100) / 100;
    }
    const any = cur.x || cur.z || cur.y || cur.turn;
    const changed = !xrLast || cur.x !== xrLast.x || cur.z !== xrLast.z ||
        cur.y !== xrLast.y || cur.turn !== xrLast.turn || cur.run !== xrLast.run;
    xrIdleTicks = any ? xrIdleTicks + 1 : 0;
    // 止まっている間は送らない（最後の 0 は変化として 1 回だけ送る）。
    if (!changed && (!any || xrIdleTicks % 5 !== 0)) return;
    // XR カメラのページでなく、送ったことも無ければ何もしない。
    if (!xrLast && !any) { xrLast = cur; return; }
    xrLast = cur;
    if (!owner) return;
    send('xr.move', Object.assign({ ttl: 1.0 }, cur));
  }, 50);

  // ---- カメラの追加（Cameras の見出しの ＋）---------------------------------
  function addCameraMenu(ev) {
    showContextMenu(ev, [
      { label: '🎥 カメラ', hint: 'オービット（注視点のまわりを回る）',
        onClick: () => send('edit.camera.add') },
      { label: '🥽 XR カメラ', hint: '一人称（歩く・見回す）',
        onClick: () => send('edit.camera.add', { xr: true }) },
    ]);
  }

  // ---- Inspector の選択カメラ節の XR 欄 ------------------------------------
  function applyXr(patch) { applyCamEdit({ xr: patch }); }
  function applyXrField(key, id, fallback) {
    const v = num(id, fallback);
    applyXr({ [key]: v });
  }
  function applyXrSelect(key, id) {
    applyXr({ [key]: document.getElementById(id).value });
  }
  function applyXrBody() {
    const b = parseInt(document.getElementById('cmXrBody').value, 10);
    applyXr({ body: Number.isFinite(b) ? b : -1 });
  }

  // renderEditor（app.js）が選択カメラ節を描くたびに呼ぶ。
  function renderXrInspector(camSel) {
    const box = document.getElementById('cmXr');
    if (!box) return;
    const x = camSel && camSel.xr;
    const isEditor = camSel && camSel.index ===
        ((sceneData.editorCam !== undefined) ? sceneData.editorCam : 0);
    const toggle = document.getElementById('cmXrToggle');
    toggle.textContent = x ? '🎥 通常のカメラに戻す' : '🥽 XR カメラにする';
    toggle.disabled = !camSel || isEditor;
    toggle.title = isEditor ? 'エディタカメラは XR カメラにできません'
                            : (x ? 'オービットのカメラに戻す（今の視点を保つ）'
                                 : '一人称のカメラにする（今の視点の真下に立つ）');
    toggle.onclick = () => applyXr({ enabled: !x });
    box.hidden = !x;
    // XR カメラは向きのピッチを持たない（設計は足元の位置とヨーだけ）。
    const rx = document.getElementById('cmRX');
    if (rx) rx.disabled = !!x;
    if (!x) return;
    setField('cmXrHeight', x.height);
    setField('cmXrLoco', x.locomotion);
    setField('cmXrMove', x.move);
    setField('cmXrSpeed', x.speed);
    setField('cmXrRun', x.run);
    setField('cmXrTurn', x.turn);
    setField('cmXrSnap', x.snap);
    setField('cmXrTurnSpeed', x.turnSpeed);
    setField('cmXrStep', x.step);
    setField('cmXrRadius', x.radius);
    document.getElementById('cmXrSnapRow').hidden = x.turn !== 'snap';
    document.getElementById('cmXrTurnSpeedRow').hidden = x.turn === 'snap';
    document.getElementById('cmXrStepRow').hidden = x.locomotion !== 'walk';
    // 載る物の select（ワールド + 生きているオブジェクト）。
    const selEl = document.getElementById('cmXrBody');
    if (selEl && selEl !== document.activeElement) {
      const objs = (sceneData.objects || []).filter((o) => o.alive !== false);
      const key = objs.map((o) => o.index + ':' + (o.name || '')).join(',');
      if (selEl.dataset.key !== key) {
        selEl.dataset.key = key;
        selEl.innerHTML = '<option value="-1">ワールド（歩く）</option>' +
          objs.map((o) => '<option value="' + o.index + '">' +
                   ndEsc(o.name || ('#' + o.index)) + '</option>').join('');
      }
      selEl.value = String(x.body >= 0 ? x.body : -1);
    }
    const rt = x.runtime;
    document.getElementById('cmXrRuntime').textContent = rt
      ? '今の足元: ' + [rt.x, rt.y, rt.z].map((v) => v.toFixed(2)).join(', ') + ' m'
      : '';
  }
