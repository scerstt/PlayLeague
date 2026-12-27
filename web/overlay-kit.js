// Custom OBS layouts: the engine behind /overlay/custom?layout=ID (an OBS Browser Source) and the layout editor
// (/overlay/editor). A layout is a JSON document:
//   theme      colours, fonts, corner radius, shadows, background (transparent or a colour), extra CSS
//   widgets    boxes on a 1920 x 1080 stage: what (type + props), where (x, y, w, h), how (style), and in which
//              scenes each one shows
//   scenes     per scene: blur / dim the video under it, hide the pilot tiles' info; plus scenes of your own
//   after      the steps after a race, in order, each with its seconds (one step can wait for the confirmed result)
//   between    the rotation between races (up next, the bracket, your own scenes ...)
//   timing     the GO hold, the arrows' time
// The built-in presets (PRESETS) are the Race day sources rebuilt this way, to duplicate and edit.
import {esc, get, secs, clock, video} from '/ui/arx.js';
import {resultTable} from '/ui/result-table.js';
import {bracketHtml, bracketHeats, fitBracket} from '/ui/bracket-card.js';

export const W = 1920, H = 1080;
const ord = n => n + (['th', 'st', 'nd', 'rd'][n % 100 > 10 && n % 100 < 14 ? 0 : Math.min(n % 10, 4) % 4] || 'th');
const STAGING = ['video', 'gate', 'review', 'staging'];
const clone = o => JSON.parse(JSON.stringify(o));

// ---------------------------------------------------------------- scenes
// [key, name, when it shows]
export const SCENES = [
  ['idle', 'Nothing up next', 'Between races, no heat waiting'],
  ['next', 'Up next', 'Between races: a heat waiting (in the between-races rotation)'],
  ['staging', 'On the start', 'Pilots staging: video check, gate check'],
  ['countdown', 'Countdown', 'The start countdown'],
  ['go', 'GO', 'The first moments of the race (Workflow: GO hold)'],
  ['racing', 'Racing', 'The race'],
  ['finish', 'Finish', 'After the race (a step of the after-race sequence)'],
  ['result', 'Result table', 'After the race (a step of the after-race sequence)'],
  ['bracket', 'Bracket', 'After a bracket heat, or in the between-races rotation'],
];
export const SCENE_KEYS = SCENES.map(s => s[0]);
// every scene of a layout: the built-in ones, then its own
export function sceneList(L) {
  const out = SCENES.map(([key, name, what]) => ({key, name, what, builtin: true}));
  for (const [key, s] of Object.entries(L.scenes || {})) if (s.custom) out.push({key, name: s.name || key, what: 'Your own scene: add it to the after-race steps or the between-races rotation', builtin: false});
  return out;
}
export const sceneName = (L, k) => sceneList(L).find(s => s.key === k)?.name || k;
const SCENE0 = {blur: 0, dim: 0, info: true, obs: ''};  // obs: the OBS scene the app switches to (Settings → OBS: switch with a layout)
export const sceneCfg = (L, k) => ({...SCENE0, ...(L.scenes?.[k] || {})});

// ---------------------------------------------------------------- the workflow: which scene shows now
// The steps after a race play from the moment it ends; a step marked "hold" stays until the result is confirmed,
// then plays its seconds. Then the between-races rotation loops until the next race starts its staging.
export function workflow() {
  let lastPhase = '', goUntil = 0, afterStart = 0, confirmAt = 0, betweenStart = 0, mode = '';
  const inBracket = (L, st, id) => L.bracket !== false && !!id && bracketHeats(st.ev).some(h => h.heat.id === id);
  return function at(L, st, now) {
    const ph = st.flow.phase, r = st.race, T = L.timing || {};
    if (ph === 'racing' && lastPhase === 'countdown') goUntil = now + (T.go_s ?? 1.5) * 1000;
    if (ph === 'results' && lastPhase !== 'results') {
      // a race just ended; opened mid-review: straight to the step that waits for the result
      afterStart = lastPhase ? now : now - 1e7;
      confirmAt = 0;
    }
    if (afterStart && !confirmAt && ((ph === 'finished' && lastPhase === 'results') || (ph === 'results' && r.phase === 'confirmed'))) confirmAt = now;
    lastPhase = ph;
    const res = {scene: 'idle', after: false, next: null, bk: null, staging: STAGING.includes(ph)};
    if (ph === 'countdown') { afterStart = 0; mode = ''; res.scene = 'countdown'; return res; }
    if (ph === 'racing') { afterStart = 0; mode = ''; res.scene = now < goUntil ? 'go' : 'racing'; return res; }
    if (res.staging || ph === 'idle') afterStart = 0;
    // after the race
    if (afterStart) {
      const bk = inBracket(L, st, r.heat_id), steps = (L.after || []).filter(s => s.when !== 'bracket' || bk);
      let t0 = afterStart, scene = null;
      for (const s of steps) {
        const d = Math.max(0, +s.s || 0) * 1000;
        if (s.hold) {
          if (!confirmAt) { scene = s.scene; break; }
          const end = Math.max(t0 + d, confirmAt + d);
          if (now < end) { scene = s.scene; break; }
          t0 = end;
        } else {
          if (now < t0 + d) { scene = s.scene; break; }
          t0 += d;
        }
      }
      // all played but still in review: the last step stays (the heat isn't "up next" again)
      if (!scene && ph === 'results' && !confirmAt && steps.length) scene = steps.at(-1).scene;
      if (scene) {
        mode = 'after';
        Object.assign(res, {scene, after: true, bk: {live: r.heat_id, kicker: 'Bracket'}});
        return res;
      }
      afterStart = 0;
    }
    // between races
    const n = upNext(st) || casualNext(st);
    res.next = n;
    if (res.staging) { mode = ''; res.scene = 'staging'; return res; }
    const nb = n && inBracket(L, st, n.heat?.id);
    const steps = (L.between || []).filter(s => +s.s > 0 && (s.scene !== 'next' || n) && (s.when !== 'bracket' || nb) && (s.scene !== 'bracket' || bracketHeats(st.ev).length));
    if (mode !== 'between') { mode = 'between'; betweenStart = now; }
    res.bk = {live: n?.heat?.id, kicker: 'Up next in the bracket'};
    if (!steps.length) { res.scene = n && (L.between || []).some(s => s.scene === 'next') ? 'next' : 'idle'; return res; }
    const total = steps.reduce((a, s) => a + s.s * 1000, 0);
    let t = (now - betweenStart) % total;
    for (const s of steps) { if (t < s.s * 1000) { res.scene = s.scene; return res; } t -= s.s * 1000; }
    res.scene = steps[0].scene;
    return res;
  };
}
// the heat to announce: the loaded one before it is raced, else the event's next heat waiting with its pilots
function upNext(st) {
  const ev = st.ev, h = st.state?.heat;
  if (!ev || !h) return null;
  const loaded = ev.heats.find(x => x.heat.id === h.id);
  if (loaded && (loaded.heat.status !== 'done' || st.race.phase !== 'confirmed')) return loaded;
  return ev.heats.find(x => x.heat.status !== 'done' && x.pilots.length && x.heat.id !== h.id) || null;
}
function casualNext(st) {  // a quick race session (no event), as an up-next card
  const c = st.state?.casual;
  if (!c?.on || st.state?.heat) return null;
  return {heat: {bracket_label: c.label}, sub: c.mode === 'duel' ? `Quick race · 1v1${c.best_of > 1 ? ` · best of ${c.best_of}` : ''}` : c.mode === 'race' ? `Quick race · ${c.pilots.length} pilots` : 'Quick race · solo',
    pilots: c.pilots.map(p => ({name: p.name, channel: p.channel, callsign: c.mode === 'duel' && c.best_of > 1 ? `${p.wins} win${p.wins === 1 ? '' : 's'}` : p.pb ? `PB ${p.pb.toFixed(2)}` : ''}))};
}
const heatLabel = h => h.heat.bracket_label || `${h.heat.kind === 'practice' ? 'Practice' : h.heat.kind === 'main' ? 'Main' : 'Qualifying'} ${h.heat.round} · Heat ${h.heat.number}`;
const counted = p => (p.passes || []).filter(q => q.counted && !q.removed).map(q => q.t);
function progress(r, lead, elapsed, result) {
  if (result) return 'Result';
  const left = r.time_s - elapsed;
  return r.mode === 'laps' ? `Lap ${Math.min((lead?.laps || 0) + 1, r.laps_target)} / ${r.laps_target}`
    : (r.mode === 'practice' || r.mode === 'unlimited') ? 'Practice' : left > 0 ? `${clock(left).replace(/\.\d$/, '')} left` : 'Final lap';
}

// ---------------------------------------------------------------- the theme
export const FONTS = ['Segoe UI', 'Segoe UI Variable Display', 'Segoe UI Black', 'Bahnschrift', 'Bahnschrift SemiBold Condensed', 'Arial', 'Arial Black',
  'Impact', 'Verdana', 'Tahoma', 'Trebuchet MS', 'Georgia', 'Cascadia Mono', 'Consolas', 'Courier New'];
export const THEME0 = {background: 'transparent', accent: '#f5b301', onAccent: '#18181b', panel: 'rgba(24, 24, 27, .86)', text: '#fafafa', text2: '#a1a1aa',
  p1: '#f5b301', p2: '#d4d4d8', p3: '#d08a4f', up: '#16a34a', down: '#dc2626', font: '', display: '', mono: '', gfonts: '', radius: 8, shadow: true, css: ''};
// any CSS colour at an opacity (the browser parses it)
function alpha(c, a) {
  const g = alpha.cv ||= document.createElement('canvas').getContext('2d');
  g.fillStyle = '#000';
  g.fillStyle = c || '#000';
  const v = g.fillStyle;  // "#rrggbb" or "rgba(r, g, b, a)"
  if (v[0] === '#') return `rgba(${parseInt(v.slice(1, 3), 16)}, ${parseInt(v.slice(3, 5), 16)}, ${parseInt(v.slice(5, 7), 16)}, ${a})`;
  const m = v.match(/[\d.]+/g) || [0, 0, 0, 1];
  return `rgba(${m[0]}, ${m[1]}, ${m[2]}, ${a * (m[3] ?? 1)})`;
}
// Google Fonts named in the theme ("Oswald, Bebas Neue"): each family's CSS fetched once (the PC running OBS needs
// the internet). Families differ in the weights they have, and asking for a missing one fails the whole request,
// so try the full range (variable fonts), then the usual weights, then the family's default.
const gfLoaded = new Map();  // family -> promise
export const gfontList = s => String(s || '').split(',').map(x => x.trim()).filter(Boolean).slice(0, 8);
export function webFonts(spec, doc = document) {
  for (const fam of gfontList(spec)) {
    if (gfLoaded.has(fam)) continue;
    const q = encodeURIComponent(fam).replace(/%20/g, '+');
    const tries = [`${q}:wght@100..900`, `${q}:wght@400;600;700;900`, `${q}:wght@400;700`, q];
    gfLoaded.set(fam, (async () => {
      for (const t of tries) {
        try {
          const r = await fetch(`https://fonts.googleapis.com/css2?family=${t}&display=swap`);
          if (!r.ok) continue;
          const st = doc.createElement('style');
          st.dataset.gfont = fam;
          st.textContent = await r.text();
          doc.head.append(st);
          return true;
        } catch { /* an error answer has no CORS header, so it throws: try the next form (offline: all fail) */ }
      }
      return false;
    })());
  }
}
export const webFontOk = fam => gfLoaded.get(fam) || Promise.resolve(false);
const fontStack = (f, dflt) => (f ? `"${f.replace(/"/g, '')}", ${dflt}` : dflt);
export function applyTheme(L, doc = document) {
  const t = {...THEME0, ...(L.theme || {})}, s = doc.documentElement.style;
  const set = (k, v) => s.setProperty(k, v);
  set('--accent', t.accent); set('--on-accent', t.onAccent); set('--overlay', t.panel); set('--text', t.text); set('--text-2', t.text2);
  set('--p1', t.p1); set('--p2', t.p2); set('--p3', t.p3); set('--up', t.up); set('--down', t.down);
  for (const a of [35, 55, 80]) set(`--p1-${a}`, alpha(t.p1, a / 100));  // the P1 glow (no color-mix in older OBS)
  set('--accent-28', alpha(t.accent, .28));
  set('--font', fontStack(t.font, '"Segoe UI Variable Text", "Segoe UI", system-ui, sans-serif'));
  set('--font-display', fontStack(t.display || t.font, '"Segoe UI Variable Display", "Segoe UI", system-ui, sans-serif'));
  set('--mono', fontStack(t.mono, '"Cascadia Mono", Consolas, ui-monospace, monospace'));
  const r = Math.max(0, +t.radius || 0);
  set('--r-sm', `calc(1vh * ${(r * 0.75 / 10.8).toFixed(3)})`); set('--r-md', `calc(1vh * ${(r / 10.8).toFixed(3)})`);
  set('--shadow', t.shadow ? '0 .8vh 2.4vh rgba(0, 0, 0, .4)' : 'none');
  doc.body.style.background = t.background || 'transparent';
  webFonts(t.gfonts, doc);
  let css = doc.getElementById('lk-css');
  if (!css) { css = doc.createElement('style'); css.id = 'lk-css'; doc.head.append(css); }
  if (css.textContent !== (t.css || '')) css.textContent = t.css || '';
}

// ---------------------------------------------------------------- widgets
// Each: {name, what, size [w, h], props: [{k, label, type: bool|select|number|text|textarea|color|image, ...}],
// mount(el, w) -> {update(ctx), tick?(ctx), event?(e), destroy?()}}. `el` is the widget's inner box.
const P = (k, label, type, def, more = {}) => ({k, label, type, def, ...more});
export const STYLE = [
  P('scale', 'Size', 'number', 1, {min: 0.3, max: 4, step: 0.05, hint: 'text and parts'}),
  P('opacity', 'Opacity', 'number', 1, {min: 0, max: 1, step: 0.05}),
  P('anim', 'Comes in', 'select', 'fade', {options: [['fade', 'Fade'], ['up', 'Slide up'], ['down', 'Slide down'], ['left', 'Slide from the right'], ['right', 'Slide from the left'], ['zoom', 'Zoom'], ['none', 'Cut (no animation)']]}),
  P('animS', 'Animation seconds', 'number', 0.4, {min: 0, max: 3, step: 0.05}),
  P('panel', 'Panel colour', 'color', '', {hint: 'empty: the theme\'s'}),
  P('accent', 'Accent colour', 'color', '', {hint: 'empty: the theme\'s'}),
  P('color', 'Text colour', 'color', '', {hint: 'empty: the theme\'s'}),
  P('font', 'Font', 'font', '', {hint: 'empty: the theme\'s'}),
];

const tileInfo = [['pos', 'Position'], ['move', 'Up / down arrows'], ['lap', 'Lap counter'], ['timer', 'Lap timer'], ['name', 'Name'], ['channel', 'Channel'],
  ['last', 'Last lap'], ['best', 'Best lap'], ['gap', 'Gap'], ['stamp', 'Final place stamp'], ['flash', 'Gate flash'], ['glow', 'P1 glow']];

export const WIDGETS = {
  video: {name: 'Pilot video', what: 'Every pilot in the race as tiles (laid out by how many fly), or one pilot by slot or race position, with their timing on each tile.', size: [960, 720],
    props: [P('pick', 'Which pilots', 'select', 'all', {options: [['all', 'Everyone in the race'], ['pos', 'The pilot in race position…'], ['slot', 'The pilot in slot…']]}),
      P('n', 'Position / slot', 'number', 1, {min: 1, max: 8, step: 1, show: p => p.pick !== 'all'}),
      P('order', 'Tile order', 'select', 'position', {options: [['position', 'Race position (tiles slide)'], ['slot', 'Slot order (stable)']], show: p => p.pick === 'all'}),
      P('aspect', 'Picture', 'select', '4:3', {options: [['4:3', '4:3 (whole picture)'], ['fill', 'Fill the box (crops)']]}),
      P('gap', 'Gap between tiles', 'number', 13, {min: 0, max: 80, step: 1, show: p => p.pick === 'all'}),
      P('tradius', 'Tile corners', 'number', 17, {min: 0, max: 80, step: 1}),
      ...tileInfo.map(([k, l]) => P(k, l, 'bool', true, {group: 'On each tile'}))],
    mount: mountVideo},
  header: {name: 'Heat title', what: 'The event, the heat, Lap 2 / 3 or the time left, PROVISIONAL, and the race clock.', size: [1920, 92],
    props: [P('kicker', 'Event name', 'bool', true), P('title', 'Heat', 'bool', true), P('prog', 'Lap / time left', 'bool', true), P('prov', 'Provisional', 'bool', true), P('clock', 'Race clock', 'bool', true)],
    mount: mountHeader},
  clock: {name: 'Clock', what: 'The race clock (counts during the race, stays at the end), or the time of day.', size: [260, 80],
    props: [P('show', 'Shows', 'select', 'race', {options: [['race', 'Race clock'], ['left', 'Time left (timed races)'], ['wall', 'Time of day']]}), P('box', 'On a panel', 'bool', true)],
    mount: mountClock},
  upnext: {name: 'Up next', what: 'The heat waiting: its name and pilots (with channel). "On the start" while pilots stage.', size: [884, 520],
    props: [P('kicker', 'Heading', 'text', '', {hint: 'empty: Up next / On the start'}), P('sub', 'Event line', 'bool', true), P('num', 'Numbers', 'bool', true),
      P('cs', 'Call signs', 'bool', true), P('ch', 'Channels', 'bool', true), P('valign', 'In the box', 'select', 'center', {options: [['center', 'Centred'], ['start', 'Top'], ['end', 'Bottom']]})],
    mount: mountNext},
  countdown: {name: 'Countdown', what: '"Get ready" during the countdown, then "GO".', size: [600, 400],
    props: [P('ready', 'Countdown text', 'text', 'Get ready'), P('sub', 'Small line', 'text', 'Start on the tone'), P('go', 'Start text', 'text', 'GO')],
    mount: mountCountdown},
  tower: {name: 'Timing tower', what: 'Live standings: position, pilot, laps and the gap (best 3 in qualifying, best lap in practice).', size: [576, 420],
    props: [P('head', 'Heading with clock', 'bool', true), P('laps', 'Laps', 'bool', true), P('gap', 'Gap', 'bool', true), P('last', 'Last lap', 'bool', false), P('best', 'Best lap', 'bool', false),
      P('ch', 'Channel', 'bool', false)],
    mount: mountTower},
  result: {name: 'Result table', what: 'The race lap by lap: holeshot, every lap, best, best 3, time, gap (as on the Race day sources).', size: [1728, 880],
    props: [P('fit', 'Shrink to fit the box', 'bool', true)], mount: mountResult},
  bracket: {name: 'Bracket', what: 'The event\'s mains bracket, the heat just raced (or up next) outlined.', size: [1844, 950],
    props: [P('head', 'Heading', 'bool', true)], mount: mountBracket},
  text: {name: 'Text', what: 'Your words, with live parts: {event} {heat} {next} {leader} {progress} {time} {date}.', size: [700, 100],
    props: [P('text', 'Text', 'textarea', '{event}'), P('fs', 'Font size', 'number', 4, {min: 0.5, max: 30, step: 0.1, hint: '% of the height'}),
      P('weight', 'Weight', 'select', '600', {options: [['400', 'Regular'], ['600', 'Semibold'], ['700', 'Bold'], ['900', 'Black']]}),
      P('align', 'Align', 'select', 'left', {options: [['left', 'Left'], ['center', 'Centre'], ['right', 'Right']]}),
      P('valign', 'Vertical', 'select', 'center', {options: [['start', 'Top'], ['center', 'Middle'], ['end', 'Bottom']]}),
      P('upper', 'CAPITALS', 'bool', false), P('box', 'On a panel', 'bool', false), P('shadow', 'Text shadow', 'bool', true)],
    mount: mountText},
  image: {name: 'Image', what: 'A logo, a sponsor, a frame (PNG with transparency works).', size: [400, 200],
    props: [P('src', 'Image', 'image', ''), P('fit', 'Fit', 'select', 'contain', {options: [['contain', 'Whole image'], ['cover', 'Fill (crops)'], ['fill', 'Stretch']]})],
    mount: mountImage},
  rotator: {name: 'Sponsors', what: 'Several images (sponsor logos, ads) taking turns. Every source showing it is on the same image at the same moment.', size: [480, 240],
    props: [P('srcs', 'Images', 'images', []), P('every', 'Seconds each', 'number', 8, {min: 1, max: 120, step: 1}),
      P('trans', 'Change', 'select', 'fade', {options: [['fade', 'Cross-fade'], ['slide', 'Slide'], ['cut', 'Cut']]}),
      P('fit', 'Fit', 'select', 'contain', {options: [['contain', 'Whole image'], ['cover', 'Fill (crops)'], ['fill', 'Stretch']]})],
    mount: mountRotator},
  box: {name: 'Shape', what: 'A panel, a bar or a frame behind other widgets.', size: [600, 200],
    props: [P('fill', 'Fill', 'color', 'rgba(24, 24, 27, .86)'), P('fill2', 'Gradient to', 'color', '', {hint: 'empty: plain'}),
      P('angle', 'Gradient angle', 'number', 90, {min: 0, max: 360, step: 5, show: p => !!p.fill2}),
      P('border', 'Border', 'color', ''), P('bw', 'Border width', 'number', 0, {min: 0, max: 40, step: 1}), P('radius', 'Corners', 'number', 8, {min: 0, max: 540, step: 1}),
      P('blur', 'Blur what is behind', 'number', 0, {min: 0, max: 60, step: 1, hint: 'inside this source only'}), P('shadowOn', 'Shadow', 'bool', false)],
    mount: mountBox},
  scrim: {name: 'Darken', what: 'Darkens everything under it (on a transparent source: the OBS scene below).', size: [1920, 1080],
    props: [P('amount', 'Darkness', 'number', 0.6, {min: 0, max: 1, step: 0.05}), P('vignette', 'Darker at the edges', 'bool', true)],
    mount: mountScrim},
  embed: {name: 'Other source', what: 'Another Play League OBS page inside this one: leaderboard, league table, bracket, replay, one pilot\'s feed.', size: [960, 540],
    props: [P('page', 'Page', 'select', '/overlay/board?event=current&top=10', {options: [['/overlay/board?event=current&top=10', 'Leaderboard (the loaded event)'],
      ['/overlay/board?league=current&top=10', 'League table (the loaded event\'s league)'], ['/overlay/bracket?event=current', 'Bracket (full page)'], ['/replay/out', 'Replay'],
      ['/overlay/race', 'Race standings'], ['custom', 'Another address…']]}),
      P('url', 'Address', 'text', '/pilot/1', {show: p => p.page === 'custom', hint: 'a path on this app, e.g. /pilot/1'})],
    mount: mountEmbed},
};
export function widgetDefaults(type) {
  const d = WIDGETS[type], props = {}, style = {};
  for (const p of d.props) props[p.k] = p.def;
  for (const p of STYLE) style[p.k] = p.def;
  return {props, style};
}

// ---- the video tiles (the Race day all-pilots source)
const TILE_HTML = `<canvas></canvas><div class="nosig hidden">NO SIGNAL</div><div class="pos hidden"></div><div class="move"></div>
  <div class="lap hidden"><b></b><span class="cur"></span></div>
  <div class="bar"><div class="tag"><span class="nm"></span><span class="ch"></span></div>
    <div class="stats"><div class="stat" data-k="last"></div><div class="stat" data-k="best"></div><div class="stat" data-k="gap"></div></div></div>
  <div class="stamp"></div><div class="flash"></div>`;
function gapOf(p, lead, r) {  // behind the leader at the same lap (laps / timed); best 3 laps; best lap (practice)
  if (r.mode === 'best3') return p.best3_s ? ['best 3', p.best3_s.toFixed(2)] : null;
  if ((r.mode === 'practice' || r.mode === 'unlimited') || !lead || p === lead) return null;
  const a = counted(p), b = counted(lead);
  if (a.length < 2) return null;
  const k = a.length - 1;
  return k < b.length ? ['gap', `+${(a[k] - b[k]).toFixed(2)}`] : null;
}
function mountVideo(el, w) {
  el.innerHTML = '<div class="vt"></div>';
  const host = el.firstChild, T = new Map();
  let feed = null, feedSig = '', last = null;
  const tile = slot => {
    let t = T.get(slot);
    if (t) return t;
    const e = document.createElement('div');
    e.className = 'lt';
    e.innerHTML = TILE_HTML;
    host.append(e);
    t = {slot, el: e, cv: e.querySelector('canvas'), prev: 0, moveUntil: 0, q: s => e.querySelector(s)};
    T.set(slot, t);
    return t;
  };
  const shown = () => !el.parentNode?.classList.contains('off');
  function layout(n, p) {  // the column count that gives the biggest tiles; a short last row is centred
    const bw = host.clientWidth, bh = host.clientHeight, gap = (p.pick === 'all' ? +p.gap || 0 : 0) * innerHeight / H;
    if (p.aspect === 'fill' && n === 1) return [{x: 0, y: 0, w: bw, h: bh}];
    let best = null;
    for (let cols = 1; cols <= Math.max(1, n); cols++) {
      const rows = Math.ceil(n / cols);
      const tw = Math.min((bw - (cols - 1) * gap) / cols, ((bh - (rows - 1) * gap) / rows) * 4 / 3);
      if (!best || tw > best.tw + .5) best = {cols, rows, tw, th: tw * 3 / 4};
    }
    const {cols, rows, tw, th} = best, out = [];
    const top = (bh - (rows * th + (rows - 1) * gap)) / 2;
    for (let i = 0; i < n; i++) {
      const r = Math.floor(i / cols), inRow = r === rows - 1 ? n - r * cols : cols;
      const left = (bw - (inRow * tw + (inRow - 1) * gap)) / 2;
      out.push({x: left + (i % cols) * (tw + gap), y: top + r * (th + gap), w: tw, h: th});
    }
    return out;
  }
  return {
    update(ctx) {
      last = ctx;
      const p = w.props, {st, r, racers, live, result, racing, now} = ctx, cfg = ctx.cfg;
      let slots = live ? racers.map(x => x.slot) : st.slots.filter(s => s.used).map(s => s.slot);
      let order = slots.slice().sort((a, b) => a - b);
      const pos = s => { const x = racers.find(q => q.slot === s); return x && x.status === 'ok' ? x.position : 99 + s; };
      if (live && (p.order !== 'slot' || p.pick === 'pos')) order = slots.slice().sort((a, b) => pos(a) - pos(b));
      if (p.pick === 'slot') order = [Math.max(1, +p.n || 1)];
      else if (p.pick === 'pos') order = order[(+p.n || 1) - 1] ? [order[(+p.n || 1) - 1]] : [];
      host.style.setProperty('--blur', cfg.blur || 0);
      host.style.setProperty('--bright', 1 - (cfg.dim || 0));
      host.style.setProperty('--zoom', cfg.blur ? 1 + Math.min(.1, cfg.blur * .045) : 1);
      host.style.setProperty('--tr', `${(+p.tradius || 0) * innerHeight / H}px`);
      host.classList.toggle('under', !cfg.info);
      host.classList.toggle('fill', p.aspect === 'fill');
      for (const [k] of tileInfo) host.classList.toggle('no-' + k, p[k] === false);
      const sig = order.slice().sort((a, b) => a - b).join(',');
      if (sig !== feedSig) {
        feedSig = sig;
        feed?.close();
        feed = order.length ? video(order.slice().sort((a, b) => a - b), s => (shown() ? T.get(s)?.cv : null)) : null;
      }
      for (const s of order) tile(s);
      for (const [s, t] of T) if (!order.includes(s)) { t.el.remove(); T.delete(s); }
      const Lb = layout(order.length, p);
      order.forEach((s, i) => {
        const t = T.get(s), box = Lb[i], x = racers.find(q => q.slot === s), sl = st.slots.find(q => q.slot === s) || {};
        const u = box.h / 100;
        Object.assign(t.el.style, {left: box.x + 'px', top: box.y + 'px', width: box.w + 'px', height: box.h + 'px'});
        t.el.style.setProperty('--u', u + 'px');
        const ok = x && x.status === 'ok', ps = ok ? x.position : 0;
        if (racing && ok && t.prev && ps !== t.prev && ps && now > 2500) { t.move = t.prev - ps; t.moveUntil = now + (ctx.L.timing?.move_s ?? 4) * 1000; }
        if (racing && ok) t.prev = ps;
        if (ctx.scene === 'countdown') { t.prev = 0; t.moveUntil = 0; }
        t.el.className = 'lt' + (live && ps ? ` p${ps}` : '') + (live && ps === 1 && x.laps > 0 ? ' lead' : '');
        t.q('.nosig').classList.toggle('hidden', !!sl.live || !sl.used || ctx.demo);
        t.q('.pos').classList.toggle('hidden', !live || !x);
        t.q('.pos').textContent = !x ? '' : ok ? ps : x.status.toUpperCase();
        const mv = t.q('.move'), showMove = now < t.moveUntil && t.move;
        mv.className = 'move' + (showMove ? ' on ' + (t.move > 0 ? 'up' : 'down') : '');
        if (showMove) mv.textContent = (t.move > 0 ? '▲' : '▼') + Math.abs(t.move);
        mv.style.left = `calc(3% + ${p.pos === false ? 0 : t.q('.pos').offsetWidth}px + ${u * 1.2}px)`;
        t.q('.nm').textContent = x?.name || sl.name || '';
        t.q('.ch').textContent = sl.channel || x?.channel || '';
        const lap = t.q('.lap');
        lap.classList.toggle('hidden', !live || !x);
        if (x) {
          const n = counted(x).length, fin = x.finished;
          lap.classList.toggle('done', fin);
          lap.querySelector('b').textContent = !n ? 'START' : r.mode === 'laps' ? (fin ? `${r.laps_target}/${r.laps_target} ✓` : `LAP ${Math.min(x.laps + 1, r.laps_target)}/${r.laps_target}`) : `LAP ${x.laps + (fin ? 0 : 1)}`;
          t.lastPass = n ? counted(x).at(-1) : null;
          t.timing = racing && n > 0 && !fin && x.status === 'ok';
          if (!t.timing) lap.querySelector('.cur').textContent = fin && r.mode === 'laps' ? secs(x.finish_s + (x.penalty_s || 0)) : '';
        } else t.timing = false;
        const stat = (k, v) => { t.q(`[data-k="${k}"]`).innerHTML = v ? `<small>${v[0]}</small>${v[1]}` : ''; };
        stat('last', live && x?.last_s > 0 ? ['last', secs(x.last_s)] : null);
        stat('best', live && x?.best_s > 0 ? ['best', secs(x.best_s)] : null);
        stat('gap', live && x ? gapOf(x, ctx.lead, r) : null);
        const stamp = t.q('.stamp');
        const on = x && ((result && r.mode !== 'practice') || (racing && x.finished && r.mode === 'laps') || (live && x.status !== 'ok'));
        stamp.className = 'stamp' + (on ? ' on' : '') + (x && x.status !== 'ok' ? ' out' : ps <= 3 ? ` s${ps}` : '');
        if (on) stamp.innerHTML = x.status !== 'ok' ? x.status.toUpperCase() : `${ord(ps).toUpperCase()}<small>${result ? (r.phase === 'review' ? 'PROVISIONAL' : 'FINAL') : 'FINISHED'}</small>`;
      });
    },
    tick(ctx) {
      const e = ctx.elapsed();
      for (const t of T.values()) if (t.timing && t.lastPass != null) t.q('.lap .cur').textContent = Math.max(0, e - t.lastPass).toFixed(1);
    },
    event(e) {
      if (e.type !== 'pass') return;
      const f = T.get(e.slot)?.q('.flash');
      if (f) { f.classList.remove('go'); void f.offsetWidth; f.classList.add('go'); }
    },
    resize() { if (last) this.update(last); },
    destroy() { feed?.close(); },
  };
}

function mountHeader(el, w) {
  el.innerHTML = '<div class="hd"><div class="hd-l"><div class="kicker"></div><div class="title"></div></div><span class="prog"></span><span class="prov"></span><span class="clock"></span></div>';
  const q = s => el.querySelector(s);
  let show = false;
  return {
    update(ctx) {
      const p = w.props, {st, r, live, result} = ctx;
      const ev = st.ev?.event?.name || st.state?.heat?.event || '';
      q('.kicker').textContent = p.kicker === false ? '' : live ? (r.event || ev) : ev;
      q('.title').textContent = p.title === false ? '' : live ? r.heat || 'Race' : (st.state?.heat?.label || st.state?.casual?.label || '');
      q('.prog').textContent = p.prog === false || !live ? '' : progress(r, ctx.lead, ctx.elapsed(), result);
      q('.prov').textContent = p.prov !== false && result && r.phase === 'review' ? 'provisional' : '';
      show = p.clock !== false && live && !!r.id && (ctx.scene === 'racing' || ctx.scene === 'go' || ctx.scene === 'finish');
      this.tick(ctx);
    },
    tick(ctx) { q('.clock').textContent = show ? clock(ctx.elapsed()) : ''; },
  };
}
function mountClock(el, w) {
  el.innerHTML = '<div class="ck"></div>';
  const c = el.firstChild;
  return {
    update(ctx) { c.classList.toggle('plain', w.props.box === false); this.tick(ctx); },
    tick(ctx) {
      const s = w.props.show, r = ctx.r;
      let t = '';
      if (s === 'wall') t = new Date().toLocaleTimeString([], {hour: '2-digit', minute: '2-digit'});
      else if (r.id && ctx.live) {
        const e = ctx.elapsed();
        t = s === 'left' ? (r.mode === 'laps' || (r.mode === 'practice' || r.mode === 'unlimited') ? clock(e) : clock(Math.max(0, r.time_s - e))) : clock(e);
      }
      if (c.textContent !== t) c.textContent = t;
      c.classList.toggle('blank', !t);
    },
  };
}
function mountNext(el, w) {
  el.innerHTML = '<div class="nx-wrap"><div class="panel nx"></div></div>';
  const box = el.querySelector('.nx');
  return {
    update(ctx) {
      const p = w.props, h = ctx.next;
      el.firstChild.style.justifyContent = p.valign === 'start' ? 'flex-start' : p.valign === 'end' ? 'flex-end' : 'center';
      if (!h) { box.innerHTML = ''; return; }
      const html = `<div class="ph"><div class="kicker">${esc(p.kicker || (ctx.staging ? 'On the start' : 'Up next'))}</div><div class="title">${esc(heatLabel(h))}</div>
          ${p.sub === false ? '' : `<div class="sub">${esc(h.sub || ctx.st.ev?.event.name || '')}</div>`}</div>
        ${h.pilots.map((x, i) => `<div class="line${p.num === false ? ' nonum' : ''}">${p.num === false ? '' : `<span class="badge">${i + 1}</span>`}<span>${esc(x.name)}${p.cs !== false && x.callsign ? `<span class="cs">${esc(x.callsign)}</span>` : ''}</span>
          <span class="ch">${p.ch === false ? '' : esc(x.channel)}</span></div>`).join('')}`;
      if (box.innerHTML !== html) box.innerHTML = html;
    },
  };
}
function mountCountdown(el, w) {
  el.innerHTML = '<div class="cd-wrap"><div class="panel cd"><b></b><span></span></div></div>';
  const cd = el.querySelector('.cd');
  return {
    update(ctx) {
      const go = ctx.scene === 'go' || (ctx.st.flow.phase === 'racing');
      cd.classList.toggle('go', go);
      cd.querySelector('b').textContent = go ? w.props.go : w.props.ready;
      cd.querySelector('span').textContent = go ? '' : w.props.sub;
    },
  };
}
function mountTower(el, w) {
  el.innerHTML = '<div class="panel tw"></div>';
  const box = el.firstChild;
  let flashSlot = 0, flashAt = 0;
  const gap = (p, lead, r) => {
    if (r.mode === 'best3') return p.best3_s ? p.best3_s.toFixed(2) : '–';
    if ((r.mode === 'practice' || r.mode === 'unlimited')) return secs(p.best_s);
    if (p === lead) return p.laps ? 'Leader' : '';
    const a = counted(p), b = counted(lead);
    if (!p.laps || a.length < 2) return '';
    const k = a.length - 1;
    return k < b.length ? `+${(a[k] - b[k]).toFixed(2)}` : '';
  };
  return {
    update(ctx) {
      const p = w.props, r = ctx.r, rows = r.pilots.filter(x => x.in).sort((a, b) => a.position - b.position), lead = rows[0];
      const cols = ['calc(var(--k) * 3.6)', '1fr'];
      if (p.ch) cols.push('auto');
      if (p.laps !== false) cols.push('calc(var(--k) * 5)');
      if (p.last) cols.push('calc(var(--k) * 8)');
      if (p.best) cols.push('calc(var(--k) * 8)');
      if (p.gap !== false) cols.push('calc(var(--k) * 9)');
      box.style.setProperty('--cols', cols.join(' '));
      const fl = performance.now() - flashAt < 700;
      box.innerHTML = (p.head === false ? '' : `<div class="ph tw-h"><div><div class="kicker">${esc(r.heat || 'Race')}</div><div class="prog">${progress(r, lead, ctx.elapsed(), ctx.result)}</div></div><span class="clock"></span></div>`)
        + rows.map(x => `<div class="row p${x.position}${x.finished ? ' done' : ''}${x.slot === flashSlot && fl ? ' flash' : ''}">
          <span class="badge">${x.status !== 'ok' ? '–' : x.position}</span><span class="nm">${esc(x.name)}</span>${p.ch ? `<span class="chn">${esc(x.channel || '')}</span>` : ''}
          ${p.laps !== false ? `<span class="laps">${x.laps}${x.finished && r.mode === 'laps' ? '✓' : ''}</span>` : ''}
          ${p.last ? `<span class="num">${secs(x.last_s)}</span>` : ''}${p.best ? `<span class="num">${secs(x.best_s)}</span>` : ''}
          ${p.gap !== false ? `<span class="gap">${gap(x, lead, r)}</span>` : ''}</div>`).join('');
      this.tick(ctx);
    },
    tick(ctx) { const c = box.querySelector('.clock'); if (c) c.textContent = ctx.r.id ? clock(ctx.elapsed()) : ''; },
    event(e) { if (e.type === 'pass') { flashSlot = e.slot; flashAt = performance.now(); } },
  };
}
function mountResult(el, w) {
  el.innerHTML = '<div class="rs-wrap"><div class="rt"></div></div>';
  const rt = el.querySelector('.rt');
  let html = '';
  const fit = () => {
    rt.style.transform = 'none';
    if (w.props.fit === false) return;
    const s = Math.min(1, el.clientWidth / Math.max(1, rt.offsetWidth), el.clientHeight / Math.max(1, rt.offsetHeight));
    rt.style.transform = `scale(${s})`;
  };
  return {
    update(ctx) {
      const h = ctx.r.pilots.some(p => p.in) ? resultTable(ctx.r) : '';
      if (h !== html) { html = h; rt.innerHTML = h; fit(); }
    },
    resize: fit,
  };
}
function mountBracket(el, w) {
  el.innerHTML = '<div class="bkv"><div class="bkv-h"></div><div class="bkv-t"></div><div class="bk"></div></div>';
  const q = s => el.querySelector(s);
  let html = '', lastEv = null;
  return {
    update(ctx) {
      const ev = ctx.st.ev, live = ctx.bk?.live;
      lastEv = ev;
      q('.bkv-h').textContent = w.props.head === false ? '' : ctx.bk?.kicker || 'Bracket';
      q('.bkv-t').textContent = w.props.head === false ? '' : `${ev?.event?.name || ''} · Mains`;
      const h = bracketHtml(ev, live);
      if (h !== html) { html = h; q('.bk').innerHTML = h; }
      if (!el.parentNode?.classList.contains('off')) fitBracket(q('.bk'), ev, 1.4);
    },
    resize() { html = ''; },
    shown() { fitBracket(q('.bk'), lastEv, 1.4); },
  };
}
function tokens(ctx) {
  const {st, r} = ctx, ev = st.ev?.event?.name || st.state?.heat?.event || '', d = new Date();
  const lead = ctx.lead;
  return {
    event: ev,
    heat: ctx.live ? r.heat || '' : st.state?.heat?.label || st.state?.casual?.label || '',
    next: ctx.next ? heatLabel(ctx.next) : '',
    leader: lead?.name || '',
    progress: ctx.live ? progress(r, lead, ctx.elapsed(), ctx.result) : '',
    time: d.toLocaleTimeString([], {hour: '2-digit', minute: '2-digit'}),
    date: d.toLocaleDateString([], {day: 'numeric', month: 'long', year: 'numeric'}),
  };
}
function mountText(el, w) {
  el.innerHTML = '<div class="tx"><span></span></div>';
  const tx = el.firstChild, sp = tx.firstChild;
  return {
    update(ctx) {
      const p = w.props, tk = tokens(ctx);
      const t = String(p.text ?? '').replace(/\{(\w+)\}/g, (m, k) => (k in tk ? tk[k] : m));
      if (sp.textContent !== t) sp.textContent = t;
      Object.assign(tx.style, {textAlign: p.align, justifyContent: p.valign === 'start' ? 'flex-start' : p.valign === 'end' ? 'flex-end' : 'center',
        fontSize: `calc(var(--k) * ${+p.fs || 4})`, fontWeight: p.weight, textTransform: p.upper ? 'uppercase' : 'none'});
      tx.classList.toggle('boxed', !!p.box);
      tx.classList.toggle('shad', p.shadow !== false);
    },
  };
}
function mountImage(el, w) {
  el.innerHTML = '<img class="im" alt="">';
  const im = el.firstChild;
  return {
    update() {
      const src = w.props.src || '';
      if (im.getAttribute('src') !== src) { if (src) im.src = src; else im.removeAttribute('src'); }
      im.style.objectFit = w.props.fit || 'contain';
      im.classList.toggle('blank', !src);
    },
  };
}
function mountRotator(el, w) {
  el.innerHTML = '<div class="ro"></div>';
  const box = el.firstChild;
  let sig = '', cur = -1;
  return {
    update() { this.tick(); },
    tick() {
      const p = w.props, srcs = (p.srcs || []).filter(Boolean), every = Math.max(1, +p.every || 8);
      const s = srcs.length + '|' + srcs.map(x => x.length + x.slice(-16)).join() + p.fit;
      if (s !== sig) {
        sig = s; cur = -1;
        box.innerHTML = srcs.map(x => `<img alt="" src="${x.replace(/"/g, '&quot;')}" style="object-fit:${p.fit || 'contain'}">`).join('');
      }
      box.dataset.t = p.trans || 'fade';
      if (!srcs.length) return;
      const i = Math.floor(Date.now() / 1000 / every) % srcs.length;  // the wall clock: every source agrees
      if (i === cur) return;
      const prev = cur;
      cur = i;
      [...box.children].forEach((im, k) => { im.className = k === i ? 'on' : k === prev ? 'was' : ''; });
    },
  };
}
function mountBox(el, w) {
  el.innerHTML = '<div class="bx"></div>';
  const b = el.firstChild;
  return {
    update() {
      const p = w.props, k = innerHeight / H;
      Object.assign(b.style, {
        background: p.fill2 ? `linear-gradient(${+p.angle || 0}deg, ${p.fill || 'transparent'}, ${p.fill2})` : p.fill || 'transparent',
        border: +p.bw > 0 && p.border ? `${p.bw * k}px solid ${p.border}` : 'none',
        borderRadius: `${(+p.radius || 0) * k}px`,
        backdropFilter: +p.blur > 0 ? `blur(${p.blur * k}px)` : 'none',
        boxShadow: p.shadowOn ? 'var(--shadow)' : 'none'});
    },
  };
}
function mountScrim(el, w) {
  el.innerHTML = '<div class="sc"></div>';
  const s = el.firstChild;
  return {
    update() {
      const a = Math.max(0, Math.min(1, +w.props.amount || 0));
      s.style.background = w.props.vignette === false ? `rgba(0, 0, 0, ${a})` : `radial-gradient(ellipse at center, rgba(0, 0, 0, ${a * .7}), rgba(0, 0, 0, ${Math.min(1, a * 1.2)}))`;
    },
  };
}
function mountEmbed(el, w) {
  el.innerHTML = '<iframe class="em" title="source"></iframe>';
  const f = el.firstChild;
  let src = '';
  return {
    update(ctx) {
      let u = w.props.page === 'custom' ? String(w.props.url || '') : w.props.page;
      if (!u.startsWith('/')) u = '/' + u;  // this app's pages only
      if (ctx.demo) u += (u.includes('?') ? '&' : '?') + 'demo=1';
      if (u !== src) { src = u; f.src = u; }
    },
  };
}

// ---------------------------------------------------------------- presets: the Race day sources, rebuilt
let wid = 0;
export const newId = () => Date.now().toString(36).slice(-5) + (++wid).toString(36) + Math.random().toString(36).slice(2, 5);
function wgt(type, name, x, y, w, h, scenes, props = {}, style = {}) {
  const d = widgetDefaults(type);
  return {id: newId(), type, name, x, y, w, h, scenes, props: {...d.props, ...props}, style: {...d.style, ...style}};
}
const AFTER0 = [{scene: 'finish', s: 6}, {scene: 'result', s: 25, hold: true}, {scene: 'bracket', s: 15, when: 'bracket'}];
const BETWEEN0 = [{scene: 'next', s: 20}, {scene: 'bracket', s: 12, when: 'bracket'}];
const ALL = SCENE_KEYS;
export const PRESETS = [
  {id: 'preset-grid', name: 'Race day (all pilots)', what: 'Every pilot\'s video with the race day on it: the all-pilots source as a starting point.',
    make: () => ({theme: {...THEME0}, timing: {go_s: 1.5, move_s: 4}, bracket: true, after: clone(AFTER0), between: clone(BETWEEN0),
      scenes: {next: {blur: .9, dim: .28, info: false}, staging: {blur: .9, dim: .28, info: false}, result: {blur: 1.8, dim: .55, info: false}, bracket: {blur: 1.8, dim: .55, info: false}},
      widgets: [
        wgt('video', 'Pilot tiles', 23, 92, 1874, 972, ALL),
        wgt('header', 'Heat title', 0, 0, 1920, 92, ALL),
        wgt('upnext', 'Up next', 518, 160, 884, 800, ['next', 'staging']),
        wgt('countdown', 'Countdown', 660, 340, 600, 400, ['countdown', 'go']),
        wgt('result', 'Result table', 60, 110, 1800, 940, ['result']),
        wgt('bracket', 'Bracket', 38, 97, 1844, 950, ['bracket']),
      ]})},
  {id: 'preset-auto', name: 'Race day (transparent)', what: 'The all-in-one overlay on a transparent background, to go over your own OBS scene.',
    make: () => ({theme: {...THEME0}, timing: {go_s: 1.5, move_s: 4}, bracket: true, after: clone(AFTER0), between: clone(BETWEEN0), scenes: {},
      widgets: [
        wgt('scrim', 'Darken', 0, 0, 1920, 1080, ['result', 'bracket']),
        wgt('upnext', 'Up next', 518, 140, 884, 800, ['next', 'staging']),
        wgt('countdown', 'Countdown', 660, 340, 600, 400, ['countdown', 'go']),
        wgt('tower', 'Timing tower', 38, 32, 576, 460, ['racing']),
        wgt('result', 'Result table', 60, 70, 1800, 940, ['finish', 'result']),
        wgt('bracket', 'Bracket', 38, 97, 1844, 950, ['bracket']),
      ]})},
  {id: 'preset-blank', name: 'Blank (transparent)', what: 'Nothing on it yet: build your own from the widgets.',
    make: () => ({theme: {...THEME0}, timing: {go_s: 1.5, move_s: 4}, bracket: true, after: clone(AFTER0), between: clone(BETWEEN0), scenes: {}, widgets: []})},
];
export function preset(id) {
  const p = PRESETS.find(x => x.id === id);
  return p ? {v: 1, id: p.id, name: p.name, preset: true, ...p.make()} : null;
}
// a layout made complete (older files, missing parts) so the engine and the editor can rely on every field
export function normalize(L) {
  L = {v: 1, theme: {}, timing: {}, scenes: {}, after: [], between: [], widgets: [], bracket: true, ...L};
  L.theme = {...THEME0, ...L.theme};
  L.timing = {go_s: 1.5, move_s: 4, ...L.timing};
  L.widgets = L.widgets.filter(w => WIDGETS[w.type]).map(w => {
    const d = widgetDefaults(w.type);
    return {id: w.id || newId(), name: w.name || WIDGETS[w.type].name, x: 0, y: 0, w: 400, h: 200, scenes: [...ALL], ...w, props: {...d.props, ...w.props}, style: {...d.style, ...w.style}};
  });
  return L;
}
export async function loadLayout(id) {
  if (!id) return null;
  if (id.startsWith('preset-')) return preset(id);
  const r = await fetch(`/api/layouts/${encodeURIComponent(id)}`, {cache: 'no-store'});
  if (!r.ok) return null;
  return normalize(await r.json());
}

// ---------------------------------------------------------------- the stage: a layout's widgets on a page
// stage(root) -> {set(L), render(st, now, forceScene), tick(), event(e), resize(), scene}
export function stage(root, o = {}) {
  let L = null, inst = new Map(), ctxLast = null, sceneNow = '';
  const flow = workflow();
  let clk = {el: 0, at: 0, run: false};
  const setClock = (el, run) => {
    const shown = clk.run ? clk.el + (performance.now() - clk.at) / 1000 : clk.el;
    clk = {el: run && clk.run && Math.abs(shown - el) < .3 ? Math.max(el, shown) : el, at: performance.now(), run};
  };
  const elapsed = () => (clk.run ? clk.el + (performance.now() - clk.at) / 1000 : clk.el);
  function build() {
    for (const i of inst.values()) i.api.destroy?.();
    inst = new Map();
    root.innerHTML = '';
    L.widgets.forEach((w, z) => {
      const outer = document.createElement('div');
      outer.className = `w w-${w.type} off`;
      outer.dataset.id = w.id;
      const inner = document.createElement('div');
      inner.className = 'wi';
      outer.append(inner);
      root.append(outer);
      place(outer, w, z);
      inst.set(w.id, {w, el: outer, inner, api: WIDGETS[w.type].mount(inner, w), on: false});
    });
  }
  function place(el, w, z) {
    const s = w.style || {}, st = el.style;
    Object.assign(st, {left: `${w.x / W * 100}%`, top: `${w.y / H * 100}%`, width: `${w.w / W * 100}%`, height: `${w.h / H * 100}%`, zIndex: z + 1});
    st.setProperty('--k', `calc(1vh * ${+s.scale || 1})`);
    st.setProperty('--op', s.opacity ?? 1);
    st.setProperty('--ad', `${s.animS ?? .4}s`);
    for (const [k, v] of [['--overlay', s.panel], ['--accent', s.accent], ['--text', s.color]]) v ? st.setProperty(k, v) : st.removeProperty(k);
    if (s.font) { st.setProperty('--font', `"${s.font}", sans-serif`); st.setProperty('--font-display', `"${s.font}", sans-serif`); }
    else { st.removeProperty('--font'); st.removeProperty('--font-display'); }
    st.color = s.color || '';
    el.dataset.anim = s.anim || 'fade';
  }
  const api = {
    get scene() { return sceneNow; },
    get layout() { return L; },
    set(layout) {
      const rebuild = !L || L.widgets.length !== layout.widgets.length || L.widgets.some((w, i) => w.id !== layout.widgets[i].id || w.type !== layout.widgets[i].type);
      L = layout;
      applyTheme(L);
      if (rebuild) build();
      // the same widgets, edited: the instances read w.props / w.style on every update, so refresh them in place
      // (no remount: the video keeps its connection while a slider is dragged)
      else L.widgets.forEach((w, z) => { const i = inst.get(w.id); Object.assign(i.w, w); place(i.el, i.w, z); i.api.resize?.(); });
      if (ctxLast) api.render(ctxLast.st, performance.now(), o.force?.());
    },
    render(st, now, force) {
      if (!L) return;
      const r = st.race, ph = st.flow.phase;
      const wf = flow(L, st, now);
      const scene = force || wf.scene;
      // in the editor a forced scene shows its own data (after the race: the race result; between: the next heat)
      const after = force ? ['finish', 'result'].includes(force) || (force === 'bracket' && ph !== 'idle' && r.phase === 'confirmed' && !wf.next) : wf.after;
      const racers = r.pilots.filter(p => p.in);
      const live = ph === 'racing' || (after && scene !== 'bracket') || (!!force && ['racing', 'go', 'finish', 'result'].includes(force) && !!r.id);
      setClock(r.elapsed_s || 0, ph === 'racing' && r.running);
      const ctx = {L, st, r, now, scene, cfg: sceneCfg(L, scene), after, live, result: after && scene !== 'bracket', racing: ph === 'racing' && r.running,
        racers, lead: racers.filter(p => p.status === 'ok').sort((a, b) => a.position - b.position)[0], next: wf.next || upNext(st) || casualNext(st),
        staging: wf.staging, bk: wf.bk || {live: r.heat_id, kicker: 'Bracket'}, elapsed, demo: !!o.demo?.()};
      ctxLast = ctx;
      if (scene !== sceneNow) { sceneNow = scene; o.onScene?.(scene); }
      for (const i of inst.values()) {
        const on = (i.w.scenes || []).includes(scene);
        if (on !== i.on) { i.on = on; i.el.classList.toggle('off', !on); if (on) requestAnimationFrame(() => i.api.shown?.()); }
        try { i.api.update(ctx); } catch (e) { console.warn(i.w.type, e); }
      }
    },
    tick() { if (ctxLast) for (const i of inst.values()) if (i.on) i.api.tick?.(ctxLast); },
    event(e) { for (const i of inst.values()) i.api.event?.(e); },
    resize() { for (const i of inst.values()) i.api.resize?.(); if (ctxLast) api.render(ctxLast.st, performance.now(), o.force?.()); },
  };
  return api;
}
