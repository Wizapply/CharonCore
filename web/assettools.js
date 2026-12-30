// 横断検索・お気に入り・履歴でも通常のタイルを使い、配置、プレビュー、右クリックを共通にする。
const assetTools = (() => {
  const list = document.getElementById('assetList');
  const get = id => document.getElementById('as' + id);
  const search = get('Search'), size = get('Size'), star = get('Favorite');
  const pageSize = 200;
  let page = 0;

  function load(key, fallback) {
    try { return JSON.parse(localStorage.getItem('assets-' + key)) ?? fallback; }
    catch { return fallback; }
  }
  function save(key, value) {
    try { localStorage.setItem('assets-' + key, JSON.stringify(value)); }
    catch { showAssetStatus('このブラウザでは設定を保存できません'); }
  }
  function keys(key) {
    const values = load(key, []);
    return Array.isArray(values) ? values.filter(v => typeof v === 'string') : [];
  }
  const favorites = new Set(keys('favorites'));
  let recent = keys('recent');
  const query = () => hierarchyKey(search.value.trim());
  const selected = () => list.querySelector('.asItem.pick:not(.folder)');
  const nameOf = tile => tile.querySelector('.name').textContent;
  const kinds = ['event', 'formula', 'prefab', 'nodebeam', 'uiasset', 'mesh', 'terrain'];
  function identity(tile) {
    if (tile.dataset.apath) return tile.dataset.apath;
    const kind = kinds.find(k => tile.dataset[k] !== undefined);
    return kind ? JSON.stringify([sceneData.sceneFile || '', kind, tile.dataset[kind]])
                : JSON.stringify(['create', nameOf(tile)]);
  }
  function redraw() {
    assetListKey = '';
    renderAssets();
    list.scrollTop = 0;
  }
  function clearSearch() {
    search.value = '';
    page = 0;
    list.scrollTop = 0;
  }
  search.oninput = () => { page = 0; redraw(); };
  search.addEventListener('contextmenu', e => e.stopPropagation());
  get('Refresh').onclick = async () => {
    if (!owner) return showAssetStatus('操作権が必要です');
    const response = await send('edit.asset.refresh', {});
    if (!response?.ok) showAssetStatus('一覧の更新を要求できませんでした');
  };
  const parent = () => assetFolder.startsWith(':') ? '' : assetFolder;
  get('Mkdir').onclick = () => {
    if (!owner) return showAssetStatus('操作権が必要です');
    newAssetFolder(parent());
  };
  function view(rows) {
    list.classList.toggle('asRows', rows);
    get('Rows').setAttribute('aria-pressed', rows);
    get('Tiles').setAttribute('aria-pressed', !rows);
    size.disabled = rows;
  }
  for (const button of ['Rows', 'Tiles']) {
    get(button).onclick = () => {
      view(button === 'Rows');
      save('rows', button === 'Rows');
      selected()?.scrollIntoView({block:'nearest'});
    };
  }
  view(load('rows', false) === true);
  size.value = load('size', 78);
  size.oninput = () => list.style.setProperty('--tile-width', size.value + 'px');
  size.onchange = () => save('size', size.valueAsNumber);
  size.oninput();

  function sync() {
    const tile = selected();
    const on = !!tile && favorites.has(identity(tile));
    star.disabled = !tile;
    star.textContent = on ? '★ 登録済み' : '☆ お気に入り';
    star.setAttribute('aria-pressed', on);
    get('Usage').disabled = !tile || !(tile.dataset.apath || kinds.some(k => k in tile.dataset));
    get('Mkdir').disabled = assetSealed(parent()) || !!query();
    get('Mkdir').title = query() ? '検索を解除してから作成してください' :
      assetSealed(parent()) ? '固定フォルダの中には作成できません' : 'assets/' + parent() + ' に新しいフォルダを作成';
  }
  star.onclick = () => {
    const tile = selected();
    if (!tile) return;
    const key = identity(tile);
    if (!favorites.delete(key)) favorites.add(key);
    save('favorites', [...favorites]);
    if (assetFolder === ':favorites' && !query()) redraw();
    else sync();
  };
  // ダブルクリックの処理で画面が切り替わる前に記録する。単なる選択は含めない。
  list.addEventListener('dblclick', e => {
    const tile = e.target.closest('.asItem[ondblclick]:not(.folder)');
    if (!tile || e.target.closest('input')) return;
    const key = identity(tile);
    recent = [key, ...recent.filter(k => k !== key)].slice(0, 30);
    save('recent', recent);
    if (assetFolder === ':recent') assetListKey = '';
  }, true);
  list.addEventListener('click', e => {
    const button = e.target.closest('[data-page]');
    if (button) { page = Number(button.dataset.page); redraw(); }
  });

  function results(pieces) {
    const q = query();
    const saved = assetFolder === ':favorites' ? [...favorites] : assetFolder === ':recent' ? recent : null;
    if (!q && !saved) return null;
    // 保存するのは識別子だけ。HTML は現在のシーンと一覧から作り、存在しない項目を除く。
    const live = new Map();
    const template = document.createElement('template');
    template.innerHTML = pieces.create + pieces.local +
      Object.keys(pieces.kinds).map(k => assetUnsavedTiles(pieces, k)).join('');
    for (const tile of template.content.querySelectorAll('.asItem')) {
      if (!q || hierarchyKey(nameOf(tile)).includes(q)) live.set(identity(tile), tile.outerHTML);
    }
    const files = q ? assetTree.entries.filter(e => e.searchKey?.includes(q)) : [];
    const ids = q ? [...live.keys(), ...files.map(e => e.path)]
                  : saved.filter(k => live.has(k) || (assetTree.byPath.has(k) && assetTree.byPath.get(k).kind !== 'dir'));
    const pages = Math.ceil(ids.length / pageSize);
    page = Math.max(0, Math.min(page, pages - 1));
    const title = q ? '検索結果' : assetFolder === ':favorites' ? 'お気に入り' : '最近使用';
    let html = `<div class="asCrumb">${title}　${ids.length} 件`;
    if (pages > 1) {
      if (page) html += ` <button data-page="${page-1}">前へ</button>`;
      html += `　${page+1} / ${pages}　`;
      if (page+1 < pages) html += `<button data-page="${page+1}">次へ</button>`;
    }
    html += '</div>';
    if (!ids.length) {
      const hint = q ? '一致するアセットがありません。' : assetFolder === ':favorites'
        ? 'タイルを選び「☆ お気に入り」で登録できます。' : 'ダブルクリックしたアセットを最大30件表示します。';
      return html + `<div class="asEmpty">${hint}</div>`;
    }
    for (const key of ids.slice(page * pageSize, (page+1) * pageSize)) {
      if (live.has(key)) { html += live.get(key); continue; }
      const entry = assetTree.byPath.get(key);
      const path = ndEsc(assetParentOf(key) || 'assets');
      html += assetFileTile(pieces, entry).replace(/<\/div>$/, () =>
        `<span class="asPath" title="${path}">${path}</span></div>`);
    }
    return html;
  }

  // 未保存の編集を含むシーン XML から、ファイル→宣言名→使用先の順にたどる。
  function references(doc, data) {
    const found = new Set(), names = new Map();
    const add = (kind, name) => {
      if (!name) return;
      if (!names.has(kind)) names.set(kind, new Set());
      names.get(kind).add(name);
    };
    const samePath = value => data.apath && (value === data.apath || value === 'assets/' + data.apath);
    if (data.apath) {
      for (const a of doc.querySelectorAll('asset > *')) {
        if (samePath(a.getAttribute('file'))) add(a.tagName, a.getAttribute('name'));
      }
    } else {
      for (const kind of kinds) add(kind === 'uiasset' ? 'ui' : kind, data[kind]);
    }
    if (data.scenefile) add('scene', data.scenefile);
    const label = el => {
      const owner = el.closest('body, light, camera, canvas, asset > *, controller') || el;
      const name = owner.getAttribute('name') || owner.getAttribute('formula');
      const type = {body:'オブジェクト', controller:'コントローラー', light:'ライト',
                    camera:'カメラ', canvas:'キャンバス', terrain:'テレイン'}[owner.tagName] || owner.tagName;
      return type + '「' + (name || [...owner.parentNode.children].indexOf(owner) + 1) + '」';
    };
    for (const el of doc.querySelectorAll('*')) {
      const declaration = el.parentElement?.tagName === 'asset';
      if (el.tagName === 'terrain' && data.terrain && el.getAttribute('data') === data.terrain)
        found.add('テレイン → ' + data.terrain);
      if (!declaration && names.get(el.tagName)?.has(el.getAttribute('name'))) {
        found.add(`${label(el)} → ${el.tagName}`);
      }
      for (const attr of el.attributes) {
        if (samePath(attr.value) || names.get(attr.name)?.has(attr.value)) {
          found.add(`${label(el)} → ${el.tagName}.${attr.name}`);
        }
      }
    }
    return [...found];
  }
  get('Usage').onclick = async () => {
    const tile = selected();
    if (!tile) return;
    const title = '使用箇所：' + nameOf(tile);
    try {
      const response = await fetch('scene.xml', {cache:'no-store'});
      if (!response.ok) throw Error();
      const doc = new DOMParser().parseFromString(await response.text(), 'application/xml');
      if (doc.querySelector('parsererror')) throw Error();
      const refs = references(doc, tile.dataset);
      uiAlert('現在のシーン XML 内の参照（外部ファイルの内部は対象外）\n\n' +
        (refs.join('\n') || '一致する参照は見つかりませんでした。'), {title});
    } catch { uiAlert('現在のシーンを確認できませんでした。', {title}); }
  };
  return {sync, results, clearSearch};
})();
