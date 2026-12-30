// Charon web UI: ノード＆ビーム構造（汎用のソフトボディの網。サーバーの nodebeam/）の
// アセットパネルのタイル・オブジェクトの Inspector の行・構造編集モード。app.js の後ろに
// 読む古典スクリプトで、app.js のトップレベル（send / sceneData / myEditorSel / ndEsc /
// setField / uiPrompt / uiConfirm / importLibraryAsset / libraryMenuItems / isEditorCam など）を
// そのまま使う。ここの関数もグローバルのままにする（app.js と index.html が名前で呼ぶ）。
//
// サーバーの /scene:
//   nodebeams     = [{name, file, nodes, beams, wheels, powertrain}]（資産の一覧）
//   library.nodebeams = グローバル（assets/nodebeams/*.xml）の名前
//   nodebeamEdit  = 構造編集モードの中身（Scene::nodeBeamJson）
// 操作は edit.nodebeam.*（Scene::applyNodeBeamOp）と select.node。

// ---- 構造編集モード -------------------------------------------------------------
function nodeBeamEdit() {
  return (sceneData && sceneData.nodebeamEdit) ? sceneData.nodebeamEdit : null;
}
function openNodeBeamEdit(index) {
  send('edit.nodebeam.open', index === undefined || index === null ? {} : { index: index });
}
function closeNodeBeamEdit() {
  nbConnectFrom = -1;
  send('edit.nodebeam.close');
}
function selectNode(i) {
  const e = myEditorSel();
  send('select.node', { index: (e.kind === 'node' && e.index === i) ? -1 : i });
}
function selectedNodeIndex() {
  const e = myEditorSel();
  return e.kind === 'node' ? e.index : -1;
}
function removeSelectedNode() {
  const i = selectedNodeIndex();
  if (i >= 0) send('edit.nodebeam.node.remove', { index: i });
}
function addNodeBeamNode() {
  send('edit.nodebeam.node.add', { index: selectedNodeIndex() });
}
// ビームを張る: 押した後に次に選んだノードとの間に張る（renderNodeBeamEditor が選択の
// 変化を見て送る）。
let nbConnectFrom = -1;
function startNodeBeamConnect() {
  const i = selectedNodeIndex();
  if (i < 0) return;
  nbConnectFrom = nbConnectFrom === i ? -1 : i;
  nbKey = '';
}
function nodeBeamEditMenuItems() {
  const nb = nodeBeamEdit();
  const i = selectedNodeIndex();
  return [
    { head: '🕸 ' + nb.name },
    { label: '＋ ノードを足す', hint: i >= 0 ? '#' + i + ' の隣に' : '原点に', onClick: addNodeBeamNode },
    i >= 0 && { label: '⟷ ビームを張る…', hint: '次に選んだノードへ', onClick: startNodeBeamConnect },
    i >= 0 && { label: '🗑 ノード #' + i + ' を削除', hint: 'Delete', danger: true,
                onClick: removeSelectedNode },
    { sep: true },
    { label: '◀ 構造の編集を終了', hint: 'Esc', onClick: closeNodeBeamEdit },
  ];
}

// ---- 送る口（触った欄だけ = 部分更新）-------------------------------------------
function nbNum(id, fallback) {
  const el = document.getElementById(id);
  const v = el ? parseFloat(el.value) : NaN;
  return Number.isFinite(v) ? v : fallback;
}
function nbSet(patch) { send('edit.nodebeam.set', patch); }
function nbSetPowertrain(key, id, isBool) {
  const p = {};
  p[key] = isBool ? document.getElementById(id).checked : nbNum(id, 0);
  nbSet({ powertrain: p });
}
function nbSetSteering(key, id) {
  const p = {};
  p[key] = nbNum(id, 0);
  nbSet({ steering: p });
}
function nbSetWheel(index, key, el) {
  const w = { index: index };
  w[key] = el.type === 'checkbox' ? el.checked : (parseFloat(el.value) || 0);
  nbSet({ wheel: w });
}
function nbSetNode(key, el) {
  const i = selectedNodeIndex();
  if (i < 0) return;
  const patch = { index: i };
  if (key === 'pos') {
    patch.pos = { x: nbNum('nbPX', 0), y: nbNum('nbPY', 0), z: nbNum('nbPZ', 0) };
  } else if (el.type === 'checkbox') {
    patch[key] = el.checked;
  } else if (key === 'group') {
    patch[key] = el.value;
  } else {
    patch[key] = parseFloat(el.value) || 0;
  }
  send('edit.nodebeam.node.set', patch);
}
function nbSetBeam(index, key, el) {
  const patch = { index: index };
  patch[key] = key === 'role' ? el.value : (parseFloat(el.value) || 0);
  send('edit.nodebeam.beam.set', patch);
}
function nbRemoveBeam(index) { send('edit.nodebeam.beam.remove', { index: index }); }
function nbScaleRole() {
  const role = document.getElementById('nbRole').value;
  const prop = document.getElementById('nbRoleProp').value;
  const f = nbNum('nbRoleFactor', 1);
  if (!(f > 0)) return;
  const msg = { role: role };
  msg[prop] = f;
  send('edit.nodebeam.role', msg);
}
function nbToggleSkin(el) { send('edit.nodebeam.skin', { on: el.checked }); }
// 改造用の写し: このシーン専用（ローカル）の複製を作って、編集中の物に付け替える。
async function nbDuplicateForEdit() {
  const nb = nodeBeamEdit();
  if (!nb) return;
  const name = await uiPrompt('複製の名前（英数字と _ -）。このシーン専用の写しを作り、' +
                              'この物に付け替えます。元の「' + nb.name + '」は変わりません。',
                              nb.name + '_custom', { title: 'ノード＆ビーム構造を複製' });
  if (!name) return;
  const index = nb.index;
  await send('edit.nodebeam.add', { name: name, from: nb.name });
  await send('edit.nodebeam.attach', { index: index, name: name });
  openNodeBeamEdit(index);
}

// ---- オブジェクトの Inspector の行（付いている構造の名前） -------------------------
function renderNodeBeamObject(sel) {
  const box = document.getElementById('edNodeBeamObj');
  if (!box) return;
  const name = sel && sel.nodebeam;
  box.hidden = !name;
  // 剛体の車両・粒子のソフトボディの欄はノード＆ビームの物には出さない（判断は app.js の
  // renderVehicleSection / renderSoftSection が sel.nodebeam を見て持つ）。
  if (!name) return;
  const a = (sceneData.nodebeams || []).find((x) => x.name === name);
  document.getElementById('edNbObjName').textContent =
    (a && a.file ? '🌐 ' : '🕸 ') + name;
  const st = lastStats && lastStats.nodebeam;
  document.getElementById('edNbObjHint').textContent =
    (a ? 'ノード ' + a.nodes + ' / ビーム ' + a.beams +
         (a.wheels ? ' / 車輪 ' + a.wheels : '') + (a.powertrain ? '（駆動系あり: W/S/A/D・Space で運転）' : '')
       : '資産が見つかりません') +
    (st ? '・損傷 ' + Math.round(st.damage * 100) + '%（へこみ ' + st.deformed + ' 本・破断 ' +
          st.broken + ' 本、' + st.rate + ' Hz・' + Number(st.ms).toFixed(1) + ' ms/step）' : '') +
    (a && a.file ? '。グローバルの資産（' + a.file + '）を直すと、それを使う全シーンが変わります' : '');
}

// ---- 構造編集モードの Inspector -------------------------------------------------
let nbKey = '';
let nbLastSel = -1;
function renderNodeBeamEditor() {
  const nb = nodeBeamEdit();
  const editing = !!sceneData && sceneData.mode === 'editor' && isEditorCam();
  const on = !!nb && editing;
  const sec = document.getElementById('secNodeBeam');
  const banner = document.getElementById('vhNodeBeam');
  if (!sec || !banner) return;
  sec.hidden = !on;
  banner.hidden = !on;
  if (!on) {
    nbKey = '';
    nbConnectFrom = -1;
    nbLastSel = -1;
    return;
  }
  // 通常の節は隠す（中身だけを見せる = プレハブ編集モードと同じ）。
  for (const id of ['secObj', 'secGround', 'secTerrain', 'secUi', 'secJoint', 'secCable',
                    'secAudioSrc', 'secPrefab']) {
    const el = document.getElementById(id);
    if (el) el.hidden = true;
  }
  const selIdx = selectedNodeIndex();
  // ビームを張る: 起点と違うノードが選ばれたら張る。
  if (nbConnectFrom >= 0 && selIdx >= 0 && selIdx !== nbConnectFrom && selIdx !== nbLastSel) {
    send('edit.nodebeam.beam.add', { a: nbConnectFrom, b: selIdx });
    nbConnectFrom = -1;
  }
  nbLastSel = selIdx;
  document.getElementById('vhNodeBeamName').textContent =
    '🕸 ' + nb.name + '（' + (nb.objectName || ('#' + nb.index)) + '）' +
    (nbConnectFrom >= 0 ? ' — ビームの相手のノードをクリック' : '');
  const body = document.getElementById('nbBody');
  const key = JSON.stringify(nb) + '@' + selIdx + '@' + nbConnectFrom;
  if (key === nbKey) return;
  // 打っている途中の欄は消さない（入力欄の「フォーカス中は触らない」と同じ理由）。
  if (body.contains(document.activeElement) && document.activeElement !== document.body &&
      document.activeElement.tagName !== 'BUTTON') {
    return;
  }
  nbKey = key;
  const f = (v, d) => (v === undefined || v === null) ? '' : Number(v).toFixed(d === undefined ? 3 : d);
  const row = (label, input, title) =>
    '<div class="edRow"' + (title ? ' title="' + ndEsc(title) + '"' : '') + '><span>' + label +
    '</span>' + input + '</div>';
  const numIn = (id, v, onchange, step, d) =>
    '<input id="' + id + '" class="num" type="number" step="' + (step || 'any') + '" value="' +
    f(v, d) + '" onchange="' + onchange + '">';
  let h = '';
  h += '<div class="edHint">' + (nb.file ? '🌐 グローバル（' + ndEsc(nb.file) + '）: 直すとシーンの保存で' +
       'ファイルに書かれ、使っている全シーンが変わります。' : '📍 このシーン専用。') +
       ' ノード ' + nb.nodeCount + '・ビーム ' + nb.beamCount + '・質量 ' + f(nb.mass, 1) + ' kg。' +
       'ビューでノードをクリックして選び、ギズモで動かす（Delete で削除）。</div>';
  h += '<div class="edRow"><button onclick="addNodeBeamNode()" title="選んだノードの写しを隣に（無ければ原点に）">＋ ノード</button>' +
       '<button onclick="nbDuplicateForEdit()" title="このシーン専用の写しを作って付け替える（元の資産は変えない）">⧉ 複製して改造</button></div>';
  h += row('見た目を表示', '<input type="checkbox"' + (nb.skin ? ' checked' : '') +
           ' onchange="nbToggleSkin(this)">', '外すと網だけが見える（見た目の flexbody を隠す）');

  // 選んだノード。
  const n = nb.node;
  if (n) {
    h += '<div class="edLabel">ノード #' + n.index + (n.wheel >= 0 ? '（車輪 ' + n.wheel + ' の部品）' : '') + '</div>';
    h += '<div class="trRow" title="資産のローカル座標 (m)。前 = -Z、右 = +X、上 = +Y">' +
         '<span class="trName">位置</span>' +
         ['X', 'Y', 'Z'].map((ax) => '<span class="trCell"><span class="axis ax' + ax + '">' + ax +
           '</span><input id="nbP' + ax + '" class="num" type="number" step="0.01" value="' +
           f(n.pos[ax.toLowerCase()], 4) + '" onchange="nbSetNode(\'pos\', this)"></span>').join('') +
         '</div>';
    h += row('質量 (kg)', numIn('nbMass', n.mass, "nbSetNode('mass', this)", 0.1));
    h += row('摩擦', numIn('nbFric', n.friction, "nbSetNode('friction', this)", 0.05, 2));
    h += row('当たりの半径 (m)', numIn('nbRad', n.radius, "nbSetNode('radius', this)", 0.005));
    h += row('当たる', '<input type="checkbox"' + (n.collide ? ' checked' : '') +
             ' onchange="nbSetNode(\'collide\', this)">');
    h += row('群', '<input class="txt" type="text" value="' + ndEsc(n.group || '') +
             '" onchange="nbSetNode(\'group\', this)">', 'flexbody の結び付け・姿勢の当てはめで使う名前');
    h += '<div class="edRow"><button onclick="startNodeBeamConnect()">' +
         (nbConnectFrom === n.index ? '✕ ビームを張るのをやめる' : '⟷ ビームを張る…') + '</button>' +
         '<button class="danger" onclick="removeSelectedNode()">🗑 ノードを削除</button></div>';
    // つながったビーム。
    const roles = ['body', 'tire', 'arm', 'spring', 'bump', 'axle'];
    h += '<div class="edLabel">つながったビーム（' + (n.beams || []).length + '）</div>';
    for (const b of (n.beams || [])) {
      const other = b.a === n.index ? b.b : b.a;
      h += '<div class="nbBeam">' +
        '<div class="edRow"><span><span class="link" onclick="selectNode(' + other + ')">#' + n.index +
        ' ⇄ #' + other + '</span>（' + f(b.length, 3) + ' m' + (b.steer ? '・舵で伸縮' : '') +
        (b.bounded ? '・範囲 ' + f(b.lo, 3) + '〜' + f(b.hi, 3) : '') + '）</span>' +
        '<select class="strSel" onchange="nbSetBeam(' + b.index + ', \'role\', this)">' +
        roles.map((r) => '<option' + (r === b.role ? ' selected' : '') + '>' + r + '</option>').join('') +
        '</select><span class="x" title="ビームを削除" onclick="nbRemoveBeam(' + b.index + ')">✕</span></div>' +
        '<div class="nbGrid">' +
        'k <input class="num" type="number" step="any" value="' + f(b.k, 0) +
        '" title="ばね定数 (N/m)" onchange="nbSetBeam(' + b.index + ', \'k\', this)">' +
        'c <input class="num" type="number" step="any" value="' + f(b.c, 1) +
        '" title="減衰 (N·s/m)" onchange="nbSetBeam(' + b.index + ', \'c\', this)">' +
        'へこみ <input class="num" type="number" step="0.005" value="' + f(b.deform, 3) +
        '" title="塑性の始まるひずみ（0 = へこまない）" onchange="nbSetBeam(' + b.index + ', \'deform\', this)">' +
        '破断 <input class="num" type="number" step="0.01" value="' + f(b.strength, 3) +
        '" title="破断の伸びひずみ（0 = 切れない）" onchange="nbSetBeam(' + b.index + ', \'strength\', this)">' +
        '</div></div>';
    }
  } else {
    h += '<div class="edHint">ノードを選ぶと位置・質量・つながったビームが出ます。</div>';
  }

  // 役割ごとの一括の倍率。
  const roleCounts = nb.roles || {};
  h += '<div class="edLabel">ビームを役割ごとにまとめて変える</div>';
  h += '<div class="edRow"><select id="nbRole" class="strSel">' +
       Object.keys(roleCounts).map((r) => '<option value="' + r + '">' + r + '（' + roleCounts[r] + '）</option>').join('') +
       '</select><select id="nbRoleProp" class="strSel">' +
       '<option value="k">硬さ k</option><option value="c">減衰 c</option>' +
       '<option value="deform">へこみやすさ</option><option value="strength">ちぎれにくさ</option></select></div>';
  h += '<div class="edRow"><span>倍率</span><input id="nbRoleFactor" class="num" type="number" step="0.1" min="0" value="1.2">' +
       '<button onclick="nbScaleRole()" title="その役割のビーム全部の値に倍率を掛ける">× 適用</button></div>';

  // 駆動系と舵。
  const pt = nb.powertrain || {};
  h += '<div class="edLabel">駆動系（車輪を回す）</div>';
  h += row('駆動系を使う', '<input id="nbPtOn" type="checkbox"' + (pt.enabled ? ' checked' : '') +
           ' onchange="nbSetPowertrain(\'enabled\', \'nbPtOn\', true)">',
           'エンジン・自動クラッチ・自動変速・デフ（driven の車輪へ）。W/S/A/D・Space で運転');
  if (pt.enabled) {
    h += row('最大トルク (Nm)', numIn('nbPtTorque', pt.torque, "nbSetPowertrain('torque', 'nbPtTorque')", 10, 0));
    h += row('最高回転 (rpm)', numIn('nbPtRpm', pt.maxrpm, "nbSetPowertrain('maxrpm', 'nbPtRpm')", 100, 0));
    h += row('最終減速比', numIn('nbPtFinal', pt.final, "nbSetPowertrain('final', 'nbPtFinal')", 0.1, 2));
    h += row('前軸への配分', numIn('nbPtCenter', pt.center, "nbSetPowertrain('center', 'nbPtCenter')", 0.05, 2),
             'センターデフ（軸が 2 本以上のとき）');
  }
  const stg = nb.steering || {};
  h += row('舵を絞る速度 (m/s)', numIn('nbStSpeed', stg.speed, "nbSetSteering('speed', 'nbStSpeed')", 1, 1),
           'この速度で舵の上限が半分（0 = 絞らない）');
  h += row('舵の速さ (1/s)', numIn('nbStRate', stg.rate, "nbSetSteering('rate', 'nbStRate')", 0.5, 1));
  for (const w of (nb.wheels || [])) {
    h += '<div class="edRow nbWheel"><span>車輪 ' + w.index + '（軸 ' + w.axle + '）</span>' +
      '駆動 <input type="checkbox"' + (w.driven ? ' checked' : '') +
      ' onchange="nbSetWheel(' + w.index + ', \'driven\', this)">' +
      'ブレーキ <input class="num" type="number" step="100" value="' + f(w.brake, 0) +
      '" title="制動トルクの上限 (Nm)" onchange="nbSetWheel(' + w.index + ', \'brake\', this)">' +
      'ハンド <input class="num" type="number" step="100" value="' + f(w.handbrake, 0) +
      '" title="ハンドブレーキの制動トルクの上限 (Nm)" onchange="nbSetWheel(' + w.index + ', \'handbrake\', this)"></div>';
  }
  // 積分と空気。
  h += '<div class="edLabel">積分と空気</div>';
  h += row('刻み (Hz)', numIn('nbRate', nb.rate, "nbSet({ rate: Math.round(nbNum('nbRate', 2000)) })", 100, 0),
           '網の硬さに足りなければ自動で上げる（上限 6000 Hz）');
  h += row('空気抵抗 Cd·A (m²)', numIn('nbDrag', nb.drag, "nbSet({ drag: nbNum('nbDrag', 0) })", 0.05, 2));
  if ((nb.flexbodies || []).length) {
    h += '<div class="edHint">見た目（flexbody）: ' + nb.flexbodies.map((x) => ndEsc(x.mesh) +
         (x.wheels ? '（車輪に結ぶ）' : x.groups ? '（群 ' + ndEsc(x.groups) + '）' : '')).join('、') +
         '。flexbody・群の名前などの残りは 📄 XML で編集します。</div>';
  }
  body.innerHTML = h;
}

// ---- アセットパネルのタイル -----------------------------------------------------
// tile / BADGE は app.js の renderAssets から（ダブルクリックで操作する作り）。
function nodeBeamTiles(tile, BADGE) {
  const assets = (sceneData && sceneData.nodebeams) || [];
  const lib = ((sceneData && sceneData.library) || {}).nodebeams || [];
  const key = assets.map((a) => a.name + ':' + a.nodes + ':' + a.beams + ':' + (a.file || '')).join('|') +
              '/' + lib.join('|');
  const one = (a) => tile('data-nodebeam="' + a.name + '" onclick="previewAsset(this)"',
    'ノード＆ビーム構造（ノード ' + a.nodes + '・ビーム ' + a.beams + (a.wheels ? '・車輪 ' + a.wheels : '') + '）' +
    (a.file ? '\nグローバル（' + a.file + '）' : '') +
    '\nクリック: 中身を見る ／ 右クリック: カメラ正面に置くなど',
    '🕸' + (a.file ? BADGE : ''), ndEsc(a.name), 'nodebeam', '', a.file ? 'global' : 'local');
  // byName = グローバルのタイルを名前で引く表（アセットパネルのフォルダの見え方が使う）。
  let local = '', global = '';
  const byName = new Map();
  for (const a of assets) {
    if (a.file) { const t = one(a); global += t; byName.set(a.name, t); }
    else local += one(a);
  }
  const used = new Set(assets.map((a) => a.name));
  for (const n of lib) {
    if (used.has(n)) continue;
    const t = tile('data-nblib="' + ndEsc(n) + '" onclick="previewAsset(this)"',
      'グローバル（assets/nodebeams/ の ' + n + '.xml）。このシーンではまだ使っていません\n' +
      'クリック: 中身を見る ／ 右クリック: カメラ正面に置くなど',
      '🕸' + BADGE, ndEsc(n), 'nodebeam', 'lib', 'global');
    global += t;
    byName.set(n, t);
  }
  return { local: local, global: global, key: key, byName: byName };
}
function placeNodeBeam(name) {
  if (!name) return;
  send('edit.add', { shape: 'none', nodebeam: name });
}
async function placeLibraryNodeBeam(name) {
  if (!name) return;
  await send('edit.lib.import', { kind: 'nodebeam', name: name });
  placeNodeBeam(name);
}
async function newNodeBeamAsset() {
  const name = await uiPrompt('新しい（空の）ノード＆ビーム構造の名前（英数字と _ -）', 'structure',
                              { title: 'ノード＆ビーム構造' });
  if (!validNewAssetName(name)) return;
  watchNewAsset('nodebeam', name);
  send('edit.nodebeam.add', { name });
}
function nodeBeamTileMenuItems(tileEl, sel) {
  const libName = tileEl.dataset.nblib;
  if (libName !== undefined) {
    return [
      { head: '🌐 ' + libName + '（グローバルのノード＆ビーム構造）' },
      { label: 'カメラ正面に置く', hint: 'このシーンで使う', onClick: () => placeLibraryNodeBeam(libName) },
      { label: 'このシーンで使う', hint: '参照として読み込む',
        onClick: () => importLibraryAsset('nodebeam', libName) },
      { sep: true },
      { label: '🗑 グローバルから削除', danger: true,
        hint: 'ごみ箱へ（使っている他のシーンでは読めなくなります）',
        onClick: () => deleteLibraryAsset('nodebeam', libName) },
    ];
  }
  const name = tileEl.dataset.nodebeam;
  const a = ((sceneData && sceneData.nodebeams) || []).find((x) => x.name === name);
  const file = (a && a.file) || '';
  return [
    { head: (file ? '🌐 ' : '🕸 ') + name + (file ? '（グローバル）' : '') },
    { label: 'カメラ正面に置く', onClick: () => placeNodeBeam(name) },
    { label: '＋ 選択オブジェクトに付ける', hint: sel ? ('#' + sel.index) : '未選択', disabled: !sel,
      onClick: () => send('edit.nodebeam.attach', { index: sel.index, name: name }) },
    { label: '⧉ 複製（このシーン専用）…', hint: '雛形を壊さずに改造する',
      onClick: async () => {
        const n = await uiPrompt('複製の名前（英数字と _ -）', name + '_custom',
                                 { title: 'ノード＆ビーム構造を複製' });
        if (n) send('edit.nodebeam.add', { name: n, from: name });
      } },
    { sep: true },
    ...libraryMenuItems('nodebeam', name, file),
    { sep: true },
    { label: '🕸 新しい（空の）ノード＆ビーム構造…', onClick: newNodeBeamAsset },
    { label: file ? '🗑 このシーンから外す' : '🗑 この構造を削除', danger: true,
      hint: file ? 'グローバルのファイルは残ります' : '',
      onClick: async () => {
        if (await uiConfirm('ノード＆ビーム構造「' + name + '」を' +
                            (file ? 'このシーンから外します' : '削除します') +
                            '。付けてある物からも外れます。',
                            { title: 'ノード＆ビーム構造', ok: file ? '外す' : '削除', danger: true })) {
          send('edit.nodebeam.remove', { name: name });
        }
      } },
  ];
}
