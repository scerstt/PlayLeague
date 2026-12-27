// The field page (/field): Play League from a phone. Made for portable mode (a Raspberry Pi outside, lap timing
// only, phones on the Pi's own Wi-Fi), and works with any Play League on the network. Big buttons, one hand.
//   Race     start / gate check / staging / go / stop, live laps, + Lap, the result to confirm
//   Pilots   who flies: a quick race (solo, 1v1) or a group (the slots), channels, the format
//   Gate     each pilot's gate graph: drag the enter / exit lines, or type them
//   Results  the races saved on the Pi
//   More     the voice on this phone, keep the screen on, sunlight colours, portable mode, the Pi's Wi-Fi
// The voice: what the race voice says is spoken by this phone (outside, the Pi has no speaker). The start tone is
// timed here from the engine's clock, so it lands with the race clock and not a network delay later.
import {$, $$, esc, get, post, secs, clock, liveClock, toast, every, gateGraph} from './arx.js';

const S = {state: null, race: null, flow: null, settings: null, channels: [], pilots: null, ok: true, failAt: 0};
const PRE = new Set(['video', 'gate', 'review', 'staging', 'countdown']);
const PHASE = {idle: 'Ready', video: 'Video check', gate: 'Gate check', review: 'Review', staging: 'Staging', countdown: 'Starting',
  racing: 'Racing', results: 'Result to confirm', finished: 'Finished'};
const MODES = {laps: 'First to N laps', best3: 'Fastest 3 consecutive laps', timed: 'Most laps in the time', practice: 'Practice (no finish)'};
const VERDICT = {
  waiting: ['Waiting', '', 'Fly through the start gate.'],
  good: ['Confirmed', 'pill-good', 'Clear passes.'],
  marginal: ['Marginal', 'pill-warn', 'Passes only just clear the enter level. Apply the suggestion.'],
  not_detected: ['Not detected', 'pill-bad', 'The rise never reached the enter level. Apply the suggestion.'],
  weak: ['Weak', 'pill-bad', 'Small rise: is the gate antenna connected and near the gate?'],
  overloaded: ['Overloaded', 'pill-warn', 'Passes reach 0 dBFS: lower the gain on the Gate tab.'],
  auto_gain: ['Auto gain', 'pill-warn', 'Timing needs a fixed gain.'],
};
const pref = (k, def) => { try { const v = localStorage.getItem('field.' + k); return v === null ? def : v === '1'; } catch { return def; } };
const setPref = (k, on) => { try { localStorage.setItem('field.' + k, on ? '1' : '0'); } catch { /* private window */ } };
const used = () => (S.state ? S.state.slots.filter(s => s.used) : []);
const fmtText = (mode, laps, t) => {
  const ts = t >= 60 ? `${Math.floor(t / 60)}:${String(Math.round(t % 60)).padStart(2, '0')}` : `${Math.round(t)} s`;
  return mode === 'laps' ? `First to ${laps} lap${laps === 1 ? '' : 's'}` : mode === 'best3' ? `Fastest 3 laps in ${ts}` : mode === 'timed' ? `Most laps in ${ts}` : 'Practice';
};
const stale = () => ['idle', 'finished'].includes(S.flow?.phase) && (S.race?.heat_id || 0) !== (S.state?.heat?.id || 0);
const busy = () => S.flow && !['idle', 'finished'].includes(S.flow.phase);
// someone is typing or choosing in `box`: don't redraw it under them
const editing = box => !!box && box.contains(document.activeElement) && document.activeElement.matches('input, select, textarea');
const setHtml = (box, html) => { if (box && box.dataset.html !== html) { box.dataset.html = html; box.innerHTML = html; } };

// ---------------------------------------------------------------- tabs
let tab = 'race';
const tabs = {};  // name -> {show(el), hide(), update(el)}
function go(name) {
  if (!tabs[name]) name = 'race';
  if (tab !== name) tabs[tab]?.hide?.();
  tab = name;
  for (const s of $$('main > section')) s.hidden = s.dataset.tab !== name;
  $$('#fnav button').forEach(b => b.classList.toggle('on', b.dataset.go === name));
  try { sessionStorage.setItem('field.tab', name); } catch { /* private */ }
  tabs[name].show?.(sec(name));
  if (S.state) tabs[name].update?.(sec(name));
  window.scrollTo(0, 0);
}
const sec = name => $(`main > section[data-tab="${name}"]`);
$('#fnav').onclick = e => { const b = e.target.closest('[data-go]'); if (b) go(b.dataset.go); };

// ---------------------------------------------------------------- polling
async function poll() {
  const t0 = performance.now();
  try {
    const [state, race, flow] = await Promise.all([get('/api/state'), get('/api/race'), get('/api/flow')]);
    const t1 = performance.now();
    S.state = state; S.race = race; S.flow = flow;
    S.clockOff = flow.now - (t0 + t1) / 2000;  // engine seconds minus this phone's (for the start tone)
    S.ok = true; S.failAt = 0;
  } catch {
    if (!S.failAt) S.failAt = performance.now();
    S.ok = performance.now() - S.failAt < 2500;
    banner();
    return;
  }
  render();
}
async function loadSettings() {
  try { S.settings = await get('/api/settings'); } catch { /* keep */ }
}
function render() {
  const f = S.flow, r = S.race, ph = f.phase;
  const pill = $('#fphase');
  pill.className = 'pill ' + (ph === 'racing' ? 'pill-bad pill-live' : PRE.has(ph) ? 'pill-accent pill-live' : ph === 'results' ? 'pill-warn' : 'plain');
  pill.textContent = ph === 'finished' && stale() ? 'Ready' : PHASE[ph] || ph;
  liveClock('field', $('#fclock'), stale() ? 0 : r.elapsed_s || 0, r.running);
  tone();
  banner();
  tabs[tab].update?.(sec(tab));
}
function banner() {
  const b = $('#fbanner');
  let html = '';
  if (!S.ok) html = '<b>Not connected to Play League.</b> Is this phone on the Pi\'s Wi-Fi?';
  else if (voice.on && !voice.unlocked) html = 'Tap anywhere to turn on the race voice on this phone.';
  else if (S.state && S.state.edition === 'rx') html = 'This is Play RX: races need Play League.';
  b.classList.toggle('hidden', !html);
  setHtml(b, html);
}

// ---------------------------------------------------------------- the voice on this phone
const voice = {on: pref('voice', true), unlocked: false, seq: -1, ctx: null, go: null, en: null};
function audio() {
  try { voice.ctx ||= new (window.AudioContext || window.webkitAudioContext)(); if (voice.ctx.state !== 'running') voice.ctx.resume(); } catch { /* no audio */ }
  return voice.ctx;
}
// phones only allow sound after a tap: the first tap anywhere unlocks speech, the tone and keeping the screen on
function unlock() {
  audio();
  if (!voice.unlocked && 'speechSynthesis' in window) {
    try { const u = new SpeechSynthesisUtterance(' '); u.volume = 0; speechSynthesis.speak(u); } catch { /* no speech */ }
  }
  voice.unlocked = true;
  if (keep.on) keepAwake(true);
  banner();
}
document.addEventListener('pointerdown', unlock, {capture: true});
function pickVoice() {
  if (voice.en !== null || !('speechSynthesis' in window)) return voice.en;
  const all = speechSynthesis.getVoices();
  if (!all.length) return null;
  voice.en = all.find(v => /^en[-_]GB/i.test(v.lang) && v.localService) || all.find(v => /^en/i.test(v.lang) && v.localService) || all.find(v => /^en/i.test(v.lang)) || false;
  return voice.en;
}
function speak(text, force = false) {
  if ((!voice.on && !force) || !('speechSynthesis' in window) || !text) return;
  const u = new SpeechSynthesisUtterance(text), v = pickVoice();
  if (v) { u.voice = v; u.lang = v.lang; } else u.lang = 'en-GB';
  u.rate = 1.05;
  speechSynthesis.speak(u);
}
function beep(hz, ms, delay = 0, force = false) {
  const ctx = audio();
  if (!ctx || (!voice.on && !force)) return null;
  const o = ctx.createOscillator(), g = ctx.createGain(), t = ctx.currentTime + Math.max(0, delay);
  o.type = 'sine'; o.frequency.value = hz;
  g.gain.setValueAtTime(0, t); g.gain.linearRampToValueAtTime(.6, t + .01);
  g.gain.setValueAtTime(.6, t + ms / 1000 - .03); g.gain.linearRampToValueAtTime(0, t + ms / 1000);
  o.connect(g).connect(ctx.destination);
  o.start(t); o.stop(t + ms / 1000 + .02);
  return o;
}
// the start tone, from the engine's own start time (flow.go_at): scheduled ahead, cancelled by Back
function tone() {
  const f = S.flow;
  if (f.phase === 'countdown' && f.go_at > 0 && voice.on && voice.go?.at !== f.go_at) {
    voice.go?.osc?.stop();
    const delay = f.go_at - S.clockOff - performance.now() / 1000;
    if (delay > -0.25) {
      voice.go = {at: f.go_at, osc: beep(1000, 900, delay)};
      setTimeout(() => { if (voice.go?.at === f.go_at && 'speechSynthesis' in window) speechSynthesis.cancel(); }, Math.max(0, delay * 1000 - 50));
    }
  } else if (f.phase !== 'countdown' && f.phase !== 'racing' && voice.go) {
    if (f.go_at - S.clockOff > performance.now() / 1000) voice.go.osc?.stop();  // back to staging before the tone
    voice.go = null;
  }
}
async function pollVoice() {
  const j = await get('/api/voice/said?since=' + voice.seq);
  if (voice.seq < 0 || j.seq < voice.seq) { voice.seq = j.seq; return; }  // just opened, or the app restarted
  voice.seq = j.seq;
  if (!voice.on) return;
  for (const x of j.items) {
    if (x.text) speak(x.text);
    else if (x.hz && x.now) { if (!voice.go || Math.abs(voice.go.at - x.t) > 1.5) beep(x.hz, x.ms); }  // the start tone: already scheduled
    else if (x.hz) beep(x.hz, x.ms);
    else if (x.now && 'speechSynthesis' in window) speechSynthesis.cancel();  // the race voice was cut (abort)
  }
}
function voiceButton() {
  const b = $('#fvoice');
  b.classList.toggle('off', !voice.on);
  b.innerHTML = voice.on
    ? '<svg viewBox="0 0 24 24"><path d="M4 9v6h4l5 4V5L8 9zM16 8.5a5 5 0 0 1 0 7M18.5 6a8.5 8.5 0 0 1 0 12"/></svg>'
    : '<svg viewBox="0 0 24 24"><path d="M4 9v6h4l5 4V5L8 9zM17 9l5 6M22 9l-5 6"/></svg>';
}
function setVoice(on) {
  voice.on = on; setPref('voice', on);
  if (!on && 'speechSynthesis' in window) speechSynthesis.cancel();
  voiceButton(); banner();
  if (on) { unlock(); speak('Race voice on.'); }
}
$('#fvoice').onclick = () => setVoice(!voice.on);

// ---------------------------------------------------------------- keep the screen on (racing with the phone in a pocket)
// The Screen Wake Lock needs https; the Pi serves http, so a tiny silent looping video keeps the screen on instead.
const KEEP_MP4 = 'data:video/mp4;base64,AAAAIGZ0eXBpc29tAAACAGlzb21pc28yYXZjMW1wNDEAAANobW9vdgAAAGxtdmhkAAAAAAAAAAAAAAAAAAAD6AAAB9AAAQAAAQAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAgAAApN0cmFrAAAAXHRraGQAAAADAAAAAAAAAAAAAAABAAAAAAAAB9AAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAEAAAABAAAAAAAAkZWR0cwAAABxlbHN0AAAAAAAAAAEAAAfQAAAAAAABAAAAAAILbWRpYQAAACBtZGhkAAAAAAAAAAAAAAAAAAAoAAAAUABVxAAAAAAALWhkbHIAAAAAAAAAAHZpZGUAAAAAAAAAAAAAAABWaWRlb0hhbmRsZXIAAAABtm1pbmYAAAAUdm1oZAAAAAEAAAAAAAAAAAAAACRkaW5mAAAAHGRyZWYAAAAAAAAAAQAAAAx1cmwgAAAAAQAAAXZzdGJsAAAArnN0c2QAAAAAAAAAAQAAAJ5hdmMxAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAEAAQABIAAAASAAAAAAAAAABGUxhdmM2MS4xOS4xMDEgbGlib3BlbmgyNjQAAAAAAAAAGP//AAAAJGF2Y0MBQsAK/+EADWdCwAqMaEJMBAeEQjUBAARozjyAAAAAEHBhc3AAAAABAAAAAQAAABRidHJ0AAAAAAAATiAAAAP4AAAAGHN0dHMAAAAAAAAAAQAAABQAAAQAAAAAFHN0c3MAAAAAAAAAAQAAAAEAAAAcc3RzYwAAAAAAAAABAAAAAQAAABQAAAABAAAAZHN0c3oAAAAAAAAAAAAAABQAAAAcAAAACwAAAAsAAAAMAAAADAAAAAwAAAAMAAAADAAAAAwAAAAMAAAADAAAAAwAAAAMAAAADAAAAAwAAAAMAAAADAAAAAwAAAAMAAAADAAAABRzdGNvAAAAAAAAAAEAAAOYAAAAYXVkdGEAAABZbWV0YQAAAAAAAAAhaGRscgAAAAAAAAAAbWRpcmFwcGwAAAAAAAAAAAAAAAAsaWxzdAAAACSpdG9vAAAAHGRhdGEAAAABAAAAAExhdmY2MS43LjEwMwAAAAhmcmVlAAABBm1kYXQAAAAYZbgABBOTFAAEL+Tk5Orrrrq6666krrrwAAAAB2HgAH5BOEYAAAAHYeAAvkPhGAAAAAhh4AD+QJ4RgAAAAAhh4AE+QP4RgAAAAAhh4AF+QFeEYAAAAAhh4AG+QG+EYAAAAAhh4AH+QHeEYAAAAAhh4AI+QHeEYAAAAAhh4AJ+QHeEYAAAAAhh4AK+QHeEYAAAAAhh4AL+QHeEYAAAAAhh4AM+QHeEYAAAAAhh4AN+QHeEYAAAAAhh4AO+QHeEYAAAAAhh4AP+QHeEYAAAAAhh4AQ+QHeEYAAAAAhh4AR+QHeEYAAAAAhh4AS+QHeEYAAAAAhh4AT+QHeEYA==';
const keep = {on: pref('awake', true), video: null, lock: null};
async function keepAwake(on) {
  keep.on = on;
  if (!on) {
    keep.video?.pause();
    keep.lock?.release().catch(() => {});
    keep.lock = null;
    return;
  }
  if ('wakeLock' in navigator && window.isSecureContext) {
    try { keep.lock = await navigator.wakeLock.request('screen'); return; } catch { /* fall back to the video */ }
  }
  if (!keep.video) {
    const v = document.createElement('video');
    v.setAttribute('playsinline', ''); v.setAttribute('muted', ''); v.muted = true; v.loop = true; v.src = KEEP_MP4;
    v.className = 'fd-keep';
    document.body.append(v);
    keep.video = v;
  }
  keep.video.play().catch(() => {});
}
document.addEventListener('visibilitychange', () => { if (!document.hidden && keep.on && voice.unlocked) keepAwake(true); });

// ---------------------------------------------------------------- Race
function gapOf(p, lead, r) {
  if (r.mode === 'best3') return p.best3_s ? p.best3_s.toFixed(2) : '–';
  if (r.mode === 'practice' || r.mode === 'unlimited') return secs(p.best_s);
  if (!lead || p === lead) return p.laps ? 'Leader' : '–';
  const at = x => (x.passes || []).filter(q => q.counted).map(q => q.t), a = at(p), b = at(lead);
  if (!p.laps || a.length < 2) return '–';
  const k = a.length - 1;
  return k < b.length ? `+${(a[k] - b[k]).toFixed(2)}` : '–';
}
tabs.race = {
  show(el) {
    el.innerHTML = `<div class="fd-what" id="rwhat"></div><div class="fd-action" id="ract"></div><div class="fd-rows" id="rrows"></div>`;
    el.onclick = e => {
      const a = e.target.closest('[data-a]')?.dataset.a;
      if (a) return raceAct(a);
      const row = e.target.closest('[data-slot]'), m = e.target.closest('[data-m]')?.dataset.m;
      if (!row || !m) return;
      const n = row.dataset.slot;
      if (m === 'lap') post(`/api/result/lap/${n}`).then(j => { S.race = j; render(); if (navigator.vibrate) navigator.vibrate(30); }).catch(err => toast(err.body?.error || 'Not possible now'));
      else if (m === 'recheck') flowAct('recheck/' + n);
      else if (m === 'apply') flowAct('apply/' + n).then(() => toast('Suggestion applied: fly through again to check'));
      else if (m === 'manual') flowAct('manual/' + n, {on: !S.flow.pilots.find(p => p.slot == n)?.manual});
    };
    el.onchange = e => {
      const row = e.target.closest('[data-slot]');
      if (row && e.target.dataset.m === 'status') post(`/api/result/status/${row.dataset.slot}`, {status: e.target.value}).then(j => { S.race = j; render(); });
    };
  },
  update(el) {
    if (!$('#ract', el)) this.show(el);
    const st = S.state, f = S.flow, ph = f.phase, n = used().length;
    const what = st.heat ? `${esc(st.heat.event)} · ${esc(st.heat.label)}` : st.casual?.on ? `Quick race · ${esc(st.casual.label)}`
      : n ? `${n} pilot${n > 1 ? 's' : ''} · ${esc(fmtText(S.settings?.quick_mode, S.settings?.quick_laps, S.settings?.quick_time))}` : '';
    setHtml($('#rwhat', el), what ? `<span>${what}</span>${busy() ? '' : '<button class="btn btn-sm btn-ghost" data-a="pilots">Change</button>'}` : '');
    setHtml($('#ract', el), actions(ph, n, f));
    rows(el);
  },
};
function actions(ph, n, f) {
  const need = f.passes_needed === 1 ? 'once' : `${f.passes_needed} times`;
  if (ph === 'idle' || ph === 'finished') return n
    ? (S.state?.session?.kind === 'unlimited' && !S.state?.heat && !S.state?.casual?.on
      ? '<button class="btn fd-big btn-good" data-a="start">Start Unlimited</button><p class="fd-hint">No race start: lap times are called out from each pilot\'s first pass.</p>'
      : `<button class="btn fd-big btn-good" data-a="start">Start race</button>${S.settings?.guided ? `<p class="fd-hint">Each pilot flies through the gate ${need}, then staging and the start tone.</p>` : ''}`)
    : `<div class="fd-empty"><b>Nobody to race yet</b>Add pilots first.</div><button class="btn fd-big btn-primary" data-a="pilots">Add pilots</button>`;
  if (ph === 'video') {
    const good = f.pilots.filter(p => p.video_ok).length;
    return `<p class="fd-hint">Video check: ${good} of ${f.pilots.length} pilot${f.pilots.length === 1 ? '' : 's'} with a picture.
      ${S.settings?.timing_only ? '' : ' <b>Lap timing only?</b> Turn on <b>Portable mode</b> (More): the race start then skips the video check.'}</p>
      <div class="fd-btns"><button class="btn fd-mid btn-ghost" data-a="abort">Cancel</button><button class="btn fd-mid" data-a="skip">Skip gate check</button><button class="btn fd-mid btn-primary" data-a="next">Continue</button></div>`;
  }
  if (ph === 'gate') return `<p class="fd-hint">Each pilot flies through the start gate ${need}.
      ${!f.auto_gate ? 'Auto tuning is off: tune by hand.' : f.auto_go_at > 0 ? '<b>All good: on to staging…</b>' : f.auto_hold ? 'Auto tuning waits: Recheck a pilot or Continue.' : 'Clear fixes are applied and it moves on by itself.'}</p>
    <label class="fd-hint" style="display:flex;align-items:center;justify-content:space-between;gap:12px">Auto tuning
      <input type="checkbox" class="switch" data-a="autogate" ${f.auto_gate ? 'checked' : ''}></label>
    <div class="fd-btns"><button class="btn fd-mid btn-ghost" data-a="abort">Cancel</button><button class="btn fd-mid" data-a="skip">Skip</button><button class="btn fd-mid btn-primary" data-a="next">Continue</button></div>`;
  if (ph === 'review') return `<p class="fd-hint">Apply the suggested gate levels where a pilot was missed.</p>
    <div class="fd-btns"><button class="btn fd-mid btn-ghost" data-a="back">Back</button><button class="btn fd-mid" data-a="apply_all">Apply all</button><button class="btn fd-mid btn-primary" data-a="next">Confirm</button></div>`;
  if (ph === 'staging') return `<button class="btn fd-big btn-good" data-a="go">Pilots ready</button><p class="fd-hint">Pilots land at the start gate. Once they have: Pilots ready, then "Arm your quads", "Ready" and the buzzer after a random hold.</p>
    <div class="fd-btns"><button class="btn fd-mid btn-ghost" data-a="back">Back</button><button class="btn fd-mid btn-ghost" data-a="abort">Cancel</button></div>`;
  if (ph === 'countdown') return `<div class="fd-count">${f.ready_at - f.now > 0 ? 'Arm your quads…' : f.go_at - f.now > 0 ? 'Ready…' : 'GO!'}</div><div class="fd-btns"><button class="btn fd-mid btn-ghost" data-a="back">Back to staging</button></div>`;
  if (ph === 'racing') return `<button class="btn fd-big btn-bad" data-a="abort">${S.race?.mode === 'unlimited' ? 'Stop Unlimited' : 'Stop race'}</button>`;
  if (ph === 'results') return `<p class="fd-hint">${S.race.reopened ? 'Editing a saved result.' : S.race.recovered ? 'Recovered after a restart: check the laps, then confirm to save.' : 'Check the laps, then confirm to save.'}</p>
    <div class="fd-btns"><button class="btn fd-mid" data-a="discard">${S.race.reopened ? 'Cancel' : 'Discard'}</button><button class="btn fd-mid btn-primary" data-a="confirm">${S.race.reopened ? 'Save' : 'Confirm result'}</button></div>`;
  return '';
}
function flowAct(a, body) {
  return post('/api/flow/' + a, body).then(j => { S.flow = j; render(); }).catch(() => toast('Not possible right now'));
}
async function raceAct(a) {
  if (a === 'pilots') return go('pilots');
  if (a === 'start') return post('/api/flow/start').then(poll).catch(() => toast('Could not start'));
  if (a === 'confirm') return post('/api/result/confirm').then(j => { toast(j.saved ? 'Result saved' : 'Result confirmed'); poll(); }).catch(e => toast(e.body?.error || 'Could not confirm'));
  if (a === 'discard') { if (S.race.reopened || confirm(S.race.recovered ? 'Discard this recovered race? Its passes are lost for good.' : 'Discard this race? Its result is not saved.')) post('/api/result/discard').then(poll); return; }
  if (a === 'autogate') {  // automatic gate tuning on / off (same as Settings → Race)
    const on = !S.flow.auto_gate;
    return post('/api/settings', {auto_gate: on}).then(() => { S.flow.auto_gate = on; toast(on ? 'Auto tuning on' : 'Auto tuning off: tune by hand'); poll(); })
      .catch(() => toast('Could not change auto tuning'));
  }
  if (a === 'abort' && S.flow.phase === 'racing' && !confirm('Stop the race now?')) return;
  flowAct(a);
}
function rows(el) {
  const host = $('#rrows', el), f = S.flow, ph = f.phase, r = S.race;
  if (editing(host)) return;
  let html = '';
  const inRace = ['racing', 'results'].includes(ph) || (ph === 'finished' && !stale() && r.phase === 'confirmed');
  if (inRace) {
    const ps = (r.pilots || []).filter(p => p.in).sort((a, b) => (a.position || 99) - (b.position || 99)), lead = ps[0];
    const target = r.mode === 'laps' ? `<small>/${r.laps_target}</small>` : '';
    html = ps.map(p => {
      const pos = p.status !== 'ok' ? `<div class="fd-pos out">${esc(p.status.toUpperCase())}</div>` : `<div class="fd-pos p${Math.min(p.position || 4, 4)}">${p.position || '–'}</div>`;
      const STAT = ['ok', 'dnf', 'dns', 'dq'].map(v => `<option value="${v}" ${p.status === v ? 'selected' : ''}>${v === 'ok' ? 'OK' : v.toUpperCase()}</option>`).join('');
      return `<div class="fd-row" data-slot="${p.slot}">${pos}
        <div class="fd-who"><b>${esc(p.name)}</b><span>${esc(p.channel)} · last ${secs(p.last_s)}</span>
          <span>best ${secs(p.best_s)}${['practice', 'unlimited'].includes(r.mode) ? '' : ` · ${r.mode === 'best3' ? 'best 3' : 'gap'} ${gapOf(p, lead, r)}`}${p.penalty_s ? ` · +${p.penalty_s} s` : ''}</span></div>
        <div class="fd-laps"><b>${p.laps}${target}</b><span>laps</span></div>
        ${ph === 'racing' ? '<button class="btn fd-lapbtn" data-m="lap" aria-label="Add a lap the gate missed">+ Lap</button>' : ''}
        ${ph === 'results' ? `<select class="select fd-status" data-m="status">${STAT}</select>` : ''}
        ${(p.lap_times || []).length ? `<div class="fd-times">${p.lap_times.map((t, i) => `<span>${i + 1}<b>${t.toFixed(2)}</b></span>`).join('')}</div>` : ''}</div>`;
    }).join('');
  } else if (PRE.has(ph)) {
    html = f.pilots.map(p => {
      const c = p.check, [vt, vc, why] = VERDICT[c.verdict] || [c.verdict, '', ''];
      const gate = ph === 'gate' || ph === 'review', vid = ph === 'video';
      const vwhy = p.state === 'no_adapter' ? 'No adapter for this pilot: one adapter per pilot with video, or Portable mode (timing only).'
        : p.state === 'no_signal' ? `No picture: is the quad powered, on ${esc(p.channel)}?` : '';
      const cls = gate && !p.manual ? (c.verdict === 'good' ? 'ok' : ['not_detected', 'weak'].includes(c.verdict) ? 'bad' : '') : vid ? (p.video_ok ? 'ok' : 'bad') : '';
      return `<div class="fd-row ${cls}" data-slot="${p.slot}">
        <div class="fd-pos">${p.slot}</div>
        <div class="fd-who"><b>${esc(p.name)}</b><span>${esc(p.channel)} ${Math.round(p.mhz)}${gate && !p.manual && p.auto_applied ? ` · <b>Adjusted automatically${p.auto_applied > 1 ? ' twice' : ''}</b>` : ''}${gate && !p.manual && why ? ` · ${esc(why)}` :vid && !p.video_ok && vwhy ? ` · ${vwhy}` : ''}</span></div>
        ${vid ? (p.video_ok ? '<span class="pill pill-good">Video good</span>' : statePill(p)) : ''}
        ${gate ? `<div class="fd-laps"><b>${p.manual ? '–' : `${Math.min(c.passes, f.passes_needed)}<small>/${f.passes_needed}</small>`}</b><span>passes</span></div>` : ''}
        <div class="fd-rowbtns">${p.manual ? '<span class="pill plain">Laps by hand</span>' : gate ? `<span class="pill ${vc}">${esc(vt)}</span>` : ''}
          ${gate ? `<button class="btn btn-sm" data-m="recheck">Recheck</button>
            ${!p.manual && c.can_suggest && c.verdict !== 'good' ? '<button class="btn btn-sm" data-m="apply">Apply suggestion</button>' : ''}
            <button class="btn btn-sm btn-ghost" data-m="manual">${p.manual ? 'Use gate' : 'Laps by hand'}</button>` : ''}</div></div>`;
    }).join('');
  } else {
    html = used().map(s => `<div class="fd-row" data-slot="${s.slot}"><div class="fd-pos">${s.slot}</div>
      <div class="fd-who"><b>${esc(s.name)}</b><span>${esc(s.channel)} ${Math.round(s.mhz)}</span></div>${statePill(s)}</div>`).join('');
  }
  setHtml(host, html);
}
const STATE = {locked: ['Locked', 'pill-good'], timing: ['Timing', 'pill-good'], no_signal: ['No signal', 'pill-warn'], opening: ['Opening', 'pill-accent'],
  no_adapter: ['No adapter', 'pill-bad'], reconnecting: ['Reconnecting', 'pill-warn'], error: ['Adapter error', 'pill-bad'], rotorhazard: ['RotorHazard', 'pill-good']};
const statePill = s => { const [t, c] = STATE[s.state] || [s.state || '?', '']; return `<span class="pill ${c}">${esc(t)}</span>`; };

// ---------------------------------------------------------------- Pilots
let pilotsMode = null;
tabs.pilots = {
  show(el) {
    pilotsMode ||= S.state?.casual?.on ? 'quick' : 'group';
    el.innerHTML = `<div class="seg fd-seg" id="pmode"><button data-p="quick">Quick race</button><button data-p="group">Group</button></div>
      <div id="pbody"></div>`;
    if (!S.pilots) get('/api/db/pilots').then(p => { S.pilots = p; if (tab === 'pilots') draw(el, true); }).catch(() => { S.pilots = []; });
    el.onclick = e => pilotsClick(el, e);
    el.onchange = e => pilotsChange(el, e);
    draw(el, true);
  },
  update(el) { draw(el, false); },
};
function draw(el, force) {
  const body = $('#pbody', el);
  if (!body) return;
  $$('#pmode button', el).forEach(b => b.classList.toggle('on', b.dataset.p === pilotsMode));
  const locked = busy();
  if (pilotsMode === 'quick') {
    const c = S.state?.casual;
    const sig = JSON.stringify([c, locked, !!S.pilots]);
    if (!force && (body.dataset.sig === sig || editing(body))) return;
    body.dataset.sig = sig;
    body.innerHTML = quickHtml(c, locked);
  } else {
    const sig = JSON.stringify([used().map(s => [s.slot, s.name, s.channel]), S.state?.heat?.id, locked, S.settings?.quick_mode, S.settings?.quick_laps, S.settings?.quick_time]);
    if (!force && (body.dataset.sig === sig || editing(body))) return;
    body.dataset.sig = sig;
    body.innerHTML = groupHtml(locked);
  }
}
// "Everyone on one adapter": the channels it uses are offered whatever the bands in Settings
const ONE = ['F1', 'F4', 'F2', 'F3'];
const oneAdapter = name => !!(S.settings?.one_adapter && S.settings?.timing_only && ONE.includes(name));
function chOpts(cur) {
  const on = new Set(S.settings?.bands || ['R']);
  return S.channels.filter(c => on.has(c.band) || c.name === cur || oneAdapter(c.name)).map(c => `<option value="${esc(c.name)}" data-mhz="${c.mhz}" ${c.name === cur ? 'selected' : ''}>${esc(c.name)} · ${c.mhz}</option>`).join('');
}
function quickHtml(c, locked) {
  let sum = '';
  if (c?.on) {
    const need = Math.floor(c.best_of / 2) + 1;
    sum = `<div class="card fd-card"><div class="fd-sum">${c.pilots.map(p => `<div><b>${esc(p.name)}</b><span>${esc(p.channel)}${p.pb ? ` · PB ${p.pb.toFixed(2)}` : ''}</span>
        ${c.mode === 'duel' && c.best_of > 1 ? `<span class="fd-wins${p.wins >= need ? ' won' : ''}">${p.wins}</span>` : ''}</div>`).join(c.mode === 'race' ? '<i>·</i>' : '<i>v</i>')}</div>
      <p class="fd-hint">${esc(fmtText(c.fmt, c.laps, c.time_s))}${c.mode === 'duel' && c.best_of > 1 ? ` · best of ${c.best_of}` : ''}${c.winner ? ` · <b>${esc(c.winner)} wins</b>` : ''}</p>
      <div class="fd-btns">${c.mode === 'duel' && c.races ? '<button class="btn fd-mid btn-ghost" data-q="reset">Reset score</button>' : ''}<button class="btn fd-mid btn-ghost" data-q="end" ${locked ? 'disabled' : ''}>End quick race</button></div></div>`;
  }
  const mode = quickHtml.mode || c?.mode || 'solo', duel = mode === 'duel';
  const n = mode === 'race' ? Math.min(8, Math.max(2, c?.mode === 'race' ? c.pilots.length : 4)) : duel ? 2 : 1;  // Race: 2 .. 8 pilots
  const list = (S.pilots || []).map(p => `<option value="${p.id}">${esc(p.name)}${p.callsign ? ` · ${esc(p.callsign)}` : ''}</option>`).join('');
  const who = k => `<div class="fd-field" data-k="${k}"><label>${mode === 'solo' ? 'Pilot' : `Pilot ${k}`}</label>
      <select class="select" data-q="p"><option value="guest">New name…</option>${list}</select>
      <input class="input" data-q="n" placeholder="Name" maxlength="40" autocomplete="off">
      <select class="select" data-q="c"><option value="">Auto channel</option>${chOpts('')}</select></div>`;
  quickHtml.who = who;
  return `${sum}<div class="card fd-card"><div class="seg fd-seg" id="qmode"><button data-qm="solo" class="${mode === 'solo' ? 'on' : ''}">Solo</button><button data-qm="duel" class="${duel ? 'on' : ''}">1v1</button><button data-qm="race" class="${mode === 'race' ? 'on' : ''}">Race</button></div>
    <div id="qrows">${Array.from({length: n}, (_, i) => who(i + 1)).join('')}</div>
    ${mode === 'race' ? '<div class="fd-btns"><button class="btn fd-mid btn-ghost" data-qc="rm">− Pilot</button><button class="btn fd-mid" data-qc="add">+ Pilot</button></div>' : ''}
    <div class="fd-field"><label>Format</label><select class="select" id="qfmt">${Object.entries(MODES).map(([k, t]) => `<option value="${k}" ${k === 'laps' ? 'selected' : ''}>${t}</option>`).join('')}</select></div>
    <div class="fd-pair"><div class="fd-field"><label>Laps</label><input class="input" id="qlaps" type="number" inputmode="numeric" min="1" max="20" value="3"></div>
      <div class="fd-field"><label>Time (s)</label><input class="input" id="qtime" type="number" inputmode="numeric" min="10" max="900" step="10" value="120"></div></div>
    <label class="fd-hint" style="display:flex;align-items:center;justify-content:space-between;gap:12px">Time limit (first to N laps stops at the time)<input type="checkbox" class="switch" id="qcap"></label>
    ${duel ? '<div class="fd-field"><label>Series</label><select class="select" id="qbo"><option value="1">One race</option><option value="3">Best of 3</option><option value="5">Best of 5</option></select></div>' : ''}
    <button class="btn fd-big btn-primary" data-q="setup" ${locked ? 'disabled' : ''}>${c?.on ? 'Set up this race instead' : 'Set up the race'}</button>
    ${locked ? '<p class="fd-hint">A race is on: change pilots after it.</p>' : ''}</div>`;
}
function groupHtml(locked) {
  const st = S.state, s = S.settings || {};
  const heat = st.heat ? `<div class="card fd-card"><p class="fd-hint">An event heat is loaded: <b>${esc(st.heat.event)} · ${esc(st.heat.label)}</b>. Its pilots are below.</p>
    <button class="btn fd-mid btn-ghost" data-g="unload" ${locked ? 'disabled' : ''}>Unload it (race the group instead)</button></div>` : '';
  const list = used().map(p => `<div class="fd-row" data-slot="${p.slot}"><div class="fd-pos">${p.slot}</div>
      <div class="fd-who"><input class="input fd-name" data-g="name" value="${esc(p.name)}" maxlength="40" ${locked ? 'disabled' : ''}>
        <select class="select" data-g="ch" ${locked ? 'disabled' : ''}>${chOpts(p.channel)}</select></div>
      <button class="btn fd-iconbtn btn-ghost" data-g="remove" aria-label="Remove ${esc(p.name)}" ${locked ? 'disabled' : ''}><svg viewBox="0 0 24 24"><path d="M6 6l12 12M18 6L6 18"/></svg></button></div>`).join('');
  const free = (S.state?.slots || []).some(x => !x.used);
  return `${heat}<div class="fd-rows">${list || '<div class="fd-empty"><b>No pilots yet</b>Add each pilot with their video channel.</div>'}</div>
    ${free ? `<div class="card fd-card"><div class="fd-field"><label>Add a pilot</label>
      <select class="select" id="gpick"><option value="">New name…</option>${(S.pilots || []).map(p => `<option value="${p.id}">${esc(p.name)}</option>`).join('')}</select>
      <input class="input" id="gname" placeholder="Name" maxlength="40" autocomplete="off"><select class="select" id="gch">${chOpts(nextChannel())}</select></div>
      <button class="btn fd-big btn-primary" data-g="add" ${locked ? 'disabled' : ''}>Add pilot</button></div>` : ''}
    <div class="card fd-card"><div class="fd-field"><label>Group race format</label><select class="select" data-s="quick_mode">${Object.entries(MODES).map(([k, t]) => `<option value="${k}" ${k === s.quick_mode ? 'selected' : ''}>${t}</option>`).join('')}</select></div>
      <div class="fd-pair"><div class="fd-field"><label>Laps</label><input class="input" data-s="quick_laps" type="number" inputmode="numeric" min="1" max="20" value="${s.quick_laps || 3}"></div>
      <div class="fd-field"><label>Time (s)</label><input class="input" data-s="quick_time" type="number" inputmode="numeric" min="10" max="900" step="10" value="${s.quick_time || 120}"></div></div>
      <label class="fd-hint" style="display:flex;align-items:center;justify-content:space-between;gap:12px">Time limit (first to N laps stops at the time)<input type="checkbox" class="switch" data-s="quick_cap" ${s.quick_cap ? 'checked' : ''}></label>
      ${st.casual?.on || st.heat ? '' : '<p class="fd-hint">Everyone above races together in this format.</p>'}
      ${st.casual?.on ? `<button class="btn fd-mid btn-ghost" data-g="usegroup" ${locked ? 'disabled' : ''}>Race the group (ends the quick race)</button>` : ''}</div>`;
}
// a channel nobody uses yet, spread out like pilots fly (R1, R3, R6, R8 ...)
function nextChannel() {
  const taken = new Set(used().map(s => s.channel));
  return [...(S.settings?.one_adapter && S.settings?.timing_only ? ONE : []), 'R1', 'R8', 'R3', 'R6', 'R5', 'R2', 'R4', 'R7'].find(c => !taken.has(c) && S.channels.some(x => x.name === c)) || S.channels[0]?.name || '';
}
const chosen = sel => ({channel: sel.value, mhz: Number(sel.selectedOptions[0]?.dataset.mhz) || 0});
async function pilotsClick(el, e) {
  const pm = e.target.closest('[data-p]')?.dataset.p;
  if (pm) { pilotsMode = pm; draw(el, true); return; }
  const qm = e.target.closest('[data-qm]')?.dataset.qm;
  if (qm) { quickHtml.mode = qm; draw(el, true); return; }
  const qc = e.target.closest('[data-qc]')?.dataset.qc;  // Race: a pilot more / fewer (2 .. 8), what is chosen stays
  if (qc) {
    const box = $('#qrows', el), k = $('[data-k]', box).length;
    if (qc === 'add' && k < 8) box.insertAdjacentHTML('beforeend', quickHtml.who(k + 1));
    if (qc === 'rm' && k > 2) $('[data-k]', box).at(-1).remove();
    return;
  }
  const q = e.target.closest('[data-q]')?.dataset.q;
  if (q === 'end' || q === 'reset') { await post('/api/casual/' + q).catch(() => {}); poll(); return; }
  if (q === 'setup') {
    const body = {mode: quickHtml.mode || S.state?.casual?.mode || 'solo', fmt: $('#qfmt', el).value, laps: Number($('#qlaps', el).value), time_s: Number($('#qtime', el).value), best_of: Number($('#qbo', el)?.value || 1), cap: !!$('#qcap', el)?.checked, count: $('#qrows [data-k]', el).length};
    for (const row of $$('[data-k]', el)) {
      const k = row.dataset.k, p = $('[data-q=p]', row).value;
      body[`p${k}`] = p && p !== 'guest' ? Number(p) : 0;
      body[`n${k}`] = p === 'guest' ? $('[data-q=n]', row).value.trim() : '';
      body[`c${k}`] = $('[data-q=c]', row).value;
    }
    try { await post('/api/casual', body); toast('Ready: the adapters retune'); await poll(); go('race'); }
    catch (err) { toast(err.body?.error || 'Could not set it up'); }
    return;
  }
  const g = e.target.closest('[data-g]')?.dataset.g, row = e.target.closest('[data-slot]');
  if (g === 'remove' && row) { await post(`/api/pilots/${row.dataset.slot}/remove`).catch(() => toast('Not possible right now')); poll(); }
  else if (g === 'add') {
    const pick = $('#gpick', el).value, name = $('#gname', el).value.trim(), ch = chosen($('#gch', el));
    const p = (S.pilots || []).find(x => String(x.id) === pick);
    if (!p && !name) return toast('Type a name');
    try { await post('/api/pilots', {name: p ? p.name : name, pilot_id: p ? p.id : 0, ...ch}); toast(`${p ? p.name : name} added on ${ch.channel}`); }
    catch { toast('No free slot'); }
    poll();
  } else if (g === 'unload') { await post('/api/heat/unload').catch(() => {}); poll(); }
  else if (g === 'usegroup') { await post('/api/casual/end').catch(() => {}); poll(); }
}
async function pilotsChange(el, e) {
  const t = e.target, row = t.closest('[data-slot]');
  if (t.dataset.q === 'p') {  // a listed pilot: their channel; a new name: type it
    const k = t.closest('[data-k]'), p = (S.pilots || []).find(x => String(x.id) === t.value);
    $('[data-q=n]', k).classList.toggle('hidden', t.value !== 'guest');
    if (p?.channel) $('[data-q=c]', k).value = p.channel;
  } else if (t.id === 'gpick') {
    $('#gname', el).classList.toggle('hidden', !!t.value);
    const p = (S.pilots || []).find(x => String(x.id) === t.value);
    if (p?.channel && [...$('#gch', el).options].some(o => o.value === p.channel)) $('#gch', el).value = p.channel;
  } else if (t.dataset.g === 'ch' && row) {
    await post(`/api/pilots/${row.dataset.slot}`, chosen(t)).catch(() => toast('Not possible right now'));
    poll();
  } else if (t.dataset.g === 'name' && row && t.value.trim()) {
    await post(`/api/pilots/${row.dataset.slot}`, {name: t.value.trim()}).catch(() => {});
    t.blur(); poll();
  } else if (t.dataset.s) {
    const v = t.dataset.s === 'quick_mode' ? t.value : t.type === 'checkbox' ? t.checked : Number(t.value);
    S.settings = await post('/api/settings', {[t.dataset.s]: v}).catch(() => S.settings);
  }
}

// ---------------------------------------------------------------- Gate
const gate = {cards: new Map(), alive: false, sig: '', say: pref('gatesay', false), win: (() => { try { return Number(localStorage.getItem('field.gatewin')) === 10 ? 10 : 30; } catch { return 30; } })()};
tabs.gate = {
  show(el) {
    gate.alive = true; gate.sig = '';
    el.innerHTML = `<div class="fd-what"><span>Drag a pilot's enter / exit line, or type the levels.</span></div>
      <label class="fd-say"><span><b>Announce passes</b><small>This phone says each pass the gate counts, with the time since the last one:
        handy when you fly alone.</small></span><input type="checkbox" class="switch" id="gsay" ${gate.say ? 'checked' : ''}></label>
      <label class="fd-say hidden" id="gbuzz-row"><span><b>Buzz on each pass</b><small>The Pi's buzzer gives a quick blip for every pass the gate
        counts (any pilot): you hear it on the field without a phone.</small></span><input type="checkbox" class="switch" id="gbuzz"></label>
      <div class="fd-legend"><span><i style="background:var(--series-level)"></i>Signal</span><span><i style="background:var(--series-enter)"></i>Enter</span>
      <span><i style="background:var(--series-exit)"></i>Exit</span><span><i style="background:var(--series-pass)"></i>Pass</span></div><div id="gcards"></div>`;
    // the Pi's buzzer: only on a Pi (the field Wi-Fi API answers there), the setting lives on the Pi
    get('/api/wifi').then(w => {
      if (!w?.supported || !$('#gbuzz-row', el)) return;
      $('#gbuzz-row', el).classList.remove('hidden');
      return get('/api/settings').then(st => { $('#gbuzz', el).checked = !!st.buzz_pass; });
    }).catch(() => {});
    $('#gbuzz', el).onchange = async e => {
      try {
        const st = await post('/api/settings', {buzz_pass: e.target.checked});
        e.target.checked = !!st.buzz_pass;
        toast(st.buzz_pass ? 'The Pi buzzes on each pass' : 'Pass buzzer off');
      } catch { e.target.checked = !e.target.checked; toast('Could not change it'); }
    };
    $('#gsay', el).onchange = e => {
      gate.say = e.target.checked;
      setPref('gatesay', gate.say);
      if (gate.say) speak('Announcing passes.', true);
      toast(gate.say ? 'Announcing passes on this phone' : 'Pass announcements off');
    };
    this.update(el);
  },
  hide() {
    gate.alive = false;
    for (const cd of gate.cards.values()) cd.gg?.stop();
    gate.cards.clear();
  },
  update(el) {
    const host = $('#gcards', el);
    if (!host) return;
    const sl = used(), sig = sl.map(s => s.slot).join(',');
    if (sig !== gate.sig) {
      gate.sig = sig;
      for (const cd of gate.cards.values()) { cd.alive = false; cd.gg?.stop(); }
      gate.cards.clear();
      host.innerHTML = sl.length ? '' : '<div class="fd-empty"><b>No pilots</b>Add pilots first.</div>';
      for (const s of sl) gateCard(host, s.slot);
    }
    for (const s of sl) {
      const cd = gate.cards.get(s.slot);
      if (!cd) continue;
      $('[data-k=name]', cd.el).textContent = s.name;
      $('[data-k=ch]', cd.el).textContent = `${s.channel} ${Math.round(s.mhz)}`;
      setHtml($('[data-k=pill]', cd.el), statePill(s));
      cd.gainShared?.();
    }
  },
};
function gateCard(host, slot) {
  const card = document.createElement('div');
  card.className = 'card fd-card fd-gate';
  card.innerHTML = `<div class="fd-gh"><b data-k="name"></b><span class="faint" data-k="ch"></span><span data-k="pill"></span><div class="spacer"></div>
      <span class="fd-now"><b data-k="now">–</b> dBFS</span>
      <div class="seg fd-win" data-k="win"><button data-w="10">10 s</button><button data-w="30">30 s</button></div></div>
    <canvas class="graph"></canvas>
    <div class="fd-gf">
      <label data-gm="1">Rise <input class="input" data-g="rise_db" type="number" inputmode="decimal" step="0.5" min="2"></label>
      <label data-gm="1">Hysteresis <input class="input" data-g="hyst_db" type="number" inputmode="decimal" step="0.5" min="1"></label>
      <label data-gm="0">Enter <input class="input" data-g="enter_db" type="number" inputmode="decimal" step="0.5"></label>
      <label data-gm="0">Exit <input class="input" data-g="exit_db" type="number" inputmode="decimal" step="0.5"></label>
      <label><span>Min <span class="faint">s</span></span><input class="input" data-g="min_lap_s" type="number" inputmode="decimal" step="0.5" min="0.5"></label></div>
    <div class="fd-gs">
      <div class="fd-gr"><span>Timing input</span><div class="seg" data-gs="path"><button data-v="2">Best of A/B</button><button data-v="1">B · gate</button><button data-v="0">A · video</button></div></div>
      <div class="fd-gr"><span>Thresholds</span><div class="seg" data-gs="mode"><button data-v="1">Relative</button><button data-v="0">Fixed</button></div></div>
      <div class="fd-gr"><span>Smoothing</span><label class="fd-unit"><input class="input" data-g="smooth_ms" type="number" inputmode="decimal" step="1" min="0" max="500"> ms</label></div>
      <div class="fd-gr"><span>Gain</span><div class="seg" data-gs="agc"><button data-v="0">Fixed</button><button data-v="1">Chip AGC</button></div></div>
      <div class="fd-gr" data-k="gainrow"><span></span><div class="row tight"><label class="fd-unit"><input class="input" data-g="gain_db" type="number" inputmode="numeric" step="1" min="0" max="60"> dB</label>
        <button class="btn btn-sm" data-x="autogain" title="A gain that puts the strongest signal of the last 20 s at about -8 dBFS: fly close to the antenna first">Auto set</button></div></div>
      <div class="fd-gnote" data-k="gainnote"></div>
      <p class="fd-hint" style="margin:0">Gain too high (the line flat at the top, passes that never come down)? Lower it, or fly close to the
        antenna and press <b>Auto set</b>. Chip AGC flattens passes: keep a fixed gain for timing.</p>
    </div>
    <button class="btn btn-ghost fd-mid" data-x="reset">Reset the lines</button>`;
  host.append(card);
  const cd = {el: card, cfg: null, gg: null, alive: true, gen: 0};
  gate.cards.set(slot, cd);
  const fill = () => {
    if (!cd.cfg) return;
    for (const i of $$('[data-g]', card)) if (document.activeElement !== i) i.value = i.dataset.g === 'gain_db' && cd.cfg.gain_db < 0 ? '' : cd.cfg[i.dataset.g];
    $$('[data-gm]', card).forEach(x => { x.style.display = Number(x.dataset.gm) === cd.cfg.mode ? '' : 'none'; });
    const segv = {path: cd.cfg.path, mode: cd.cfg.mode, agc: cd.cfg.gain_db < 0 ? 1 : 0};
    for (const g of $$('[data-gs]', card)) for (const b of $$('button', g)) b.classList.toggle('on', Number(b.dataset.v) === segv[g.dataset.gs]);
    $('[data-k=gainrow]', card).style.display = cd.cfg.gain_db < 0 ? 'none' : '';
    gainShared();
  };
  // timing only: a pilot timed on another pilot's adapter uses that pilot's gain (one gain per adapter)
  const gainShared = () => {
    const st = (S.state?.slots || [])[slot - 1] || {}, lead = st.timing_only && st.timed_by && st.timed_by !== slot ? st.timed_by : 0;
    const ln = lead ? ((S.state.slots[lead - 1] || {}).name || 'slot ' + lead) : '';
    setHtml($('[data-k=gainnote]', card), lead ? `Shares <b>${esc(ln)}</b>'s adapter: its gain is set on ${esc(ln)}'s card.` : '');
    for (const x of $$('[data-gs=agc] button, [data-g=gain_db], [data-x=autogain]', card)) x.disabled = !!lead;
  };
  cd.gainShared = gainShared;
  const save = async () => { cd.gen++; try { cd.cfg = await post('/api/gate/' + slot, cd.cfg); } finally { cd.gen++; } fill(); };
  for (const i of $$('[data-g]', card)) i.addEventListener('change', () => { if (cd.cfg) { cd.cfg[i.dataset.g] = Number(i.value); save(); } });
  for (const g of $$('[data-gs]', card)) g.addEventListener('click', e => {
    const b = e.target.closest('button[data-v]');
    if (!b || !cd.cfg || b.disabled) return;
    const v = Number(b.dataset.v), k = g.dataset.gs;
    if (k === 'agc') cd.cfg.gain_db = v ? -1 : (cd.cfg.gain_db < 0 ? 30 : cd.cfg.gain_db);
    else cd.cfg[k] = v;
    fill();
    save().then(() => { if (k === 'agc') toast(v ? 'Chip AGC on: passes flatten, use a fixed gain for timing' : `Fixed gain ${cd.cfg.gain_db} dB`); });
  });
  $('[data-x=autogain]', card).addEventListener('click', async () => {
    cd.gen++;
    try {
      cd.cfg = await post(`/api/gate/${slot}/autogain`, {});
      toast(`Gain set to ${cd.cfg.gain_db} dB`);
    } catch { toast('Could not set the gain'); } finally { cd.gen++; }
    fill();
  });
  $('[data-x=reset]', card).addEventListener('click', async () => {  // the enter / exit lines back to the defaults
    cd.gen++;
    try { cd.cfg = await post(`/api/gate/${slot}/reset`, {}); toast('Lines reset'); } catch { toast('Could not reset the lines'); } finally { cd.gen++; }
    fill();
  });
  // how much of the signal the graph shows: 30 s (time to fly round and check), or 10 s for a closer look; the
  // choice is kept on this phone
  const showWin = () => $$('[data-w]', card).forEach(b => b.classList.toggle('on', Number(b.dataset.w) === gate.win));
  $('[data-k=win]', card).addEventListener('click', e => {
    const b = e.target.closest('[data-w]');
    if (!b) return;
    gate.win = Number(b.dataset.w);
    try { localStorage.setItem('field.gatewin', String(gate.win)); } catch { /* private window */ }
    for (const c of gate.cards.values()) $$('[data-w]', c.el).forEach(x => x.classList.toggle('on', Number(x.dataset.w) === gate.win));
  });
  showWin();
  // a pass the gate counted: say it (the Gate tab's switch), with the time since this pilot's last one
  let lastPass = 0;
  const onPass = (t, old) => {
    const gap = lastPass && t - lastPass < 300 ? t - lastPass : 0;
    lastPass = t;
    if (old || !gate.say || !gate.alive) return;
    const name = ((S.state?.slots || [])[slot - 1] || {}).name || 'Pilot ' + slot;
    if (voice.unlocked) beep(1400, 70, 0, true);
    speak(`${name}, pass${gap ? ', ' + gap.toFixed(1) : ''}`, true);
  };
  cd.gg = gateGraph($('canvas', card), slot, {win: () => gate.win, cfg: () => cd.cfg, pass: onPass, changed: fill, commit: save, compact: true, poll: 250,
    alive: () => gate.alive && cd.alive, level: v => { $('[data-k=now]', card).textContent = v.toFixed(1); }});
  get('/api/gate/' + slot).then(j => { cd.cfg = j; fill(); });
  every(3000, async () => {  // changed elsewhere (the PC, the race start's suggestion)
    if (cd.gg.dragging() || editing(card)) return;
    const gen = cd.gen, j = await get('/api/gate/' + slot);
    if (gen === cd.gen && !cd.gg.dragging() && !editing(card)) { cd.cfg = j; fill(); }
  }, () => gate.alive && cd.alive);
}

// ---------------------------------------------------------------- Results
tabs.results = {
  async show(el) {
    el.innerHTML = '<div class="fd-what"><span>Races saved on this Play League, newest first. Tap one for its result.</span></div><div id="rlist" class="fd-rows"></div>';
    let list = [];
    try { list = await get('/api/races?limit=40'); } catch { /* none */ }
    const host = $('#rlist', el);
    if (!host) return;
    host.innerHTML = list.length ? list.map(r => {
      const when = r.started ? new Date(r.started.replace(' ', 'T')).toLocaleString(undefined, {weekday: 'short', hour: '2-digit', minute: '2-digit'}) : '';
      const what = r.event ? `${esc(r.event)} · ${esc(r.bracket_label || `${r.kind === 'main' ? 'Main' : 'Heat'} ${r.number || ''}`)}` : 'Quick race';
      return `<details class="card fd-card fd-race" data-id="${r.id}"><summary><div><b>${esc(r.pilots || '–')}</b><span>${what} · ${esc(fmtText(r.mode, r.laps, r.time_s))}</span></div>
        <span class="faint">${esc(when)}</span></summary><div class="fd-detail">Loading…</div></details>`;
    }).join('') : '<div class="fd-empty"><b>No saved races yet</b>Confirm a result after a race to keep it.</div>';
    host.ontoggle = null;
    for (const d of $$('details', host)) d.addEventListener('toggle', () => { if (d.open && !d.dataset.loaded) detail(d); });
  },
};
async function detail(d) {
  d.dataset.loaded = '1';
  const box = $('.fd-detail', d);
  try {
    const j = await get('/api/races/' + d.dataset.id);
    const rs = [...j.results].sort((a, b) => (a.position || 99) - (b.position || 99));
    box.innerHTML = `<table class="table fd-table"><thead><tr><th>#</th><th>Pilot</th><th class="r">Laps</th><th class="r">Best</th><th class="r">Total</th></tr></thead><tbody>
      ${rs.map(r => `<tr><td>${r.status !== 'ok' ? esc(r.status.toUpperCase()) : r.position || '–'}</td><td><b>${esc(r.name)}</b> <span class="faint">${esc(r.channel)}</span></td>
        <td class="r">${r.laps}</td><td class="r">${secs(r.best_s)}</td><td class="r">${secs(r.total_s)}</td></tr>`).join('')}</tbody></table>`;
  } catch { box.textContent = 'Could not load it.'; }
}

// ---------------------------------------------------------------- More
let wifi = null;
tabs.more = {
  show(el) {
    el.innerHTML = `<div class="card fd-card">
        ${sw('voice', 'Race voice on this phone', 'Speaks the race calls and plays the start tone here. Turn the phone\'s volume up.', voice.on)}
        <button class="btn fd-mid btn-ghost" data-x="test">Test the voice</button>
        ${sw('awake', 'Keep the screen on', 'So the voice keeps going with the phone in a pocket.', keep.on)}
        ${sw('light', 'Sunlight colours', 'Dark text on light: easier to read outside.', document.documentElement.classList.contains('fd-light'))}</div>
      <div class="card fd-card">${sw('portable', 'Portable mode', 'Lap timing only (no video), run from phones. For a Raspberry Pi outside.', !!S.settings?.portable, 'set')}
        ${sw('one_adapter', 'Everyone on one adapter (up to 4)', 'Timing only: races of 2 to 4 pilots get channels one adapter can time together: F1, F2, F3, F4. Pilots must set their video transmitter to the channel shown. Off: the usual Raceband spacing.', !!S.settings?.one_adapter, 'set')}
        ${sw('timing_wide', 'Two pilots per adapter (R1 + R3)', 'Timing only: one adapter times two pilots on spaced Raceband channels (R1 + R3, R6 + R8). Without it only neighbours (R1 + R2) share. Experimental.', !!S.settings?.timing_wide, 'set')}</div>
      <div class="card fd-card hidden" id="wifi"></div>
      <div class="card fd-card"><a class="btn fd-mid btn-ghost" href="/?full=1">Open the full app</a>
        <p class="fd-hint" id="ver"></p></div>`;
    el.onchange = async e => {
      const k = e.target.dataset.sw;
      if (!k) return;
      const on = e.target.checked;
      if (k === 'voice') setVoice(on);
      else if (k === 'awake') { setPref('awake', on); keepAwake(on); }
      else if (k === 'light') { setPref('light', on); document.documentElement.classList.toggle('fd-light', on); }
      else if (k === 'portable') {
        S.settings = await post('/api/settings', {portable: on}).catch(() => S.settings);
        toast(on ? 'Portable mode on: lap timing only' : 'Portable mode off');
      } else if (k === 'one_adapter') {
        S.settings = await post('/api/settings', {one_adapter: on}).catch(() => S.settings);
        toast(on ? 'Races of up to 4 now use F1 to F4' : 'Channels are spread out again');
        poll();
      } else if (k === 'timing_wide') {
        S.settings = await post('/api/settings', {timing_wide: on}).catch(() => S.settings);
        toast(on ? 'R1 + R3 can share one adapter now' : 'Only neighbouring channels share an adapter');
      }
    };
    el.onclick = async e => {
      const x = e.target.closest('[data-x]')?.dataset.x;
      if (x === 'test') { unlock(); speak('This is the race voice. Pilots, fly through the start gate.'); beep(1000, 400, 3.2); }
      else if (x === 'hotspot' || x === 'home') {
        const msg = x === 'hotspot'
          ? `Switch the Pi to its own Wi-Fi "${wifi?.ssid}" now? This phone loses the connection: join "${wifi?.ssid}" and open http://10.42.0.1 (if nobody joins within 3 minutes, the Pi goes back to your Wi-Fi by itself)`
          : 'Switch the Pi back to your known Wi-Fi? Phones on the Pi\'s hotspot lose the connection.';
        if (!confirm(msg)) return;
        await post('/api/wifi/' + x).catch(() => {});
        toast('Switching the Wi-Fi…');
      } else if (x === 'showpass') { const p = $('#wpass', el); p.textContent = wifi?.password || ''; }
    };
    $('#ver', el).textContent = S.state ? `Play League ${S.state.version || ''} · ${S.state.platform || ''}` : '';
    loadWifi(el);
  },
};
function sw(k, title, hint, on, kind = 'pref') {
  return `<label class="fd-sw"><div><b>${esc(title)}</b><span>${esc(hint)}</span></div><input type="checkbox" class="switch" data-sw="${k}" data-kind="${kind}" ${on ? 'checked' : ''}></label>`;
}
async function loadWifi(el) {
  try { wifi = await get('/api/wifi'); } catch { wifi = null; }
  const box = $('#wifi', el);
  if (!box || !wifi?.supported) return;
  box.classList.remove('hidden');
  const hot = wifi.mode === 'hotspot';
  box.innerHTML = `<div class="fd-gh"><b>Pi Wi-Fi</b><div class="spacer"></div><span class="pill ${hot ? 'pill-accent' : wifi.mode === 'home' ? 'pill-good' : ''}">${hot ? 'Own hotspot' : wifi.mode === 'home' ? 'Home Wi-Fi' : 'Off'}</span></div>
    ${hot ? `<p class="fd-hint">${wifi.clients} device${wifi.clients === 1 ? '' : 's'} connected. Other phones: join the network, then open <b>http://10.42.0.1</b></p>`
      : `<p class="fd-hint">On ${esc(wifi.home || 'your Wi-Fi')}${wifi.address ? ` at ${esc(wifi.address)}` : ''}. Outside, with no known Wi-Fi in range, the Pi makes its own network about 30 s after it starts.</p>`}
    ${wifi.set_up ? `<dl class="fd-dl"><dt>Network</dt><dd>${esc(wifi.ssid)}</dd><dt>Password</dt><dd id="wpass"><button class="btn btn-sm btn-ghost" data-x="showpass">Show</button></dd></dl>
      <div class="fd-qr"><figure><img src="/api/wifi/qr/join" alt="QR code: join the Pi's Wi-Fi"><figcaption>Scan to join the Wi-Fi</figcaption></figure>
        ${hot ? '<figure><img src="/api/wifi/qr/page" alt="QR code: open this page"><figcaption>Then scan to open this page</figcaption></figure>' : ''}</div>` : '<p class="fd-hint">No hotspot set up: run linux/install.sh on the Pi.</p>'}
    ${wifi.set_up ? `<button class="btn fd-mid ${hot ? '' : 'btn-ghost'}" data-x="${hot ? 'home' : 'hotspot'}">${hot ? 'Back to home Wi-Fi' : 'Start the hotspot now'}</button>` : ''}`;
}

// ---------------------------------------------------------------- start
if (pref('light', false)) document.documentElement.classList.add('fd-light');
voiceButton();
(async () => {
  await loadSettings();
  try { S.channels = await get('/api/channels'); } catch { /* none */ }
  let first = 'race';
  try { first = sessionStorage.getItem('field.tab') || 'race'; } catch { /* private */ }
  await poll();
  go(first);
  every(400, poll);
  every(350, pollVoice);
  every(5000, loadSettings);
})();
