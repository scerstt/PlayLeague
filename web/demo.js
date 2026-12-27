// The demo race: a made-up race day that every OBS source can show instead of the real one, so the feeds,
// overlays and scenes can be seen (and OBS set up) without a race running. Nothing real is touched: arx.js's get()
// answers the API paths below from here, video() draws generated FPV-style footage, events() fires the passes.
//
// On when the page's URL has ?demo=1 (the OBS page's previews), or for every OBS source when the OBS page's
// "Demo race in OBS too" is on (GET /api/demo, polled here). Every page follows one clock (epoch time from
// /api/demo's t0, or paused at `pause`), so all the sources show the same moment of the same race.
//
// One cycle (CYCLE s): up next -> on the start -> countdown -> the race (a 3-lap final, 4 pilots) -> result in
// review -> a slow-motion replay of the winner's last lap -> confirmed, up next again.
const q = new URLSearchParams(location.search);
const forced = q.get('demo') === '1';
const source = /^\/(overlay|pilot|replay)\//.test(location.pathname);
let srv = {on: false, t0: 0, pause: -1};

export const CYCLE = 110;
// the phases: [from s, flow phase, scene key (Settings → OBS scenes), what it is]
export const PHASES = [
  [0, 'idle', 'scene_pre', 'Up next'],
  [8, 'staging', 'scene_pre', 'On the start'],
  [14, 'countdown', 'scene_pre', 'Countdown'],
  [18, 'racing', 'scene_race', 'Racing'],
  [76, 'results', 'scene_results', 'Result in review'],
  [92, 'finished', 'scene_replay', 'Replay'],
  [102, 'finished', 'scene_pre', 'Between races'],
];
const GO = 18, RACE_END = 76, REVIEW_END = 92, REPLAY_END = 102;

export const active = () => forced || (source && srv.on);
export const serverOn = () => srv.on;
// seconds into the cycle
export function now() {
  if (held != null) return held % CYCLE;
  if (srv.pause >= 0) return srv.pause % CYCLE;
  return (((Date.now() - (srv.t0 || 0)) / 1000) % CYCLE + CYCLE) % CYCLE;
}
export function phaseAt(t = now()) {
  let p = PHASES[0];
  for (const x of PHASES) if (t >= x[0]) p = x;
  return {from: p[0], flow: p[1], scene: p[2], name: p[3]};
}
let polling = false;
export function poll() {  // keeps srv (on / clock) current; a source page turns itself into the demo while it is on
  if (polling) return;
  polling = true;
  const once = () => fetch('/api/demo', {cache: 'no-store'}).then(r => r.json()).then(j => { srv = j; }).catch(() => {});
  once();
  setInterval(() => { if (!document.documentElement.hasAttribute('data-obs-off')) once(); }, 1500);  // (the OBS switch: arx.js)
}
if (forced || source) poll();
// the OBS page's clock changes reach its own previews (same browser) at once; OBS itself polls /api/demo
const bc = typeof BroadcastChannel === 'undefined' ? null : new BroadcastChannel('arx-demo');
if (bc) bc.onmessage = e => { srv = {...srv, ...e.data}; };
// this page only (the layout editor's preview: pausing it at a scene must not move the other pages' demo)
// hold(t): stay at t seconds into the cycle; hold(null): follow the shared clock again
let held = null;
export function hold(t) { held = t; }
export function set(j) {
  srv = {...srv, ...j};
  try { bc?.postMessage(srv); } catch { /* closed */ }
}

// ---- the race day
const P = [
  {slot: 1, pilot_id: 9101, name: 'Ava Reyes', callsign: 'Rocket', channel: 'R1', mhz: 5658, lap: 15.3, hs: 2.2, hue: 205},
  {slot: 2, pilot_id: 9102, name: 'Ben Ortiz', callsign: 'Blitz', channel: 'R3', mhz: 5732, lap: 15.7, hs: 1.9, hue: 15},
  {slot: 3, pilot_id: 9103, name: 'Cleo Hart', callsign: 'Comet', channel: 'R6', mhz: 5843, lap: 16.2, hs: 2.6, hue: 140},
  {slot: 4, pilot_id: 9104, name: 'Dev Patel', callsign: 'Dash', channel: 'R8', mhz: 5917, lap: 16.6, hs: 2.4, hue: 45},
];
const OTHERS = [
  {pilot_id: 9105, name: 'Eva Lind', callsign: 'Ember'}, {pilot_id: 9106, name: 'Finn Moss', callsign: 'Flux'},
  {pilot_id: 9107, name: 'Gus Hale', callsign: 'Glide'}, {pilot_id: 9108, name: 'Hana Ito', callsign: 'Halo'},
];
const LAPS = 3, EV = 9001, LG = 9002, HEAT = 9013;
// each pilot's gate passes (race seconds): the holeshot, then 3 laps with a little variety
const jitter = [[0.4, -0.3, 0.1], [-0.2, 0.5, -0.4], [0.3, 0.2, -0.6], [-0.5, 0.1, 0.6]];
for (const [i, p] of P.entries()) {
  p.passes = [p.hs];
  for (let k = 0; k < LAPS; k++) p.passes.push(p.passes[k] + p.lap + jitter[i][k]);
}

function pilotAt(p, el) {
  const done = p.passes.filter(t => t <= el);
  const lt = done.slice(1).map((t, k) => +(t - done[k]).toFixed(3));
  const laps = lt.length, fin = laps >= LAPS;
  return {slot: p.slot, in: true, name: p.name, pilot_id: p.pilot_id, channel: p.channel, laps, holeshot_s: done.length ? p.hs : 0,
    last_s: lt.at(-1) || 0, best_s: lt.length ? Math.min(...lt) : 0, best3_s: fin ? +lt.reduce((a, b) => a + b, 0).toFixed(3) : 0,
    total_s: done.length ? +done.at(-1).toFixed(3) : 0, finished: fin, finish_s: fin ? +p.passes[LAPS].toFixed(3) : 0, status: 'ok', penalty_s: 0,
    lap_times: lt, passes: done.map(t => ({t: +t.toFixed(3), manual: false, removed: false, early: false, counted: true})), _last: done.at(-1) ?? 1e9};
}
function race(t = now()) {
  const empty = n => ({slot: n, in: false, laps: 0, holeshot_s: 0, last_s: 0, best_s: 0, total_s: 0, lap_times: []});
  if (t < GO) return {id: 0, running: false, elapsed_s: 0, pilots: [1, 2, 3, 4, 5, 6, 7, 8].map(empty)};
  const el = Math.min(t - GO, RACE_END - GO);
  const ps = P.map(p => pilotAt(p, el));
  [...ps].sort((a, b) => b.laps - a.laps || a._last - b._last).forEach((p, i) => { p.position = i + 1; });
  for (const p of ps) delete p._last;
  return {id: 9900, running: t < RACE_END, phase: t < RACE_END ? 'racing' : t < REVIEW_END ? 'review' : 'confirmed',
    elapsed_s: el, mode: 'laps', laps_target: LAPS, time_s: 0, heat: 'Final', event: 'Demo Cup',
    saved: t >= REVIEW_END ? 9900 : 0, reopened: false, started: '', db_id: 0, heat_id: HEAT,
    pilots: [...ps, ...[5, 6, 7, 8].map(empty)]};
}
const winner = () => race(RACE_END).pilots.filter(p => p.in).sort((a, b) => a.position - b.position)[0];

function slots() {
  return [1, 2, 3, 4, 5, 6, 7, 8].map(n => {
    const p = P[n - 1];
    return p ? {slot: n, used: true, name: p.name, channel: p.channel, mhz: p.mhz, live: true, locked: true}
      : {slot: n, used: false, name: '', channel: '', mhz: 0, live: false, locked: false};
  });
}
function heatRow(id, number, label, pilots, sources, places, status, result, extra = {}) {
  return {heat: {id, event_id: EV, kind: 'main', round: extra.round ?? 1, number, status, bracket_label: label, places, final: extra.final ? 1 : 0, ace: 0, walkover: null},
    pilots: pilots.map((p, i) => ({slot: i + 1, pilot_id: p.pilot_id, name: p.name, callsign: p.callsign, bands: '', channel: P[i].channel})),
    result: result.map((p, i) => ({slot: i + 1, pilot_id: p.pilot_id, name: p.name, channel: P[i].channel, position: i + 1, laps: 3, total_s: 50 + i * 1.3,
      best_s: 15.1 + i * 0.3, best3_s: 46.8 + i, holeshot_s: 2, finished: 1, status: 'ok', penalty_s: 0})),
    sources, wins: [], races: status === 'done' ? 1 : 0};
}
function event(t = now()) {
  // the semis are done: Ava and Cleo came through semi 1, Ben and Dev semi 2; the final is the race being flown
  const s1 = [P[0], OTHERS[0], P[2], OTHERS[1]], s2 = [P[1], OTHERS[2], P[3], OTHERS[3]];
  const seed = (n, from, pos) => ({slot: n, seed: from ? null : n, from_heat: from || null, from_number: from ? from - 9010 : null, from_label: null, from_pos: pos || 0, hand: null, hand_name: null});
  const done = t >= REVIEW_END;  // confirmed at the end of the review
  const fin = race(RACE_END).pilots.filter(p => p.in).sort((a, b) => a.position - b.position);
  const final = [P[0], P[1], P[2], P[3]];
  const heats = [
    heatRow(9011, 1, 'Upper · Round 1 · Semi 1', s1, [1, 4, 5, 8].map(n => seed(n)), '0, 0, 5, 7', 'done', [P[0], P[2], OTHERS[0], OTHERS[1]]),
    heatRow(9012, 2, 'Upper · Round 1 · Semi 2', s2, [2, 3, 6, 7].map(n => seed(n)), '0, 0, 6, 8', 'done', [P[1], P[3], OTHERS[2], OTHERS[3]]),
    heatRow(HEAT, 3, 'Final', final, [seed(1, 9011, 1), seed(2, 9012, 1), seed(3, 9011, 2), seed(4, 9012, 2)], '1, 2, 3, 4', done ? 'done' : 'pending',
      done ? fin.map(p => P.find(x => x.slot === p.slot)) : [], {final: true, round: 2}),
  ];
  // semis: the pilot order in a heat is the slot order; results in finishing order
  heats[0].result = [P[0], P[2], OTHERS[0], OTHERS[1]].map((p, i) => ({...heats[0].result[i], pilot_id: p.pilot_id, name: p.name}));
  heats[1].result = [P[1], P[3], OTHERS[2], OTHERS[3]].map((p, i) => ({...heats[1].result[i], pilot_id: p.pilot_id, name: p.name}));
  const everyone = [...P, ...OTHERS];
  return {event: {id: EV, name: 'Demo Cup', date: new Date().toISOString().slice(0, 10), heat_size: 4, qual_mode: 'best3', main_mode: 'laps', main_laps: 3,
      status: 'open', league_id: LG, bracket_type: 'final', bracket_size: 8, ace: 0, format: 'standard'},
    entrants: everyone.map((p, i) => ({id: p.pilot_id, name: p.name, callsign: p.callsign, seed: i + 1, dq: 0})),
    heats, loaded_heat: HEAT,
    ranking: everyone.map((p, i) => ({pilot_id: p.pilot_id, name: p.name, callsign: p.callsign, races: 3, best_s: +(14.9 + i * 0.27).toFixed(2), best3_s: +(46.1 + i * 0.83).toFixed(2)})),
    rr: []};
}
function league(t = now()) {
  const pts = [[P[0], 46], [P[1], 41], [OTHERS[0], 33], [P[2], 31], [P[3], 26], [OTHERS[2], 22], [OTHERS[1], 15], [OTHERS[3], 11]];
  if (t >= REVIEW_END) {  // the final confirmed: its points added
    const f = race(RACE_END).pilots.filter(p => p.in);
    for (const r of pts) { const x = f.find(p => p.pilot_id === r[0].pilot_id); if (x) r[1] += [10, 8, 6, 4][x.position - 1]; }
  }
  pts.sort((a, b) => b[1] - a[1]);
  return {league: {id: LG, name: 'Demo League', season: String(new Date().getFullYear())}, events: [], units: ['Round 1', 'Round 2', 'Demo Cup'],
    standings: pts.map(([p, n], i) => ({position: i + 1, pilot_id: p.pilot_id, name: p.name, callsign: p.callsign, points: n, wins: n > 40 ? 2 : n > 30 ? 1 : 0}))};
}
function state() {
  return {edition: 'league', demo: true, heat: {id: HEAT, event_id: EV, event: 'Demo Cup', label: 'Final', kind: 'main', mode: 'laps', laps: 3, time_s: 0},
    casual: {on: false}, slots: slots()};
}
// the replay window: the winner's last lap at half speed, as the Replay page would send it
function replay(t = now()) {
  if (t < REVIEW_END || t >= REPLAY_END) return {on: false};
  const w = winner(), p = P.find(x => x.slot === w.slot), from = p.passes[LAPS - 1] - 2, rate = 0.5;
  return {on: true, demo: true, title: 'Final', event: 'Demo Cup', start_ms: 0, slot: p.slot, name: p.name, channel: p.channel, status: 'ok',
    passes: p.passes.map(x => ({t: x, removed: false, manual: false})), segs: [], show: {laps: true, timer: true, name: true},
    rt: from + (t - REVIEW_END) * rate, playing: true, rate, at: Date.now()};
}

// get(): the demo's answer for an API path, or undefined (then the real one is used)
export function answer(path) {
  const p = path.split('?')[0], t = now();
  if (p === '/api/slots') return slots();
  if (p === '/api/race') return race(t);
  if (p === '/api/flow') return {phase: phaseAt(t).flow, guided: false, passes_needed: 2, now: 0, go_at: 0, pilots: []};
  if (p === '/api/state') return state();
  if (p === '/api/replay') return replay(t);
  if (/^\/api\/events\/(\d+|current)$/.test(p)) return event(t);
  if (/^\/api\/leagues\/(\d+|current)$/.test(p)) return league(t);
  return undefined;
}
export const pilots = () => P.map(p => ({slot: p.slot, name: p.name, channel: p.channel}));
// the race time a pilot's camera shows now (the replay page: its own clock)
export const raceTime = (t = now()) => t - GO;

// events(): a 'pass' as each demo pilot crosses the gate (the overlays flash the row)
export function passes(fn) {
  let last = now();
  const id = setInterval(() => {
    if (!active()) return;
    const t = now(), a = last - GO, b = t - GO;
    last = t;
    if (b < a) return;  // the cycle wrapped
    for (const p of P) for (const x of p.passes) if (x > a && x <= b) fn({type: 'pass', slot: p.slot, demo: true});
  }, 200);
  return () => clearInterval(id);
}

// ---- generated footage: an FPV-style view (horizon, gates, OSD, analog noise) for a pilot at race time rt.
// Before the start the quad sits on the pad; it flies from GO, through a gate every few seconds and the start /
// finish gate at each of its passes; after its last lap it slows and lands.
const noise = (() => {
  if (typeof document === 'undefined') return null;
  const c = document.createElement('canvas');
  c.width = 256, c.height = 256;
  const g = c.getContext('2d'), d = g.createImageData(256, 256);
  for (let i = 0; i < d.data.length; i += 4) { const v = Math.random() * 255; d.data[i] = d.data[i + 1] = d.data[i + 2] = v; d.data[i + 3] = 255; }
  g.putImageData(d, 0, 0);
  return c;
})();
export function draw(canvas, slot, rt, opts = {}) {
  const p = P.find(x => x.slot === slot) || P[(slot - 1) % P.length];
  const W = 640, H = 480;
  if (canvas.width !== W || canvas.height !== H) { canvas.width = W; canvas.height = H; }
  const g = canvas.getContext('2d');
  const fin = p.passes[LAPS], flying = rt > 0 && rt < fin + 3;
  const s = flying ? Math.min(1, rt / 1.5) * (rt > fin ? Math.max(0, 1 - (rt - fin) / 3) : 1) : 0;  // speed 0..1
  const w = rt * 1.7 + p.slot;
  const roll = s * (Math.sin(w * 0.9) * 0.35 + Math.sin(w * 0.37) * 0.2), pitch = s * (Math.sin(w * 0.6) * 40 + 70) + (1 - s) * -60;
  g.save();
  g.translate(W / 2, H / 2);
  g.rotate(roll);
  // sky and ground (the pilot's hue tints the field a little, so feeds are told apart)
  const sky = g.createLinearGradient(0, -H, 0, pitch);
  sky.addColorStop(0, `hsl(${p.hue} 45% 35%)`);
  sky.addColorStop(1, `hsl(${p.hue} 30% 70%)`);
  g.fillStyle = sky;
  g.fillRect(-W, -H * 1.5, W * 2, H * 1.5 + pitch);
  const gr = g.createLinearGradient(0, pitch, 0, H);
  gr.addColorStop(0, 'hsl(100 25% 38%)');
  gr.addColorStop(1, 'hsl(95 35% 18%)');
  g.fillStyle = gr;
  g.fillRect(-W, pitch, W * 2, H * 1.5);
  // ground stripes rushing past
  g.strokeStyle = 'rgba(255,255,255,.07)';
  g.lineWidth = 2;
  for (let i = 0; i < 9; i++) {
    const z = ((i / 9 + rt * s * 0.8) % 1), y = pitch + Math.pow(z, 2.2) * H;
    g.beginPath(); g.moveTo(-W, y); g.lineTo(W, y); g.stroke();
  }
  // gates: the start / finish gate at each pass, two others between
  if (flying) {
    const marks = [];
    for (let k = 0; k < p.passes.length; k++) {
      marks.push({t: p.passes[k], sf: true});
      if (k < LAPS) for (const f of [0.33, 0.66]) marks.push({t: p.passes[k] + (p.passes[k + 1] - p.passes[k]) * f, sf: false});
    }
    for (const m of marks) {
      const dt = m.t - rt;
      if (dt < 0 || dt > 2.2) continue;
      const k = 1 - dt / 2.2, sz = 30 + Math.pow(k, 3) * 900, x = Math.sin(m.t * 3.1) * 60 * (1 - k), y = pitch * 0.4 - sz * 0.15;
      g.lineWidth = Math.max(2, sz / 14);
      g.strokeStyle = m.sf ? `hsl(${p.hue} 90% 55%)` : 'hsl(30 95% 55%)';
      g.strokeRect(x - sz / 2, y - sz / 2, sz, sz * 0.75);
      if (m.sf && sz > 60) {
        g.fillStyle = '#fff';
        g.font = `700 ${Math.round(sz / 9)}px system-ui, sans-serif`;
        g.textAlign = 'center';
        g.fillText('START / FINISH', x, y - sz / 2 - sz / 30);
      }
    }
  }
  g.restore();
  // analog: noise, a rolling bar, a breakup now and then
  if (noise) {
    g.globalAlpha = 0.16 + (flying ? 0.04 * Math.max(0, Math.sin(rt * 0.7 + p.slot)) : 0);
    g.globalCompositeOperation = 'overlay';
    const ox = Math.random() * 256, oy = Math.random() * 256;
    g.fillStyle = g.createPattern(noise, 'repeat');
    g.save(); g.translate(-ox, -oy); g.fillRect(ox, oy, W, H); g.restore();
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
    const by = ((performance.now() / 40) % (H + 60)) - 30;
    g.fillStyle = 'rgba(255,255,255,.04)';
    g.fillRect(0, by, W, 24);
    if (flying && Math.sin(rt * 2.3 + p.slot * 1.7) > 0.985) {
      g.globalAlpha = 0.6;
      g.drawImage(noise, 0, Math.random() * 200, 256, 40, 0, Math.random() * H, W, 30 + Math.random() * 60);
      g.globalAlpha = 1;
    }
  }
  // OSD (white, outlined, like Betaflight's)
  g.font = '700 22px ui-monospace, Consolas, monospace';
  g.lineWidth = 4;
  g.strokeStyle = 'rgba(0,0,0,.8)';
  g.fillStyle = '#fff';
  const osd = (txt, x, y, al = 'left') => { g.textAlign = al; g.strokeText(txt, x, y); g.fillText(txt, x, y); };
  const v = (16.6 - Math.max(0, rt) * 0.012 - s * 0.5).toFixed(1);
  osd(`${v}V`, 24, 40);
  osd(p.callsign.toUpperCase(), W / 2, 40, 'center');
  osd(flying || rt > 0 ? `${String(Math.floor(Math.max(0, rt) / 60)).padStart(1, '0')}:${String(Math.floor(Math.max(0, rt) % 60)).padStart(2, '0')}` : 'DISARMED', W - 24, 40, 'right');
  osd(`${Math.round(s * 100)}%`, 24, H - 24);
  osd(`${p.channel}`, W - 24, H - 24, 'right');
  g.strokeStyle = 'rgba(255,255,255,.75)';
  g.lineWidth = 2;
  g.beginPath(); g.moveTo(W / 2 - 18, H / 2); g.lineTo(W / 2 + 18, H / 2); g.moveTo(W / 2, H / 2 - 10); g.lineTo(W / 2, H / 2 + 10); g.stroke();
  if (opts.label) { g.font = '600 15px system-ui, sans-serif'; g.fillStyle = 'rgba(255,255,255,.55)'; g.textAlign = 'right'; g.fillText(opts.label, W - 14, H - 54); }
}
// a pilot's camera now
export const drawNow = (canvas, slot) => draw(canvas, slot, raceTime(), {label: 'DEMO FOOTAGE'});
