// シーンへの追加・配置を行わず、アセットや個々のノードの内容を表示する。
const assetPreview = document.getElementById('assetPreview');
assetPreview.addEventListener('keydown', (e) => e.stopPropagation());
let previewRequest = 0;

function showAssetPreview(title, pages) {
  const text = assetPreview.querySelector('textarea');
  const tabs = document.getElementById('previewTabs');
  document.getElementById('previewTitle').textContent = title;
  tabs.replaceChildren();
  const select = (index) => {
    text.value = pages[index][1];
    text.scrollTop = text.scrollLeft = 0;
    Array.from(tabs.children).forEach((b, i) => b.setAttribute('aria-pressed', String(i === index)));
  };
  if (pages.length > 1) pages.forEach(([label], i) => {
    const button = document.createElement('button');
    button.textContent = label;
    button.onclick = () => select(i);
    tabs.appendChild(button);
  });
  select(0);
  if (!assetPreview.open) assetPreview.showModal();
}

// ファイルの文字列は HTML に挿入しない。XML は別の文書として読み、表示には値だけを使う。
function previewXml(text, localName) {
  const doc = new DOMParser().parseFromString(text, 'application/xml');
  let root = doc.documentElement;
  if (localName) {
    root = Array.from(doc.querySelectorAll('asset > nodebeam')).find((n) => n.getAttribute('name') === localName);
    if (!root) throw new Error('このシーンに構造が見つかりません。');
    text = new XMLSerializer().serializeToString(root);
  }
  const pages = [];
  const source = Array.from(root.querySelectorAll('source'), (s) => s.getAttribute('line'));
  if (source.length) pages.push(['数式', source.join('\n')]);
  const nodes = root.querySelectorAll('node');
  if (root.tagName === 'nodebeam') {
    const beams = root.querySelectorAll('beam');
    pages.push(['構造', `ノード ${nodes.length} 個 ・ ビーム ${beams.length} 本\n\n` + text]);
    return pages;
  }
  if (nodes.length) {
    const formula = root.tagName === 'formula';
    const defs = formula ? FNODE_DEF : NODE_DEF;
    const rows = [];
    for (const n of nodes) {
      const type = n.getAttribute('type');
      const def = defs[type];
      rows.push(`#${n.getAttribute('id')}  ${def && def.label || type}`);
      for (const a of n.attributes) {
        if (!['id', 'type', 'pos'].includes(a.name)) rows.push(`    ${a.name}: ${a.value}`);
      }
      rows.push('');
    }
    rows.push('接続');
    for (const w of root.querySelectorAll('wire')) {
      const port = (attr) => formula ? ` [${w.getAttribute(attr) || 0}]` : '';
      rows.push(`  #${w.getAttribute('from')}${port('fromPort')} → #${w.getAttribute('to')}${port('port')}`);
    }
    pages.push(['ノードと接続', rows.join('\n')]);
  }
  pages.push(['XML', text]);
  return pages;
}

async function previewAsset(tile) {
  const path = tile.dataset.apath;
  const localName = path ? '' : tile.dataset.nodebeam;
  if (!path && !localName) return;
  const request = ++previewRequest;
  const title = path || 'このシーン / ' + localName;
  showAssetPreview(title, [['', '読み込み中…']]);
  try {
    const response = await fetch(path ? 'assets/preview?path=' + encodeURIComponent(path) : 'scene.xml');
    if (!response.ok) throw new Error('ファイルを開けませんでした。場所とサイズ（上限 8 MiB）を確認してください。');
    const data = path ? await response.json() : {text: await response.text()};
    if (request !== previewRequest || !assetPreview.open) return;
    if (data.graph?.nodes.length) {
      assetPreview.close();
      // 階層の開閉状態が同名のシーン内の式と混ざらないよう、パスで区別する。
      data.graph.name = path;
      ndPreview = {...data, path, previousKind: ndKind};
      ndKind = data.kind;
      openNodeEditor();
      return;
    }
    const pages = data.kind === 'formulalib' ? [['関数', data.text]] : previewXml(data.text, localName);
    showAssetPreview(title, pages);
  } catch (err) {
    if (request === previewRequest && assetPreview.open) showAssetPreview(title, [['', err.message]]);
  }
}

function showPreviewSource() {
  if (ndPreview) showAssetPreview(ndPreview.path, previewXml(ndPreview.text));
}

function previewGraphNode(element) {
  ++previewRequest;
  const id = +element.dataset.id;
  const formula = ndKind === 'formula';
  const graph = formula ? currentFormulaGraph() : currentGraph();
  const node = formula ? fNodeById(id) : nodeById(id);
  if (!node) return;
  if (formula && graph.fromText) {
    if (ndPreview) { showPreviewSource(); return; }
    openFormulaTextAt(graph.name, node.line || 0);
    return;
  }
  const defs = formula ? FNODE_DEF : NODE_DEF;
  const labels = new Map(graph.nodes.map((n) => {
    const type = formula ? n.type : n.kind;
    return [n.id, `#${n.id}  ${n.label || (defs[type] && defs[type].label) || type}`];
  }));
  const wires = (graph.wires || []).filter((w) => w.from === id || w.to === id);
  const port = (n) => formula ? ` [${n || 0}]` : '';
  // ノードに表示している日本語の項目名と選択肢をそのまま使う。
  const rows = [];
  for (const row of element.querySelectorAll('.ndRow')) {
    const fields = Array.from(row.querySelectorAll('input,select,textarea'), (field) => {
      if (field.tagName === 'SELECT') return field.selectedOptions[0]?.textContent || field.value;
      if (field.type === 'checkbox') return field.checked ? 'オン' : 'オフ';
      return field.value || '（未入力）';
    });
    if (fields.length) rows.push(`${row.firstElementChild.textContent}: ${fields.join('  ')}`);
  }
  if (node.note) rows.push(node.note);
  if (rows.length) rows.push('');
  rows.push('接続 ' + wires.length + ' 件');
  for (const w of wires) {
    rows.push(labels.get(w.from) + port(w.fromPort) + ' → ' + labels.get(w.to) + port(w.port));
  }
  showAssetPreview(graph.name + ' / ' + labels.get(id),
                   [['設定と接続', rows.join('\n')], ['JSON', JSON.stringify(node, null, 2)]]);
}
