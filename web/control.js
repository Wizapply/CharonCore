// Charon web UI: 制御器（ブロック線図）とスコープ。app.js の後ろに読む古典
// スクリプトで、そのトップレベル（send / sceneData / isEditorCam / ndEsc /
// formulaAssets / openFormulaAsset / cleanAssetName / storeJson /
// loadStoredJson）をそのまま使う。ここの関数もグローバルのまま（index.html の
// onclick= と app.js が typeof で確かめてから呼ぶ）。
//
// サーバー側の約束:
//   /scene の formulas.controllers … [{formula, period, enabled}]（文書の値）
//   /scene の formulas.sensors / actuators … 量の名前（候補を組む材料）
//   /scene の control … 実行状態 {running, run, seq, controllers:[{formula, ok,
//                       errors, warnings, inputs, outputs, execs, failures, last}]}
//   /control?since=N  … 記録の差分 {run, seq, series:[{formula, names, rows}]}
//                       rows の 1 行 = [t, 入力..., 出力...]
//   edit.control.add / remove / set、edit.formula.add {template, target}、
//   edit.formula.text {name, text}（数式のテキスト → グラフ）


  // in / out ノードの名前の候補。シーンのオブジェクト・ジョイントの名前と
  // サーバーが渡す量の名前から組む（名前の無い物は信号で指せない）。
  function controlSignalSuggestions(isIn) {
    if (!sceneData || !sceneData.formulas) return [];
    const q = (isIn ? sceneData.formulas.sensors : sceneData.formulas.actuators) || {};
    const out = isIn ? ['time'] : [];
    const objs = (sceneData.objects || []).filter((o) => o.name);
    for (const o of objs) {
      for (const k of q.body || []) out.push('body:' + o.name + '.' + k);
      if (o.vehicle) {
        for (const k of q.vehicle || []) out.push('vehicle:' + o.name + '.' + k);
      }
    }
    for (const j of sceneData.joints || []) {
      if (!j.name) continue;
      for (const k of q.joint || []) out.push('joint:' + j.name + '.' + k);
    }
    // 遊星歯車式 AT（<control> の <transmission>）。読める量は AT ごと（要素・軸の名前を含む）。
    for (const t of sceneData.formulas.transmissions || []) {
      if (!t.name) continue;
      const ks = isIn ? (t.sensors || q.trans || []) : (q.trans || []);
      for (const k of ks) out.push('trans:' + t.name + '.' + k);
    }
    // 時系列の表（<control> の <table>。CSV）。読めるのは列（読み込んだ結果 =
    // control.tables の columns）と time / duration、書けるのは time（再生時刻）だけ。
    {
      const loaded = (sceneData.control && sceneData.control.tables) || [];
      for (const t of sceneData.formulas.tables || []) {
        if (!t.name) continue;
        if (isIn) {
          const hit = loaded.find((x) => x.name === t.name);
          for (const c of (hit && hit.columns) || []) out.push('table:' + t.name + '.' + c);
          out.push('table:' + t.name + '.duration', 'table:' + t.name + '.changes');
        } else {
          out.push('table:' + t.name + '.open');
        }
        out.push('table:' + t.name + '.time');
      }
    }
    // 空気（シーン全体。air:<量>）。読める量と書ける量はサーバーの一覧どおり。
    for (const k of q.air || []) out.push('air:' + k);
    // 重力場（シーン全体。gravity:<量> = cx cy cz strength）。
    for (const k of q.gravity || []) out.push('gravity:' + k);
    // 見ている人の目と XR の手（読むだけ）。
    if (isIn) {
      const cams = (sceneData.cameras || []).filter((c) => c.active).map((c) => 'cam' + c.index);
      for (const who of ['viewer'].concat(cams)) {
        for (const k of q.view || []) out.push('view:' + who + '.' + k);
      }
      for (const side of ['left', 'right']) {
        for (const k of q.hand || []) out.push('hand:' + side + '.' + k);
      }

    }
    // パラメータは読むのも書くのもできる。変数（var:）も同じで、今ある名前を候補に。
    for (const p of controlParams()) out.push('param:' + p.name);
    if (typeof fVarNames === 'function') {
      for (const v of fVarNames()) out.push('var:' + v);
    }
    out.push('var:');
    // 共有メモリのチャンネル（shm:<名前>。今ある名前 = 外のプログラムが作ったものも含む）。
    for (const k of Object.keys((sceneData.control && sceneData.control.shm) || {}).sort()) {
      out.push('shm:' + k);
    }
    out.push('shm:');
    if (!isIn) {
      // パーティクルのエミッタ（<worldbody> の <emitter>）
      for (const m of sceneData.emitters || []) {
        if (!m.name) continue;
        for (const k of q.emitter || []) out.push('emitter:' + m.name + '.' + k);
      }
      // オーディオソース（<worldbody> の <audiosource>。play / volume / pitch）
      for (const a of (sceneData.audio && sceneData.audio.sources) || []) {
        if (!a.name) continue;
        for (const k of q.audio || []) out.push('audio:' + a.name + '.' + k);
      }
      // イベントの onMessage への合図（受けるノードのある名前）。
      const msgs = new Set();
      for (const a of (sceneData.events && sceneData.events.assets) || []) {
        for (const n of a.nodes || []) {
          if (n.kind === 'onMessage' && n.element) msgs.add(n.element);
        }
      }
      for (const m of Array.from(msgs).sort()) out.push('message:' + m);
      out.push('message:');
      out.push('scope:');
    }
    return out;
  }

  // PID の雛形を向けるジョイント: モータ付きの最初のもの、無ければ最初のもの。
  function defaultControlJoint() {
    const joints = ((sceneData && sceneData.joints) || []).filter((j) => j.name);
    const motor = joints.find((j) => j.motor && j.motor !== 'none');
    return motor ? motor.name : (joints.length ? joints[0].name : '');
  }

  // 雛形が指す相手: ジョイントならモータ付きの最初のもの、物なら選択中の物
  // （無ければ名前のある最初の固定でない物）。
  function templateTarget(needs) {
    if (needs === 'joint') return defaultControlJoint();
    if (needs === 'body') {
      const sel = typeof mySelectedDesc === 'function' ? mySelectedDesc() : null;
      if (sel && sel.name) return sel.name;
      const o = (sceneData.objects || []).find((x) => x.name && !x.fixed);
      return o ? o.name : '';
    }
    return '';
  }

  // ---- 数式エディタ（#fxEd）-------------------------------------------------
  // 書いた式は edit.formula.text でサーバーへ。サーバーが検証してノードの
  // グラフに起こす（formula/FormulaText.h）。壊れていれば行番号付きの理由が
  // ステータスに出て、何も変わらない。
  let fxOpen = false;
  let fxStatusSeq = -1;
  // 'formula' = 計算式（✓ 適用 = edit.formula.text）、'lib' = 関数ファイル
  // （assets/formulas/lib/*.fml。✓ 保存 = POST formula/lib。エンジンが 1 秒以内に気づいて
  // テキストの計算式を起こし直す）。
  let fxMode = 'formula';
  function fxSetMode(mode, name) {
    fxMode = mode;
    document.getElementById('fxTitle').textContent =
      mode === 'lib' ? '📚︎ 関数ファイル ' + name : '📝︎ 数式で編集';
    document.getElementById('fxTemplate').hidden = mode === 'lib';
    document.getElementById('fxName').readOnly = mode === 'lib';
  }
  // 関数ファイルの一覧を見出しの選択に入れる。
  async function fxFillLibraries() {
    const sel = document.getElementById('fxLib');
    let h = '<option value="">📚 関数ファイル…</option>';
    try {
      const j = await (await fetch('formula/lib')).json();
      for (const f of j.files || []) {
        h += '<option value="' + ndEsc(f.name) + '">' + ndEsc(f.name) +
             (f.name === 'lib/std' ? '（標準ライブラリ）' : '') + ' — ' + f.functions + ' 関数' +
             (f.error ? ' ⚠' : '') + '</option>';
      }
    } catch (e) { /* 一覧が取れなくても新規は作れる */ }
    h += '<option value="+">＋ 新しい関数ファイル…</option>';
    if (fxMode === 'lib') h += '<option value="-">↩ 計算式へ戻る</option>';
    sel.innerHTML = h;
    sel.value = '';
  }
  async function pickFormulaLibrary(v) {
    document.getElementById('fxLib').value = '';
    if (!v) return;
    if (v === '-') {
      openFormulaText(typeof ndFormula !== 'undefined' && ndFormula ? ndFormula : 'formula');
      return;
    }
    let name = v;
    if (v === '+') {
      const n = await uiPrompt('新しい関数ファイルの名前（英数字と _ -。assets/formulas/lib/<名前>.fml になり、' +
                               '式からは use "lib/<名前>" で読む）', 'mylib', { title: '新しい関数ファイル' });
      if (!n) return;
      name = 'lib/' + n.trim().replace(/\.fml$/, '');
    }
    await openFormulaLibrary(name, v === '+');
  }
  async function openFormulaLibrary(name, isNew) {
    let text = '';
    if (!isNew) {
      try { text = await (await fetch('formula/lib?name=' + encodeURIComponent(name))).text(); }
      catch (e) { text = ''; }
    }
    if (isNew || !text) {
      text = '# 関数ファイル ' + name + '（式から use "' + name + '" で読む）。書けるのは def と' +
             '名前付きの定数だけ。\n\n# 例: 2 乗の和の平方根\ndef norm2(x, y) = sqrt(x * x + y * y)\n';
    }
    document.getElementById('fxName').value = name;
    document.getElementById('fxText').value = text;
    document.getElementById('fxStatus').textContent = isNew ? '新しい関数ファイル（✓ で保存）' : '';
    fxSetMode('lib', name);
    document.getElementById('fxEd').hidden = false;
    fxOpen = true;
    fxFillLibraries();
    checkFormulaText(true);
  }
  function openFormulaText(name, isNew) {
    fxSetMode('formula', '');
    fxFillLibraries();
    const a = formulaAssets().find((x) => x.name === name);
    document.getElementById('fxName').value = name || 'formula';
    document.getElementById('fxText').value = a && !isNew ? (a.text || '') : '';
    const sel = document.getElementById('fxTemplate');
    sel.innerHTML = '<option value="">雛形を差し込む…</option>' +
      formulaTemplates().filter((t) => t.text).map((t) =>
        '<option value="' + ndEsc(t.id) + '">' + ndEsc(t.label) + '</option>').join('');
    document.getElementById('fxStatus').textContent = '';
    fxStatusSeq = sceneData ? sceneData.statusSeq : -1;
    document.getElementById('fxEd').hidden = false;
    fxOpen = true;
    document.getElementById('fxText').focus();
    document.getElementById('fxDiag').innerHTML = '';
    checkFormulaText(true);
  }
  // 数式エディタを開いて line 行目へ（0 = 先頭のまま）。
  function openFormulaTextAt(name, line) {
    openFormulaText(name);
    if (line > 0) fxJump(line, 0);
  }
  // 見出し（# ---- …）と関数（def）の一覧。選ぶとその行へ。
  function fxFillToc() {
    const sel = document.getElementById('fxToc');
    if (!sel) return;
    let h = '<option value="">≡ 見出しへ移動…</option>';
    document.getElementById('fxText').value.split('\n').forEach((l, i) => {
      const head = /^\s*#\s*----\s*(.+)$/.exec(l), def = /^\s*def\s+([^\s(]+)/.exec(l);
      if (head) h += '<option value="' + (i + 1) + '">▦ ' + ndEsc(head[1].slice(0, 50)) + '</option>';
      else if (def) h += '<option value="' + (i + 1) + '">　ƒ ' + ndEsc(def[1]) + '</option>';
    });
    if (sel.dataset.html !== h) { sel.innerHTML = h; sel.dataset.html = h; }
    sel.value = '';
  }
  function fxTocGo(v) {
    document.getElementById('fxToc').value = '';
    if (v) fxJump(parseInt(v, 10), 0);
  }
  function closeFormulaText() {
    document.getElementById('fxEd').hidden = true;
    fxOpen = false;
  }

  // ---- 検査（保存しない。POST formula/check = control/FormulaTools）----------------
  // 打つたびに 0.6 秒待って検査し、エラーと警告を全部並べる（行・列つき、クリックで
  // その場所へ）。最後に結果の届いた依頼だけを描く（遅れて届いた古い結果は捨てる）。
  let fxCheckTimer = null;
  let fxCheckSeq = 0;
  let fxLastCheck = null;
  async function checkFormulaText(now) {
    fxFillToc();
    clearTimeout(fxCheckTimer);
    if (!now) { fxCheckTimer = setTimeout(() => checkFormulaText(true), 600); return; }
    const seq = ++fxCheckSeq;
    const text = document.getElementById('fxText').value;
    try {
      const url = fxMode === 'lib'
        ? 'formula/lib/check?name=' + encodeURIComponent(document.getElementById('fxName').value)
        : 'formula/check';
      const r = await fetch(url, { method: 'POST', body: text });
      if (!r.ok) throw new Error('HTTP ' + r.status);
      const j = await r.json();
      if (seq !== fxCheckSeq) return;
      fxLastCheck = j;
      renderFormulaDiag(j);
    } catch (e) {
      if (seq === fxCheckSeq) {
        document.getElementById('fxDiag').innerHTML =
          '<div class="fxDiagRow warn">検査できません（' + ndEsc(String(e.message || e)) + '）</div>';
      }
    }
  }
  function renderFormulaDiag(j) {
    const el = document.getElementById('fxDiag');
    const row = (d, kind) => '<div class="fxDiagRow ' + kind + '" data-line="' + (d.line || 0) +
      '" data-col="' + (d.col || 0) + '" title="クリックでこの場所へ">' +
      (kind === 'err' ? '✗ ' : '⚠ ') + ndEsc(d.message) + '</div>';
    let h = '';
    if (j.ok && fxMode === 'lib') {
      h += '<div class="fxDiagRow okay">✓ 問題なし（関数 ' + j.functions + ' 個）</div>';
    } else if (j.ok) {
      h += '<div class="fxDiagRow okay">✓ 問題なし（ノード ' + j.nodes + '、関数の呼び出し ' + j.calls +
           '、入力 ' + (j.inputs || []).length + '、出力 ' + (j.outputs || []).length + '）</div>';
    }
    for (const d of j.errors || []) h += row(d, 'err');
    for (const d of j.warnings || []) h += row(d, 'warn');
    el.innerHTML = h;
  }
  // 行・列（1 から、列は文字単位）→ テキストの場所へカーソルを置いて見せる。
  function fxJump(line, col) {
    const ta = document.getElementById('fxText');
    const lines = ta.value.split('\n');
    let pos = 0;
    for (let i = 0; i < Math.min(line - 1, lines.length); ++i) pos += lines[i].length + 1;
    const lineText = lines[Math.max(0, line - 1)] || '';
    pos += Math.min(Math.max(0, col - 1), lineText.length);
    ta.focus();
    ta.setSelectionRange(pos, Math.max(pos, pos + (col > 0 ? 1 : lineText.length)));
    const lh = parseFloat(getComputedStyle(ta).lineHeight) || 16;
    ta.scrollTop = Math.max(0, (line - 4) * lh);
  }
  document.getElementById('fxDiag').addEventListener('click', (e) => {
    const r = e.target.closest ? e.target.closest('[data-line]') : null;
    if (r && parseInt(r.dataset.line, 10) > 0) {
      fxJump(parseInt(r.dataset.line, 10), parseInt(r.dataset.col, 10) || 0);
    }
  });
  document.getElementById('fxText').addEventListener('input', () => checkFormulaText(false));

  function openFormulaSpec() { window.open('formula/spec', '_blank'); }

  // LLM に貼る 1 つの文章: 仕様 + このシーンの名前（物・ジョイント・パラメータ・表）+
  // 今の式 + 検査の結果。外のチャット（Claude / ChatGPT など）で直してもらい、返ってきた
  // 式を貼り戻して ✓ 適用する使い方。
  async function copyFormulaForLlm() {
    const status = document.getElementById('fxStatus');
    try {
      const text = document.getElementById('fxText').value;
      const name = document.getElementById('fxName').value || 'formula';
      const [spec, check] = await Promise.all([
        fetch('formula/spec').then((r) => r.text()),
        fetch(fxMode === 'lib' ? 'formula/lib/check?name=' + encodeURIComponent(name) : 'formula/check',
              { method: 'POST', body: text }).then((r) => r.json()),
      ]);
      const names = (list) => (list || []).map((x) => x.name).filter((x) => x).join(' ') || '(なし)';
      const f = sceneData.formulas || {};
      const params = (f.params || []).map((p) => p.name + ' (' + p.min + '..' + p.max + ')').join(' ') || '(なし)';
      let out = '以下は Charon Core の計算式（制御器の式）の書き方の仕様と、直したい式です。' +
        '仕様どおりの書き方で式を直し、直した式の全文だけを ```text のコードブロックで返してください。\n\n' +
        spec + '\n\n## このシーンの名前\n' +
        '- body: ' + names(sceneData.objects) + '\n' +
        '- joint: ' + names(sceneData.joints) + '\n' +
        '- param: ' + params + '\n' +
        '- table: ' + names(f.tables) + '\n\n' +
        (fxMode === 'lib' ? '## 今の関数ファイル（' + name + '.fml。def と名前付きの定数だけ）\n```text\n'
                          : '## 今の式（計算式 "' + name + '"）\n```text\n') + text + (text.endsWith('\n') ? '' : '\n') + '```\n\n' +
        '## 今の検査結果\n';
      if (check.ok && !(check.warnings || []).length) out += '- 問題なし\n';
      for (const d of check.errors || []) out += '- エラー: ' + d.message + '\n';
      for (const d of check.warnings || []) out += '- 警告: ' + d.message + '\n';
      out += '\n## 直してほしいこと\n（ここに書く）\n';
      await copyText(out);
      status.textContent = 'LLM 用の文章をコピーしました（' + out.length + ' 文字）';
    } catch (e) {
      status.textContent = 'コピーできません: ' + (e.message || e);
    }
  }
  async function copyText(s) {
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(s);
        return;
      } catch (e) { /* フォーカスが無い等: 下の方法で */ }
    }
    // http の別のマシンからのページは clipboard API が使えないので、昔ながらの方法で。
    const ta = document.createElement('textarea');
    ta.value = s;
    ta.style.position = 'fixed';
    ta.style.opacity = '0';
    document.body.appendChild(ta);
    ta.select();
    document.execCommand('copy');
    ta.remove();
  }
  async function applyFormulaText() {
    if (fxMode === 'lib') {
      const name = document.getElementById('fxName').value;
      const st = document.getElementById('fxStatus');
      st.textContent = '保存中…';
      try {
        const j = await (await fetch('formula/lib?name=' + encodeURIComponent(name),
          { method: 'POST', body: document.getElementById('fxText').value })).json();
        st.textContent = j.ok
          ? '保存しました（' + j.functions + ' 関数、' + j.path + '）。テキストの計算式は 1 秒ほどで起こし直されます'
          : '保存できません: ' + (j.error || '?');
        if (j.ok) fxFillLibraries();
      } catch (e) {
        st.textContent = '保存できません: ' + (e.message || e);
      }
      return;
    }
    const name = cleanAssetName(document.getElementById('fxName').value || '');
    if (!name) return;
    document.getElementById('fxName').value = name;
    fxStatusSeq = sceneData ? sceneData.statusSeq : -1;
    document.getElementById('fxStatus').textContent = '送信中…';
    send('edit.formula.text', { name: name, text: document.getElementById('fxText').value });
  }
  async function insertFormulaTemplate(id) {
    const sel = document.getElementById('fxTemplate');
    const t = formulaTemplates().find((x) => x.id === id);
    sel.value = '';
    if (!t) return;
    const ta = document.getElementById('fxText');
    if (ta.value.trim() &&
        !(await uiConfirm('いまのテキストを雛形「' + t.label + '」で置き換えます。',
                          { title: '雛形の差し込み', ok: '置き換える' }))) return;
    const who = templateTarget(t.needs) || (t.needs === 'joint' ? 'hinge' : 'box');
    ta.value = t.text.split('{joint}').join(who).split('{body}').join(who);
  }
  // サーバーのステータス（適用の結果・式のエラー）を窓の中にも出す。
  function renderFormulaTextStatus() {
    if (!fxOpen || !sceneData) return;
    if (sceneData.statusSeq !== fxStatusSeq) {
      document.getElementById('fxStatus').textContent = sceneData.status || '';
    }
  }

  // 🧮 タイルの右クリックメニューに足す項目（app.js が差し込む）。
  function controlMenuItems(fname) {
    const here = isEditorCam();
    const items = [];
    if (isControllerFormula(fname)) {
      items.push({ label: '■ 制御器から外す', hint: '計算式は残る', disabled: !here,
                   onClick: () => controlRemove(fname) });
    } else {
      items.push({ label: '▶ 制御器にする', hint: 'シミュレート中に回す', disabled: !here,
                   onClick: () => controlAdd(fname, 0) });
    }
    items.push({ label: '📈 スコープで見る', onClick: () => openScope(fname) });
    return items;
  }

  setInterval(renderFormulaTextStatus, 500);

  // ---- スコープ -------------------------------------------------------------
  // 記録はサーバーが持ち（制御器ごとに約 5 万行）、ここは since 以降の差分を
  // 積むだけ。表示は requestAnimationFrame で、データが来たときだけ描く。
  const SCOPE_COLORS = ['#5aa9ff', '#f2a65a', '#6fd08c', '#e86f8a', '#b48cf2',
                        '#e8d36a', '#5fd4d4', '#d98f5f', '#9aa4b5', '#f07fd2'];
  const SCOPE_MAX_POINTS = 60000;  // 1 制御器あたりブラウザに持つ行数
  const SCOPE_HIDDEN_KEY = 'wiz.scope.hidden';
  const scope = {
    open: false, since: 0, run: -1, series: {}, current: '', windowSec: 10,
    paused: false, timer: null, dirty: false, hidden: {}, polling: false,
  };
  {
    const saved = loadStoredJson(SCOPE_HIDDEN_KEY);
    if (saved && typeof saved === 'object') scope.hidden = saved;
  }

  function openScope(formula) {
    const win = document.getElementById('scopeWin');
    win.hidden = false;
    scope.open = true;
    if (formula) scope.current = formula;
    if (!scope.timer) scope.timer = setInterval(scopePoll, 200);
    scopePoll();
    scope.dirty = true;
  }
  function closeScope() {
    document.getElementById('scopeWin').hidden = true;
    scope.open = false;
    if (scope.timer) clearInterval(scope.timer);
    scope.timer = null;
  }
  function scopeSelect(name) {
    scope.current = name;
    scope.dirty = true;
    scopeRenderHead();
  }
  function scopeSetWindow(v) {
    scope.windowSec = parseFloat(v) || 0;
    scope.dirty = true;
  }
  function scopeTogglePause() {
    scope.paused = !scope.paused;
    document.getElementById('scPause').textContent = scope.paused ? '再開' : '停止';
    scope.dirty = true;
  }

  async function scopePoll() {
    if (!scope.open) return;
    // 取得は重ねない（制御盤の panelPoll と同じ）。応答が 200 ms を超えると同じ since の
    // 取得が 2 本飛び、同じ行を 2 回積んで時刻が逆戻りした。
    if (scope.polling) return;
    scope.polling = true;
    try {
      const r = await fetch('control?since=' + scope.since);
      if (!r.ok) return;
      const d = await r.json();
      if (d.run !== scope.run) {
        // シミュレートのやり直し（開始・Reset）: 前の記録は捨てる。
        scope.run = d.run;
        scope.series = {};
      }
      for (const s of d.series || []) {
        let cur = scope.series[s.formula];
        if (!cur || JSON.stringify(cur.names) !== JSON.stringify(s.names)) {
          cur = scope.series[s.formula] = { names: s.names, rows: [] };
        }
        for (const row of s.rows) cur.rows.push(row);
        if (cur.rows.length > SCOPE_MAX_POINTS) {
          cur.rows.splice(0, cur.rows.length - SCOPE_MAX_POINTS);
        }
        if (s.rows.length) scope.dirty = true;
      }
      // 制御器が外れた記録は消す（サーバーの並びが正）。
      const names = (d.series || []).map((s) => s.formula);
      for (const k of Object.keys(scope.series)) {
        if (!names.includes(k)) { delete scope.series[k]; scope.dirty = true; }
      }
      scope.since = d.seq || scope.since;
      if (!scope.current || !scope.series[scope.current]) {
        scope.current = names.length ? names[0] : '';
      }
      scopeRenderHead();
    } catch (e) { /* サーバーが忙しい / 落ちた: 次のティックで */
    } finally { scope.polling = false; }
  }

  let scopeHeadKey = '';
  function scopeRenderHead() {
    const sel = document.getElementById('scSeries');
    const names = Object.keys(scope.series);
    const s = scope.series[scope.current];
    const key = names.join(',') + '|' + scope.current + '|' + (s ? s.names.join(',') : '');
    if (key === scopeHeadKey) return;
    scopeHeadKey = key;
    sel.innerHTML = names.length
      ? names.map((n) => '<option value="' + ndEsc(n) + '"' + (n === scope.current ? ' selected' : '') +
                         '>' + ndEsc(n) + '</option>').join('')
      : '<option value="">（記録なし: 制御器を付けてシミュレート）</option>';
    document.getElementById('scCsv').href =
      'control.csv?formula=' + encodeURIComponent(scope.current || '');
    const legend = document.getElementById('scLegend');
    if (!s) { legend.innerHTML = ''; return; }
    legend.innerHTML = s.names.map((n, i) => {
      const id = scope.current + '/' + n;
      return '<label title="' + ndEsc(n) + '"><input type="checkbox" data-sig="' + ndEsc(id) + '"' +
        (scope.hidden[id] ? '' : ' checked') + ' onchange="scopeToggleSignal(this.dataset.sig, this.checked)">' +
        '<span class="sw" style="background:' + SCOPE_COLORS[i % SCOPE_COLORS.length] + '"></span>' +
        ndEsc(scopeShortName(n)) + ' <span class="val" data-val="' + i + '"></span></label>';
    }).join('');
    scope.dirty = true;
  }
  // "joint:arm.angle" → "arm.angle"、"scope:u" → "u"（凡例を短く）。
  function scopeShortName(n) {
    const c = n.indexOf(':');
    return c >= 0 ? n.slice(c + 1) : n;
  }
  function scopeToggleSignal(id, on) {
    if (on) delete scope.hidden[id];
    else scope.hidden[id] = true;
    storeJson(SCOPE_HIDDEN_KEY, scope.hidden);
    scope.dirty = true;
  }


  function scopeDraw() {
    if (scope.open && (scope.dirty && !scope.paused)) {
      scope.dirty = false;
      scopePaint();
    }
    requestAnimationFrame(scopeDraw);
  }

  requestAnimationFrame(scopeDraw);

  function scopePaint() {
    const cv = document.getElementById('scCanvas');
    const dpr = window.devicePixelRatio || 1;
    const w = cv.clientWidth, h = cv.clientHeight;
    if (w <= 0 || h <= 0) return;
    if (cv.width !== Math.round(w * dpr) || cv.height !== Math.round(h * dpr)) {
      cv.width = Math.round(w * dpr);
      cv.height = Math.round(h * dpr);
    }
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, h);
    const s = scope.series[scope.current];
    g.font = '11px system-ui, sans-serif';
    if (!s || !s.rows.length) {
      g.fillStyle = '#7b7f88';
      g.fillText('記録がありません（制御器を付けてシミュレートを開始）', 12, 22);
      return;
    }
    const rows = s.rows;
    const tEnd = rows[rows.length - 1][0];
    const tStart = scope.windowSec > 0 ? Math.max(rows[0][0], tEnd - scope.windowSec) : rows[0][0];
    // 表示範囲の先頭（二分探索）。
    let lo = 0, hi = rows.length - 1;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (rows[mid][0] < tStart) lo = mid + 1; else hi = mid;
    }
    const first = Math.max(0, lo - 1);
    const visible = [];
    for (let i = 0; i < s.names.length; ++i) {
      if (!scope.hidden[scope.current + '/' + s.names[i]]) visible.push(i);
    }
    let yMin = Infinity, yMax = -Infinity;
    for (let r = first; r < rows.length; ++r) {
      for (const i of visible) {
        const v = rows[r][i + 1];
        if (v < yMin) yMin = v;
        if (v > yMax) yMax = v;
      }
    }
    if (!isFinite(yMin)) { yMin = -1; yMax = 1; }
    if (yMax - yMin < 1e-9) { yMin -= 0.5; yMax += 0.5; }
    const pad = (yMax - yMin) * 0.06;
    yMin -= pad; yMax += pad;
    const L = 52, R = 8, T = 6, B = 18;
    const pw = w - L - R, ph = h - T - B;
    const span = Math.max(tEnd - tStart, 1e-6);
    const X = (t) => L + (t - tStart) / span * pw;
    const Y = (v) => T + (yMax - v) / (yMax - yMin) * ph;

    // 格子と目盛り
    g.strokeStyle = '#262b34';
    g.fillStyle = '#7b818c';
    g.lineWidth = 1;
    const ys = niceStep(yMax - yMin, Math.max(2, Math.floor(ph / 40)));
    g.textAlign = 'right';
    for (let v = Math.ceil(yMin / ys) * ys; v <= yMax; v += ys) {
      const y = Math.round(Y(v)) + 0.5;
      g.beginPath(); g.moveTo(L, y); g.lineTo(w - R, y); g.stroke();
      g.fillText(fmtNum(v), L - 4, y + 4);
    }
    const ts = niceStep(span, Math.max(2, Math.floor(pw / 80)));
    g.textAlign = 'center';
    for (let t = Math.ceil(tStart / ts) * ts; t <= tEnd; t += ts) {
      const x = Math.round(X(t)) + 0.5;
      g.beginPath(); g.moveTo(x, T); g.lineTo(x, T + ph); g.stroke();
      g.fillText(fmtNum(t) + ' s', x, h - 4);
    }
    if (yMin < 0 && yMax > 0) {
      g.strokeStyle = '#3a414e';
      const y0 = Math.round(Y(0)) + 0.5;
      g.beginPath(); g.moveTo(L, y0); g.lineTo(w - R, y0); g.stroke();
    }

    // 線（横 1 ピクセルに何点も来るときは min/max だけ描く = 速くて形が残る）
    g.save();
    g.beginPath(); g.rect(L, T, pw, ph); g.clip();
    g.lineWidth = 1.5;
    for (const i of visible) {
      g.strokeStyle = SCOPE_COLORS[i % SCOPE_COLORS.length];
      g.beginPath();
      let px = -1, mn = 0, mx = 0, started = false, lastY = 0;
      for (let r = first; r < rows.length; ++r) {
        const x = Math.round(X(rows[r][0]));
        const y = Y(rows[r][i + 1]);
        if (x !== px) {
          if (started && mn !== mx) { g.lineTo(px, mn); g.lineTo(px, mx); g.lineTo(px, lastY); }
          if (!started) { g.moveTo(x, y); started = true; } else g.lineTo(x, y);
          px = x; mn = mx = y;
        } else {
          if (y < mn) mn = y;
          if (y > mx) mx = y;
        }
        lastY = y;
      }
      g.stroke();
    }
    g.restore();

    // 凡例に最新値
    const last = rows[rows.length - 1];
    for (const el of document.querySelectorAll('#scLegend .val')) {
      const i = +el.dataset.val;
      el.textContent = fmtNum(last[i + 1]);
    }
  }

  // 見出しのドラッグで窓を動かす（映像の中に収める）。
  (function scopeDrag() {
    const head = document.getElementById('scHead');
    const win = document.getElementById('scopeWin');
    if (!head || !win) return;
    let sx = 0, sy = 0, ox = 0, oy = 0, drag = false;
    head.addEventListener('pointerdown', (e) => {
      if (e.target.closest('button, select, a, input')) return;
      drag = true;
      sx = e.clientX; sy = e.clientY;
      const r = win.getBoundingClientRect();
      const pr = win.offsetParent.getBoundingClientRect();
      ox = r.left - pr.left; oy = r.top - pr.top;
      head.setPointerCapture(e.pointerId);
      e.preventDefault();
    });
    head.addEventListener('pointermove', (e) => {
      if (!drag) return;
      const pr = win.offsetParent.getBoundingClientRect();
      const x = Math.max(0, Math.min(pr.width - 60, ox + e.clientX - sx));
      const y = Math.max(0, Math.min(pr.height - 30, oy + e.clientY - sy));
      win.style.left = x + 'px'; win.style.top = y + 'px';
      win.style.right = 'auto'; win.style.bottom = 'auto';
    });
    head.addEventListener('pointerup', () => { drag = false; });
    // 大きさを変えたら描き直す。
    if (window.ResizeObserver) new ResizeObserver(() => { scope.dirty = true; }).observe(win);
  })();
