// Charon web UI: AI アシスタント（右サイドバー。index.html の #aiSidebar）。app.js の
// 後ろに読む古典スクリプトで、そのトップレベル（send / sceneData / isEditorCam /
// storeJson / loadStoredJson / makeSplitter）をそのまま使う。ここの関数もグローバルの
// まま（index.html の onclick= が名前で呼ぶ）。
//
// やることは「依頼文を ai.generate で送る」と「/scene の ai を会話として描く」だけ。
// LLM を呼ぶのも、できた文書を検証して適用するのもサーバー
// （src/autogen/ + AutoGenComponent）。API キーはブラウザに来ない。
// 3D モデルや部品は Core では作らない。要るときは Charon Rocky を開くよう促す（rocky.js）。
//
// **AI はモードで 2 つに分かれる**（サーバーの AutoGenComponent と同じ）:
//   エディタ … シーンを作る・直す（ai.generate。エディタカメラのページ）。下の会話。
//   シミュレート … 走っているシミュレーションを操作する（ai.operate。どのカメラのページでも）。
//       制御盤のパラメータ・運転・メッセージ・UI のボタン・一時停止 / 再開 / Reset / 速さ。
//       シーンは変えない。会話は /scene の ai.op.history（サーバーがシーンごとにメモリに持つ）。
// サイドバーは今のモードの AI を出す（見出し・入力欄の選択肢・会話が切り替わる）。
//
// 会話の中身はサーバーの「これまでの流れ」（src/autogen/SceneHistory、シーンごと）:
// AI の依頼 = ユーザーの吹き出し、その結果 = AI の吹き出し、その間に手で変えた所 =
// 中央の注記。送ったばかりでまだ記録に載っていない依頼は、このページが覚えて
// いるぶん（aiPending）を吹き出しにし、生成中の進み具合とログをその下に出す。

  let aiGenOpen = false;
  const AI_PROMPT_KEY = 'wiz.ai.prompt';  // 打ちかけの依頼文（送ると消す）
  const AI_OPEN_KEY = 'wiz.ai.open';      // 右サイドバーを開いていたか
  const AI_MODE_KEY = 'wiz.ai.mode';      // 新規 / 編集 / 追加 の最後の選択
  const AI_STAGE_LABEL = {
    llm: 'LLM に問い合わせ中', layout: '配置を整えています',
    review: '画面を撮って見た目を確認中',
    cancelling: 'キャンセル中', done: '完了', failed: '失敗'
  };
  const AI_MODE_LABEL = { new: '新規', edit: '編集', append: '追加' };
  const OP_STAGE_LABEL = {
    llm: 'LLM に問い合わせ中', run: '操作を実行中', cancelling: 'キャンセル中',
    done: '完了', failed: '失敗'
  };

  // 今シミュレート中か = サイドバーがシミュレートの AI を出すか。
  function aiSim() { return !!(sceneData && sceneData.mode && sceneData.mode !== 'editor'); }

  // 送ったけれどまだ記録に載っていない操作の依頼（{prompt, last}。aiPending と同じ作り）。
  let opPending = null;

  // 送ったけれどまだ履歴に載っていない依頼（{prompt, mode, last}。last = 送った
  // ときの履歴の最後の項目の印。それが変わったら記録に載った = 消す）。
  let aiPending = null;

  function setAiOpen(open) {
    if (open) closeTools();  // 同じ場所に出るので片方だけ（tools.js）
    aiGenOpen = open;
    document.getElementById('aiSidebar').hidden = !open;
    document.getElementById('aiResize').hidden = !open;
    document.getElementById('vhAi').classList.toggle('on', open);
    storeJson(AI_OPEN_KEY, open);
  }
  function openAiGen() {
    const was = aiGenOpen;
    setAiOpen(true);
    const ta = document.getElementById('aiPrompt');
    if (!ta.value) {
      const saved = loadStoredJson(AI_PROMPT_KEY);
      if (typeof saved === 'string') ta.value = saved;
    }
    if (!was) aiChatKey = '';  // 開くたびに描き直す
    renderAiGen();
    ta.focus();
  }
  function closeAiGen() { setAiOpen(false); }
  function toggleAiGen() { if (aiGenOpen) closeAiGen(); else openAiGen(); }

  function aiMode() {
    const el = document.querySelector('input[name="aiMode"]:checked');
    return el ? el.value : 'new';
  }

  function aiHistSig(list) {
    const e = list.length ? list[list.length - 1] : null;
    return e ? JSON.stringify([list.length, e.time, e.source, e.request, e.outcome]) : '';
  }

  // シミュレートの AI へ送る（シーンは変えないので確認は出さない）。
  function aiOperate(prompt) {
    send('ai.operate', { prompt: prompt });
    const op = (sceneData && sceneData.ai && sceneData.ai.op) || {};
    // seq = 送った時点の進みの番号（変わらないまま = まだ受け付けていない）、at = 送った時刻
    // （サーバーが断った = 走り出さないまま 5 秒経ったら吹き出しを下ろす。理由はステータス）。
    opPending = { prompt: prompt, last: aiHistSig(op.history || []), seq: op.seq || 0,
                  at: Date.now() };
  }

  async function aiGenerate() {
    const ta = document.getElementById('aiPrompt');
    const prompt = ta.value.trim();
    if (!prompt) { ta.focus(); return; }
    if (document.getElementById('aiGo').disabled) return;
    if (aiSim()) {
      aiOperate(prompt);
      ta.value = '';
      storeJson(AI_PROMPT_KEY, '');
      aiAcClose();
      document.getElementById('aiStage').textContent = '送信しました...';
      aiChatKey = '';
      renderAiGen();
      return;
    }
    const mode = aiMode();
    // @ の名前はサーバーも確かめるが（無い名前なら送らずに断る）、ここで先に止める。
    const m = aiResolveMentions(prompt, aiNameList().map((x) => x.name));
    if (mode === 'new' && (m.found.length || m.unknown.length)) {
      document.getElementById('aiStage').textContent =
        '「新規」では今のシーンの物を @ で指せません（「編集」か「追加」を選んでください）';
      return;
    }
    if (m.unknown.length) {
      document.getElementById('aiStage').textContent =
        'シーンに無い名前です: @' + m.unknown.join('、@');
      return;
    }
    // 置き換えるモードは確認する（📄 XML の適用と同じく今の配置が消える）。
    if (mode !== 'append' &&
        !(await uiConfirm('生成したシーンで現在のシーンを置き換えます（未保存の変更は失われます）。よろしいですか？',
                          { title: 'AI でシーンを作る', ok: '置き換える' }))) {
      return;
    }
    // テレインの未保存の筆を捨てる確認（XML の適用と同じ扱い）。
    if (mode !== 'append' && typeof discardTerrain === 'function') discardTerrain();
    send('ai.generate', {
      prompt: prompt,
      mode: mode,
      // 選択中の物を「これ」として渡すか（欄が出ていて、チェックが付いているとき）。
      useSelection: !document.getElementById('aiSelLbl').hidden &&
                    document.getElementById('aiUseSel').checked
    });
    const hist = (sceneData && sceneData.ai && sceneData.ai.history) || [];
    aiPending = { prompt: prompt, mode: mode, last: aiHistSig(hist), sent: Date.now() };
    // チャットと同じく、送った文は欄から消す（打ちかけの保存も消す）。
    ta.value = '';
    storeJson(AI_PROMPT_KEY, '');
    aiAcClose();
    renderAiPointing();
    document.getElementById('aiStage').textContent = '送信しました...';
    aiChatKey = '';
    renderAiGen();
  }
  function aiCancel() { send('ai.cancel'); }

  // 右上の 🤖 AI の印（開いているか・生成中か）は閉じていても毎回直す。
  function renderAiButton() {
    const b = document.getElementById('vhAi');
    if (!b) return;
    const ai = sceneData && sceneData.ai;
    const op = ai && ai.op;
    const busy = !!(ai && ai.busy);
    const opBusy = !!(op && op.busy);
    b.classList.toggle('busy', (busy || opBusy) && !aiGenOpen);
    b.title = 'AI アシスタント（右サイドバー）の表示 / 非表示' +
      (busy ? ' - 生成中: ' + (AI_STAGE_LABEL[ai.stage] || ai.stage) : '') +
      (opBusy ? ' - 操作中: ' + (OP_STAGE_LABEL[op.stage] || op.stage) : '');
  }

  function renderAiGen() {
    renderAiButton();
    if (!aiGenOpen || !sceneData) return;
    const ai = sceneData.ai;
    const conf = document.getElementById('aiConf');
    const go = document.getElementById('aiGo');
    const stop = document.getElementById('aiStop');
    if (!ai) {
      conf.textContent = 'このサーバーは AI シーン生成に対応していません';
      conf.classList.add('bad');
      go.disabled = true;
      stop.disabled = true;
      return;
    }
    // 今のモードの AI を出す（見出し・選択肢・入力欄の例・会話）。
    const sim = aiSim();
    const side = document.getElementById('aiSidebar');
    if (side.classList.contains('sim') !== sim) {
      side.classList.toggle('sim', sim);
      document.getElementById('aiTitle').textContent =
        sim ? '🎮︎ AI（シミュレート）' : '🤖︎ AI（エディタ）';
      document.getElementById('aiTitle').title = sim
        ? 'シミュレート中の AI: 制御盤・運転・メッセージ・ボタンなどを操作する（シーンは変えない）'
        : 'エディタの AI: シーンを作る・直す（シミュレート中は使えない）';
      document.getElementById('aiPrompt').placeholder = sim
        ? '例: アクセルを全開にして 5 秒走ってから止まって。／ mode を車両にして 3000 rpm まで回して。\nEnter で送信、Shift+Enter で改行。'
        : '例: 木のテーブルの上にリンゴとマグカップ。夕方の光で。\n@ でシーンの物を名指し（編集・追加）。Enter で送信、Shift+Enter で改行。';
      document.getElementById('aiHistClear').title = sim
        ? 'このシーンのシミュレートの会話を消す = LLM に渡さなくなる'
        : 'このシーンの会話（これまでの流れ）を消す = LLM に渡さなくなる';
      aiAcClose();
      aiChatKey = '';
    }
    if (sim) { renderOpGen(ai); return; }

    const editable = sceneData.mode === 'editor' && isEditorCam();
    const parts = [];
    // 使えない理由はサーバーが言い分ける（llmIssue）。古いサーバーは
    // 理由を返さないので、そのときは従来の「未設定」の文面に落とす。
    const why = (issue, host, unset) => {
      if (issue === 'https') return host + ' は https ですが、このビルドは OpenSSL 無し（https 不可）';
      if (issue === 'url') return '接続先の URL が読めません（config.json の ai.llm.url）';
      return unset;
    };
    parts.push(ai.llm ? ('LLM: ' + ai.llmModel + ' @ ' + ai.llmHost)
                      : 'LLM: ' + why(ai.llmIssue, (ai.llmModel ? ai.llmModel + ' @ ' : '') + ai.llmHost,
                                      '未設定（config.json の ai.llm.model）'));
    if (!ai.https && ai.llmIssue !== 'https') parts.push('https 不可のビルド');
    if (!editable) parts.push('送信はエディタモードの Editor Camera のページで');
    conf.textContent = parts.join(' ／ ');
    conf.classList.toggle('bad', !ai.llm);

    renderAiRocky();

    go.disabled = ai.busy || !ai.llm || !editable;
    go.title = !editable ? 'エディタモードの Editor Camera のページで使えます' : '送信（Enter）';
    stop.disabled = !ai.busy;
    document.getElementById('aiBarFill').style.width =
      Math.round((ai.busy || ai.stage === 'done' ? ai.progress : 0) * 100) + '%';
    const stage = document.getElementById('aiStage');
    if (ai.busy) {
      stage.textContent = (AI_STAGE_LABEL[ai.stage] || ai.stage) + ' ' +
                          Math.round(ai.progress * 100) + '%';
    } else if (!stage.textContent.startsWith('「新規」') && !stage.textContent.startsWith('シーンに無い')) {
      stage.textContent = '';
    }
    renderAiPointing();
    renderAiChat(ai);
  }

  // ---- Charon Rocky への促し ----------------------------------------------------
  // 入力欄の上の 1 行。Rocky が動いているかは rocky.js が確かめている。
  function renderAiRocky() {
    const st = typeof rockyState === 'function' ? rockyState() : { known: false };
    let text = '3D モデルや部品は Charon Rocky で作ります';
    if (st.known && !st.url) text += '（接続先が未設定: config.json の rocky.url）';
    else if (st.known && !st.online) text += '（起動していません）';
    const el = document.getElementById('aiRockyText');
    if (el.textContent !== text) el.textContent = text;
    document.getElementById('aiRockyOpen').hidden = st.known && !st.url;
  }
  // サーバーの 1 行「箱の名前, 箱の名前: 説明」→ { text: 説明, boxes: まだシーンにある箱 }。
  function aiRockyWant(line) {
    const at = line.indexOf(': ');
    const names = at < 0 ? [] : line.slice(0, at).split(', ');
    const plain = new Set(((sceneData && sceneData.objects) || [])
      .filter((o) => o.shape === 'box' && !o.prefab && !o.vehicle && !o.soft).map((o) => o.name));
    return { text: at < 0 ? line : line.slice(at + 2), boxes: names.filter((n) => plain.has(n)) };
  }
  // 会話の中のカード: 仮の箱で置いた物と、その形を Rocky で作る案内（LLM の文章なので
  // textContent で入れる）。箱がもう無い物（入れ替えた・消した）には、ボタンを出さない。
  function aiRockyCard(lines) {
    const d = document.createElement('div');
    d.className = 'aiRockyCard';
    const wants = lines.map(aiRockyWant);
    d.append(wants.some((w) => w.boxes.length)
      ? '次の物は仮の箱で置きました。「⚙︎ 3D設計で作る」で形を作り、Rocky の「📥 Core へ配置」で箱と入れ替えてください。'
      : '次の物は仮の箱で置きました（箱はもうシーンにありません）。');
    lines.forEach((line, i) => {
      const r = document.createElement('div');
      r.className = 'aiRockyItem';
      const s = document.createElement('span');
      s.textContent = line;
      r.appendChild(s);
      if (wants[i].boxes.length) {
        const b = document.createElement('button');
        b.textContent = '⚙︎ 3D設計で作る';
        b.addEventListener('click', () => openRocky(aiRockyWant(line)));
        r.appendChild(b);
      }
      d.appendChild(r);
    });
    return d;
  }

  // ---- シミュレートの AI（操作）---------------------------------------------------
  function renderOpGen(ai) {
    const op = ai.op || {};
    const conf = document.getElementById('aiConf');
    const go = document.getElementById('aiGo');
    const stop = document.getElementById('aiStop');
    const llm = ai.llm ? ('LLM: ' + ai.llmModel + ' @ ' + ai.llmHost)
                       : 'LLM: 未設定（config.json の ai.llm.model）';
    conf.textContent = llm + ' ／ 操作: 制御盤・運転・メッセージ・UI のボタン・一時停止など' +
                       '（シーンは変えません）';
    conf.classList.toggle('bad', !ai.llm);
    go.disabled = !!op.busy || !ai.llm || !owner;
    go.title = !owner ? '操作できるのはこのカメラを見ている（操作権のある）ページだけです'
                      : '送信（Enter）';
    stop.disabled = !op.busy;
    stop.title = '操作を止める';
    document.getElementById('aiBarFill').style.width =
      Math.round((op.busy || op.stage === 'done' ? (op.progress || 0) : 0) * 100) + '%';
    const stage = document.getElementById('aiStage');
    stage.textContent = op.busy ? (OP_STAGE_LABEL[op.stage] || op.stage || '') : '';
    document.getElementById('aiMentions').innerHTML = '';
    renderOpChat(op);
  }

  // 結果の英文（SceneOperator の outcome）を日本語の一言に。
  function opOutcomeText(o) {
    if (!o) return '';
    if (o === 'done') return '実行しました';
    if (o === 'stopped') return 'シミュレートが止まったので中断しました';
    if (o === 'cancelled') return 'キャンセルしました';
    if (o.startsWith('failed: ')) return '失敗: ' + o.slice(8);
    return o;
  }

  function renderOpChat(op) {
    const list = op.history || [];
    const limit = op.historyLimit || 0;
    if (opPending && !op.busy) {
      if (aiHistSig(list) !== opPending.last) opPending = null;
      else if ((op.seq || 0) === opPending.seq && Date.now() - opPending.at > 5000) opPending = null;
    }
    const key = JSON.stringify(['op', list, limit, opPending, op.busy, op.stage, op.seq]);
    if (key === aiChatKey) return;
    aiChatKey = key;
    document.getElementById('aiHistClear').disabled = list.length === 0;
    const chat = document.getElementById('aiChat');
    const atBottom = chat.scrollHeight - chat.scrollTop - chat.clientHeight < 40;
    const openLog = !!chat.querySelector('details[open]');
    chat.innerHTML = '';
    if (!list.length && !opPending && !op.busy) {
      const w = document.createElement('div');
      w.className = 'aiWelcome';
      w.innerHTML =
        'シミュレート中の AI です。走っているシミュレーションを操作します: ' +
        '<b>制御盤のパラメータ</b>・<b>運転</b>（車両があるとき）・<b>メッセージ</b>' +
        '（イベントの「メッセージを受けたら」へ）・<b>UI のボタン</b>・一時停止 / 再開 / ' +
        '最初から / 時間の速さ。今の計測値についての質問にも答えます。<br>' +
        '<b>シーン（物・ジョイント・ライトなど）は変えられません</b>。変えるときは' +
        'エディタへ戻って、エディタの AI に頼んでください。<br>' +
        '例: 「アクセルを全開にして 5 秒走ってから止まって」「スローにして」「今の速度は？」';
      chat.appendChild(w);
    }
    const userMsg = (text, when, old) => {
      const d = aiMsg('user' + (old ? ' old' : ''));
      const tag = document.createElement('span');
      tag.className = 'tag';
      tag.textContent = '操作';
      d.append(tag, text || '');
      if (when) d.append(aiMeta(when));
      return d;
    };
    list.forEach((e, i) => {
      const old = limit <= 0 || i < list.length - limit;
      const isLast = i === list.length - 1;
      chat.appendChild(userMsg(e.request, e.time, old));
      const failed = e.outcome !== 'done';
      const b = aiMsg('bot' + (failed ? ' fail' : '') + (old ? ' old' : ''),
                      '🎮 ' + (e.reply || opOutcomeText(e.outcome)));
      if (e.reply) b.append(aiMeta(opOutcomeText(e.outcome)));
      if (e.actions && e.actions.length) b.appendChild(aiChangesList(e.actions));
      if (isLast && !opPending && !op.busy && (op.log || []).length) {
        b.appendChild(aiLogDetails(op, openLog));
      }
      chat.appendChild(b);
    });
    if (opPending || op.busy) {
      if (opPending) chat.appendChild(userMsg(opPending.prompt, '', false));
      const b = aiMsg('bot live');
      if (op.busy) {
        const s = document.createElement('span');
        s.className = 'aiDots';
        s.textContent = '🎮 ' + (OP_STAGE_LABEL[op.stage] || op.stage || '');
        b.appendChild(s);
        const lines = op.log || [];
        if (lines.length) b.append(aiMeta(lines[lines.length - 1]));
      } else {
        // 送った後にまだ走り出していない間は、前の依頼の一言を出さない。
        const started = opPending && (op.seq || 0) !== opPending.seq;
        b.append('🎮 ' + ((started && op.message) || '受け付け待ち…'));
      }
      if ((op.log || []).length) b.appendChild(aiLogDetails(op, openLog));
      chat.appendChild(b);
    }
    if (atBottom || opPending || op.busy) chat.scrollTop = chat.scrollHeight;
  }

  // ---- 会話（これまでの流れ）--------------------------------------------------
  // サーバー（src/autogen/SceneHistory）がシーンごとに記録する「AI の依頼と結果」と
  // 「その間にユーザーが手で変えた所」。次の依頼で直近 historyLimit 件が LLM に渡る
  // （それより古いぶんは薄く出す）。中身が変わったときだけ組み直し、下端を見て
  // いたときだけ下へ送る（上を読み返している最中に飛ばさない）。
  let aiChatKey = '';

  // サーバーの結果の英文（SceneHistory の outcome）を日本語の一言に。
  function aiOutcomeText(o) {
    if (!o) return '';
    if (o.startsWith('cancelled')) return 'キャンセルしました（何も適用していません）';
    if (o.startsWith('failed')) return '失敗しました（何も適用していません）';
    let t = 'シーンに適用しました';
    const r = /revised (\d+)x/.exec(o);
    if (r) t += '（画面を見て ' + r[1] + ' 回直しました）';
    if (o.includes('unknown')) t += '（変わった所は不明）';
    return t;
  }

  function aiChangesList(changes) {
    const ul = document.createElement('ul');
    changes.slice(0, 12).forEach((c) => {
      const it = document.createElement('li');
      it.textContent = c;
      ul.appendChild(it);
    });
    if (changes.length > 12) {
      const it = document.createElement('li');
      it.textContent = '... ほか ' + (changes.length - 12) + ' 件';
      ul.appendChild(it);
    }
    return ul;
  }

  function aiMsg(cls, text) {
    const d = document.createElement('div');
    d.className = 'aiMsg ' + cls;
    if (text) d.append(text);
    return d;
  }
  function aiMeta(text) {
    const s = document.createElement('span');
    s.className = 'meta';
    s.textContent = text;
    return s;
  }
  function aiUserMsg(mode, prompt, when, old) {
    const d = aiMsg('user' + (old ? ' old' : ''));
    const tag = document.createElement('span');
    tag.className = 'tag';
    tag.textContent = AI_MODE_LABEL[mode] || mode || 'AI';
    d.append(tag, prompt || '');
    if (when) d.append(aiMeta(when));
    return d;
  }
  function aiLogDetails(ai, open) {
    const det = document.createElement('details');
    if (open) det.open = true;
    const sum = document.createElement('summary');
    sum.textContent = '詳細ログ（' + (ai.log || []).length + ' 行）';
    const pre = document.createElement('pre');
    pre.className = 'aiLog';
    pre.textContent = (ai.log || []).join('\n');
    det.append(sum, pre);
    det.addEventListener('toggle', () => { if (det.open) pre.scrollTop = pre.scrollHeight; });
    return det;
  }

  function renderAiChat(ai) {
    const list = ai.history || [];
    const limit = ai.historyLimit || 0;
    // 載ったら（最後の項目が変わったら）送ったぶんの吹き出しは記録のほうに任せる。
    if (aiPending && !ai.busy && aiHistSig(list) !== aiPending.last) aiPending = null;
    const key = JSON.stringify([list, limit, aiPending, ai.busy, ai.stage,
                                Math.round((ai.progress || 0) * 20), ai.seq, ai.message,
                                // 仮の箱を入れ替えた・消したら、案内のボタンも変える。
                                list.map((e) => (e.rocky || []).map((r) => aiRockyWant(r).boxes))]);
    if (key === aiChatKey) return;
    aiChatKey = key;
    document.getElementById('aiHistClear').disabled = list.length === 0;
    const chat = document.getElementById('aiChat');
    const atBottom = chat.scrollHeight - chat.scrollTop - chat.clientHeight < 40;
    // 開いている詳細ログは描き直しても開いたままにする。
    const openLog = !!chat.querySelector('details[open]');
    chat.innerHTML = '';

    if (!list.length && !aiPending && !ai.busy) {
      const w = document.createElement('div');
      w.className = 'aiWelcome';
      w.innerHTML =
        '作りたいシーンを日本語で書いて送ってください。<br>' +
        '<b>新規</b> = 今のシーンを置き換えて作る、<b>編集</b> = 今のシーンを直す、' +
        '<b>追加</b> = 今のシーンに足す。<br>' +
        '編集・追加では <b>@名前</b> でシーンの物を名指しでき、選択中の物は「これ」で通じます' +
        '（オブジェクトの右クリック「🤖 AI の依頼で名指し」でも入ります）。<br>' +
        '結果は今のシーンへ反映されます（ファイルには書きません。残すなら 💾 保存）。' +
        'やり取りはシーンごとに記録され、次の依頼で LLM に渡ります。<br>' +
        '<b>3D モデルや部品</b>は Charon Rocky で作ります。形が要る物は仮の箱で置き、' +
        'Rocky で作る物としてお知らせします。';
      chat.appendChild(w);
    }

    list.forEach((e, i) => {
      const old = limit <= 0 || i < list.length - limit;
      const isLast = i === list.length - 1;
      if (e.source === 'user') {
        const d = aiMsg('note' + (old ? ' old' : ''), '✋ 手で変更');
        if (e.time) d.append(aiMeta(e.time));
        if (e.changes && e.changes.length) d.appendChild(aiChangesList(e.changes));
        chat.appendChild(d);
        return;
      }
      chat.appendChild(aiUserMsg(e.mode, e.request, e.time, old));
      const failed = /^(failed|cancelled)/.test(e.outcome || '');
      const b = aiMsg('bot' + (failed ? ' fail' : '') + (old ? ' old' : ''),
                      '🤖 ' + aiOutcomeText(e.outcome));
      // 最後の 1 件はサーバーの一言（物体の数・失敗の理由）とログも付ける。
      if (isLast && !aiPending && !ai.busy && ai.message) b.append(aiMeta(ai.message));
      if (e.changes && e.changes.length) b.appendChild(aiChangesList(e.changes));
      if (e.rocky && e.rocky.length) b.appendChild(aiRockyCard(e.rocky));
      if (isLast && !aiPending && !ai.busy && (ai.log || []).length) {
        b.appendChild(aiLogDetails(ai, openLog));
      }
      chat.appendChild(b);
    });

    if (aiPending || ai.busy) {
      if (aiPending) chat.appendChild(aiUserMsg(aiPending.mode, aiPending.prompt, '', false));
      const b = aiMsg('bot live');
      if (ai.busy) {
        const s = document.createElement('span');
        s.className = 'aiDots';
        s.textContent = '🤖 ' + (AI_STAGE_LABEL[ai.stage] || ai.stage) + ' ' +
                        Math.round((ai.progress || 0) * 100) + '%';
        b.appendChild(s);
        const lines = ai.log || [];
        if (lines.length) b.append(aiMeta(lines[lines.length - 1]));
      } else {
        // 生成が始まらなかった（断られた）か、終わったがまだ記録に載っていない。
        b.append('🤖 ' + (ai.message || '受け付け待ち…'));
      }
      if ((ai.log || []).length) b.appendChild(aiLogDetails(ai, openLog));
      chat.appendChild(b);
    }
    if (atBottom || aiPending || ai.busy) chat.scrollTop = chat.scrollHeight;
  }
  async function aiHistoryClear(ev) {
    if (ev) { ev.preventDefault(); ev.stopPropagation(); }
    const what = aiSim() ? 'シミュレートの AI の会話' : 'AI の会話（これまでの流れ）';
    if (!(await uiConfirm('このシーンの' + what + 'を消します。LLM にも渡さなくなります。よろしいですか？',
                          { title: '会話を消す', ok: '消す', danger: true }))) return;
    if (aiSim()) opPending = null;
    else aiPending = null;
    send('ai.history.clear');
  }

  // ---- 名指し（@名前）と選択中の物 --------------------------------------------
  // LLM は XML の数値だけでは「これ」「左の箱」がどれか分からないので、
  // ユーザーが名前で指せるようにする。サーバーは今のシーンの要約
  // （src/autogen/SceneDigest）に「選択中」「名指し」の印を付けて渡す。

  // @ で指せる名前（サーバーの mentionableNames と同じ顔ぶれ）。名前の無い物は、
  // サーバーが送る前に付ける "body<番号>" で出す（番号 = objects の並び =
  // 削除済みを詰めた番号。既にある名前と重なれば _2 … = nameUnnamedBodies と同じ）。
  function aiObjectNames() {
    const objs = (sceneData && sceneData.objects) || [];
    const taken = new Set(objs.filter((o) => o.name).map((o) => o.name));
    const byIndex = new Map();
    objs.forEach((o, k) => {
      let n = o.name;
      if (!n) {
        const base = 'body' + k;
        n = base;
        for (let i = 2; taken.has(n); ++i) n = base + '_' + i;
        taken.add(n);
      }
      byIndex.set(o.index, { name: n, unnamed: !o.name, shape: o.shape || 'body' });
    });
    return byIndex;
  }
  function aiNameList() {
    const out = [];
    const seen = new Set();
    const add = (name, kind) => {
      if (name && !seen.has(name)) { seen.add(name); out.push({ name: name, kind: kind }); }
    };
    if (!sceneData) return out;
    for (const v of aiObjectNames().values()) {
      add(v.name, v.shape + (v.unnamed ? '（名前なし）' : ''));
    }
    (sceneData.joints || []).forEach((j) => add(j.name, 'joint'));
    (sceneData.lights || []).forEach((l) => add(l.name, 'light'));
    (sceneData.cameras || []).forEach((c, i) => { if (c.active) add('cam' + i, 'camera'); });
    return out;
  }

  // 依頼文の @名前 を拾う（サーバーの resolveMentions と同じ規則: 名前のうち最も
  // 長く一致するもの。日本語の名前の後ろに助詞が続いても切れる。英数字の直後の
  // @ = メールアドレスは名指しではない）。
  const AI_IDENT = /[A-Za-z0-9_]/;
  const AI_PREV = /[A-Za-z0-9_.]/;
  const AI_BREAK = /[\s、。，．「」『』【】（）！？,;!?()[\]{}"'`<>\/\\\u3000]/;
  function aiResolveMentions(text, names) {
    const found = [], unknown = [];
    for (let i = 0; i < text.length; ++i) {
      if (text[i] !== '@') continue;
      if (i > 0 && AI_PREV.test(text[i - 1])) continue;
      const start = i + 1;
      let best = '';
      for (const n of names) {
        if (n.length <= best.length || !text.startsWith(n, start)) continue;
        const end = start + n.length;
        if (end < text.length && AI_IDENT.test(n[n.length - 1]) && AI_IDENT.test(text[end])) {
          continue;  // @box10 に対する box1 は一致と見なさない
        }
        best = n;
      }
      if (best) {
        if (!found.includes(best)) found.push(best);
        i = start + best.length - 1;
        continue;
      }
      let end = start;
      while (end < text.length && !AI_BREAK.test(text[end])) ++end;
      let tok = text.slice(start, end).replace(/[.:-]+$/, '');
      if (tok.length > 20) tok = tok.slice(0, 20) + '…';
      if (tok && !unknown.includes(tok)) unknown.push(tok);
      if (end > start) i = end - 1;
    }
    return { found: found, unknown: unknown };
  }

  // 選択中の物の欄と、名指しの確認の行。
  function renderAiPointing() {
    if (aiSim()) return;  // 名指しはエディタの AI だけ（シミュレートの AI は名前を見ない）
    const mode = aiMode();
    const selLbl = document.getElementById('aiSelLbl');
    const sel = sceneData && sceneData.selected;
    const selName = sel ? (aiObjectNames().get(sel.index) || {}).name : '';
    selLbl.hidden = mode === 'new' || !selName;
    if (selName) document.getElementById('aiSelName').textContent = selName;

    const text = document.getElementById('aiPrompt').value;
    const m = aiResolveMentions(text, aiNameList().map((x) => x.name));
    const out = document.getElementById('aiMentions');
    const esc = (t) => String(t).replace(/[&<>"]/g, (c) =>
      ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[c]);
    if (!m.found.length && !m.unknown.length) {
      out.innerHTML = mode === 'new' ? '' : '@ でシーンの物を名指しできます（候補が出ます）';
      return;
    }
    if (mode === 'new') {
      out.innerHTML = '<span class="bad">「新規」では @ で今のシーンの物を指せません</span>';
      return;
    }
    out.innerHTML = m.found.map((n) => '<span class="ok">✓ @' + esc(n) + '</span>')
      .concat(m.unknown.map((n) => '<span class="bad">✗ @' + esc(n) + '（シーンに無い）</span>'))
      .join(' ');
  }

  // ---- @ の補完 --------------------------------------------------------------
  let aiAcItems = [];
  let aiAcPick = 0;
  let aiAcAt = -1;  // 補完中の @ の位置（-1 = 閉じている）

  // カーソルの直前が「@ + 打ちかけの名前」なら @ の位置を返す。
  function aiAcQueryAt(ta) {
    const text = ta.value;
    const caret = ta.selectionStart;
    if (caret !== ta.selectionEnd) return -1;
    for (let i = caret - 1; i >= 0 && caret - i <= 64; --i) {
      const ch = text[i];
      if (ch === '@') return (i > 0 && AI_PREV.test(text[i - 1])) ? -1 : i;
      if (AI_BREAK.test(ch)) return -1;
    }
    return -1;
  }
  function aiAcClose() {
    aiAcAt = -1;
    aiAcItems = [];
    document.getElementById('aiAc').hidden = true;
  }
  function aiAcUpdate() {
    const ta = document.getElementById('aiPrompt');
    const at = aiAcQueryAt(ta);
    if (at < 0 || !sceneData || aiSim()) { aiAcClose(); return; }
    const q = ta.value.slice(at + 1, ta.selectionStart).toLowerCase();
    const all = aiNameList();
    const head = all.filter((x) => x.name.toLowerCase().startsWith(q));
    const mid = all.filter((x) => !x.name.toLowerCase().startsWith(q) &&
                                  x.name.toLowerCase().includes(q));
    const items = head.concat(mid).slice(0, 40);
    if (!items.length) { aiAcClose(); return; }
    if (at !== aiAcAt) aiAcPick = 0;
    aiAcAt = at;
    aiAcItems = items;
    aiAcPick = Math.min(aiAcPick, items.length - 1);
    const box = document.getElementById('aiAc');
    box.innerHTML = '';
    items.forEach((x, i) => {
      const row = document.createElement('div');
      if (i === aiAcPick) row.className = 'on';
      const n = document.createElement('span');
      n.textContent = '@' + x.name;
      const k = document.createElement('span');
      k.className = 'aiAcKind';
      k.textContent = x.kind;
      row.append(n, k);
      // mousedown で入れる（click だと先に textarea の blur が来て一覧が消える）。
      row.addEventListener('mousedown', (e) => { e.preventDefault(); aiAcAccept(i); });
      box.appendChild(row);
    });
    box.hidden = false;
    const on = box.children[aiAcPick];
    if (on && on.scrollIntoView) on.scrollIntoView({ block: 'nearest' });
  }
  function aiAcAccept(i) {
    const ta = document.getElementById('aiPrompt');
    const x = aiAcItems[i];
    if (!x || aiAcAt < 0) return;
    const before = ta.value.slice(0, aiAcAt + 1);
    const after = ta.value.slice(ta.selectionStart);
    const sep = after.startsWith(' ') ? '' : ' ';
    ta.value = before + x.name + sep + after;
    const caret = before.length + x.name.length + sep.length;
    ta.setSelectionRange(caret, caret);
    aiAcClose();
    renderAiPointing();
    ta.focus();
  }
  // 依頼文の欄に @名前 を入れて開く（オブジェクトの右クリックから）。「新規」なら
  // 名指しが意味を持たないので「編集」に切り替える。
  function aiMentionObject(index) {
    const v = aiObjectNames().get(index);
    if (!v) return;
    if (!aiGenOpen) openAiGen();
    if (aiMode() === 'new') {
      const edit = document.querySelector('input[name="aiMode"][value="edit"]');
      if (edit) edit.checked = true;
    }
    const ta = document.getElementById('aiPrompt');
    const pos = ta.selectionStart === ta.selectionEnd && document.activeElement === ta
      ? ta.selectionStart : ta.value.length;
    const pre = ta.value.slice(0, pos);
    const lead = pre && !/\s$/.test(pre) ? ' ' : '';
    const text = lead + '@' + v.name + ' ';
    ta.value = pre + text + ta.value.slice(pos);
    ta.setSelectionRange(pos + text.length, pos + text.length);
    ta.focus();
    renderAiPointing();
  }

  (function wireAiPrompt() {
    const ta = document.getElementById('aiPrompt');
    if (!ta) return;
    ta.addEventListener('input', () => {
      aiAcUpdate();
      renderAiPointing();
      storeJson(AI_PROMPT_KEY, ta.value);  // 打ちかけは閉じても・読み直しても残す
    });
    ta.addEventListener('click', aiAcUpdate);
    ta.addEventListener('blur', aiAcClose);
    ta.addEventListener('keydown', (e) => {
      // 日本語入力の変換を確定する Enter は送信にしない。
      if (e.isComposing || e.keyCode === 229) return;
      if (aiAcAt >= 0 && aiAcItems.length) {
        if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
          e.preventDefault();
          const n = aiAcItems.length;
          aiAcPick = (aiAcPick + (e.key === 'ArrowDown' ? 1 : n - 1)) % n;
          aiAcUpdate();
          return;
        }
        if ((e.key === 'Enter' && !e.ctrlKey && !e.metaKey && !e.shiftKey) || e.key === 'Tab') {
          e.preventDefault();
          aiAcAccept(aiAcPick);
          return;
        }
        if (e.key === 'Escape') {
          e.preventDefault();  // 一覧だけ閉じる
          aiAcClose();
          return;
        }
      }
      // Enter で送信、Shift+Enter で改行（Ctrl+Enter も送信）。
      if (e.key === 'Enter' && !e.shiftKey && !e.altKey) {
        e.preventDefault();
        aiGenerate();
      }
    });
    // ←→ や Home / End でカーソルが @ の語から出たら閉じる（keyup で位置が決まる）。
    ta.addEventListener('keyup', (e) => {
      if (e.key.startsWith('Arrow') && e.key !== 'ArrowUp' && e.key !== 'ArrowDown') aiAcUpdate();
      if (e.key === 'Home' || e.key === 'End') aiAcUpdate();
    });
    document.querySelectorAll('input[name="aiMode"]').forEach((r) =>
      r.addEventListener('change', () => {
        storeJson(AI_MODE_KEY, aiMode());
        renderAiPointing();
      }));
    // 覚えている値は型を見ない（壊れた値でセレクタを組むと querySelector が投げて、
    // この後ろの初期化が全部止まる）。知っているモードの名前のときだけ使う。
    const mode = loadStoredJson(AI_MODE_KEY);
    const radio = typeof mode === 'string' && /^[a-z]+$/.test(mode) &&
      document.querySelector('input[name="aiMode"][value="' + mode + '"]');
    if (radio) radio.checked = true;

    // 幅のつまみ（左のサイドバーと同じ makeSplitter。右側にあるので向きを逆に）。
    if (typeof makeSplitter === 'function') {
      makeSplitter(document.getElementById('aiResize'), {
        vertical: true, invert: true, varName: '--ai-width', fallback: 340,
        min: 260, max: () => Math.min(720, window.innerWidth - 320)
      });
    }
    // 前回開いていたら開いて始める（プレビュー窓 ?popup=1 と狭い画面では開かない）。
    if (loadStoredJson(AI_OPEN_KEY) === true && !document.body.classList.contains('popup') &&
        window.matchMedia('(min-width: 901px)').matches) {
      setAiOpen(true);
      const saved = loadStoredJson(AI_PROMPT_KEY);
      if (typeof saved === 'string') ta.value = saved;
    }
  })();

  // app.js の pollScene（500ms）が sceneData を更新する。こちらも同じ間隔で
  // 描き直す（閉じている間は右上のボタンの印だけ。pollScene に手を入れずに済む）。
  setInterval(renderAiGen, 500);
