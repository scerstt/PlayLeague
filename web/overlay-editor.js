// The layout editor (/overlay/editor): build an OBS source from widgets on a 1920 x 1080 canvas, scene by scene,
// with the after-race and between-races workflow and a theme. The canvas is the real source (/overlay/custom?edit=1)
// in an iframe, fed the layout being edited and the scene to show; boxes and handles are drawn over it here.
// Saved layouts live in the app (/api/layouts); every OBS source showing one updates when it is saved.
// Several widgets can be selected (Shift / Ctrl click, or drag a box on empty canvas) to move, align and distribute
// together; Ctrl+C / Ctrl+V copy widgets between layouts (and editor windows); Export / Import move a layout as a file.
import {$, esc, toast, copy, ask, download, fileName} from '/ui/arx.js';
import {W, H, WIDGETS, STYLE, PRESETS, FONTS, THEME0, sceneList, sceneName, sceneCfg, normalize, loadLayout, widgetDefaults, newId,
  webFonts, webFontOk, gfontList} from '/ui/overlay-kit.js';

const frame = $('#frame'), cv = $('#cv'), ov = $('#ov'), wrap = $('#wrap');
// the demo race paused at a moment that shows each scene (demo.js: up next 0-8 s, staging, countdown 14, GO 18 ...)
const DEMO_AT = {idle: 4, next: 4, staging: 10, countdown: 15.5, go: 18.4, racing: 52, finish: 78, result: 86, bracket: 104};
const clone = o => JSON.parse(JSON.stringify(o));
let L = null, curId = null, saved = '', list = [], scene = 'racing', follow = false, liveScene = '', ltab = 'layers', demoData = true;
let sels = [], undo = [], redo = [], s = 1, settings = {};
const sel = () => (sels.length === 1 ? sels[0] : null);  // the one widget the inspector edits
const selected = () => sels.map(id => W_(id)).filter(Boolean);
function select(ids, add) {
  ids = [].concat(ids || []);
  if (add) { for (const id of ids) sels = sels.includes(id) ? sels.filter(x => x !== id) : [...sels, id]; }
  else sels = ids;
}

// ---------------------------------------------------------------- loading, saving
async function refreshList() {
  try { list = await (await fetch('/api/layouts', {cache: 'no-store'})).json(); } catch { list = []; }
  drawPick();
}
async function refreshSettings() { try { settings = await (await fetch('/api/settings', {cache: 'no-store'})).json(); } catch { settings = {}; } }
function drawPick() {
  $('#pick').innerHTML = `<optgroup label="Your layouts">${list.map(x => `<option value="${esc(x.id)}">${esc(x.name || x.id)}</option>`).join('') || '<option disabled>(none saved yet)</option>'}</optgroup>
    <optgroup label="Start from a preset">${PRESETS.map(p => `<option value="${p.id}">${esc(p.name)}</option>`).join('')}</optgroup>`;
  $('#pick').value = curId || L?.base || '';
}
function use(x, id) {  // a layout into the editor; id: its saved id (null: a new, unsaved one)
  L = normalize(x);
  curId = id;
  saved = curId ? JSON.stringify(L) : '';
  undo = []; redo = [];
  sels = [];
  drawAll();
  send();
}
async function open(id) {
  const x = await loadLayout(id);
  if (!x) { toast('Could not open that layout'); return; }
  if (x.preset) { x.name = `${x.name} (my copy)`; delete x.preset; x.base = id; }
  try { localStorage.setItem('lk.last', id); } catch { /* private window */ }
  use(x, id.startsWith('preset-') ? null : id);
}
const dirty = () => JSON.stringify(L) !== saved;
const unsavedWork = () => dirty() && (curId || L.widgets.length);
const slug = n => (String(n).toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-|-$/g, '').slice(0, 30) || 'layout') + '-' + Math.random().toString(36).slice(2, 6);
async function save(asNew) {
  if (!L.name?.trim()) { toast('Give the layout a name first'); $('#name').focus(); return; }
  let id = curId;
  if (!id || asNew) {
    if (asNew) {
      const n = await askText('Name of the new layout', `${L.name} copy`);
      if (!n) return;
      L.name = n;
    }
    id = slug(L.name);
  }
  const {name, ...rest} = L;
  const body = JSON.stringify({name, updated: new Date().toISOString(), ...rest, id});
  const r = await fetch(`/api/layouts/${id}`, {method: 'POST', body});
  if (!r.ok) { toast('Could not save: ' + ((await r.json().catch(() => ({}))).error || r.status)); return; }
  curId = id; L.id = id;
  saved = JSON.stringify(L);
  try { localStorage.setItem('lk.last', id); } catch { /* private window */ }
  toast('Saved: every OBS source showing this layout has updated');
  await refreshList();
  drawTop();
  if (ltab === 'flow') drawLeft();
}
async function del() {
  if (!curId) { toast('This layout isn\'t saved yet'); return; }
  if (!await ask({title: `Delete "${esc(L.name)}"?`, text: 'OBS sources using it will show a "No layout" message until you point them at another one. This can\'t be undone.', ok: 'Delete', danger: true})) return;
  await fetch(`/api/layouts/${curId}/delete`, {method: 'POST'});
  if (settings.obs_layout === curId) await setDriver(false);
  toast('Layout deleted');
  curId = null; saved = '';
  await refreshList();
  open(list[0]?.id || 'preset-grid');
}
// ---- a layout as a file (to keep, or to give another club)
function exportFile() {
  const {name, ...rest} = L;
  download(`${fileName(name || 'layout')}.playlayout.json`, JSON.stringify({name, exported: new Date().toISOString(), app: 'Play League', ...rest}, null, 1), 'application/json');
  toast('Layout exported (images and all)');
}
async function importFile(file) {
  if (!file) return;
  if (unsavedWork() && !await ask({title: 'Open the file without saving this one?', text: `Your changes to "${esc(L.name)}" will be lost.`, ok: 'Open the file'})) return;
  try {
    const x = JSON.parse(await file.text());
    if (!x || !Array.isArray(x.widgets)) throw new Error('not a layout');
    delete x.id; delete x.preset; delete x.exported; delete x.app;
    x.name = x.name || file.name.replace(/\..*$/, '');
    use(x, null);
    toast(`Opened "${x.name}": Save to keep it here`);
  } catch { toast('That file isn\'t a Play League layout'); }
}

// a name typed in the page (the app window can block prompt()); resolves the text, or null on Cancel / Esc
function askText(title, value = '', placeholder = '') {
  return new Promise(resolve => {
    const bg = document.createElement('div');
    bg.className = 'ask-bg';
    bg.innerHTML = `<div class="ask" role="dialog" aria-modal="true"><h3>${esc(title)}</h3>
      <p><input class="input" style="width:100%" value="${esc(value)}" placeholder="${esc(placeholder)}"></p>
      <div class="row" style="justify-content:flex-end"><button class="btn btn-ghost" data-a="no">Cancel</button><button class="btn btn-primary" data-a="yes">OK</button></div></div>`;
    const inp = bg.querySelector('input');
    const done = v => { bg.remove(); resolve(v); };
    bg.addEventListener('click', e => { if (e.target === bg) done(null); const a = e.target.closest('[data-a]'); if (a) done(a.dataset.a === 'yes' ? inp.value.trim() || null : null); });
    inp.addEventListener('keydown', e => { e.stopPropagation(); if (e.key === 'Enter') done(inp.value.trim() || null); if (e.key === 'Escape') done(null); });
    document.body.append(bg);
    inp.focus();
    inp.select();
  });
}

// ---------------------------------------------------------------- edits and history
function commit(fn, merge) {  // change the layout; merge: part of one gesture (a drag, typing) -> one undo step
  const before = JSON.stringify(L);
  fn();
  if (JSON.stringify(L) === before) return;
  if (!merge || !undo.length || undo.at(-1).k !== merge) undo.push({k: merge || null, v: before});
  if (undo.length > 200) undo.shift();
  redo = [];
  send();
  drawTop();
}
function history(back) {
  const from = back ? undo : redo, to = back ? redo : undo;
  if (!from.length) return;
  to.push({k: null, v: JSON.stringify(L)});
  L = JSON.parse(from.pop().v);
  sels = sels.filter(id => W_(id));
  send();
  drawAll();
}
let sendQ = false;
function send() {  // the layout (and scene) to the preview, once per frame
  if (sendQ) return;
  sendQ = true;
  requestAnimationFrame(() => {
    sendQ = false;
    frame.contentWindow?.postMessage({lk: 'layout', layout: L}, location.origin);
    frame.contentWindow?.postMessage({lk: 'scene', scene: follow ? null : scene, demoAt: follow || !demoData ? null : DEMO_AT[scene] ?? 52}, location.origin);
    drawOverlay();
  });
}
addEventListener('message', e => {
  if (e.origin !== location.origin || !e.data?.lk) return;
  if (e.data.lk === 'hello') send();
  if (e.data.lk === 'scene') { liveScene = e.data.scene; if (follow) { drawScenes(); drawOverlay(); drawLeft(); } }
});
const W_ = id => L.widgets.find(w => w.id === id);
const shownScene = () => (follow ? liveScene : scene);

// ---------------------------------------------------------------- the top bar, the scene bar
function drawTop() {
  $('#name').value = L.name || '';
  const d = dirty();
  $('#state').textContent = !curId ? 'Not saved yet' : d ? 'Unsaved changes' : 'Saved';
  $('#state').classList.toggle('dirty', !curId || d);
  $('#save').disabled = !!curId && !d;
  $('#del').disabled = !curId;
  $('#undo').disabled = !undo.length; $('#redo').disabled = !redo.length;
  $('#url').textContent = curId ? `${location.origin}/overlay/custom?layout=${curId}` : 'Save to get the OBS address';
  $('#copy').disabled = !curId;
  $('#pick').value = curId || L.base || '';
}
function drawScenes() {
  const cur = shownScene();
  $('#scenes').innerHTML = sceneList(L).map(x => `<button class="chip${x.key === cur ? ' on' : ''}${follow && x.key === liveScene ? ' now' : ''}" data-scene="${x.key}" title="${esc(x.what)}">${esc(x.name)}</button>`).join('')
    + `<span class="sep"></span><button class="chip follow${follow ? ' on' : ''}" id="follow" title="Play the demo race and let the workflow pick the scenes, as OBS will">${follow ? '■ Stop' : '▶ Run the race'}</button>
      <button class="chip${demoData ? '' : ' on'}" id="live" title="Show the real race data instead of the demo race">${demoData ? 'Demo data' : 'Live data'}</button>`;
}
$('#scenes').addEventListener('click', e => {
  const b = e.target.closest('[data-scene]');
  if (b) { follow = false; scene = b.dataset.scene; drawAll(); send(); return; }
  if (e.target.closest('#follow')) { follow = !follow; drawAll(); send(); return; }
  if (e.target.closest('#live')) { demoData = !demoData; loadFrame(); drawScenes(); }
});
function loadFrame() { frame.src = `/overlay/custom?edit=1${demoData ? '&demo=1' : ''}`; }

// ---------------------------------------------------------------- the canvas: boxes, selection, drag, resize, snapping
function fitCanvas() {
  const r = wrap.getBoundingClientRect(), pad = 28;
  s = Math.max(.1, Math.min((r.width - pad * 2) / W, (r.height - pad * 2) / H));
  const x = (r.width - W * s) / 2, y = (r.height - H * s) / 2;
  cv.style.transform = `translate(${x}px, ${y}px) scale(${s})`;
  cv.style.setProperty('--s', s);
}
new ResizeObserver(fitCanvas).observe(wrap);
function drawOverlay() {
  const sc = shownScene(), one = sels.length === 1;
  const boxes = L.widgets.map((w, z) => {
    const inScene = w.scenes.includes(sc), on = sels.includes(w.id);
    if (!inScene && !on) return '';
    return `<div class="ob${on ? ' sel' : ''}${on && one ? ' one' : ''}${inScene ? '' : ' ghost'}" data-id="${w.id}" style="left:${w.x}px;top:${w.y}px;width:${w.w}px;height:${w.h}px;z-index:${z + 1}">
      <span class="tag">${esc(w.name)}${inScene ? '' : ' (not in this scene)'}</span>${['nw', 'n', 'ne', 'e', 'se', 's', 'sw', 'w'].map(d => `<i class="hd" data-d="${d}"></i>`).join('')}</div>`;
  }).join('');
  const m = drag?.d === 'box' && drag.r ? `<div class="marq" style="left:${drag.r.x}px;top:${drag.r.y}px;width:${drag.r.w}px;height:${drag.r.h}px"></div>` : '';
  ov.innerHTML = boxes + m + guides.map(g => `<div class="guide ${g.v ? 'v' : 'h'}" style="${g.v ? `left:${g.at}px` : `top:${g.at}px`}"></div>`).join('');
  const w = W_(sel()), b = bounds(selected());
  $('#info').textContent = w ? `${w.name} · ${Math.round(w.x)}, ${Math.round(w.y)} · ${Math.round(w.w)} × ${Math.round(w.h)}`
    : sels.length ? `${sels.length} widgets · ${Math.round(b.x)}, ${Math.round(b.y)} · ${Math.round(b.w)} × ${Math.round(b.h)}` : `${sceneName(L, sc)} · 1920 × 1080`;
}
function bounds(ws) {
  if (!ws.length) return {x: 0, y: 0, w: 0, h: 0};
  const x = Math.min(...ws.map(w => w.x)), y = Math.min(...ws.map(w => w.y));
  return {x, y, w: Math.max(...ws.map(w => w.x + w.w)) - x, h: Math.max(...ws.map(w => w.y + w.h)) - y};
}
let guides = [], drag = null;
const SNAP = 8;
function snapLines(skip) {  // the stage's edges and centre, and every other widget in this scene
  const sc = shownScene(), xs = [0, W / 2, W], ys = [0, H / 2, H];
  for (const w of L.widgets) if (!skip.includes(w.id) && w.scenes.includes(sc)) { xs.push(w.x, w.x + w.w / 2, w.x + w.w); ys.push(w.y, w.y + w.h / 2, w.y + w.h); }
  return {xs, ys};
}
function snap(vals, lines, tol) {  // the smallest move that lands one of vals on a line
  let best = null;
  for (const v of vals) for (const l of lines) { const d = l - v; if (Math.abs(d) <= tol && (!best || Math.abs(d) < Math.abs(best.d))) best = {d, at: l}; }
  return best;
}
const stagePt = e => { const r = cv.getBoundingClientRect(); return {x: (e.clientX - r.left) / s, y: (e.clientY - r.top) / s}; };
ov.addEventListener('pointerdown', e => {
  const ob = e.target.closest('.ob'), multi = e.shiftKey || e.ctrlKey || e.metaKey;
  e.preventDefault();
  ov.setPointerCapture(e.pointerId);
  if (!ob) {  // empty canvas: a selection box
    if (!multi) sels = [];
    drag = {d: 'box', p0: stagePt(e), base: [...sels], moved: false};
    drawAll();
    return;
  }
  const id = ob.dataset.id;
  if (multi) { select(id, true); drawAll(); if (!sels.includes(id)) return; }
  else if (!sels.includes(id)) select(id);
  const hd = e.target.closest('.hd');
  const ids = hd ? [id] : [...sels];
  drag = {ids, d: hd?.dataset.d || 'move', x0: e.clientX, y0: e.clientY, bs: ids.map(i => { const w = W_(i); return {id: i, x: w.x, y: w.y, w: w.w, h: w.h}; }),
    key: 'drag' + Date.now(), lines: snapLines(ids), moved: false};
  drag.b = drag.d === 'move' ? bounds(drag.bs) : {...drag.bs[0]};
  drawAll();
});
ov.addEventListener('pointermove', e => {
  if (!drag) return;
  if (drag.d === 'box') {
    const p = stagePt(e), a = drag.p0;
    if (!drag.moved && Math.hypot(p.x - a.x, p.y - a.y) * s < 4) return;
    drag.moved = true;
    const r = drag.r = {x: Math.min(a.x, p.x), y: Math.min(a.y, p.y), w: Math.abs(p.x - a.x), h: Math.abs(p.y - a.y)};
    const sc = shownScene(), hit = L.widgets.filter(w => w.scenes.includes(sc) && w.x < r.x + r.w && w.x + w.w > r.x && w.y < r.y + r.h && w.y + w.h > r.y).map(w => w.id);
    sels = [...new Set([...drag.base, ...hit])];
    drawOverlay();
    return;
  }
  const dx = (e.clientX - drag.x0) / s, dy = (e.clientY - drag.y0) / s;
  if (!drag.moved && Math.hypot(dx, dy) * s < 3) return;
  drag.moved = true;
  const b = {...drag.b}, d = drag.d, tol = SNAP / s, free = e.altKey;
  guides = [];
  if (d === 'move') {
    b.x += dx; b.y += dy;
    if (!free) {
      const sx = snap([b.x, b.x + b.w / 2, b.x + b.w], drag.lines.xs, tol), sy = snap([b.y, b.y + b.h / 2, b.y + b.h], drag.lines.ys, tol);
      if (sx) { b.x += sx.d; guides.push({v: true, at: sx.at}); }
      if (sy) { b.y += sy.d; guides.push({v: false, at: sy.at}); }
    }
    const mx = b.x - drag.b.x, my = b.y - drag.b.y;
    commit(() => { for (const o of drag.bs) Object.assign(W_(o.id), {x: Math.round(o.x + mx), y: Math.round(o.y + my)}); }, drag.key);
  } else {
    let {x, y, w, h} = b;
    if (d.includes('e')) w = Math.max(10, b.w + dx);
    if (d.includes('s')) h = Math.max(10, b.h + dy);
    if (d.includes('w')) { w = Math.max(10, b.w - dx); x = b.x + b.w - w; }
    if (d.includes('n')) { h = Math.max(10, b.h - dy); y = b.y + b.h - h; }
    if (e.shiftKey && d.length === 2) {  // keep the shape
      const k = b.w / b.h;
      if (w / h > k) w = h * k; else h = w / k;
      if (d.includes('w')) x = b.x + b.w - w;
      if (d.includes('n')) y = b.y + b.h - h;
    }
    if (!free) {
      if (d.includes('e')) { const q = snap([x + w], drag.lines.xs, tol); if (q) { w += q.d; guides.push({v: true, at: q.at}); } }
      if (d.includes('w')) { const q = snap([x], drag.lines.xs, tol); if (q) { x += q.d; w -= q.d; guides.push({v: true, at: q.at}); } }
      if (d.includes('s')) { const q = snap([y + h], drag.lines.ys, tol); if (q) { h += q.d; guides.push({v: false, at: q.at}); } }
      if (d.includes('n')) { const q = snap([y], drag.lines.ys, tol); if (q) { y += q.d; h -= q.d; guides.push({v: false, at: q.at}); } }
    }
    commit(() => Object.assign(W_(drag.ids[0]), {x: Math.round(x), y: Math.round(y), w: Math.round(w), h: Math.round(h)}), drag.key);
  }
  drawInspPos();
});
ov.addEventListener('pointerup', () => {
  const box = drag?.d === 'box';
  drag = null; guides = [];
  if (box) drawAll(); else drawOverlay();
});

// ---------------------------------------------------------------- keys
addEventListener('keydown', e => {
  const typing = /^(INPUT|TEXTAREA|SELECT)$/.test(document.activeElement?.tagName);
  const k = e.key.toLowerCase(), mod = e.ctrlKey || e.metaKey;
  if (mod && k === 's') { e.preventDefault(); save(false); return; }
  if (typing || document.querySelector('.ask-bg')) return;
  if (mod && k === 'z') { e.preventDefault(); history(!e.shiftKey); return; }
  if (mod && k === 'y') { e.preventDefault(); history(false); return; }
  if (mod && k === 'v') { e.preventDefault(); paste(); return; }
  if (mod && k === 'a') { e.preventDefault(); const sc = shownScene(); sels = L.widgets.filter(w => w.scenes.includes(sc)).map(w => w.id); drawAll(); return; }
  const ws = selected();
  if (!ws.length) return;
  if (mod && k === 'c') { e.preventDefault(); copyWidgets(ws); return; }
  if (mod && k === 'x') { e.preventDefault(); copyWidgets(ws); remove(ws); return; }
  if (mod && k === 'd') { e.preventDefault(); duplicate(ws); return; }
  if (k === 'delete' || k === 'backspace') { e.preventDefault(); remove(ws); return; }
  if (k === 'escape') { sels = []; drawAll(); return; }
  const step = e.shiftKey ? 10 : 1, mv = {arrowleft: [-step, 0], arrowright: [step, 0], arrowup: [0, -step], arrowdown: [0, step]}[k];
  if (mv) { e.preventDefault(); commit(() => { for (const w of ws) { w.x += mv[0]; w.y += mv[1]; } }, 'nudge' + sels.join()); drawInspPos(); }
});
addEventListener('beforeunload', e => { if (unsavedWork()) { e.preventDefault(); e.returnValue = ''; } });

// ---------------------------------------------------------------- widget actions
const DEFAULT_SCENES = {video: 'all', header: 'all', text: 'all', image: 'all', box: 'all', rotator: 'all', upnext: ['next', 'staging'], countdown: ['countdown', 'go'],
  tower: ['racing'], result: ['result'], bracket: ['bracket']};
function add(type) {
  const d = WIDGETS[type], {props, style} = widgetDefaults(type), [w, h] = d.size;
  const scenes = DEFAULT_SCENES[type] === 'all' ? sceneList(L).map(x => x.key) : [...(DEFAULT_SCENES[type] || [])];
  const sc = shownScene() || scene;
  if (!scenes.includes(sc)) scenes.push(sc);
  const n = L.widgets.filter(x => x.type === type).length;
  const wd = {id: newId(), type, name: d.name + (n ? ` ${n + 1}` : ''), x: Math.round((W - w) / 2), y: Math.round((H - h) / 2), w, h, scenes, props, style};
  commit(() => L.widgets.push(wd));
  select(wd.id);
  ltab = 'layers';
  drawAll();
}
// new copies of widgets on this layout (scenes it doesn't have dropped; always in the scene on screen)
function place(ws, dx = 20, dy = 20) {
  const keys = sceneList(L).map(x => x.key), sc = shownScene() || scene;
  const out = ws.map(w => {
    const scenes = w.scenes.filter(k => keys.includes(k));
    if (!scenes.includes(sc)) scenes.push(sc);
    return {...clone(w), id: newId(), x: w.x + dx, y: w.y + dy, scenes};
  });
  commit(() => L.widgets.push(...out));
  select(out.map(w => w.id));
  drawAll();
}
function duplicate(ws) { place(ws.map(w => ({...w, name: w.name + ' copy'}))); }
const CLIP = 'lk.clip';
function copyWidgets(ws) {
  try { localStorage.setItem(CLIP, JSON.stringify({widgets: ws, from: curId || L.name})); } catch { toast('Could not copy (the browser storage is full or off)'); return; }
  toast(`${ws.length === 1 ? `"${ws[0].name}"` : `${ws.length} widgets`} copied: Ctrl+V pastes here or into another layout`);
}
function paste() {
  let c = null;
  try { c = JSON.parse(localStorage.getItem(CLIP) || 'null'); } catch { /* nothing */ }
  if (!c?.widgets?.length) { toast('Nothing copied yet: select widgets and press Ctrl+C'); return; }
  const ws = c.widgets.filter(w => WIDGETS[w.type]);
  const same = ws.some(w => L.widgets.some(x => x.x === w.x && x.y === w.y));  // pasting where they already are: offset
  place(ws, same ? 20 : 0, same ? 20 : 0);
}
function remove(ws) {
  const ids = ws.map(w => w.id);
  commit(() => { L.widgets = L.widgets.filter(w => !ids.includes(w.id)); });
  sels = [];
  drawAll();
}
function zmove(w, to) {  // 'up' 'down' 'top' 'bottom' (the list is drawn top-most first)
  commit(() => {
    const a = L.widgets, i = a.indexOf(w);
    a.splice(i, 1);
    const j = to === 'top' ? a.length : to === 'bottom' ? 0 : to === 'up' ? Math.min(a.length, i + 1) : Math.max(0, i - 1);
    a.splice(j, 0, w);
  });
  drawAll();
}
// line up: several widgets against each other (their box), one against the canvas
function align(how) {
  const ws = selected();
  if (!ws.length) return;
  const b = ws.length > 1 ? bounds(ws) : {x: 0, y: 0, w: W, h: H};
  commit(() => {
    for (const w of ws) {
      if (how === 'l') w.x = b.x;
      if (how === 'c') w.x = Math.round(b.x + (b.w - w.w) / 2);
      if (how === 'r') w.x = b.x + b.w - w.w;
      if (how === 't') w.y = b.y;
      if (how === 'm') w.y = Math.round(b.y + (b.h - w.h) / 2);
      if (how === 'b') w.y = b.y + b.h - w.h;
    }
  });
  drawInspPos();
}
function distribute(axis) {  // equal gaps between them, the outer two staying put
  const ws = selected();
  if (ws.length < 3) return;
  const X = axis === 'h', p = X ? 'x' : 'y', z = X ? 'w' : 'h';
  const o = ws.slice().sort((a, b) => a[p] - b[p]);
  const span = o.at(-1)[p] + o.at(-1)[z] - o[0][p], used = o.reduce((a, w) => a + w[z], 0), gap = (span - used) / (o.length - 1);
  commit(() => { let at = o[0][p]; for (const w of o) { w[p] = Math.round(at); at += w[z] + gap; } });
  drawInspPos();
}
function matchSize(k) {  // the selection's width / height made the same as the first one picked
  const ws = selected();
  if (ws.length < 2) return;
  commit(() => { for (const w of ws.slice(1)) w[k] = ws[0][k]; });
  drawInspPos();
}

// ---------------------------------------------------------------- the left panel
function drawLeft() {
  for (const b of $('#ltabs').children) b.classList.toggle('on', b.dataset.t === ltab);
  const p = $('#lpane');
  if (ltab === 'layers') p.innerHTML = paneLayers();
  if (ltab === 'add') p.innerHTML = `<div class="pane"><p class="hint" style="margin:0">Click a widget to add it to the middle of the canvas, then drag it into place. It shows in the scene you are on (and where it usually belongs); change that in its settings.</p>
    <div class="addw">${Object.entries(WIDGETS).map(([k, d]) => `<button data-add="${k}"><b>${esc(d.name)}</b><span>${esc(d.what)}</span></button>`).join('')}</div>
    <button class="btn btn-sm" data-paste>Paste copied widgets (Ctrl+V)</button></div>`;
  if (ltab === 'flow') p.innerHTML = paneFlow();
  if (ltab === 'theme') { p.innerHTML = paneTheme(); fontStatus(); }
}
function paneLayers() {
  const sc = shownScene();
  if (!L.widgets.length) return '<div class="pane"><p class="empty-sel">No widgets yet. Open <b>Add</b> to put some on the canvas.</p></div>';
  return `<div class="pane"><p class="hint" style="margin:0">Top of the list is drawn on top. Dimmed: not in the <b>${esc(sceneName(L, sc))}</b> scene. The eye adds or removes it there. <kbd>Shift</kbd> or <kbd>Ctrl</kbd> click picks several.</p><div>
    ${L.widgets.slice().reverse().map(w => `<div class="layer${sels.includes(w.id) ? ' sel' : ''}${w.scenes.includes(sc) ? '' : ' out'}" data-sel="${w.id}">
      <button data-eye="${w.id}" title="Show in this scene">${w.scenes.includes(sc) ? '◉' : '○'}</button>
      <span class="ln">${esc(w.name)}<br><span class="lt">${esc(WIDGETS[w.type].name)} · ${w.scenes.length} scene${w.scenes.length === 1 ? '' : 's'}</span></span>
      <button data-z="up" data-id="${w.id}" title="Bring forward">▲</button><button data-z="down" data-id="${w.id}" title="Send backward">▼</button></div>`).join('')}</div>
    <p class="hint" style="margin:0">Drag on empty canvas to box-select · <kbd>Ctrl</kbd>+<kbd>A</kbd> all in this scene · <kbd>Ctrl</kbd>+<kbd>C</kbd> / <kbd>V</kbd> copy, paste (also into another layout) · <kbd>Ctrl</kbd>+<kbd>D</kbd> duplicate · <kbd>Del</kbd> delete · arrows nudge (<kbd>Shift</kbd> ×10) · <kbd>Alt</kbd> while dragging: no snapping · <kbd>Shift</kbd> on a corner: keep the shape</p></div>`;
}
const sceneOpts = cur => sceneList(L).map(x => `<option value="${x.key}" ${x.key === cur ? 'selected' : ''}>${esc(x.name)}</option>`).join('');
function stepRow(lst, i, st) {
  return `<div class="step" data-list="${lst}" data-i="${i}">
    <select class="select" data-f="scene">${sceneOpts(st.scene)}</select>
    <input class="input" type="number" min="0" max="600" step="0.5" value="${st.s}" data-f="s" title="Seconds">
    <span class="mv"><button data-act="up" title="Earlier">▲</button><button data-act="down" title="Later">▼</button><button data-act="rm" title="Remove">✕</button></span>
    <div class="opts">${lst === 'after' ? `<label><input type="checkbox" class="check" data-f="hold" ${st.hold ? 'checked' : ''}> waits for the confirmed result</label>` : ''}
      <label><input type="checkbox" class="check" data-f="when" ${st.when === 'bracket' ? 'checked' : ''}> only ${lst === 'after' ? 'after a bracket heat' : 'when a bracket heat is next'}</label></div></div>`;
}
function driverBlock() {
  const drv = settings.obs_layout || '', mine = !!curId && drv === curId, other = drv && !mine ? list.find(x => x.id === drv)?.name || drv : '';
  return `<div class="grp"><b>OBS scenes</b>
    <label class="row tight"><input type="checkbox" class="switch" data-driver ${mine ? 'checked' : ''} ${curId ? '' : 'disabled'}><span>Switch OBS scenes with this layout</span></label>
    <p class="hint" style="margin:0">${!curId ? 'Save the layout first. ' : ''}Then OBS cuts to the scene named under each scene below as this layout's workflow moves on (sponsor breaks, a replay scene ...), instead of the three phase scenes in Settings. ${other ? `<br><b>Now switching with "${esc(other)}".</b> ` : ''}Needs <b>Switch OBS scenes</b> on in Settings → OBS, and the Play League window open.</p></div>`;
}
function paneFlow() {
  const t = L.timing;
  const seq = arr => arr.map(x => `<b>${esc(sceneName(L, x.scene))}</b> ${x.s}s${x.hold ? ' (after the result is confirmed)' : ''}${x.when === 'bracket' ? ' (bracket heats)' : ''}`).join(' → ');
  return `<div class="pane"><datalist id="obsscenes">${[...new Set([settings.scene_pre, settings.scene_race, settings.scene_results, settings.scene_replay, ...Object.values(L.scenes || {}).map(x => x.obs)].filter(Boolean))].map(x => `<option value="${esc(x)}">`).join('')}</datalist>
    <div class="flowline">On the start → <b>Countdown</b> → <b>GO</b> ${t.go_s}s → <b>Racing</b> → ${seq(L.after) || '…'} → <i>between races:</i> ${seq(L.between) || '<b>Nothing up next</b>'} <i>(loops)</i></div>
    <h3>After the race</h3><p class="hint">Plays in order from the moment the race ends. The step that waits for the confirmed result stays up while the result is in review, then plays its seconds.</p>
    ${L.after.map((x, i) => stepRow('after', i, x)).join('')}
    <button class="btn btn-sm" data-addstep="after">Add a step</button>
    <h3>Between races</h3><p class="hint">Loops until the next race goes to the start. Steps showing <i>Up next</i> are skipped when no heat is waiting (then <i>Nothing up next</i> shows).</p>
    ${L.between.map((x, i) => stepRow('between', i, x)).join('')}
    <button class="btn btn-sm" data-addstep="between">Add a step</button>
    <h3>Timing</h3>
    ${fld('GO shows for', `<div class="rng"><input type="range" min="0" max="10" step="0.1" value="${t.go_s}" data-t="go_s"><input class="input" type="number" min="0" max="10" step="0.1" value="${t.go_s}" data-t="go_s"></div>`)}
    ${fld('Arrows show for', `<div class="rng"><input type="range" min="0" max="15" step="0.5" value="${t.move_s}" data-t="move_s"><input class="input" type="number" min="0" max="15" step="0.5" value="${t.move_s}" data-t="move_s"></div>`, 'seconds, when a pilot moves up or down')}
    <label class="row tight"><input type="checkbox" class="switch" data-bracket ${L.bracket !== false ? 'checked' : ''}><span>Show the bracket (bracket steps on)</span></label>
    ${driverBlock()}
    <h3>Scenes</h3><p class="hint">What happens to the pilot video in each scene, and the OBS scene to cut to (when this layout switches OBS scenes; empty: OBS stays where it is).</p>
    ${sceneList(L).map(x => { const c = sceneCfg(L, x.key); return `<div class="scn" data-scn="${x.key}"><div class="h">${x.builtin ? `<b>${esc(x.name)}</b>` : `<input class="input" style="height:28px;flex:1" value="${esc(x.name)}" data-sf="name">`}
        ${x.builtin ? '' : `<button class="btn btn-sm btn-ghost" data-sdel="${x.key}" title="Delete this scene">✕</button>`}</div><div class="w">${esc(x.what)}</div>
        ${fld('OBS scene', `<input class="input" list="obsscenes" value="${esc(c.obs || '')}" data-sf="obs" placeholder="(don't switch)">`)}
        ${fld('Blur video', `<div class="rng"><input type="range" min="0" max="4" step="0.1" value="${c.blur}" data-sf="blur"><input class="input" type="number" min="0" max="4" step="0.1" value="${c.blur}" data-sf="blur"></div>`)}
        ${fld('Dim video', `<div class="rng"><input type="range" min="0" max="0.95" step="0.05" value="${c.dim}" data-sf="dim"><input class="input" type="number" min="0" max="0.95" step="0.05" value="${c.dim}" data-sf="dim"></div>`)}
        <label class="row tight" style="font-size:13px"><input type="checkbox" class="check" data-sf="info" ${c.info ? 'checked' : ''}> timing on the pilot tiles</label></div>`; }).join('')}
    <button class="btn btn-sm" id="addscene">New scene</button>
    <p class="hint">Your own scenes (sponsors, a leaderboard, a break screen) show when you add them as a step above.</p></div>`;
}
async function setDriver(on) {
  try {
    const r = await fetch('/api/settings', {method: 'POST', body: JSON.stringify({obs_layout: on ? curId : ''})});
    settings = await r.json();
    toast(on ? `OBS scenes now follow "${L.name}"` : 'OBS scenes follow the race phases again (Settings → OBS)');
  } catch { toast('Could not change the setting'); }
  if (ltab === 'flow') drawLeft();
}
const fld = (label, html, hint) => `<label class="fld"><span>${esc(label)}</span>${html}${hint ? `<small>${esc(hint)}</small>` : ''}</label>`;
function colorInput(val, attrs, optional) {
  const hex = toHex(val);
  return `<div class="clr"><input type="color" value="${hex}" ${attrs} data-hex><input class="input" value="${esc(val || '')}" ${attrs} placeholder="${optional ? 'theme' : ''}"></div>`;
}
function toHex(c) {
  if (!c) return '#000000';
  const g = toHex.g ||= document.createElement('canvas').getContext('2d');
  g.fillStyle = '#000'; g.fillStyle = c;
  const v = g.fillStyle;
  if (v[0] === '#') return v;
  const m = v.match(/[\d.]+/g) || [0, 0, 0];
  return '#' + m.slice(0, 3).map(n => (+n).toString(16).padStart(2, '0')).join('');
}
const fontNames = () => [...gfontList(L.theme.gfonts), ...FONTS];
const fontList = id => `<datalist id="${id}">${fontNames().map(x => `<option value="${esc(x)}">`).join('')}</datalist>`;
function paneTheme() {
  const t = L.theme;
  const c = (k, label, hint) => fld(label, colorInput(t[k], `data-th="${k}"`), hint);
  const f = (k, label) => fld(label, `<input class="input" list="fonts" value="${esc(t[k] || '')}" data-th="${k}" placeholder="Segoe UI (default)">`);
  return `<div class="pane">${fontList('fonts')}
    <div class="grp"><b>Background</b>
      <label class="row tight"><input type="checkbox" class="switch" data-transparent ${t.background === 'transparent' ? 'checked' : ''}><span>Transparent (goes over your OBS scene)</span></label>
      ${t.background === 'transparent' ? '' : c('background', 'Colour')}</div>
    <div class="grp"><b>Colours</b>${c('accent', 'Accent')}${c('onAccent', 'Text on accent')}${c('panel', 'Panels', 'rgba(…) for see-through')}${c('text', 'Text')}${c('text2', 'Quiet text')}
      ${c('p1', '1st')}${c('p2', '2nd')}${c('p3', '3rd')}${c('up', 'Moved up')}${c('down', 'Moved down')}</div>
    <div class="grp"><b>Fonts</b>
      ${fld('Google Fonts', `<input class="input" value="${esc(t.gfonts || '')}" data-th="gfonts" placeholder="e.g. Oswald, Bebas Neue">`, 'names from fonts.google.com, commas between; the PC running OBS needs the internet')}
      <div class="hint" id="gfstat" style="margin:0"></div>
      ${f('font', 'Text')}${f('display', 'Headings')}${f('mono', 'Times')}
      <p class="hint" style="margin:0">A Google Font above, or any font installed on the PC running OBS.</p></div>
    <div class="grp"><b>Shape</b>
      ${fld('Corners', `<div class="rng"><input type="range" min="0" max="40" step="1" value="${t.radius}" data-th="radius"><input class="input" type="number" min="0" max="40" value="${t.radius}" data-th="radius"></div>`)}
      <label class="row tight"><input type="checkbox" class="switch" data-th="shadow" ${t.shadow ? 'checked' : ''}><span>Shadows</span></label></div>
    <div class="grp"><b>Your own CSS</b><textarea class="input" rows="8" style="height:auto;font:12px var(--mono);padding:8px" data-th="css" placeholder=".w-header .title { text-transform: uppercase; }">${esc(t.css || '')}</textarea>
      <p class="hint" style="margin:0">For anything the editor doesn't cover. Each widget is <span class="mono">.w.w-TYPE</span> (e.g. <span class="mono">.w-upnext</span>).</p></div>
    <button class="btn btn-sm" id="resettheme">Reset the theme</button></div>`;
}
// whether each Google Font named loaded (here, which is the same internet as OBS when they share a PC)
async function fontStatus() {
  const el = $('#gfstat'), fams = gfontList(L.theme.gfonts);
  if (!el) return;
  if (!fams.length) { el.textContent = ''; return; }
  webFonts(L.theme.gfonts);
  const ok = await Promise.all(fams.map(f => webFontOk(f)));
  if ($('#gfstat') !== el) return;
  el.innerHTML = fams.map((f, i) => `${ok[i] ? '✓' : '✕'} ${esc(f)}${ok[i] ? '' : ' (not found, or no internet)'}`).join(' · ');
}
$('#ltabs').addEventListener('click', e => { const b = e.target.closest('button'); if (b) { ltab = b.dataset.t; drawLeft(); } });
$('#lpane').addEventListener('click', async e => {
  const t = e.target;
  const a = t.closest('[data-add]');
  if (a) return add(a.dataset.add);
  if (t.closest('[data-paste]')) return paste();
  const eye = t.closest('[data-eye]');
  if (eye) {
    const w = W_(eye.dataset.eye), sc = shownScene();
    commit(() => { w.scenes = w.scenes.includes(sc) ? w.scenes.filter(x => x !== sc) : [...w.scenes, sc]; });
    return drawAll();
  }
  const z = t.closest('[data-z]');
  if (z) return zmove(W_(z.dataset.id), z.dataset.z);
  const ly = t.closest('[data-sel]');
  if (ly) { select(ly.dataset.sel, e.shiftKey || e.ctrlKey || e.metaKey); return drawAll(); }
  const st = t.closest('.step'), act = t.closest('[data-act]');
  if (st && act) {
    const arr = L[st.dataset.list], i = +st.dataset.i;
    commit(() => {
      if (act.dataset.act === 'rm') arr.splice(i, 1);
      else { const j = act.dataset.act === 'up' ? i - 1 : i + 1; if (j >= 0 && j < arr.length) [arr[i], arr[j]] = [arr[j], arr[i]]; }
    });
    return drawLeft();
  }
  const as = t.closest('[data-addstep]');
  if (as) { commit(() => L[as.dataset.addstep].push({scene: as.dataset.addstep === 'after' ? 'result' : 'next', s: 10})); return drawLeft(); }
  if (t.id === 'addscene') {
    const n = await askText('Name of the new scene', '', 'e.g. Sponsors, Leaderboard, Break');
    if (!n) return;
    const key = 'my-' + newId();
    commit(() => { L.scenes[key] = {custom: true, name: n, blur: 0, dim: 0, info: true}; });
    follow = false; scene = key;
    return drawAll();
  }
  const sd = t.closest('[data-sdel]');
  if (sd) {
    const k = sd.dataset.sdel;
    commit(() => {
      delete L.scenes[k];
      for (const w of L.widgets) w.scenes = w.scenes.filter(x => x !== k);
      L.after = L.after.filter(x => x.scene !== k);
      L.between = L.between.filter(x => x.scene !== k);
    });
    if (scene === k) scene = 'racing';
    return drawAll();
  }
  if (t.id === 'resettheme') { commit(() => { L.theme = {...THEME0, background: L.theme.background}; }); return drawLeft(); }
});
function onLeftInput(e) {
  const t = e.target, final = e.type === 'change';
  const v = t.type === 'checkbox' ? t.checked : t.type === 'number' || t.type === 'range' ? +t.value : t.value;
  const st = t.closest('.step');
  if (st && t.dataset.f) {
    const x = L[st.dataset.list][+st.dataset.i], f = t.dataset.f;
    commit(() => {
      if (f === 'when') x.when = v ? 'bracket' : undefined;
      else if (f === 'hold') { if (v) for (const y of L.after) delete y.hold; x.hold = v || undefined; }
      else x[f] = f === 's' ? Math.max(0, v || 0) : v;
    }, 'step' + st.dataset.list + st.dataset.i + f);
    if (final) drawLeft();
    return;
  }
  if ('driver' in t.dataset) { if (final) setDriver(v); return; }
  if (t.dataset.t) { commit(() => { L.timing[t.dataset.t] = v; }, 'timing' + t.dataset.t); sync(t, 'data-t'); return; }
  if ('bracket' in t.dataset) { commit(() => { L.bracket = v; }); return; }
  const sc = t.closest('[data-scn]');
  if (sc && t.dataset.sf) {
    const k = sc.dataset.scn, f = t.dataset.sf;
    commit(() => { L.scenes[k] = {...sceneCfg(L, k), ...(L.scenes[k] || {}), [f]: typeof v === 'string' ? (f === 'obs' ? v.trim() : v) : v}; }, 'scene' + k + f);
    sync(t, 'data-sf');
    if (f === 'name' && final) drawScenes();
    return;
  }
  if ('transparent' in t.dataset) { commit(() => { L.theme.background = v ? 'transparent' : '#000000'; }); return drawLeft(); }
  if (t.dataset.th) {
    const k = t.dataset.th;
    commit(() => { L.theme[k] = v; }, 'theme' + k);
    sync(t, 'data-th');
    if (k === 'gfonts' && final) drawLeft();
  }
}
// a range and its number box (or a colour picker and its text) stay in step
function sync(t, attr) {
  const host = t.closest('.rng, .clr');
  if (!host) return;
  for (const o of host.querySelectorAll(`[${attr}]`)) if (o !== t) o.value = o.type === 'color' ? toHex(t.value) : t.value;
}
$('#lpane').addEventListener('input', onLeftInput);
$('#lpane').addEventListener('change', onLeftInput);

// ---------------------------------------------------------------- the inspector (the selected widget, or several)
function propField(p, val, scope, w) {
  if (p.show && !p.show(w.props)) return '';
  const a = `data-${scope}="${p.k}"`;
  let html;
  if (p.type === 'bool') return `<label class="row tight" style="font-size:13px"><input type="checkbox" class="check" ${a} ${val !== false ? 'checked' : ''}> ${esc(p.label)}</label>`;
  if (p.type === 'select') html = `<select class="select" ${a}>${p.options.map(([v, l]) => `<option value="${esc(v)}" ${String(val) === String(v) ? 'selected' : ''}>${esc(l)}</option>`).join('')}</select>`;
  else if (p.type === 'number') html = p.max != null ? `<div class="rng"><input type="range" min="${p.min}" max="${p.max}" step="${p.step}" value="${val}" ${a}><input class="input" type="number" min="${p.min}" max="${p.max}" step="${p.step}" value="${val}" ${a}></div>`
    : `<input class="input" type="number" value="${val}" ${a}>`;
  else if (p.type === 'textarea') html = `<textarea class="input" rows="3" ${a}>${esc(val)}</textarea>`;
  else if (p.type === 'color') html = colorInput(val, a, true);
  else if (p.type === 'font') html = `<input class="input" list="fonts2" value="${esc(val || '')}" ${a} placeholder="theme">`;
  else if (p.type === 'image') html = `<div class="btns"><label class="btn btn-sm">Choose an image…<input type="file" accept="image/*" hidden data-img="${p.k}"></label>${val ? `<button class="btn btn-sm btn-ghost" data-imgclear="${p.k}">Remove</button>` : ''}</div>`;
  else if (p.type === 'images') {
    const arr = val || [];
    return `<div class="fld" style="grid-template-columns:1fr"><span>${esc(p.label)} (${arr.length})</span><div class="thumbs">${arr.map((src, i) => `<div class="thumb"><img src="${src.replace(/"/g, '&quot;')}" alt="">
        <span><button data-imgs="${p.k}" data-i="${i}" data-op="up" title="Earlier">◀</button><button data-imgs="${p.k}" data-i="${i}" data-op="down" title="Later">▶</button><button data-imgs="${p.k}" data-i="${i}" data-op="rm" title="Remove">✕</button></span></div>`).join('')}</div>
      <label class="btn btn-sm">Add images…<input type="file" accept="image/*" multiple hidden data-imgadd="${p.k}"></label></div>`;
  } else html = `<input class="input" value="${esc(val ?? '')}" ${a}>`;
  return fld(p.label, html, p.hint);
}
const ALIGN = `<div class="btns"><button class="btn btn-sm btn-ghost" data-al="l" title="Left edges">⇤ Left</button><button class="btn btn-sm btn-ghost" data-al="c" title="Centres, across">↔ Centre</button><button class="btn btn-sm btn-ghost" data-al="r" title="Right edges">Right ⇥</button>
  <button class="btn btn-sm btn-ghost" data-al="t" title="Top edges">⤒ Top</button><button class="btn btn-sm btn-ghost" data-al="m" title="Middles, up and down">↕ Middle</button><button class="btn btn-sm btn-ghost" data-al="b" title="Bottom edges">Bottom ⤓</button></div>`;
function drawInsp() {
  const el = $('#insp');
  if (sels.length > 1) {
    const ws = selected(), keys = sceneList(L);
    el.innerHTML = `<h3 style="margin:0">${ws.length} widgets</h3><p class="hint" style="margin:-4px 0 0">${ws.map(w => esc(w.name)).join(', ')}</p>
      <div class="grp"><b>Line up with each other</b>${ALIGN}
        <div class="btns"><button class="btn btn-sm btn-ghost" data-dist="h" ${ws.length < 3 ? 'disabled' : ''}>Space evenly ↔</button><button class="btn btn-sm btn-ghost" data-dist="v" ${ws.length < 3 ? 'disabled' : ''}>Space evenly ↕</button></div>
        <div class="btns"><button class="btn btn-sm btn-ghost" data-match="w">Same width</button><button class="btn btn-sm btn-ghost" data-match="h">Same height</button></div>
        <p class="hint" style="margin:0">Same width / height: as <b>${esc(ws[0].name)}</b> (picked first). Drag any of them to move them all.</p></div>
      <div class="grp"><b>Shows in</b><div class="sc-chips">${keys.map(x => { const n = ws.filter(w => w.scenes.includes(x.key)).length;
        return `<button class="chip${n === ws.length ? ' on' : ''}" data-msc="${x.key}" title="${n} of ${ws.length}">${esc(x.name)}${n && n < ws.length ? ' ·' : ''}</button>`; }).join('')}</div>
        <p class="hint" style="margin:0">A click puts all of them in that scene (or, if all are in it, takes them out).</p></div>
      <div class="grp"><div class="btns"><button class="btn btn-sm" data-mact="copy">Copy</button><button class="btn btn-sm" data-mact="dup">Duplicate</button><button class="btn btn-sm btn-bad" data-mact="del">Delete</button></div></div>`;
    drawOverlay();
    return;
  }
  const w = W_(sel());
  if (!w) {
    el.innerHTML = `<h3 style="margin:0">${esc(sceneName(L, shownScene()))}</h3><p class="empty-sel">${esc(sceneList(L).find(x => x.key === shownScene())?.what || '')}</p>
      <p class="empty-sel">Click a widget on the canvas (or in <b>Widgets</b>) to change it, or <b>Add</b> a new one. <kbd>Shift</kbd>-click or drag a box to pick several and line them up. Pick a scene above to see what shows when; <b>▶ Run the race</b> plays the demo race through your workflow, as OBS will show it.</p>
      <p class="empty-sel">Save, then copy the OBS URL into a Browser Source (1920 × 1080). After that every save updates OBS straight away.</p>`;
    drawOverlay();
    return;
  }
  const d = WIDGETS[w.type];
  const groups = {};
  let plain = '';
  for (const p of d.props) { const h = propField(p, w.props[p.k], 'p', w); if (p.group) (groups[p.group] ||= []).push(h); else plain += h; }
  el.innerHTML = `${fontList('fonts2')}
    <input class="input" value="${esc(w.name)}" data-name style="font-weight:600">
    <p class="hint" style="margin:-4px 0 0">${esc(d.name)}: ${esc(d.what)}</p>
    <div class="grp"><b>Shows in</b><div class="sc-chips">${sceneList(L).map(x => `<button class="chip${w.scenes.includes(x.key) ? ' on' : ''}" data-wsc="${x.key}">${esc(x.name)}</button>`).join('')}</div>
      <div class="btns"><button class="btn btn-sm btn-ghost" data-wsc-all>Every scene</button><button class="btn btn-sm btn-ghost" data-wsc-none>Only this one</button></div></div>
    <div class="grp"><b>Position</b><div class="xywh" id="xywh"></div>
      <div class="btns"><button class="btn btn-sm btn-ghost" data-pos="full">Full screen</button></div>
      <span class="hint" style="margin:0">On the canvas:</span>${ALIGN}</div>
    ${plain ? `<div class="grp"><b>Settings</b>${plain}</div>` : ''}
    ${Object.entries(groups).map(([g, hs]) => `<div class="grp"><b>${esc(g)}</b>${hs.join('')}</div>`).join('')}
    <div class="grp"><b>Look</b>${STYLE.map(p => propField(p, w.style[p.k], 's', w)).join('')}</div>
    <div class="grp"><div class="btns"><button class="btn btn-sm" data-wact="copy">Copy</button><button class="btn btn-sm" data-wact="dup">Duplicate</button><button class="btn btn-sm" data-wact="top">To front</button><button class="btn btn-sm" data-wact="bottom">To back</button>
      <button class="btn btn-sm btn-bad" data-wact="del">Delete</button></div></div>`;
  drawInspPos();
}
function drawInspPos() {
  const w = W_(sel()), x = $('#xywh');
  if (!w || !x) return drawOverlay();
  const f = (k, l) => `<label>${l}<input class="input" type="number" value="${Math.round(w[k])}" data-xy="${k}"></label>`;
  if (!x.contains(document.activeElement)) x.innerHTML = f('x', 'X') + f('y', 'Y') + f('w', 'Width') + f('h', 'Height');
  drawOverlay();
}
$('#insp').addEventListener('click', e => {
  const t = e.target;
  const al = t.closest('[data-al]');
  if (al) return align(al.dataset.al);
  const ds = t.closest('[data-dist]');
  if (ds) return distribute(ds.dataset.dist);
  const mt = t.closest('[data-match]');
  if (mt) return matchSize(mt.dataset.match);
  const msc = t.closest('[data-msc]');
  if (msc) {
    const k = msc.dataset.msc, ws = selected(), all = ws.every(w => w.scenes.includes(k));
    commit(() => { for (const w of ws) w.scenes = all ? w.scenes.filter(x => x !== k) : [...new Set([...w.scenes, k])]; });
    return drawAll();
  }
  const ma = t.closest('[data-mact]');
  if (ma) { const ws = selected(); return ({copy: () => copyWidgets(ws), dup: () => duplicate(ws), del: () => remove(ws)})[ma.dataset.mact](); }
  const w = W_(sel());
  if (!w) return;
  const sc = t.closest('[data-wsc]');
  if (sc) { const k = sc.dataset.wsc; commit(() => { w.scenes = w.scenes.includes(k) ? w.scenes.filter(x => x !== k) : [...w.scenes, k]; }); return drawAll(); }
  if ('wscAll' in t.dataset) { commit(() => { w.scenes = sceneList(L).map(x => x.key); }); return drawAll(); }
  if ('wscNone' in t.dataset) { commit(() => { w.scenes = [shownScene() || scene]; }); return drawAll(); }
  if (t.closest('[data-pos="full"]')) { commit(() => Object.assign(w, {x: 0, y: 0, w: W, h: H})); return drawInspPos(); }
  const ic = t.closest('[data-imgclear]');
  if (ic) { commit(() => { w.props[ic.dataset.imgclear] = ''; }); return drawInsp(); }
  const im = t.closest('[data-imgs]');
  if (im) {
    const arr = w.props[im.dataset.imgs] ||= [], i = +im.dataset.i, op = im.dataset.op;
    commit(() => {
      if (op === 'rm') arr.splice(i, 1);
      else { const j = op === 'up' ? i - 1 : i + 1; if (j >= 0 && j < arr.length) [arr[i], arr[j]] = [arr[j], arr[i]]; }
    });
    return drawInsp();
  }
  const a = t.closest('[data-wact]');
  if (a) ({copy: () => copyWidgets([w]), dup: () => duplicate([w]), top: () => zmove(w, 'top'), bottom: () => zmove(w, 'bottom'), del: () => remove([w])})[a.dataset.wact]();
});
async function onInspInput(e) {
  const w = W_(sel()), t = e.target, final = e.type === 'change';
  if (!w) return;
  if (t.dataset.img && final) {
    const url = await readImage(t.files[0]);
    if (url) { commit(() => { w.props[t.dataset.img] = url; }); drawInsp(); }
    return;
  }
  if (t.dataset.imgadd && final) {
    const urls = (await Promise.all([...t.files].map(readImage))).filter(Boolean);
    if (urls.length) { commit(() => { w.props[t.dataset.imgadd] = [...(w.props[t.dataset.imgadd] || []), ...urls]; }); drawInsp(); }
    return;
  }
  const v = t.type === 'checkbox' ? t.checked : t.type === 'number' || t.type === 'range' ? +t.value : t.value;
  if ('name' in t.dataset) { commit(() => { w.name = v; }, 'name' + w.id); if (final) drawLeft(); return drawOverlay(); }
  if (t.dataset.xy) { commit(() => { w[t.dataset.xy] = Math.max(t.dataset.xy === 'w' || t.dataset.xy === 'h' ? 10 : -W, v || 0); }, 'xy' + w.id + t.dataset.xy); return drawOverlay(); }
  const scope = t.dataset.p ? 'props' : t.dataset.s ? 'style' : null, k = t.dataset.p || t.dataset.s;
  if (!scope) return;
  commit(() => { w[scope][k] = v; }, scope + w.id + k);
  sync(t, scope === 'props' ? 'data-p' : 'data-s');
  // a choice that shows or hides other settings: redraw (not while typing in a box)
  if (final && (t.tagName === 'SELECT' || t.type === 'checkbox')) drawInsp();
}
$('#insp').addEventListener('input', onInspInput);
$('#insp').addEventListener('change', onInspInput);
// an image as a data URL (kept inside the layout); big pictures scaled down to fit 1920 x 1080 first
function readImage(file) {
  return new Promise(resolve => {
    if (!file) return resolve(null);
    const rd = new FileReader();
    rd.onerror = () => resolve(null);
    rd.onload = () => {
      const url = rd.result;
      if (file.size < 1.5e6 || file.type === 'image/gif' || file.type === 'image/svg+xml') return resolve(url);
      const im = new Image();
      im.onerror = () => resolve(null);
      im.onload = () => {
        const sc = Math.min(1, 1920 / im.width, 1080 / im.height), c = document.createElement('canvas');
        c.width = Math.round(im.width * sc); c.height = Math.round(im.height * sc);
        c.getContext('2d').drawImage(im, 0, 0, c.width, c.height);
        resolve(c.toDataURL('image/webp', .9));
      };
      im.src = url;
    };
    rd.readAsDataURL(file);
  });
}

// ---------------------------------------------------------------- the top bar's controls
$('#pick').onchange = async e => {
  const id = e.target.value;
  if (unsavedWork() && !await ask({title: 'Leave without saving?', text: `Your changes to "${esc(L.name)}" will be lost.`, ok: 'Leave them'})) { drawTop(); return; }
  open(id);
};
$('#name').oninput = e => commit(() => { L.name = e.target.value; }, 'lname');
$('#save').onclick = () => save(false);
$('#saveas').onclick = () => save(true);
$('#del').onclick = del;
$('#undo').onclick = () => history(true);
$('#redo').onclick = () => history(false);
$('#export').onclick = exportFile;
$('#import').onchange = e => { importFile(e.target.files[0]); e.target.value = ''; };
$('#copy').onclick = () => copy(`${location.origin}/overlay/custom?layout=${curId}`).then(() => toast('Copied: paste it into an OBS Browser Source (1920 × 1080)'));

function drawAll() { drawTop(); drawScenes(); drawLeft(); drawInsp(); drawOverlay(); }

// ---------------------------------------------------------------- start
(async () => {
  await Promise.all([refreshList(), refreshSettings()]);
  const qp = new URLSearchParams(location.search), want = qp.get('layout');
  if (qp.get('scene')) scene = qp.get('scene');  // ?scene=result&tab=flow: open there
  if (qp.get('tab')) ltab = qp.get('tab');
  let last = null;
  try { last = localStorage.getItem('lk.last'); } catch { /* private window */ }
  const id = want || (last && (last.startsWith('preset-') || list.some(x => x.id === last)) ? last : list[0]?.id || 'preset-grid');
  await open(id);
  loadFrame();
  fitCanvas();
})();
