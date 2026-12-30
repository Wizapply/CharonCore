// 解析の設定は Inspector、結果は通常の映像に表示する。色の転送はサーバー内で完結する。
const solidView = (() => {
  const el = name => document.getElementById('solid' + name);
  const form = el('Form'), field = name => form.elements.namedItem(name);
  const axes = ['x', 'y', 'z'];
  const materials = {
    SS400:[206,.3], S45C:[205,.3], SUS304:[193,.29], 'A6061-T6':[69,.33],
    'A7075-T6':[72,.33], 'Ti-6Al-4V':[114,.34], ABS:[2.1,.35]
  };
  for (const grade of Object.keys(materials)) field('grade').add(new Option(grade, grade));
  field('grade').add(new Option('カスタム', ''));
  for (const a of axes) {
    for (const [target, prefix, bounds] of [
      ['ForceFields','f','min="-1e9" max="1e9" step="any"'],
      ['Divs','n','min="2" max="64" step="1"']
    ]) {
      el(target).insertAdjacentHTML('beforeend',
        `<label>${a.toUpperCase()}<input class="num" required type="number" name="${prefix+a}" ${bounds}></label>`);
    }
  }
  function preset() {
    const pair = materials[field('grade').value] || ['',''];
    field('youngGPa').value = pair[0];
    field('poisson').value = pair[1];
    const grade = Array.from(elGrade.options).find(o => o.value===field('grade').value);
    field('yieldMPa').value = grade?.dataset.y || '';
  }
  const elGrade = document.getElementById('stGrade');
  function sourceChanged() {
    const manual = field('joint').value === '-1';
    el('Forces').hidden = !manual;
    for (const a of axes) field('f'+a).disabled = !manual;
  }
  let source = '', error = '', dirty = false;
  form.oninput = e => {
    dirty = true;
    error = '';
    if (e.target === field('grade')) preset();
    if (e.target === field('joint')) sourceChanged();
    if (['youngGPa','poisson'].includes(e.target.name)) field('grade').value = '';
    updateControls();
  };
  function updateControls() {
    const count = axes.reduce((v,a)=>v*field('n'+a).valueAsNumber,1);
    el('Count').textContent = `${Number.isInteger(count) ? count : '—'} / 768 要素`;
    el('Count').classList.toggle('warn',count>768);
    const limit = field('limit').valueAsNumber, strength = field('yieldMPa').valueAsNumber;
    el('Yield').disabled = !(strength>0);
    el('Auto').setAttribute('aria-pressed',limit===0);
    el('Yield').setAttribute('aria-pressed',limit>0 && limit===strength);
  }
  function populate(sel, joints, active) {
    const grade = active ? Object.keys(materials).find(k =>
      materials[k][0]===active.youngGPa && materials[k][1]===active.poisson) : sel.strength?.grade || 'SS400';
    field('grade').value = Object.hasOwn(materials,grade) ? grade : '';
    preset();
    if (sel.strength) field('yieldMPa').value = sel.strength.yieldMPa;
    if (active) {
      field('yieldMPa').value = active.yieldMPa || '';
      field('youngGPa').value = active.youngGPa;
      field('poisson').value = active.poisson;
    }
    field('joint').replaceChildren(...joints.map(j => new Option(
      `#${j.index} ${j.name || j.kind}`, j.index)), new Option('指定荷重（一定）', -1));
    if (active) field('joint').value = active.joint;
    sourceChanged();
    field('face').value = active?.face ?? 0;
    field('limit').value = active?.limit ?? 0;
    field('hz').value = active?.hz ?? 10;
    // 長い軸を優先し、要素がなるべく立方体に近くなるようにする。
    const counts = [3,3,3];
    while (true) {
      const step = axes.map((a,i) => sel.size[a]/counts[i]);
      const i = step.indexOf(Math.max(...step));
      if (i<0 || counts[i]===64 || counts.reduce((a,b)=>a*b)*(counts[i]+1)/counts[i]>576) break;
      ++counts[i];
    }
    axes.forEach((a,i) => {
      field('n'+a).value = active?.divisions[i] ?? counts[i];
      field('f'+a).value = active?.force[i] ?? 0;
    });
    dirty = false;
    error = '';
    updateControls();
  }
  form.onsubmit = e => {
    e.preventDefault();
    const sel = mySelectedDesc();
    if (!sel || !owner) return;
    const args = {index:sel.index};
    for (const [k,v] of new FormData(form)) if (k!=='grade') args[k]=Number(v);
    if (args.nx*args.ny*args.nz>768) {
      error='分割数の積を768以下にしてください。';
      return;
    }
    dirty=false;
    error='';
    send('edit.solid',args);
  };
  el('Off').onclick = () => send('edit.solid',{off:true});
  for (const id of ['Auto','Yield']) el(id).onclick = () => {
    field('limit').value = id==='Auto' ? 0 : field('yieldMPa').value;
    field('limit').dispatchEvent(new Event('input',{bubbles:true}));
  };
  const fmt = v => Number(v.toPrecision(4));
  function update(sel, editing) {
    const live = sceneData.solid;
    const sample = live?.sample;
    const active = live && live.index===sel?.index ? live : null;
    el('Legend').hidden = editing || !live;
    if (live && !editing) {
      const target = sceneData.objects.find(o => o.index===live.index);
      el('Name').textContent = target?.name || '#'+live.index;
      el('Source').textContent = live.joint<0 ? '指定荷重' : '反力 #'+live.joint;
      el('Reading').textContent = live.error || (sample ? 'ミーゼス相当応力の最大値' : '計測待ち');
      if (sample) {
        const peak = document.createElement('b');
        peak.textContent = `${fmt(sample.max)} MPa`;
        el('Reading').append(peak);
      }
      el('Scale').hidden = !sample;
      if (sample) el('Upper').textContent = `${fmt(sample.scale)} MPa${live.limit ? '' : '（自動）'}`;
    }
    el('Row').hidden = !owner || sel?.shape!=='box' || !!sel.soft?.enabled;
    if (el('Row').hidden) { source=''; return; }
    const joints = (sceneData.joints || []).filter(j=>j.a===sel.index || j.b===sel.index);
    const key = JSON.stringify([sceneData.sceneFile, sel.index, sel.size, sel.strength?.grade,
      joints.map(j=>[j.index,j.name,j.kind]), !!active]);
    if (key!==source) {
      source=key;
      populate(sel,joints,active);
    }
    el('Off').disabled = !live;
    form.querySelector('button[type=submit]').textContent = active ? '設定を適用' : '応力分布を表示';
    el('Badge').textContent = dirty ? '未適用' : !active ? 'オフ' :
      live.error ? '要確認' : editing ? '有効' : sample ? '計測中' : '待機中';
    el('Badge').classList.toggle('on',!!active && !live.error && !dirty);
    el('Badge').classList.toggle('warn',dirty || !!active?.error);
    el('Results').hidden = !active || editing || !sample;
    const lines=[];
    if (error) lines.push(error);
    if (!joints.length) lines.push('接続なし：指定荷重のみ使用できます');
    if (active) {
      if (editing) lines.push('有効 · シミュレート開始で表示');
      else if (live.error) lines.push(live.error);
      else if (sample) {
        const face=(sample.support<0?'−':'+')+'XYZ'[Math.abs(sample.support)-1];
        el('Meta').textContent=`固定 ${face} · ${live.hz} Hz · ${live.divisions.reduce((a,b)=>a*b)} 要素`;
        el('Max').textContent=`${fmt(sample.max)} MPa`;
        el('Disp').textContent=`${fmt(sample.maxMM)} mm`;
        el('SafetyRow').hidden = !live.yieldMPa;
        el('Safety').textContent=sample.max>0 ? fmt(live.yieldMPa/sample.max) : '—';
        const exceeded = live.yieldMPa>0 && sample.max>=live.yieldMPa;
        el('Safety').classList.toggle('warn',exceeded);
        if (exceeded) lines.push('降伏強さ以上です');
        if (sample.maxMM > Math.min(...axes.map(a=>sel.size[a]))*10)
          lines.push('変位が大きいため微小変形の仮定を確認してください');
      }
    } else if (live) lines.push(`#${live.index} の表示を置き換えます`);
    el('Status').textContent=lines.join('\n');
    el('Status').classList.toggle('warn',!!error || !!active?.error || (!!active && !!sample && lines.length>0));
  }
  return {update};
})();
