// AnalogRX shared helpers (app, OBS pages, overlays).
export const $ = (sel, root = document) => root.querySelector(sel);
export const $$ = (sel, root = document) => [...root.querySelectorAll(sel)];
import * as demo from './demo.js';  // @league-line
export {demo};  // @league-line

export function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, c => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'}[c]));
}

export async function get(path) {
  // @league-begin
  if (demo.active()) {  // the OBS demo race (demo.js): its made-up answer, when it has one
    const d = demo.answer(path);
    if (d !== undefined) return d;
  }
  // @league-end
  const r = await fetch(path, {cache: 'no-store'});
  if (!r.ok) throw new Error(`${path}: ${r.status}`);
  return r.json();
}

export async function post(path, body = {}) {
  const r = await fetch(path, {method: 'POST', body: JSON.stringify(body)});
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw Object.assign(new Error(`${path}: ${r.status}`), {status: r.status, body: j});
  return j;
}

// 12.345 -> "12.35"; 0 -> "–"
export const secs = s => (s > 0 ? s.toFixed(2) : '–');
// 75.3 -> "1:15.3"
export function clock(s) {
  s = Math.max(0, s || 0);
  const m = Math.floor(s / 60), r = s - m * 60;
  return `${m}:${r.toFixed(1).padStart(4, '0')}`;
}

// @league-begin
// ?event=current / ?league=current for overlays: the event of the heat loaded now (and that event's league), so
// one OBS source follows every race day. Between heats (nothing loaded) the last one stays.
let curEv = null, curLg = null;
export async function currentEvent() {
  const st = await get('/api/state');
  const id = st.heat?.event_id;
  if (id && id !== curEv) {
    curEv = id;
    try { curLg = (await get(`/api/events/${id}`)).event.league_id || null; } catch { curLg = null; }
  }
  return {event: curEv, league: curLg};
}
// @league-end

// A race clock that runs smoothly between updates from the engine (they come every few hundred ms): given the
// engine's elapsed time, it counts on by itself every screen refresh. `key` names the clock (the element may be
// redrawn); small differences from the next update are absorbed so it never jumps back. fmt(seconds) -> text.
const liveClocks = new Map();  // key -> {el, base, at, run, fmt}
let liveTick = 0;
export function liveClock(key, el, elapsed_s, running, fmt = clock) {
  if (!el) return;
  const now = performance.now(), prev = liveClocks.get(key);
  let base = Math.max(0, elapsed_s || 0);
  if (prev && prev.run && running) {
    const shown = prev.base + (now - prev.at) / 1000;
    if (Math.abs(shown - base) < 0.3) base = Math.max(base, shown);  // jitter from the network: keep counting forward
  }
  liveClocks.set(key, {el, base, at: now, run: !!running, fmt});
  el.textContent = fmt(base);
  if (!liveTick) {
    const tick = () => {
      const t = performance.now();
      for (const [k, c] of liveClocks) {
        if (!c.el.isConnected) { liveClocks.delete(k); continue; }
        if (!c.run) continue;
        const txt = c.fmt(c.base + (t - c.at) / 1000);
        if (c.el.textContent !== txt) c.el.textContent = txt;
      }
      liveTick = liveClocks.size ? requestAnimationFrame(tick) : 0;
    };
    liveTick = requestAnimationFrame(tick);
  }
}

// @league-begin
// Order pilots for a race: by the race's own positions (its format and marshalling) when it has them, else
// most laps, then whoever completed them first. Pilots in the race stay listed even if their slot has changed.
export function standings(race, slots) {
  return race.pilots
    .filter(p => p.in ?? slots[p.slot - 1]?.used)
    .map(p => ({...p, info: {...(slots[p.slot - 1] || {}), ...(p.name ? {name: p.name} : {}), ...(p.channel ? {channel: p.channel} : {})}}))
    .sort((a, b) => (a.position && b.position ? a.position - b.position : 0) ||
      b.laps - a.laps || (a.total_s || 1e9) - (b.total_s || 1e9) || a.slot - b.slot);
}
// @league-end

// The OBS switch (the app's top bar). Off: an OBS page (body.broadcast, on its own: not a preview inside the app)
// goes blank (transparent in OBS) and idle: its animation frames wait, its polls skip, and the app sends it no video.
// On again: everything resumes at once, without reloading the page (no delay when a scene is switched to).
const OBS_PAGE = typeof document !== 'undefined' && !!document.body?.classList.contains('broadcast') && window.top === window;
let obsOff = false;
const wakers = new Set();  // every(): run now on waking, not at the next tick
let rafQ = new Map(), rafN = 0, nativeRaf = null;
export const obsIdle = () => obsOff;
function setObs(on) {
  const off = OBS_PAGE && on === false;
  if (off === obsOff) return;
  obsOff = off;
  document.documentElement.style.visibility = off ? 'hidden' : '';
  document.documentElement.toggleAttribute('data-obs-off', off);  // (the OBS pages' poll reads it)
  if (!off) {
    const q = [...rafQ.values()];
    rafQ = new Map();
    for (const cb of q) nativeRaf(cb);
    for (const w of [...wakers]) w();
  }
}
if (OBS_PAGE) {
  // every page's frame loop (requestAnimationFrame) parks while off: no redraws at all, nothing to change per page
  nativeRaf = window.requestAnimationFrame.bind(window);
  const nativeCancel = window.cancelAnimationFrame.bind(window);
  window.requestAnimationFrame = cb => {
    if (!obsOff) return nativeRaf(cb);
    const id = -(++rafN);
    rafQ.set(id, cb);
    return id;
  };
  window.cancelAnimationFrame = id => (id < 0 ? rafQ.delete(id) : nativeCancel(id));
}

// OBS pages (body.broadcast) reload themselves when Play League's pages change (an update): an OBS Browser Source
// keeps running the copy it loaded until it is refreshed by hand, so it would go on showing the old version.
// The same answer carries the OBS switch (a page that missed the event, or one that has no events).
if (typeof document !== 'undefined' && document.body?.classList.contains('broadcast')) {
  let seen = null;
  const check = async () => {
    try {
      const a = await fetch('/api/uiver', {cache: 'no-store'}).then(r => r.json());
      if (typeof a.obs === 'boolean') setObs(a.obs);
      if (seen === null) seen = a.v;
      else if (a.v && a.v !== seen) location.reload();
    } catch { /* the app restarting: try again */ }
  };
  check();
  setInterval(check, 5000);
}

// Live events from the engine (/ws/events): fn({type, ...}) for each; reconnects on its own. Types: hello, flow,
// pass, result, heat, league. Returns {close()}. (The OBS switch's "obs" events are handled here, not passed on.)
export function events(fn) {
  let ws = null, closed = false;
  function open() {
    if (closed) return;
    ws = new WebSocket(`ws://${location.host}/ws/events`);
    ws.onmessage = e => {
      try {
        const m = JSON.parse(e.data);
        if (m.type === 'obs') {
          setObs(m.on);
          if (OBS_PAGE) return;  // (the app's own pages: passed on, for the top bar's switch)
        }
        fn(m);
      } catch { /* not JSON */ }
    };
    ws.onclose = () => { if (!closed) setTimeout(open, 1000); };
  }
  open();
  hearing = true;
  const stopDemo = demo.passes(fn);  // the demo race's gate passes (only while it is on)  // @league-line
  return {close() { closed = true; ws?.close(); stopDemo(); }};  // @league-line
  // @rx: return {close() { closed = true; ws?.close(); }};
}
// an OBS page with no events of its own (one pilot's video) still hears the OBS switch at once
let hearing = false;
if (OBS_PAGE) setTimeout(() => { if (!hearing) events(() => {}); }, 0);

let toastTimer;
export function toast(msg) {
  let t = $('.toast');
  if (!t) {
    t = document.createElement('div');
    t.className = 'toast';
    document.body.append(t);
  }
  t.textContent = msg;
  t.classList.add('on');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => t.classList.remove('on'), 1800);
}

// A yes / no question in the page (the app window's own confirm() can be switched off by the browser engine):
// resolves true on the OK button, false on Cancel / Esc / a click outside. o: {title, text, ok, cancel, danger}
export function ask(o) {
  return new Promise(resolve => {
    const bg = document.createElement('div');
    bg.className = 'ask-bg';
    bg.innerHTML = `<div class="ask" role="dialog" aria-modal="true"><h3>${esc(o.title || 'Are you sure?')}</h3>
      ${o.text ? `<p>${o.text}</p>` : ''}${o.input != null ? `<input class="input" data-a-in value="${esc(o.input)}" maxlength="60" style="width:100%;margin-bottom:var(--s3)">` : ''}<div class="row" style="justify-content:flex-end">
      <button class="btn btn-ghost" data-a="no">${esc(o.cancel || 'Cancel')}</button>
      <button class="btn ${o.danger ? 'btn-danger' : 'btn-primary'}" data-a="yes">${esc(o.ok || 'OK')}</button></div></div>`;
    // with o.input: a text box, and the answer is its text (false when cancelled or left empty)
    const inp = () => bg.querySelector('[data-a-in]');
    const yes = () => (inp() ? inp().value.trim() || false : true);
    const done = v => { bg.remove(); document.removeEventListener('keydown', key, true); resolve(v); };
    const key = e => { if (e.key === 'Escape') { e.stopPropagation(); done(false); } else if (e.key === 'Enter' && inp() && document.activeElement === inp()) { e.preventDefault(); done(yes()); } };
    bg.addEventListener('click', e => { if (e.target === bg) done(false); const a = e.target.closest('[data-a]'); if (a) done(a.dataset.a === 'yes' ? yes() : false); });
    document.addEventListener('keydown', key, true);
    document.body.append(bg);
    if (inp()) { inp().focus(); inp().select(); } else bg.querySelector('[data-a=yes]').focus();
  });
}

export async function copy(text) {
  try {
    await navigator.clipboard.writeText(text);
    toast('Copied ' + text);
  } catch {
    prompt('Copy this:', text);
  }
}

// Fit a canvas's backing store to its CSS size; returns the device pixel ratio.
export function fit(canvas) {
  const r = canvas.getBoundingClientRect(), d = devicePixelRatio || 1;
  const w = Math.max(1, Math.round(r.width * d)), h = Math.max(1, Math.round(r.height * d));
  if (canvas.width !== w || canvas.height !== h) {
    canvas.width = w;
    canvas.height = h;
  }
  return d;
}

export const cssVar = n => getComputedStyle(document.documentElement).getPropertyValue(n).trim();

// Live video over one WebSocket for any number of pilots: each message is [slot byte][JPEG]. Draws each
// picture into the canvas `canvasFor(slot)` returns (CSS object-fit: contain sizes it). Reconnects on its own.
// Returns {close()}.
// The app's own pages drop the stream while hidden (the window minimised, another tab): no pictures sent, encoded or
// decoded for nobody; it comes back when shown. (OBS pages: the OBS switch, at the app's end.)
export function video(slots, canvasFor) {
  let ws = null, closed = false;
  const busy = new Set();  // slots with a decode in flight: newer pictures replace, never queue
  const paused = () => !OBS_PAGE && document.hidden;
  function open() {
    if (closed || ws || paused()) return;
    const me = ws = new WebSocket(`ws://${location.host}/ws/feed?slots=${slots.join(',')}${OBS_PAGE ? '&obs=1' : ''}`);
    ws.binaryType = 'arraybuffer';
    ws.onmessage = async e => {
      if (demo.active()) return;  // the demo race draws its own footage  // @league-line
      const slot = new Uint8Array(e.data, 0, 1)[0];
      if (busy.has(slot)) return;
      const c = canvasFor(slot);
      if (!c) return;
      busy.add(slot);
      try {
        const bmp = await createImageBitmap(new Blob([new Uint8Array(e.data, 1)], {type: 'image/jpeg'}));
        // Analog video is 4:3: the decoder's 720 x 480 (or 576) has non-square pixels. Draw it 4:3, at about the
        // size it is shown (480 lines for small tiles, up to 1080 for full screen / an OBS 1080p source), with
        // high-quality scaling, so the picture is the right shape and the browser's stretch doesn't soften it.
        const want = Math.min(1080, Math.max(bmp.height, Math.round((c.clientHeight || bmp.height) * (devicePixelRatio || 1) / 60) * 60));
        const h = Math.abs(want - c.height) > 0.1 * want || !c.height ? want : c.height, w = Math.round(h * 4 / 3);
        if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
        const g = c.getContext('2d');
        g.imageSmoothingEnabled = true;
        g.imageSmoothingQuality = 'high';
        g.drawImage(bmp, 0, 0, w, h);
        c.dataset.at = performance.now();  // when a picture last arrived (the Live page: "weak", not "no", signal)
        bmp.close();
      } catch { /* a torn frame */ }
      busy.delete(slot);
    };
    ws.onclose = () => {
      if (ws === me) ws = null;
      if (!closed) setTimeout(open, 1000);
    };
  }
  const vis = () => {
    if (!paused()) return open();
    ws?.close();
    ws = null;
  };
  document.addEventListener('visibilitychange', vis);
  open();
  // @league-begin
  // the demo race: generated footage for each slot, 30 times a second, while it is on
  const dv = setInterval(() => {
    if (!demo.active() || document.hidden || obsOff) return;
    for (const s of slots) { const c = canvasFor(s); if (c) demo.drawNow(c, s); }
  }, 33);
  return {close() { closed = true; ws?.close(); clearInterval(dv); document.removeEventListener('visibilitychange', vis); }};
  // @league-end
  // @rx: return {close() { closed = true; ws?.close(); document.removeEventListener('visibilitychange', vis); }};
}

// Multi-select dropdown (design system .dd): a button that opens a list of checkboxes.
//   multiSelect(host, {options: [{value, label, hint}], selected: [...], min: 1, summary(sel) -> text,
//                      onChange(sel)})
// Keeps at least `min` options selected. Returns {set(selected)}.
export function multiSelect(host, o) {
  let sel = new Set(o.selected);
  host.classList.add('dd');
  host.innerHTML = `<button type="button" class="dd-btn"></button><div class="dd-menu" role="listbox">
    ${o.options.map(x => `<label class="dd-item"><input type="checkbox" class="check" value="${esc(x.value)}">
      <span class="dd-label">${esc(x.label)}</span>${x.hint ? `<span class="dd-hint">${esc(x.hint)}</span>` : ''}</label>`).join('')}
    <div class="dd-foot"><button type="button" class="btn btn-sm btn-ghost" data-all>Select all</button>
      <button type="button" class="btn btn-sm btn-ghost" data-none>Clear</button></div></div>`;
  const btn = $('.dd-btn', host), boxes = $$('input', host);
  const label = () => {
    const names = o.options.filter(x => sel.has(x.value)).map(x => x.label);
    return o.summary ? o.summary([...sel], names) : names.join(', ') || 'None';
  };
  const render = () => {
    boxes.forEach(b => {
      b.checked = sel.has(b.value);
      b.disabled = b.checked && sel.size <= (o.min ?? 0);  // the last one can't be cleared
    });
    btn.textContent = label();
  };
  const commit = next => {
    if (next.size < (o.min ?? 0)) return render();
    sel = next;
    render();
    o.onChange?.([...sel]);
  };
  btn.onclick = e => { e.stopPropagation(); host.classList.toggle('open'); };
  host.addEventListener('change', e => {
    if (!e.target.matches('input')) return;
    const next = new Set(sel);
    e.target.checked ? next.add(e.target.value) : next.delete(e.target.value);
    commit(next);
  });
  $('[data-all]', host).onclick = () => commit(new Set(o.options.map(x => x.value)));
  $('[data-none]', host).onclick = () => commit(new Set([...sel].slice(0, o.min ?? 0)));  // keeps the minimum
  const close = e => { if (!host.contains(e.target)) host.classList.remove('open'); };
  document.addEventListener('click', close);
  addEventListener('keydown', e => { if (e.key === 'Escape') host.classList.remove('open'); });
  render();
  return {set(v) { sel = new Set(v); render(); }};
}

// A repeating poll that survives errors and stops when `alive()` turns false.
// On an OBS page with the OBS switch off it parks, and runs at once when switched on.
export function every(ms, fn, alive = () => true) {
  let stopped = false;
  (async function loop() {
    if (stopped || !alive()) return;
    if (obsOff) {
      const wake = () => { wakers.delete(wake); loop(); };
      wakers.add(wake);
      return;
    }
    try { await fn(); } catch (e) { /* the app may be restarting */ }
    setTimeout(loop, ms);
  })();
  return () => { stopped = true; };
}

// ---- exports: CSV files and printable reports (no server round trip)
// rows: arrays of cells; the first row is the header. Excel-friendly: UTF-8 with a BOM, CRLF lines.
export function toCsv(rows) {
  const cell = v => {
    const s = v == null ? '' : String(v);
    return /[",\r\n]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
  };
  return '\ufeff' + rows.map(r => r.map(cell).join(',')).join('\r\n') + '\r\n';
}
export function download(name, text, type = 'text/csv;charset=utf-8') {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([text], {type}));
  a.download = name;
  document.body.append(a);
  a.click();
  setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 1000);
}
export const fileName = s => String(s).replace(/[\/:*?"<>|]+/g, '-').trim() || 'export';
// "1,2,3\n..." -> [["1","2","3"], ...] (quotes, commas and line breaks in quoted cells)
export function parseCsv(text) {
  const rows = [];
  let row = [], cur = '', q = false;
  text = text.replace(/^\ufeff/, '');
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (q) {
      if (c === '"' && text[i + 1] === '"') { cur += '"'; i++; } else if (c === '"') q = false; else cur += c;
    } else if (c === '"') q = true;
    else if (c === ',') { row.push(cur); cur = ''; }
    else if (c === '\n' || c === '\r') {
      if (c === '\r' && text[i + 1] === '\n') i++;
      row.push(cur); cur = '';
      if (row.some(x => x.trim())) rows.push(row);
      row = [];
    } else cur += c;
  }
  row.push(cur);
  if (row.some(x => x.trim())) rows.push(row);
  return rows;
}
// A printable report (black on white) in a hidden frame: the print dialog offers Save as PDF.
export function printReport(title, html) {
  const f = document.createElement('iframe');
  f.style.cssText = 'position:fixed;right:0;bottom:0;width:0;height:0;border:0';
  document.body.append(f);
  const d = f.contentDocument;
  d.open();
  d.write(`<!doctype html><html><head><meta charset="utf-8"><title>${esc(title)}</title><style>
    @page { margin: 14mm; }
    body { font: 10.5pt "Segoe UI", system-ui, sans-serif; color: #111; margin: 0; }
    h1 { font-size: 18pt; margin: 0 0 2pt; } h2 { font-size: 12.5pt; margin: 16pt 0 5pt; break-after: avoid; }
    .sub { color: #555; margin-bottom: 10pt; }
    table { width: 100%; border-collapse: collapse; margin-bottom: 6pt; break-inside: auto; }
    th, td { text-align: left; padding: 3pt 6pt; border-bottom: .5pt solid #ccc; }
    th { font-size: 8.5pt; color: #555; font-weight: 600; border-bottom: 1pt solid #888; }
    td.r, th.r { text-align: right; font-variant-numeric: tabular-nums; }
    tr { break-inside: avoid; }
    .foot { margin-top: 18pt; color: #888; font-size: 8pt; }
  </style></head><body>${html}<div class="foot">${esc(title)} · printed ${new Date().toLocaleString()}</div></body></html>`);
  d.close();
  setTimeout(() => { f.contentWindow.focus(); f.contentWindow.print(); setTimeout(() => f.remove(), 60000); }, 250);
}

// @league-begin (brackets, season points, the gate graph: to the end of the file)
// ---- a bracket drawn like a tournament tree: the upper and lower brackets as lanes, a column per round (with
// a "Round N" head), the final on the right. Square connector lines join each heat to the next heat in the
// same lane (and each lane's last heat to the final); pilots dropping from the upper to the lower bracket get
// no line, which keeps the tree readable. `heats` are the event's bracket heats (event JSON), `card(h)` the
// HTML of one heat, which must carry data-heat="<id>", hold its pilot rows in a .bt-box and give each row
// data-pilot (rows in slot order). Call bracketLines(host, heats) once it is in the page (and on resize).
const laneOf = h => (h.heat.final ? 'final' : /^lower/i.test(h.heat.bracket_label) ? 'lower' : 'upper');
// "Upper · Round 2 · Duel 1" -> "Duel 1" (the lane and round are the tree's headings); finals keep their name
export const bracketCaption = h => h.heat.bracket_label.replace(/^(upper|lower)\s*·\s*round\s*\d+\s*·\s*/i, '') || h.heat.bracket_label;
// a column's heading: "Semi-finals" or "Final" where its heats are called that, otherwise its number in its own lane
// (only the duels have a round in their names, and it is the same number)
const columnHead = (hs, n) => hs.some(h => /semi-final/i.test(h.heat.bracket_label)) ? 'Semi-finals' : hs.some(h => /final/i.test(h.heat.bracket_label)) ? 'Final' : `Round ${n}`;
export function bracketTree(heats, card) {
  const rounds = [...new Set(heats.filter(h => laneOf(h) !== 'final').map(h => h.heat.round))].sort((a, b) => a - b);
  const lanes = ['upper', 'lower'].filter(l => heats.some(h => laneOf(h) === l));
  const named = lanes.length > 1;
  const col = (l, r) => {
    const hs = heats.filter(h => laneOf(h) === l && h.heat.round === r);
    const n = rounds.filter(x => x <= r && heats.some(h => laneOf(h) === l && h.heat.round === x)).length;
    return `<div class="bt-colw"><div class="bt-col-h">${hs.length ? columnHead(hs, n) : ''}</div><div class="bt-col">${hs.map(card).join('')}</div></div>`;
  };
  return `<div class="bt"><svg class="bt-lines" aria-hidden="true"></svg>
    <div class="bt-lanes">${lanes.map(l => `<div class="bt-lane">${named ? `<div class="bt-lane-h">${l === 'upper' ? 'Upper bracket' : 'Lower bracket'}</div>` : ''}
      <div class="bt-cols">${rounds.map(r => col(l, r)).join('')}</div></div>`).join('')}</div>
    ${heats.some(h => laneOf(h) === 'final') ? `<div class="bt-colw bt-final"><div class="bt-col">${heats.filter(h => laneOf(h) === 'final').map(card).join('')}</div></div>` : ''}</div>`;
}
export function bracketLines(host, heats) {
  const bt = host.querySelector('.bt'), svg = bt?.querySelector('.bt-lines');
  if (!svg) return;
  const box = bt.getBoundingClientRect(), byId = Object.fromEntries(heats.map(h => [String(h.heat.id), h]));
  const boxOf = el => el.querySelector('.bt-box') || el;
  svg.setAttribute('width', bt.scrollWidth);
  svg.setAttribute('height', bt.scrollHeight);
  let out = '';
  for (const h of heats) {
    const to = bt.querySelector(`[data-heat="${h.heat.id}"]`);
    if (!to) continue;
    const rows = [...boxOf(to).querySelectorAll('[data-pilot]')], b = boxOf(to).getBoundingClientRect();
    const seen = new Set();
    h.sources.forEach((s, i) => {
      const src = byId[s.from_heat];
      if (!src || seen.has(s.from_heat)) return;
      if (laneOf(src) !== laneOf(h) && laneOf(h) !== 'final') return;  // a drop to the lower bracket: no line
      seen.add(s.from_heat);
      const el = bt.querySelector(`[data-heat="${s.from_heat}"]`);
      if (!el) return;
      // into the row of the pilot who came from that heat (or the row for this place while it is still open)
      const ids = new Set(src.pilots.map(p => String(p.pilot_id)));
      const row = rows.find(r => ids.has(r.dataset.pilot)) || rows[i];
      const a = boxOf(el).getBoundingClientRect(), r = row ? row.getBoundingClientRect() : b;
      const x1 = a.right - box.left, y1 = a.top + a.height / 2 - box.top;
      const x2 = b.left - box.left, y2 = r.top + r.height / 2 - box.top, xm = Math.round(x2 - 18);
      out += `<path class="${src.heat.status === 'done' ? 'lit' : ''}" d="M${x1} ${y1} H${xm} V${y2} H${x2}"/>`;
    });
  }
  svg.innerHTML = out;
}

// ---- points over a season (league page, pilot profile, dashboard)
// Validated categorical order for the dark surface (dataviz palette, dark steps): colour follows the pilot's
// place in the full league table, never a filter. Past 8 pilots the rest are thin grey lines.
export const SERIES = ['#3987e5', '#d95926', '#199e70', '#c98500', '#d55181', '#0ca30c', '#9085e9', '#e66767'];
// pointsChart(host, {units: ['Event 1', ...], series: [{id, name, per_unit: [..], color?}], height, focus, empty})
// Cumulative points after each unit (an event or a heat). Hover: a crosshair with every pilot's total there.
// A click on a legend entry or a line highlights that pilot.
export function pointsChart(host, o) {
  let focus = o.focus ?? null;
  const units = o.units || [], H = o.height || 260;
  const ser = (o.series || []).map((s, i) => {
    let t = 0;
    return {...s, cum: units.map((_, k) => (t += s.per_unit?.[k] || 0)), color: s.color || (i < SERIES.length ? SERIES[i] : null)};
  });
  host.classList.add('pchart');
  host.innerHTML = `<div class="pchart-legend"></div><div class="pchart-plot" style="height:${H}px"><svg></svg><div class="pchart-tip"></div></div>`;
  const svg = host.querySelector('svg'), tip = host.querySelector('.pchart-tip'), plot = host.querySelector('.pchart-plot');
  const leg = host.querySelector('.pchart-legend');
  if (!units.length || !ser.length) {
    plot.innerHTML = `<div class="empty" style="height:100%;display:flex;align-items:center;justify-content:center">${o.empty || 'No points yet'}</div>`;
    return;
  }
  const colored = ser.filter(s => s.color);
  const idOf = v => (isNaN(v) ? v : Number(v));
  leg.innerHTML = colored.map(s => `<button class="pchart-key ${s.id === focus ? 'on' : ''}" data-id="${s.id}"><i style="background:${s.color}"></i>${esc(s.name)}</button>`).join('') +
    (ser.length > colored.length ? `<span class="pchart-key faint"><i style="background:var(--border-strong)"></i>${ser.length - colored.length} more (grey)</span>` : '');
  function draw() {
    if (!host.isConnected) return;
    const W = Math.max(280, plot.clientWidth), padL = 36, padR = colored.length <= 4 ? 96 : 16, padT = 12, padB = 28;
    const max = Math.max(1, ...ser.map(s => s.cum[s.cum.length - 1] || 0));
    const step = max <= 10 ? 2 : max <= 25 ? 5 : max <= 60 ? 10 : max <= 150 ? 25 : max <= 300 ? 50 : 100;
    const top = Math.ceil(max / step) * step;
    const X = k => (units.length === 1 ? padL + (W - padL - padR) / 2 : padL + k * (W - padL - padR) / (units.length - 1));
    const Y = v => padT + (1 - v / top) * (H - padT - padB);
    let g = '';
    for (let v = 0; v <= top; v += step) g += `<line class="grid" x1="${padL}" x2="${W - padR}" y1="${Y(v)}" y2="${Y(v)}"/><text class="ax" x="${padL - 6}" y="${Y(v) + 4}" text-anchor="end">${v}</text>`;
    const every = Math.ceil(units.length / Math.max(1, Math.floor((W - padL - padR) / 90)));
    // heat units ("Event · Qualifying 1 · Heat 2"): short "Q1 H2" on the axis, the full name in the tooltip
    const short = u => (u.includes(' · ') ? u.split(' · ').slice(1).join(' ').replace(/Qualifying /, 'Q').replace(/Round /, 'R').replace(/Practice /, 'P').replace(/Main /, 'M').replace(/Heat /, 'H') : u);
    units.forEach((u, k) => { const t = short(u); if (k % every === 0 || k === units.length - 1) g += `<text class="ax" x="${X(k)}" y="${H - 8}" text-anchor="middle">${esc(t.length > 14 ? t.slice(0, 13) + '…' : t)}</text>`; });
    // grey lines first, coloured on top, the highlighted pilot last
    const rank = s => (s.id === focus ? 2 : s.color ? 1 : 0);
    for (const s of [...ser].sort((a, b) => rank(a) - rank(b))) {
      const dim = focus != null && s.id !== focus, col = s.color || 'var(--border-strong)';
      const d = s.cum.map((v, k) => `${k ? 'L' : 'M'}${X(k).toFixed(1)} ${Y(v).toFixed(1)}`).join('');
      g += `<path class="ln" d="${d}" stroke="${col}" stroke-width="${s.id === focus ? 3 : s.color ? 2 : 1.25}" opacity="${dim ? 0.18 : 1}"/>`;
      g += `<path class="hit" data-id="${s.id}" d="${d}"/>`;
      if (s.color || s.id === focus) {
        const k = s.cum.length - 1;
        g += `<circle cx="${X(k)}" cy="${Y(s.cum[k])}" r="4" fill="${col}" stroke="var(--surface)" stroke-width="2" opacity="${dim ? 0.25 : 1}"/>`;
      }
    }
    // names at the line ends (4 or fewer coloured lines), nudged apart
    if (padR > 20) {
      const labs = colored.map(s => ({s, y: Y(s.cum[s.cum.length - 1])})).sort((a, b) => a.y - b.y);
      for (let i = 1; i < labs.length; i++) labs[i].y = Math.max(labs[i].y, labs[i - 1].y + 14);
      for (const l of labs) g += `<text class="lab" x="${X(units.length - 1) + 8}" y="${l.y + 4}" opacity="${focus != null && l.s.id !== focus ? 0.3 : 1}">${esc(l.s.name.length > 11 ? l.s.name.slice(0, 10) + '…' : l.s.name)}</text>`;
    }
    g += `<line class="xh" x1="0" x2="0" y1="${padT}" y2="${H - padB}" style="display:none"/>`;
    svg.setAttribute('viewBox', `0 0 ${W} ${H}`);
    svg.setAttribute('width', W);
    svg.setAttribute('height', H);
    svg.innerHTML = g;
    plot.onmousemove = e => {
      const r = svg.getBoundingClientRect(), x = e.clientX - r.left;
      let k = 0, best = 1e9;
      units.forEach((_, i) => { const d = Math.abs(X(i) - x); if (d < best) { best = d; k = i; } });
      const xh = svg.querySelector('.xh');
      xh.style.display = '';
      xh.setAttribute('x1', X(k));
      xh.setAttribute('x2', X(k));
      const rows = [...ser].sort((a, b) => b.cum[k] - a.cum[k]);
      const shown = rows.slice(0, 10);
      if (focus != null && !shown.some(s => s.id === focus)) shown.push(rows.find(s => s.id === focus));
      tip.innerHTML = `<b>${esc(units[k])}</b>` + shown.map(s => `<div class="${s.id === focus ? 'on' : ''}"><i style="background:${s.color || 'var(--border-strong)'}"></i><span>${esc(s.name)}</span><em>${s.cum[k]}${s.per_unit?.[k] ? ` <small>+${s.per_unit[k]}</small>` : ''}</em></div>`).join('') +
        (rows.length > shown.length ? `<div class="faint">+${rows.length - shown.length} more</div>` : '');
      tip.style.display = 'block';
      const tw = tip.offsetWidth;
      tip.style.left = `${Math.max(0, Math.min(X(k) + 12 + tw > W ? X(k) - tw - 12 : X(k) + 12, W - tw))}px`;
    };
    plot.onmouseleave = () => {
      tip.style.display = 'none';
      const xh = svg.querySelector('.xh');
      if (xh) xh.style.display = 'none';
    };
  }
  const setFocus = id => {
    focus = focus === id ? null : id;
    for (const b of leg.querySelectorAll('[data-id]')) b.classList.toggle('on', String(focus) === b.dataset.id);
    draw();
  };
  leg.addEventListener('click', e => { const b = e.target.closest('[data-id]'); if (b) setFocus(idOf(b.dataset.id)); });
  svg.addEventListener('click', e => { const p = e.target.closest('.hit'); if (p) setFocus(idOf(p.dataset.id)); });
  new ResizeObserver(() => draw()).observe(plot);
  draw();
}

// A pilot's gate graph: signal levels (path A, path B, the smoothed timing level), the background, the enter /
// exit lines (drag them) and the passes; polls the engine for levels. Used by the pilot page and the dashboard.
//   o.win()     seconds shown        o.cfg()   the pilot's gate config (dragging edits it in place)
//   o.changed() while dragging       o.commit() after a drag (save)       o.level(v) the newest timing level
//   o.alive()   false: stop           o.poll    ms between polls (default 100)   o.compact  smaller labels
//   o.frozen()  an engine time to show up to (paused), or null: live   o.ref() the time the labels count back from (paused: when)          now()  the engine time (to pause at)
//   o.pass(t, old) each pass the gate counts from now on (engine seconds); once at the start the latest one already
//               there, with old = true (not a new pass: a starting point)
export function gateGraph(c, slot, o) {
  let lv = {t: [], a: [], b: [], s: []}, dets = [], lastT = 0, nowT = 0, drag = null, yr = [-90, 0], hold = 0, seenPass = null, hadData = false;  // hold: keep the dragged lines until then (being saved)
  let th = {base: -100, enter: 0, exit: 0};  // background and the thresholds in effect, from the engine
  const W = () => o.win(), T = () => o.frozen?.() ?? nowT;  // T: the right edge (now, or the paused time)
  function range() {
    const cfg = o.cfg();
    let lo = 0, hi = -200, any = false;
    for (let i = 0; i < lv.t.length; i++) if (lv.t[i] > T() - W() && lv.t[i] <= T()) { any = true; lo = Math.min(lo, lv.a[i], lv.b[i]); hi = Math.max(hi, lv.a[i], lv.b[i]); }
    if (!any && hadData) return yr;  // no signal in the window: keep the scale (no resizing with nothing to show)
    hadData = hadData || any;
    if (cfg) { lo = Math.min(lo, th.exit, th.base); hi = Math.max(hi, th.enter); }
    return [Math.floor((lo - 5) / 10) * 10, Math.min(5, Math.ceil((hi + 5) / 10) * 10)];
  }
  function draw() {
    if (!o.alive()) return;
    if (!c.isConnected) return requestAnimationFrame(draw);
    const cfg = o.cfg(), w0 = W();
    const d = fit(c), g = c.getContext('2d'), w = c.width, h = c.height, padL = (o.compact ? 32 : 40) * d, padB = 20 * d;
    if (!drag) yr = range();  // a fixed scale while dragging, or the line runs away from the pointer
    const tR = T(), X = t => padL + (t - (tR - w0)) / w0 * (w - padL), Y = v => (yr[1] - v) / (yr[1] - yr[0]) * (h - padB);
    g.clearRect(0, 0, w, h);
    g.font = `${(o.compact ? 10 : 11) * d}px ${cssVar('--font')}`; g.fillStyle = cssVar('--text-3'); g.strokeStyle = '#26262a'; g.lineWidth = 1;
    for (let v = Math.ceil(yr[0] / 10) * 10; v <= yr[1]; v += 10) { g.beginPath(); g.moveTo(padL, Y(v)); g.lineTo(w, Y(v)); g.stroke(); g.fillText(v, 6 * d, Math.max(Y(v) + 4 * d, 10 * d)); }
    // the time labels count back from now (paused: from when it was paused), so they stay put while looking back
    const st = w0 > 10 ? (o.compact || w0 > 20 ? 5 : 2) : (o.compact && w0 > 5 ? 2 : 1), ref = Math.max(o.ref?.() ?? nowT, tR);
    for (let k = Math.max(0, Math.ceil((ref - tR) / st - 1e-6)); ref - k * st >= tR - w0 - 1e-6; k++) {
      const x = X(ref - k * st), edge = x > w - 24 * d;  // at the right edge: right-aligned, not cut off
      g.textAlign = edge ? 'right' : 'left'; g.fillText(k ? `-${k * st}s` : 'now', edge ? w - 2 * d : Math.max(padL, x - 10 * d), h - 5 * d);
    }
    g.textAlign = 'left';
    const line = (arr, col, lw) => {
      g.strokeStyle = col; g.lineWidth = lw * d; g.beginPath(); let on = false;
      for (let i = 0; i < lv.t.length; i++) { if (lv.t[i] < tR - w0 - .1) continue; if (lv.t[i] > tR + .1) break; const x = X(lv.t[i]), y = Y(arr[i]); on ? g.lineTo(x, y) : g.moveTo(x, y); on = true; }
      g.stroke();
    };
    line(lv.a, cssVar('--series-a'), 1); line(lv.b, cssVar('--series-b'), o.compact ? 1 : 1.2); line(lv.s, cssVar('--series-level'), 1.6);
    g.setLineDash([5 * d, 4 * d]); g.strokeStyle = cssVar('--series-pass'); g.lineWidth = 1.5 * d;
    for (const t of o.nopass ? [] : dets) if (t > tR - w0 && t <= tR) { g.beginPath(); g.moveTo(X(t), 0); g.lineTo(X(t), h - padB); g.stroke(); }  // nopass: a feed node (its own passes mean nothing)
    g.setLineDash([]);
    if (cfg && th.base > -99) {  // the background the relative thresholds ride on
      g.setLineDash([2 * d, 4 * d]); g.strokeStyle = cssVar('--text-3'); g.lineWidth = 1.5 * d;
      g.beginPath(); g.moveTo(padL, Y(th.base)); g.lineTo(w, Y(th.base)); g.stroke(); g.setLineDash([]);
      if (!o.compact) { g.fillStyle = cssVar('--text-3'); g.fillText('background ' + th.base.toFixed(1), padL + 6 * d, Y(th.base) + 14 * d); }
    }
    if (cfg && (!cfg.mode || th.base > -99)) for (const [v, col, label] of [[th.enter, cssVar('--series-enter'), cfg.mode ? `+${cfg.rise_db}` : th.enter.toFixed(1)],
                                           [th.exit, cssVar('--series-exit'), cfg.mode ? `+${(cfg.rise_db - cfg.hyst_db).toFixed(1)}` : th.exit.toFixed(1)]]) {
      g.strokeStyle = col; g.lineWidth = 2 * d; g.beginPath(); g.moveTo(padL, Y(v)); g.lineTo(w, Y(v)); g.stroke();
      g.fillStyle = col; g.fillText(label, w - 40 * d, Y(v) - 5 * d);
    }
    requestAnimationFrame(draw);
  }
  const valueAt = ev => { const r = c.getBoundingClientRect(), padB = 20; return yr[1] - (ev.clientY - r.top) / (r.height - padB) * (yr[1] - yr[0]); };
  // the line under the pointer: the nearer of enter / exit, within a few pixels (touch: a finger is wider)
  const lineAt = ev => {
    const cfg = o.cfg();
    if (!cfg || (cfg.mode && th.base <= -99)) return null;  // no lines drawn
    const r = c.getBoundingClientRect(), py = v => (yr[1] - v) / (yr[1] - yr[0]) * (r.height - 20) + r.top;
    const tol = ev.pointerType === 'touch' ? 16 : 8, de = Math.abs(ev.clientY - py(th.enter)), dx = Math.abs(ev.clientY - py(th.exit));
    if (Math.min(de, dx) > tol) return null;
    // both lines under the finger (on top of each other, or nearly): the way it is dragged decides - up moves enter,
    // down moves exit. Picking one here left exit stuck under enter for good (enter cannot go below exit).
    if (Math.max(de, dx) <= tol && Math.abs(py(th.enter) - py(th.exit)) < tol) return 'both';
    return de <= dx ? 'enter' : 'exit';
  };
  let grab = 0, startV = 0;  // pointer value minus the line's value at the grab: the line keeps its distance, no jump
  c.style.touchAction = 'none';  // dragging a line on a phone / tablet must not scroll the page
  const take = (which, v) => { drag = which; grab = v - (which === 'enter' ? th.enter : th.exit); };
  c.addEventListener('pointerdown', ev => {
    const which = lineAt(ev);
    if (!which) return;
    startV = valueAt(ev);
    if (which === 'both') drag = 'both'; else take(which, startV);
    c.setPointerCapture(ev.pointerId);
  });
  c.addEventListener('pointermove', ev => {
    const cfg = o.cfg();
    if (!drag) { c.style.cursor = lineAt(ev) ? 'ns-resize' : ''; return; }
    if (!cfg) return;
    if (drag === 'both') {  // wait for a clear direction (a quarter of a dB) before choosing the line
      const dv = valueAt(ev) - startV;
      if (Math.abs(dv) < .25) return;
      take(dv > 0 ? 'enter' : 'exit', startV);
    }
    const raw = valueAt(ev) - grab, v = Math.round(raw * 2) / 2, half = x => Math.round(x * 2) / 2;
    if (cfg.mode === 1) {  // relative: enter sets the rise over the background, exit the hysteresis below enter (both in 0.5 dB steps)
      if (drag === 'enter') cfg.rise_db = Math.max(2, half(Math.max(raw, th.exit) - th.base));
      else cfg.hyst_db = Math.max(1, Math.min(cfg.rise_db, half(th.enter - raw)));
      th.enter = th.base + cfg.rise_db; th.exit = th.enter - cfg.hyst_db;
    } else {
      if (drag === 'enter') cfg.enter_db = Math.max(v, cfg.exit_db); else cfg.exit_db = Math.min(v, cfg.enter_db);
      th.enter = cfg.enter_db; th.exit = cfg.exit_db;
    }
    o.changed();
  });
  const end = async () => {
    if (!drag) return;
    if (drag === 'both') { drag = null; return; }  // touched, never moved: nothing changed
    drag = null; hold = Infinity;
    try { await o.commit(); } finally { hold = performance.now() + 500; }  // a poll already in flight still has the old levels
  };
  c.addEventListener('pointerup', end); c.addEventListener('pointercancel', end);
  const stop = every(o.poll || 100, async () => {
    const j = await get(`/api/levels/${slot}?since=${lastT}&max=4000`);
    nowT = j.now;
    for (let i = 0; i < j.t.length; i++) { lv.t.push(j.t[i]); lv.a.push(j.a[i]); lv.b.push(j.b[i]); lv.s.push(j.smooth[i]); }
    if (j.t.length) lastT = j.t[j.t.length - 1];
    let cut = 0; while (cut < lv.t.length && lv.t[cut] < Math.min(nowT, T()) - 41) cut++;  // the engine keeps 40 s; a graph shows up to 30
    if (cut) for (const k of 't a b s'.split(' ')) lv[k].splice(0, cut);
    dets = j.detections;
    if (o.pass && dets) {  // new passes since the last poll (the first poll only marks what is there)
      const top = dets.length ? Math.max(...dets) : 0;
      if (seenPass === null) { if (dets.length) o.pass(top, true); }  // the latest pass already there: a start for the time between
      else for (const t of dets) if (t > seenPass) o.pass(t);
      seenPass = Math.max(seenPass ?? 0, top);
    }
    if (!drag && performance.now() > hold && j.base !== undefined) th = {base: j.base, enter: j.enter, exit: j.exit};
    if (lv.s.length && o.level) o.level(lv.s[lv.s.length - 1]);
  }, o.alive);
  draw();
  return {stop, dragging: () => !!drag || performance.now() < hold, now: () => nowT};
}
// @league-end
