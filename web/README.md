# web/

Static files served by the built-in HTTP server.

At build time this folder is copied to `build/assets/web/`, which is where the
server reads it from at runtime (everything the program loads lives under
`assets/`).

- `index.html` — markup only
- `style.css` — all styles
- `app.js` — all logic (classic script at the end of `<body>`; top-level
  functions must stay global because the inline `onclick=` handlers use them)
- `ui.js` — the UI (Canvas) rows of the hierarchy, the UI tiles of the asset
  panel and the UI nodes of the node editor (loaded right after `app.js` and
  uses its top-level helpers; same classic-script rules)
- `ui-inspector.js` — the Inspector section of the selected Canvas / UI
  element (loaded after `ui.js`)
- `terrain.js` — the terrain section of the Inspector (`secTerrain`, shown
  when a terrain is selected): the `<terrain>` fields and their partial
  updates (loaded after `ui-inspector.js` and uses the top-level helpers of
  `app.js`; same classic-script rules)
- `terrain-rows.js` — shared parts for the indexed rows of the terrain
  section (row building from a field table, filling values, sending one
  changed field, keeping just-sent values from being overwritten by polling)
  (loaded right after `terrain.js` and uses the helpers of `app.js` and
  `terrain.js`; same classic-script rules)
- `terrain-layers.js` — the paint layer rows of the terrain section (field
  table, layer-only row handling) (loaded after `terrain-rows.js` and uses
  the helpers of `app.js`, `terrain.js` and `terrain-rows.js`; same
  classic-script rules)
- `terrain-tools.js` — the one-shot terrain tools (noise generation, undo,
  auto paint, heightmap import / export) (loaded after `terrain-layers.js`
  and uses the helpers of `app.js` and `terrain.js`; same classic-script
  rules)
- `terrain-files.js` — the terrain tiles of the asset panel (rename, context
  menu, new / open / duplicate / delete, list refresh) (loaded after
  `terrain-tools.js` and uses the helpers of `app.js` and `terrain.js`;
  same classic-script rules)
- `terrain-brush.js` — the terrain brush toolbar (`#terrainBar`) and the
  brush pointer input over the video (loaded right after `terrain-files.js`
  and uses the helpers of `app.js` and `terrain.js`; same classic-script rules)
- `terrain-scatter.js` — the scatter prototype rows of the terrain section
  (field table and redraw, placement count) (loaded after
  `terrain-brush.js`, and uses the helpers of `app.js`, `terrain.js` and
  `terrain-rows.js`; same classic-script rules)
- `autogen.js` — the AI assistant sidebar (`#aiSidebar`): scene generation in
  editor mode and the operator AI in simulate mode. Models are not made here;
  it points the user to Charon Rocky (`openRocky` / `rockyState` of `rocky.js`)
- `controlcore.js` — the parts of the controllers UI that do not touch the
  DOM of `index.html` (controller list, parameter input, number formatting).
  Shared by `index.html` and `panel.html`
- `control.js` — the formula text editor (`#fxEd`) and the scope window
  (`#scopeWin`) (needs `controlcore.js`)
- `panel.js` — the control panel (controllers, parameters, meters, charts).
  Draws into a window opened from `index.html`, or into `panel.html` itself
- `audio.js` — the audio source / listener sections and the mute button
- `controlkeys.js`, `pad.js` — keyboard and gamepad state for the
  `onKey` / `onPad` event nodes (`pad.js` also holds
  the HMD button names for `onHand`)
- `xr.js` — XR camera pages: walking keys / gamepad, the camera add menu and
  the XR fields of the camera Inspector
- `tools.js` — the `🧰 ツール` button and its right sidebar (`#toolSidebar`), the
  list of tools. Shares the place with the AI sidebar, so only one is open
- `rocky.js` — the `Charon Rocky：3D設計` tool (opens Charon Rocky, a separate program;
  see `docs/dev/rocky-link.md`)
- `panel.html` + `panel-host.js` — the stand-alone control panel page (the
  only page of the Window mode). `panel-host.js` provides what `app.js`
  provides to `panel.js` on the main page (`sceneData` polling, `send`,
  `setMode`, driving keys)

  Script order at the end of `index.html`: `app.js` → `ui.js` →
  `ui-inspector.js` → `terrain.js` → `terrain-rows.js` → `terrain-layers.js` →
  `terrain-tools.js` → `terrain-files.js` → `terrain-brush.js` →
  `terrain-scatter.js` → `autogen.js` → `controlcore.js` → `control.js` →
  `panel.js` → `audio.js` → `xr.js` → `rocky.js`. `panel.html` loads `panel-host.js` →
  `controlcore.js` → `panel.js`. Statements that run at load time must not
  touch a later file (its `const` / `let` is not defined yet), and a top-level
  `const` / `let` name must not appear in two files.

- `favicon.ico` — browser tab icon. Optional; drop your own file here and
  rebuild so the `webui` copy step picks it up (the whole folder is copied,
  so no CMake edit is needed). The server serves `/favicon.ico` from this
  file; for another format keep serving it under that name or add a
  `<link rel="icon">` to `index.html`.
