// AnalogRX app: shell (race bar, navigation) and views. Talks to the engine over the JSON API.
import {$, $$, esc, get, post, secs, clock, liveClock, standings, toast, ask, copy, fit, cssVar, every, video, multiSelect, events, toCsv, download, fileName, parseCsv, printReport, bracketTree, bracketLines, bracketCaption, pointsChart, SERIES, demo, gateGraph} from './arx.js';  // @league-line
// @rx: import {$, $$, esc, get, post, toast, ask, copy, fit, cssVar, every, video, multiSelect, events} from './arx.js';
import {logFor, cmpVer} from './changelog.js';
import {view as analyserView} from './analyser.js';
import {showDriverSteps, simpleSteps, driverFiles, copyText} from './driver.js';
import {resultTable, savedRace} from './result-table.js';  // @league-line
import {workflow, sceneCfg, loadLayout} from './overlay-kit.js';  // @league-line

// ---------------------------------------------------------------- shared state
const S = {state: null, race: null, channels: [], settings: {bands: ['R']}};
const BANDS = [
  {value: 'R', label: 'Raceband', hint: 'R1–R8'},
  {value: 'F', label: 'Fatshark / ImmersionRC', hint: 'F1–F8'},
  {value: 'A', label: 'Boscam A', hint: 'A1–A8'},
  {value: 'B', label: 'Boscam B', hint: 'B1–B8'},
  {value: 'E', label: 'Boscam E', hint: 'E1–E8'},
  {value: 'L', label: 'Lowband', hint: 'L1–L8 · 5362–5621 MHz'},
];
const listeners = new Set();  // views re-render from S on every poll
const leagueListeners = new Set();  // views showing the pilot list or events: reload on a league change
const onLeague = fn => (leagueListeners.add(fn), () => leagueListeners.delete(fn));
// @league-begin
// "First to 3 laps", "Fastest 3 consecutive laps in 2:00", ...
const MODES = {best3: 'Fastest 3 consecutive laps', laps: 'First to N laps', timed: 'Most laps in the time', practice: 'Practice (no finish)'};
function formatText(f) {
  const t = f.time_s >= 60 ? `${Math.floor(f.time_s / 60)}:${String(Math.round(f.time_s % 60)).padStart(2, '0')}` : `${Math.round(f.time_s)} s`;
  const cap = f.cap_s > 0 ? ` · stops at ${f.cap_s >= 60 ? `${Math.floor(f.cap_s / 60)}:${String(Math.round(f.cap_s % 60)).padStart(2, '0')}` : `${Math.round(f.cap_s)} s`}` : '';
  return f.mode === 'laps' ? `First to ${f.laps} lap${f.laps === 1 ? '' : 's'}${cap}` : f.mode === 'best3' ? `Fastest 3 consecutive laps in ${t}`
    : f.mode === 'timed' ? `Most laps in ${t}` : f.mode === 'unlimited' ? 'Unlimited' : f.mode === 'elimination' ? 'Elimination'
    : f.mode === 'koth' ? `King of the hill · ${t}` : f.mode === 'target' ? `Target time · ${f.laps} lap${f.laps === 1 ? '' : 's'}`
    : f.mode === 'consistency' ? `Consistency · ${f.laps} lap${f.laps === 1 ? '' : 's'}` : f.mode === 'relay' ? `Team relay · ${f.laps} lap${f.laps === 1 ? '' : 's'} a leg${f.rounds > 1 ? `, ${f.rounds} rounds` : ''}`
    : f.mode === 'pursuit' ? `Team pursuit · ${f.laps} lap${f.laps === 1 ? '' : 's'}`
    : f.mode === 'streak' ? `Streak · laps under ${f.limit_s} s in ${t}` : f.mode === 'missout' ? 'Elimination · one out every lap'
    : f.mode === 'mirror' ? `Mirror · ${f.laps} lap${f.laps === 1 ? '' : 's'}` : f.mode === 'gauntlet' ? `Gauntlet · first to ${f.laps} lap${f.laps === 1 ? '' : 's'}, ${f.need ? `${f.need} in a row` : 'beat everyone'}`
    : f.mode === 'pitstop' ? `Pit stop · ${f.laps} laps, stops up to ${f.limit_s} s` : f.mode === 'clock' ? `Beat the clock · ${f.limit_s} s, ${f.step_s} s less a lap` : 'Practice';
}
// the fun modes (Race page → Fun modes): sessions like Elimination, on whoever is in the slots
const FUN = {
  koth: {name: 'King of the hill', what: 'Whoever holds the fastest lap is king. Every new fastest lap takes the crown ("Bea takes the crown, 21.40"); the pilot who was king for longest when the time is up wins.'},
  target: {name: 'Target time', what: 'Each pilot calls the lap time they will fly. After every lap the voice says how far off they were ("Alex, plus 0.3"); the closest average over the laps wins. Rewards consistency, not speed.'},
  consistency: {name: 'Consistency', what: 'Fly the laps as evenly as you can: the smallest spread between your best and your worst lap wins.'},
  relay: {name: 'Team relay', what: 'Teams take turns: the first pilot of each team flies their laps and lands, then the next teammate (in slot order) takes off. With more than one round the turns go round again (A, B, A, B). The first team to finish every leg wins. A pass before the handover does not count.', teams: true},
  pursuit: {name: 'Team pursuit', what: 'Teams fly together. A team is home when its second pilot finishes the laps, so teammates have to stay together: the first team home wins.', teams: true},
  streak: {name: 'Streak', what: 'Fly laps faster than the set lap time, one after another. A slower lap ends your run and you start again from nought ("Alex, 4 in a row"). The longest run when the time is up wins.'},
  mirror: {name: 'Mirror', what: 'One pilot leads, the others copy: each lap is compared with the leader\'s lap of the same number ("Bea, off by 0.4"). The closest average wins; the leader is not ranked.'},
  gauntlet: {name: 'Gauntlet', what: 'A run of 1v1 races. The champion (pilot 1 to start) takes on the next challenger: the winner stays on, the loser goes to the back of the queue. Win enough races in a row to take the gauntlet. Each race is started like any other: only the two in it fly.'},
  pitstop: {name: 'Pit stop', what: "First to the laps, and every pilot must make one battery swap. Set the pit box just past the gate: fly through the gate, land, unplug the battery, plug in a fresh one and go. The app sees the stop as the pilot's video going off (at least 3 s, within 20 s of a gate pass), so a crash out on the track is not mistaken for it (\"Alex, in the pits\", then \"Alex, pit stop, 8.2\"). The stop is the time the video was off; longer than the set time costs the extra seconds. A pilot who never stops is placed behind those who did. Without the pilot's video on an adapter (RotorHazard with USB video, timing only) the stop is the one lap much longer than the others."},
  clock: {name: 'Beat the clock', what: 'Each lap must be faster than a limit that shrinks every lap. Too slow, or not back through the gate in time, and you are out ("Bea, too slow. You\'re out"). The last pilot flying wins.'},
};
const TEAMS = ['A', 'B', 'C', 'D'];
// @league-end
const onState = fn => (listeners.add(fn), () => listeners.delete(fn));
// someone is typing or choosing inside `box` (an input, list or text box has focus): don't redraw it under them.
// A clicked button keeps focus too, but must not stop a redraw (a removed pilot stayed listed, a struck lap unstruck)
const editing = box => !!box && box.contains(document.activeElement) && document.activeElement.matches('input, select, textarea');

// @league-begin
const PRE = new Set(['video', 'gate', 'review', 'staging', 'countdown']);  // race start steps
const GRAPH = new Set(['gate', 'staging', 'countdown', 'racing']);  // race phases that show each pilot's timing graph
// the last race's result belongs to another heat than the one loaded now (e.g. the next heat got loaded after a
// confirm): show the loaded heat as ready, not the old laps. A quick race or the slots as they are: no heat, kept.
const raceStale =() => ['idle', 'finished'].includes(S.flow?.phase) && (S.race?.heat_id || 0) !== (S.state?.heat?.id || 0);
let lastPhase = 'idle';
async function pollState() {
  // Play RX has no race start (no /api/flow): it always reads as idle
  const rx = S.state?.edition === 'rx';
  const [state, race, flow] = await Promise.all([get('/api/state'), get('/api/race'), rx ? {phase: 'idle', pilots: []} : get('/api/flow')]);
  S.state = state;
  S.race = race;
  S.flow = flow;
  // a race start begun anywhere (this window, a tablet) brings up the race start screen; the race itself, Live
  // a race start begun anywhere (this window, a tablet) or a race ending brings up the Race page (not over full screen Live)
  const onPage = ['race', 'replay'].includes(location.hash.split('/')[1]) || document.body.classList.contains('immersive');  // Replay reviews results too
  if (!onPage && ((PRE.has(flow.phase) && !PRE.has(lastPhase)) || (flow.phase === 'results' && lastPhase !== 'results'))) location.hash = '#/race';
  if (flow.phase !== lastPhase) obsFollow(flow.phase);
  lastPhase = flow.phase;
  renderBar();
  for (const fn of listeners) fn();
}
// @league-end
// @rx: async function pollState() {
// @rx:   const [state, race] = await Promise.all([get('/api/state'), get('/api/race')]);
// @rx:   S.state = state;
// @rx:   S.race = race;
// @rx:   S.flow = {phase: 'idle', pilots: []};
// @rx:   renderBar();
// @rx:   for (const fn of listeners) fn();
// @rx: }

const STATE_LABEL = {
  locked: ['Locked', 'pill-good'], no_signal: ['No signal', 'pill-warn'], opening: ['Opening adapter', 'pill-accent'],
  no_adapter: ['No adapter', 'pill-bad'], reconnecting: ['Reconnecting', 'pill-warn'], error: ['Adapter error', 'pill-bad'], closed: ['Closed', ''],
  analyser: ['Signal analyser', 'pill-accent'], timing: ['Timing only', 'pill-good'], rotorhazard: ['RotorHazard', 'pill-good'],
  usb_live: ['USB video', 'pill-good'], usb_wait: ['USB: no picture', 'pill-warn'], usb_error: ['USB video error', 'pill-bad'],
  net_live: ['Feed node', 'pill-good'], net_wait: ['Feed node: no picture', 'pill-warn'], net_error: ['Feed node not reached', 'pill-bad'],
};
// Slots: where a slot's pictures come from (the adapter, or a capture device such as a USB video receiver)
let CAPTURES = [];
const loadCaptures = () => get('/api/captures').then(l => { CAPTURES = Array.isArray(l) ? l : []; }).catch(() => {});
function videoOpts(p) {
  const cur = p.video || '';
  let o = `<option value="" ${cur ? '' : 'selected'}>Adapter</option>`;
  const kind = id => (String(id).startsWith('net:') ? 'Network' : 'USB');  // a feed node on the network, or a USB device
  for (const c of CAPTURES) o += `<option value="${esc(c.id)}" ${c.id === cur ? 'selected' : ''}>${kind(c.id)} · ${esc(c.name)}</option>`;
  if (cur && !CAPTURES.some(c => c.id === cur)) o += `<option value="${esc(cur)}" selected>${kind(cur)} · ${esc(p.video_name || 'device')} (${kind(cur) === 'Network' ? 'not heard' : 'not plugged in'})</option>`;
  return o;
}
// an adapter's name for people: the one given on Adapters & scan, else "Adapter <USB port>"
const adapterName = id => { const a = S.state?.adapters?.find(x => x.id === id); return a?.label || (id ? 'Adapter ' + id : ''); };
// Slots: the adapter picker for a slot (Auto, or one adapter by its USB port)
function adapterOpts(p) {
  const ads = S.state?.adapters || [];
  const cur = p.pin || '';
  let o = `<option value="" ${cur ? '' : 'selected'}>Auto${!cur && p.adapter ? ' · ' + esc(adapterName(p.adapter)) : ''}</option>`;
  for (const a of ads) o += `<option value="${esc(a.id)}" ${a.id === cur ? 'selected' : ''}>${esc(a.label || 'Adapter ' + a.id)}${a.label ? ' · ' + esc(a.id) : ''}</option>`;
  if (cur && !ads.some(a => a.id === cur)) o += `<option value="${esc(cur)}" selected>${esc(adapterName(cur))} (not plugged in)</option>`;
  return o;
}
const statePill = s => {
  const [t, c] = STATE_LABEL[s.state] || [s.state || '?', ''];
  return `<span class="pill ${c}">${esc(t)}</span>`;
};
// two-antenna video: what each antenna adds (the radio's last second)
function abInfo(p) {
  const d = p.ab;
  if (!d || !d.on) return '<span class="faint">Off</span>';
  const fu = S.settings.antennas === 'fusion' && p.system !== 'hdzero';
  if (d.snr_a <= -99) return `<span class="faint">On</span>`;
  if (d.snr_a < 0 && d.snr_b < 0) return `<span class="faint">On · no signal</span>`;
  const share = Math.round(d.b_share * 100);
  const gain = d.snr_c - Math.max(d.snr_a, d.snr_b);
  const tip = `A ${d.snr_a.toFixed(1)} dB, B ${d.snr_b.toFixed(1)} dB, combined ${d.snr_c.toFixed(1)} dB SNR · A faded ${(d.a_fade * 100).toFixed(0)}% of the time${d.a_fade > 0 ? `, ${Math.round(d.rescued * 100)}% of that rescued by B` : ''}${fu ? ` · Fusion at work ${Math.round((d.fused || 0) * 100)}% (less on a clean signal)` : ''}`;
  const cls = d.coherence < 0.1 && d.snr_b < 0 ? 'pill-warn' : 'pill-good';
  const txt = d.coherence < 0.1 && d.snr_b < 0 ? 'B hears nothing' : `B ${share}% · +${Math.max(0, gain).toFixed(1)} dB`;
  return `<span class="pill ${cls}" title="${esc(tip)}">${txt}</span>`;
}
// Record signal: how long. Analog at 20 MS/s gets more, to catch a picture breaking up; the rest is twice the data
const recSecs = p => p.system === 'hdzero' || S.settings.msps === 40 ? 1 : 3;
// How an adapter's two antennas are used (settings antennas): the Live page and Settings → Receivers
const ANT_OPTIONS = '<option value="diversity">Diversity</option><option value="fusion">Fusion</option><option value="fpvdroid">fpvDROID</option><option value="off">One antenna</option>';
const antToast = () => ({diversity: 'Diversity: both antennas combined', fusion: 'Fusion: both antennas cleaned up and combined', fpvdroid: 'fpvDROID: its own decoder, both antennas', off: 'One antenna: antenna A only'})[S.settings.antennas]
  + (S.settings.diversity && !isRx() ? '. Timing uses Best of A/B' : '');
const usedSlots = () => (S.state ? S.state.slots.filter(s => s.used) : []);
const raceOf = n => S.race?.pilots[n - 1];

// <option>s for a channel picker: the bands enabled in Settings, plus the current channel if it is in a band
// that has since been turned off. Values are channel names ("R7"); data-mhz carries the frequency.
// hdz: an HDZero pilot's picker: Raceband only (HDZero transmits on R1..R8 alone)
function channelOptions(mhz, name = '', hdz = false) {
  const on = hdz ? new Set(['R']) : new Set(S.settings.bands);
  const all = hdz ? S.channels.filter(c => c.band === 'R') : S.channels;
  let cur = all.find(c => c.name === name && Math.abs(c.mhz - mhz) < 3);
  if (!cur && mhz) {
    const near = [...all].sort((a, b) => Math.abs(a.mhz - mhz) - Math.abs(b.mhz - mhz) || on.has(b.band) - on.has(a.band));
    cur = near.find(c => on.has(c.band) && Math.abs(c.mhz - mhz) < 3) || near[0];
  }
  const one = !hdz && S.settings.one_adapter && S.settings.timing_only;  // "Everyone on one adapter" uses F1..F4 whatever the bands
  const list = all.filter(c => on.has(c.band) || c === cur || (one && /^F[1-4]$/.test(c.name)));
  if (!cur) cur = list[0];
  return list.map(c => `<option value="${esc(c.name)}" data-mhz="${c.mhz}" ${c === cur ? 'selected' : ''}>${esc(c.name)} · ${c.mhz}${on.has(c.band) ? '' : ' (band off)'}</option>`).join('');
}
const chosen = select => ({channel: select.value, mhz: Number(select.selectedOptions[0]?.dataset.mhz)});


// Windows Update can put Realtek's own Wi-Fi driver on a receiver adapter (it outranks WinUSB): the adapter then
// shows at USB 2, "too slow", and never opens. A banner says so on every page; the steps (driver.js) are on the
// Adapters page.
const copyRow = c => `<div class="drv-cmd"><code class="mono">${esc(c)}</code><button class="btn btn-sm" data-copy="${esc(c)}">Copy</button></div>`;
function copyClick(e) {
  const b = e.target.closest('[data-copy]');
  if (b) copyText(b.dataset.copy);
}
function openDriverHelp() {
  const d = $('#drv-help');
  if (d) d.open = true, d.scrollIntoView({block: 'start'});
}
document.addEventListener('click', e => { if (e.target.closest('a[href="#/adapters/driver"]')) openDriverHelp(); });  // (already on that page)
function renderDriverWarn() {
  const box = $('#drv-warn'), probs = S.state?.driver_problems || [];
  const sig = JSON.stringify(probs);
  if (box.dataset.sig === sig) return;
  box.dataset.sig = sig;
  box.classList.toggle('hidden', !probs.length);
  if (!probs.length) { box.innerHTML = ''; return; }
  const infs = driverFiles(S.state);
  const who = probs.map(p => `<b>${esc(p.name || 'RTL8812BU')}</b>${p.port ? ` <span class="faint">(port ${esc(p.port)})</span>` : ''}`).join(', ');
  box.innerHTML = `<div class="drv-row"><div><div class="drv-head">${probs.length > 1 ? `${probs.length} adapters are` : 'An adapter is'} on the Windows Wi-Fi driver, not the receiver driver</div>
    <div>Windows Update has replaced the driver on ${who}, so it shows as USB 2 and can't be used.${infs.length ? ` The file to remove on this PC: <b class="mono">${infs.map(esc).join(', ')}</b>.` : ''}</div></div>
    <a class="btn btn-primary" href="#/adapters/driver">Show the steps</a></div>`;
}


// ---------------------------------------------------------------- race bar + shell
// @rx: function renderBar() {
// @rx:   const st = S.state;
// @rx:   $('#sim-pill').classList.toggle('hidden', !st.sim);
// @rx:   $('#foot').innerHTML = `${usedSlots().length} feed(s) · ${st.adapters.length} adapter(s)<br>` +
// @rx:     `OBS: <span class="mono">localhost:${st.port}</span>` + (st.feed_error ? `<br><span style="color:var(--bad)">${esc(st.feed_error)}</span>` : '');
// @rx:   renderDriverWarn();
// @rx: }
// @league-begin
function renderBar() {
  const r = S.race, st = S.state;
  liveClock('bar', $('#race-clock'), raceStale() ? 0 : r.elapsed_s, r.running);
  const pill = $('#race-pill');
  const ph = S.flow?.phase || 'idle', pre = PRE.has(ph);
  const review = ph === 'results';
  pill.className = 'pill league-only ' + (r.running ? 'pill-good pill-live' : pre ? 'pill-accent pill-live' : review ? 'pill-warn' : r.id ? '' : 'plain');
  pill.textContent = r.running ? 'Racing' : pre ? PHASE_LABEL[ph] : review ? 'Review result' : r.id && !raceStale() ? 'Finished' : st.heat ? 'Ready' : 'No race';
  const hl = $('#heat-label'), h = st.heat, qc = st.casual, ss = st.session?.kind ? st.session : null;
  hl.classList.toggle('hidden', (!h && !qc?.on && !ss) || isRx());
  const hlText = h ? `${h.event} · ${h.label}` : qc?.on ? `Quick race · ${qc.label}` : ss ? SESSION[ss.kind] : '';  // a button: to race control (a quick race: the Race page)
  if (hl.dataset.t !== hlText) { hl.dataset.t = hlText; hl.innerHTML = `<span>${esc(hlText)}</span>`; }
  if (h) { hl.href = `#/events/${h.event_id}`; hl.title = 'Open race control for this event'; }
  else if (qc?.on || ss) { hl.href = '#/race'; hl.title = 'Open the Race page'; }
  const unlNow = !h && !qc?.on && ss?.kind === 'unlimited';
  $('#race-start').textContent = unlNow ? 'Start Unlimited' : 'Start race';
  const live = !isRx() && (pre || r.running || review);
  const rl = $('#race-live');
  rl.classList.toggle('hidden', !live);
  if (live) {
    const label = r.running ? 'Race live' : pre ? PHASE_LABEL[ph] : 'Result to confirm';
    if (rl.dataset.label !== label || !rl.querySelector('.mono')) { rl.dataset.label = label; rl.innerHTML = `<i class="rec"></i>${label} <span class="mono"></span>`; }
    liveClock('barlive', rl.querySelector('.mono'), r.elapsed_s, r.running);
  }
  pill.classList.toggle('hidden', live);
  $('#race-clock').classList.toggle('hidden', live);
  $('.nav-item[data-view="race"]').classList.toggle('live', live);
  $('#race-start').disabled = r.running || pre || review;
  $('#race-stop').disabled = !r.running && !pre;
  $('#race-stop').textContent = pre ? 'Cancel' : 'Stop';
  $('#sim-pill').classList.toggle('hidden', !st.sim);
  $('#foot').innerHTML = `${usedSlots().length} ${isRx() ? "feed" : "pilot"}(s) · ${st.adapters.length} adapter(s)<br>` +
    `OBS: <span class="mono">localhost:${st.port}</span>` + (st.feed_error ? `<br><span style="color:var(--bad)">${esc(st.feed_error)}</span>` : '');
  renderDriverWarn();
}
const PHASE_LABEL = {video: 'Video check', gate: 'Gate check', review: 'Review', staging: 'Staging', countdown: 'Starting'};
$('#race-start').onclick = () => post('/api/flow/start').then(pollState);
$('#race-stop').onclick = () => post('/api/flow/abort').then(pollState);
// @league-end

function immersive(on, slot) {
  const was = document.body.classList.contains('immersive');
  on = on ?? !was;
  document.body.classList.toggle('immersive', on);
  if (on !== was) {
    // the app window: borderless full screen (a native toggle); a browser: the page's own full screen
    if (window.arxFullscreen) window.arxFullscreen();
    else if (on) document.documentElement.requestFullscreen?.().catch(() => {});
    else if (document.fullscreenElement) document.exitFullscreen?.().catch(() => {});
  }
  if (on && location.hash.split('/')[1] !== 'live') location.hash = slot ? `#/live/${slot}` : '#/live';
  setTimeout(() => window.dispatchEvent(new Event('resize')), 50);
}
// a browser left its own full screen (its Esc): leave the video-only view too
document.addEventListener('fullscreenchange', () => {
  if (!document.fullscreenElement && !window.arxFullscreen && document.body.classList.contains('immersive')) immersive(false);
});
$('#fullscreen').onclick = () => immersive(true);

// The top bar's OBS switch: off = every OBS page (browser source) goes blank and idle and gets no video, so neither
// this PC nor OBS spends anything on them. On again: they are back at once (no reload, no delay on a scene switch).
function renderObsSwitch() {
  const b = $('#obs-src'), on = S.settings.obs_sources !== false;
  b.classList.toggle('off', !on);
  b.innerHTML = `<i class="obs-dot"></i>OBS ${on ? 'on' : 'off'}`;
  b.title = on ? 'OBS pages are live. Switch off to blank them and stop their video (saves this PC and OBS work when you are not streaming)'
    : 'OBS pages are off: blank, idle, no video. Switch on before you go live (they come back at once)';
}
$('#obs-src').onclick = async () => {
  try {
    S.settings = await post('/api/settings', {obs_sources: S.settings.obs_sources === false});
    renderObsSwitch();
  } catch { toast('Could not switch the OBS pages'); }
};
// links to other sites (Discord, the GitHub profiles in What's new): in the app window they open in the system browser
// (a browser just opens a new tab)
document.addEventListener('click', e => {
  const a = window.arxOpenExternal && e.target.closest?.('a[href^="https://"]');
  if (!a || a.origin === location.origin) return;
  e.preventDefault();
  window.arxOpenExternal(a.href);
});
addEventListener('keydown', e => {
  if (e.key === 'F11') { e.preventDefault(); immersive(); }
  else if (e.key === 'Escape' && document.body.classList.contains('immersive')) immersive(false);
});

// ---------------------------------------------------------------- editions
// One UI for both products: Play League (receivers + racing) and Play RX (receivers only: feeds to the app
// and OBS). In Play RX the racing parts (class league-only) are hidden and "pilots" read as "feeds".
const isRx = () => S.state?.edition === 'rx';
function applyEdition() {
  const rx = isRx(), product = S.state?.product || (rx ? 'Play RX' : 'Play League');
  document.body.classList.toggle('rx', rx);
  const ver = S.state?.version || '';
  document.title = ver ? `${product} ${ver}` : product;
  $('#brand-name').textContent = product;
  $('#brand-ver').textContent = ver ? 'v' + ver : '';
  $('#brand-mark').textContent = rx ? 'RX' : 'PL';
  $('#nav-pilots').textContent = rx ? 'Feeds' : 'Slots';
}

// @league-begin
// ---------------------------------------------------------------- OBS scene switching (obs-websocket 5, OBS 28+)
// Runs in the Play League window only (it alone can read the saved password, through a bound function), so a
// tablet driving the race never fights it. Phases map to three scenes from Settings; "" = leave OBS alone.
const OBS = {ws: null, ready: false, status: 'Off', scenes: [], waiters: new Map(), n: 0, phase: ''};
const isAppWindow = () => typeof window.arxObsPassword === 'function';
const b64 = buf => btoa(String.fromCharCode(...new Uint8Array(buf)));
const sha256 = async s => b64(await crypto.subtle.digest('SHA-256', new TextEncoder().encode(s)));
function obsRequest(type, data = {}) {
  return new Promise((res, rej) => {
    if (!OBS.ready) return rej(new Error('not connected'));
    const id = 'arx' + ++OBS.n;
    OBS.waiters.set(id, {res, rej});
    OBS.ws.send(JSON.stringify({op: 6, d: {requestType: type, requestId: id, requestData: data}}));
    setTimeout(() => { if (OBS.waiters.delete(id)) rej(new Error('OBS did not answer')); }, 4000);
  });
}
function obsConnect() {
  return new Promise(resolve => {
    const old = OBS.ws;
    OBS.ws = null;
    old?.close();
    OBS.ready = false;
    let ws;
    try { ws = new WebSocket(S.settings.obs_url || 'ws://localhost:4455', 'obswebsocket.json'); }
    catch { OBS.status = 'Bad address'; obsShow(); return resolve(false); }
    OBS.ws = ws;
    OBS.status = 'Connecting…';
    obsShow();
    ws.onmessage = async e => {
      const m = JSON.parse(e.data);
      if (m.op === 0) {  // Hello: answer with Identify (and the password's challenge response)
        const d = {rpcVersion: 1, eventSubscriptions: 0};
        const a = m.d.authentication;
        if (a) {
          const pass = isAppWindow() ? await window.arxObsPassword() : '';
          d.authentication = await sha256(await sha256(pass + a.salt) + a.challenge);
        }
        ws.send(JSON.stringify({op: 1, d}));
      } else if (m.op === 2) {  // Identified
        OBS.ready = true;
        OBS.status = 'Connected';
        try { OBS.scenes = (await obsRequest('GetSceneList')).scenes.map(x => x.sceneName).reverse(); } catch { /* old OBS */ }
        obsShow();
        resolve(true);
      } else if (m.op === 7) {  // RequestResponse
        const w = OBS.waiters.get(m.d.requestId);
        if (!w) return;
        OBS.waiters.delete(m.d.requestId);
        m.d.requestStatus.result ? w.res(m.d.responseData || {}) : w.rej(new Error(m.d.requestStatus.comment || `code ${m.d.requestStatus.code}`));
      }
    };
    ws.onclose = e => {
      if (ws !== OBS.ws) return resolve(false);  // replaced by a newer connection
      const was = OBS.ready;
      OBS.ready = false;
      OBS.status = e.code === 4009 ? 'Wrong password' : was ? 'Disconnected' : 'Not reachable: is OBS open, with its WebSocket server on?';
      obsShow();
      resolve(false);
      if (S.settings.obs_on && isAppWindow() && e.code !== 4009) setTimeout(() => { if (!OBS.ready && ws === OBS.ws) obsConnect(); }, 5000);
    };
  });
}
const OBS_PHASE = ph => (['video', 'gate', 'review', 'staging', 'countdown'].includes(ph) ? 'scene_pre' : ph === 'racing' ? 'scene_race' : ph === 'results' ? 'scene_results' : '');
async function obsFollow(ph) {
  if (!isAppWindow()) return;
  try { S.settings = await get('/api/settings'); } catch { /* keep what we have */ }  // set from any device
  if (!S.settings.obs_on || S.settings.obs_layout) return;  // (a layout switching the scenes: obsLayoutTick)
  const k = OBS_PHASE(ph);
  if (!k) { if (ph === 'idle') OBS.phase = ''; return; }  // finished: stay on the results scene
  if (k === OBS.phase) return;
  OBS.phase = k;
  const scene = S.settings[k];
  if (!scene) return;
  if (!OBS.ready && !(await obsConnect())) return toast(`OBS: ${OBS.status}`);
  obsRequest('SetCurrentProgramScene', {sceneName: scene}).catch(e => toast(`OBS: ${e.message}`));
}
// A layout from the layout editor switching the scenes (Settings obs_layout): its workflow runs here on the same
// data as its OBS source (so sponsor breaks, bracket and result steps get their own OBS scenes); each of its scenes
// names the OBS scene to cut to ("" = leave OBS alone). OBS is told only when that name changes, so a scene picked
// by hand in OBS stays until the layout moves on.
const OBSL = {id: '', L: null, wf: null, loaded: 0, st: {flow: {phase: 'idle'}, race: {pilots: []}, state: null, ev: null}, evAt: 0, last: '', bad: '', retry: 0, setAt: 0, busy: false};
async function obsLayoutTick() {
  if (!isAppWindow() || OBSL.busy) return;
  const now = performance.now();
  OBSL.busy = true;
  try {
    if (now - OBSL.setAt > 5000) { OBSL.setAt = now; S.settings = await get('/api/settings'); }
    const id = S.settings.obs_on ? S.settings.obs_layout || '' : '';
    if (!id) { OBSL.id = ''; OBSL.last = ''; return; }
    if (id !== OBSL.id || now - OBSL.loaded > 10000) {  // saved again in the editor: picked up within 10 s
      const L = await loadLayout(id);
      if (id !== OBSL.id) { OBSL.wf = workflow(); OBSL.last = ''; OBSL.bad = ''; }
      Object.assign(OBSL, {id, L, loaded: now});
    }
    if (!OBSL.L) return;
    const st = OBSL.st;
    [st.flow, st.race] = await Promise.all([get('/api/flow'), get('/api/race')]);
    if (!st.state || now - OBSL.evAt > 5000) {
      st.state = await get('/api/state');
      st.ev = st.state.heat ? await get(`/api/events/${st.state.heat.event_id}`) : null;
      OBSL.evAt = now;
    }
    const name = sceneCfg(OBSL.L, OBSL.wf(OBSL.L, st, performance.now()).scene).obs;
    if (!name || name === OBSL.last || name === OBSL.bad || now < OBSL.retry) return;
    if (!OBS.ready && !(await obsConnect())) { OBSL.retry = now + 5000; return; }
    try {
      await obsRequest('SetCurrentProgramScene', {sceneName: name});
      OBSL.last = name;
    } catch (e) {
      OBSL.bad = name;  // no such scene: said once, not every tick
      toast(`OBS: scene "${name}": ${e.message}`);
    }
  } catch { /* the app restarting */ } finally { OBSL.busy = false; }
}
setInterval(obsLayoutTick, 300);
// @league-end
let obsShow = () => {};  // the Settings card replaces it while open

// ---------------------------------------------------------------- views
const views = {};
let current = null;

function route() {
  const [, name0, arg] = location.hash.split('/');
  const nodeMode = !!S.settings?.node_mode;
  document.body.classList.toggle('node-mode', nodeMode);
  const name = name0 || (nodeMode ? 'node' : S.state?.edition === 'rx' ? 'live' : 'dash');  // Play League opens on the Dashboard; a feed node on its page
  const rxOff = S.state?.edition === 'rx' && ['dash', 'timing', 'start', 'race', 'events', 'roster', 'leagues', 'quick', 'replay'].includes(name);  // racing views: Play League only  // @league-line
  // @rx: const rxOff = false;  // the racing views are not in Play RX
  const nodeOff = nodeMode && !['node', 'live', 'pilots', 'adapters', 'analyser', 'settings', 'log', 'news', 'timing'].includes(name);  // a feed node: no racing pages (Timing: view only)
  const view = nodeOff ? 'node' : views[name] && !rxOff ? name : 'live';
  $$('#nav .nav-item').forEach(a => a.classList.toggle('active', a.dataset.view === view));
  if (current?.unmount) current.unmount();
  // a fresh container for every page: listeners a page adds to it go away with it (never answer another page)
  const old = $('#view'), el = old.cloneNode(false);
  for (const k of Object.keys(el.dataset)) delete el.dataset[k];  // nothing a page marked on its container carries over to the next page
  old.replaceWith(el);
  current = views[view](el, arg) || {};
}
addEventListener('hashchange', route);

// @league-begin
// ---- Dashboard: the race day at a glance (what is on now, what flies next, events coming up, the pinned league)
const pinnedLeague = () => Number(S.settings?.pin_league || 0);
async function setPinnedLeague(id) {
  S.settings = await post('/api/settings', {pin_league: id});
}
views.dash = el => {
  let alive = true;
  el.innerHTML = `<div class="view-head"><h1>Dashboard</h1><span class="sub" id="dday"></span><div class="spacer"></div>
      <a class="btn" href="#/events">Events</a><a class="btn" href="#/race">Race view</a></div>
    <div class="dash"><div class="dash-row">
      <div class="card"><div class="card-h"><h3>Now</h3><div class="spacer"></div><span id="dphase"></span></div><div class="card-b" id="dnow"></div></div>
      <div class="card"><div class="card-h"><h3>Up next</h3><div class="spacer"></div><span class="faint" id="dnextsub"></span></div><div class="card-b flush" id="dnext"></div></div>
    </div>
    <div class="card"><div class="card-h"><h3 id="dlname">Pinned league</h3><div class="spacer"></div><div class="row tight" id="dlact"></div></div><div class="card-b" id="dleague"></div></div>
    <div class="dash-row">
      <div class="card"><div class="card-h"><h3>Events</h3><div class="spacer"></div><a class="btn btn-sm" href="#/events">All events</a></div><div class="card-b flush" id="devents"></div></div>
      <div class="card"><div class="card-h"><h3>Latest results</h3><div class="spacer"></div><a class="btn btn-sm" href="#/replay">Replay</a></div><div class="card-b flush" id="dresults"></div></div>
    </div></div>`;
  $('#dday', el).textContent = new Date().toLocaleDateString(undefined, {weekday: 'long', day: 'numeric', month: 'long', year: 'numeric'});
  const today = new Date().toISOString().slice(0, 10);
  const heatName = h => h.bracket_label || `${h.kind === 'main' ? 'Main' : h.kind === 'practice' ? 'Practice' : h.kind === 'round' ? 'Round' : 'Qualifying'} ${h.round} · Heat ${h.number}`;
  const PHASE = {idle: ['Ready', ''], video: ['Video check', 'pill-accent'], gate: ['Gate check', 'pill-accent'], review: ['Gate review', 'pill-accent'],
    staging: ['Staging', 'pill-warn'], countdown: ['Countdown', 'pill-warn'], racing: ['Racing', 'pill-bad'], results: ['Results to confirm', 'pill-warn'], finished: ['Finished', 'pill-good']};

  function renderNow() {
    const st = S.state, h = st?.heat, ph = S.flow?.phase || 'idle', [pt, pc] = PHASE[ph] || [ph, ''];
    const ph2 = $('#dphase', el), html = `<span class="pill ${pc}">${esc(pt)}</span>`;
    if (ph2.innerHTML !== html) ph2.innerHTML = html;
    const slots = usedSlots();
    const body = `${h ? `<div class="stat" style="margin-bottom:var(--s3)"><b style="font-size:var(--fs-xl)">${esc(h.label)}</b><span><a href="#/events/${h.event_id}">${esc(h.event)}</a> · ${esc(MODES[h.mode] || h.mode)}${h.mode === 'laps' ? ` · first to ${h.laps}` : ''}</span></div>`
        : `<div class="faint" style="margin-bottom:var(--s3)">No heat loaded. ${slots.length ? 'The slots below race as a quick race.' : 'Load a heat from an event, or start a quick race.'}</div>`}
      ${slots.length ? `<table class="table"><tbody>${slots.map(p => `<tr><td class="slot-n">${p.slot}</td><td>${p.pilot_id ? `<a href="#/roster/${p.pilot_id}"><b>${esc(p.name)}</b></a>` : `<b>${esc(p.name)}</b>`}</td><td class="mono">${esc(p.channel)}</td><td class="r">${statePill(p)}</td></tr>`).join('')}</tbody></table>` : ''}
      <div class="row" style="margin-top:var(--s3)">${h ? `<a class="btn btn-sm btn-primary" href="#/events/${h.event_id}">Race control</a>` : `<a class="btn btn-sm btn-primary" href="#/quick">Quick race</a>`}<a class="btn btn-sm" href="#/race">Race view</a><a class="btn btn-sm" href="#/live">Video</a></div>`;
    const box = $('#dnow', el);
    if (box.dataset.sig !== body) { box.dataset.sig = body; box.innerHTML = body; }
  }

  async function load() {
    if (!alive) return;
    if (S.state && !S.state.league_db) {
      $('#dnext', el).innerHTML = `<div class="empty"><b>The league database is not available</b>${esc(S.state.league_error || '')}</div>`;
      return;
    }
    const [events, races, leagues] = await Promise.all([get('/api/events'), get('/api/races?limit=8').catch(() => []), get('/api/leagues').catch(() => [])]);
    // up next: the pending heats of events under way (the loaded heat's event first)
    const loadedEv = S.state?.heat?.event_id || 0;
    const live = events.filter(e => e.heats > e.heats_done).sort((a, b) => (b.id === loadedEv) - (a.id === loadedEv) || a.date.localeCompare(b.date));
    const details = await Promise.all(live.slice(0, 3).map(e => get(`/api/events/${e.id}`).catch(() => null)));
    const next = [];
    for (const d of details.filter(Boolean))
      for (const h of d.heats) if (h.heat.status !== 'done' && h.heat.id !== S.state?.heat?.id) next.push({ev: d.event, h});
    $('#dnextsub', el).textContent = next.length ? `${next.length} heat${next.length === 1 ? '' : 's'} to race` : '';
    $('#dnext', el).innerHTML = next.length ? `<table class="table dash-t"><tbody>${next.slice(0, 8).map(({ev, h}) => `<tr>
        <td><b>${esc(heatName(h.heat))}</b><div class="faint" style="font-size:var(--fs-xs)">${esc(ev.name)}</div></td>
        <td>${h.pilots.length ? h.pilots.map(p => `<span style="white-space:nowrap">${esc(p.name)} <span class="faint mono">${esc(p.channel || '')}</span></span>`).join(' · ') : '<span class="faint">waits for earlier heats</span>'}</td>
        <td class="r">${h.pilots.length ? `<button class="btn btn-sm" data-load="${h.heat.id}">Load</button>` : ''}</td></tr>`).join('')}
        ${next.length > 8 ? `<tr><td colspan="3" class="faint">+${next.length - 8} more</td></tr>` : ''}</tbody></table>`
      : `<div class="empty" style="padding:var(--s4)"><b>Nothing waiting</b>${live.length ? 'Every heat made so far is raced: make the next round or the bracket in race control.' : 'Open an event and make its heats.'}</div>`;
    // events: coming up first (today and later, not finished), then the latest finished ones
    const upcoming = events.filter(e => !(e.heats && e.heats_done === e.heats) && e.date >= today).sort((a, b) => a.date.localeCompare(b.date));
    const going = events.filter(e => e.heats_done > 0 && e.heats_done < e.heats && e.date < today);
    const done = events.filter(e => e.heats && e.heats_done === e.heats).sort((a, b) => b.date.localeCompare(a.date)).slice(0, 3);
    const row = (e, tag) => `<tr data-ev="${e.id}" style="cursor:pointer"><td><b>${esc(e.name)}</b><div class="faint" style="font-size:var(--fs-xs)">${esc(e.date)}${e.date === today ? ' · today' : ''}</div></td>
      <td class="r faint">${e.entrants} pilot${e.entrants === 1 ? '' : 's'}</td><td class="r">${tag}<div class="faint" style="font-size:var(--fs-xs)">${e.heats_done} / ${e.heats} heats</div></td></tr>`;
    const evRows = [...going.map(e => row(e, '<span class="pill pill-accent">Under way</span>')),
      ...upcoming.map(e => row(e, e.heats_done ? '<span class="pill pill-accent">Under way</span>' : e.date === today ? '<span class="pill pill-warn">Today</span>' : '<span class="pill">Upcoming</span>')),
      ...done.map(e => row(e, '<span class="pill pill-good">Done</span>'))];
    $('#devents', el).innerHTML = evRows.length ? `<table class="table dash-t"><tbody>${evRows.join('')}</tbody></table>` : `<div class="empty" style="padding:var(--s4)"><b>No events yet</b><a href="#/events">Create one</a></div>`;
    $('#dresults', el).innerHTML = races.length ? `<table class="table dash-t"><tbody>${races.slice(0, 8).map(r => `<tr>
        <td><b>${esc(r.event || 'Quick race')}</b><div class="faint" style="font-size:var(--fs-xs)">${esc(r.kind ? heatName(r) : r.mode)} · ${esc((r.confirmed || '').slice(5, 16))}</div></td>
        <td class="faint">${esc(r.pilots || '')}</td></tr>`).join('')}</tbody></table>` : `<div class="empty" style="padding:var(--s4)">No races yet.</div>`;
    // the pinned league (or a picker)
    const pin = pinnedLeague(), box = $('#dleague', el);
    const L = pin ? await get(`/api/leagues/${pin}`).catch(() => null) : null;
    if (!L) {
      $('#dlname', el).textContent = 'Pinned league';
      $('#dlact', el).innerHTML = '';
      box.innerHTML = leagues.length ? `<div class="row"><span class="faint">Pin a league to follow its table and points race here:</span>
          <select class="select" id="dpick">${leagues.map(l => `<option value="${l.id}">${esc(l.name)}${l.season ? ' · ' + esc(l.season) : ''}</option>`).join('')}</select><button class="btn btn-sm btn-primary" id="dpin">Pin</button></div>`
        : `<div class="empty" style="padding:var(--s3)"><b>No leagues yet</b><a href="#/leagues">Create a league</a>, then pin it here.</div>`;
      return;
    }
    $('#dlname', el).innerHTML = `<a href="#/leagues/${L.league.id}">${esc(L.league.name)}</a>${L.league.season ? ` <span class="faint">${esc(L.league.season)}</span>` : ''}`;
    $('#dlact', el).innerHTML = `<select class="select" id="dswap" title="Pin another league">${leagues.map(l => `<option value="${l.id}" ${l.id === L.league.id ? 'selected' : ''}>${esc(l.name)}</option>`).join('')}</select>
      <a class="btn btn-sm" href="#/leagues/${L.league.id}">Open</a><button class="btn btn-sm" id="dunpin">Unpin</button>`;
    const S2 = L.standings, top = Math.max(1, S2[0]?.points || 1);
    const nextEv = L.events.find(e => !(e.heats && e.heats_done === e.heats));
    box.innerHTML = `<div class="dash-league">
      <div>${S2.length ? `<table class="table"><tbody>${S2.slice(0, 8).map((p, i) => `<tr><td style="width:36px">${p.position <= 3 ? `<span class="pill plain" style="background:var(--p${p.position});color:#111">${p.position}</span>` : `<span class="pill plain">${p.position}</span>`}</td>
          <td><span class="swatch" style="background:${i < SERIES.length ? SERIES[i] : 'var(--border-strong)'}"></span><a href="#/roster/${p.pilot_id}">${esc(p.name)}</a></td>
          <td style="width:90px"><div class="pts-bar"><i style="width:${Math.round(100 * p.points / top)}%"></i></div></td><td class="r"><b>${p.points}</b></td></tr>`).join('')}</tbody></table>
          ${S2.length > 8 ? `<div class="faint" style="padding:var(--s2)">+${S2.length - 8} more · <a href="#/leagues/${L.league.id}">full table</a></div>` : ''}` : '<div class="empty">No points yet.</div>'}
        <div class="faint" style="padding:var(--s2) 0;font-size:var(--fs-sm)">${L.events.length} event${L.events.length === 1 ? '' : 's'}${nextEv ? ` · next: <a href="#/events/${nextEv.id}">${esc(nextEv.name)}</a> (${esc(nextEv.date)})` : ''}</div></div>
      <div id="dchart"></div></div>`;
    pointsChart($('#dchart', box), {units: L.units, series: S2.map(s => ({id: s.pilot_id, name: s.name, per_unit: s.per_unit})), height: 240});
  }
  el.addEventListener('click', async e => {
    const b = e.target.closest('[data-load]');
    if (b) {
      try { await post(`/api/heats/${b.dataset.load}/load`); toast('Heat loaded: the slots are retuning'); pollState(); setTimeout(() => load().catch(() => {}), 400); }
      catch (err) { toast(err.body?.error || 'Not possible right now'); }
      return;
    }
    const tr = e.target.closest('tr[data-ev]');
    if (tr && !e.target.closest('a,button')) location.hash = `#/events/${tr.dataset.ev}`;
    if (e.target.id === 'dpin') { await setPinnedLeague(Number($('#dpick', el).value)); load(); }
    if (e.target.id === 'dunpin') { await setPinnedLeague(0); load(); }
  });
  el.addEventListener('change', async e => { if (e.target.id === 'dswap') { await setPinnedLeague(Number(e.target.value)); load(); } });
  const offState = onState(renderNow), off = onLeague(() => load().catch(() => {}));
  let lastHeat = S.state?.heat?.id;
  const offH = onState(() => { if (S.state?.heat?.id !== lastHeat) { lastHeat = S.state?.heat?.id; load().catch(() => {}); } });
  if (S.state) renderNow();
  load().catch(() => {});
  return {unmount() { alive = false; offState(); off(); offH(); }};
};

// @league-end
// ---- Live: every pilot's video
// Recording and a lost feed: after the wait set in Settings its clip is finished, and a new one starts when it is back.
// Slots waiting like that (state.dvr.waiting), still in use; and the losses whose note was closed.
const recWaiting = () => (S.state?.dvr?.on ? S.state.dvr.waiting || [] : []).filter(w => S.state.slots[w.slot - 1]?.used);
const recSeen = new Set();

views.live = (el, arg) => {
  let focus = Number(arg) || 0, fsFocus = false;  // fsFocus: a tile's full-screen button chose the feed shown alone
  el.innerHTML = `
    <div class="view-head"><h1>Live</h1><span class="sub" id="live-sub"></span><div class="spacer"></div>
      <span class="faint live-hint">Click a feed to show it alone · F11 full screen</span>
      <button class="btn hidden" id="live-rec"><i class="rec-dot"></i><span></span></button>
      <button class="btn hidden" id="live-ll" title="Low latency: the feed you clicked (or the first) in its own window, each line drawn the moment it arrives instead of a whole picture at a time. F11 or double-click in that window for full screen: the lowest latency."><svg viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="2" stroke-linejoin="round" style="vertical-align:-3px;margin-right:4px"><path d="M13 2 4 14h7l-1 8 9-12h-7z"/></svg><span>Low latency</span></button>
      <select class="select" id="live-ant" aria-label="Antennas" title="How each adapter's two antennas make the picture, on every feed.&#10;Diversity: both added together, the stronger one counting for more.&#10;Fusion: each is cleaned up first, for a weak signal or reflections off walls and the ground. Uses more processor.&#10;fpvDROID: the decoder of the fpvDROID app, with its own way of combining the antennas. Made for weak signals, and uses the least processor.&#10;One antenna: antenna A only.">${ANT_OPTIONS}</select>
      <select class="select hidden" id="live-shape" aria-label="Picture shape"><optgroup label="Picture shape"><option value="0">Auto</option><option value="1">4:3</option><option value="2">16:9</option></optgroup><option value="" hidden>Mixed</option></select>
      <button class="btn" id="live-hd" title="HD picture on every feed: a steady picture (still parts like OSD text and sky settle down) and less noise near the edge of range. Adds no delay. Highlighted when on. Costs about a fifth of a CPU core per feed. (Sharp OSD is in Settings → Picture.)">HD</button>
      <span class="faint hidden" id="live-llstat" title="In the app: from a line arriving over USB to the moment it is handed to the display (average · worst in the last second). Add the display's own scan-out: about half a refresh (8 ms at 60 Hz, 2 ms at 240 Hz)."></span>
      <label class="row tight hidden" id="live-llsolo" title="While low latency is on, the other feeds stop decoding (their timing and pictures too), so the low latency feed has the PC to itself. They come back when low latency ends."><input type="checkbox" class="switch"><span class="faint">Pause other feeds</span></label>
      <select class="select" id="live-add" title="Watch a channel: adds a feed on it, no setup needed"></select></div>
    <div class="tiles" id="tiles"></div>`;
  // the quick way in: pick a channel, get a feed on it (named "Pilot n"; rename it on the Slots / Feeds page later)
  // low latency: one feed in its own Direct3D window (Windows), drawn line by line
  const llBtn = $('#live-ll', el);
  llBtn.onclick = async () => {
    const cur = S.state?.lowlat?.slot || 0, first = usedSlots()[0]?.slot || 0;
    const want = cur ? 0 : (focus || first);
    if (!cur && !want) return toast('Watch a channel first');
    try {
      const r = await post('/api/lowlat', {slot: want});
      if (want && !r.slot) toast('Could not open the low latency window');
      else if (want) toast('Low latency window open · F11 there for full screen');
      await pollState();
    } catch { toast('Could not change low latency'); }
  };
  // HD: on or off for every feed (settings hd); the button is highlighted while it is on
  const hdBtn = $('#live-hd', el);
  hdBtn.onclick = async () => {
    try {
      S.settings = await post('/api/settings', {hd: !S.settings.hd});
      toast(S.settings.hd ? 'HD on' : 'HD off');
      hdUpdate();
    } catch { toast('Could not change HD'); }
  };
  // Diversity, Fusion or one antenna, for every feed (settings antennas)
  const antSel = $('#live-ant', el);
  antSel.onchange = async () => {
    const v = antSel.value;
    antSel.blur();
    try {
      S.settings = await post('/api/settings', {antennas: v});
      toast(antToast());
    } catch { toast('Could not change the antennas'); }
    antUpdate();
  };
  function antUpdate() {
    antSel.classList.toggle('hidden', !!(S.settings.node_mode || S.settings.timing_only));  // no pictures here
    if (document.activeElement !== antSel && antSel.value !== S.settings.antennas) antSel.value = S.settings.antennas;
  }
  // Picture shape (each slot's own setting, also on its card): of the feed shown alone, else of every feed
  const shapeSel = $('#live-shape', el);
  const shapeSlots = () => usedSlots().filter(s => !focus || s.slot === focus);
  shapeSel.onchange = async () => {
    const v = Number(shapeSel.value), list = shapeSlots();
    shapeSel.blur();
    try {
      for (const s of list) await post(`/api/pilots/${s.slot}`, {shape: v});
      toast(`${focus && list[0] ? list[0].name || 'Feed ' + focus : 'Every feed'}: picture ${['Auto (16:9 when the camera says so)', '4:3', '16:9'][v]}`);
    } catch { toast('Could not change the picture shape'); }
    await pollState().catch(() => {});
    shapeUpdate();
  };
  function shapeUpdate() {
    const list = shapeSlots();
    shapeSel.classList.toggle('hidden', !list.length || !!(S.settings.node_mode || S.settings.timing_only));
    if (!list.length || document.activeElement === shapeSel) return;
    const v = list.every(s => s.shape === list[0].shape) ? String(list[0].shape) : '';
    if (shapeSel.value !== v) shapeSel.value = v;
    const said = new Set(list.map(s => s.wide_signal)), w = said.size === 1 ? [...said][0] : -1;
    const title = `Picture shape of ${focus ? list[0].name || 'this feed' : list.length > 1 ? 'every feed (click a feed to change only that one)' : 'the feed'}.\nAuto: 16:9 when the camera says so, else 4:3${w < 0 ? '' : ` (it says ${w ? '16:9' : '4:3'} now)`}.\nMany analog 16:9 cameras don't say: if the picture looks squeezed, choose 16:9.`;
    if (shapeSel.title !== title) shapeSel.title = title;
  }
  // Record: starts and stops the DVR for every feed; while it records, the time recorded so far
  const recBtn = $('#live-rec', el);
  let recAt = {s: 0, t: 0, go: false};  // the last count from the app, and when it came: the button counts on from there
  const recTime = () => {
    const s = Math.floor(recAt.s + (recAt.go ? (performance.now() - recAt.t) / 1000 : 0)), p = n => String(n).padStart(2, '0');
    return s >= 3600 ? `${Math.floor(s / 3600)}:${p(Math.floor(s / 60) % 60)}:${p(s % 60)}` : `${Math.floor(s / 60)}:${p(s % 60)}`;
  };
  function recShow() {
    const d = S.state?.dvr;
    if (!d) return;
    recBtn.classList.toggle('hidden', !!(S.settings.node_mode || S.settings.timing_only));  // no pictures here to record
    recBtn.classList.toggle('rec-on', d.on && !d.error);
    recBtn.classList.toggle('rec-bad', d.on && !!d.error);
    recBtn.classList.toggle('rec-wait', d.on && !d.slots.length);
    const txt = !d.on ? 'Record' : d.error ? "Can't record" : d.slots.length ? `REC ${recTime()}` : `${recWaiting().length ? 'Paused' : 'No video'} ${recTime()}`;
    const span = recBtn.querySelector('span');
    if (span.textContent !== txt) span.textContent = txt;
    const title = !d.on ? 'Record every feed (folder and quality: Settings → Recording)'
      : d.error ? `${d.error}. Click for the recording settings`
      : `${d.slots.length ? `Recording ${d.slots.length} feed${d.slots.length === 1 ? '' : 's'}` : recWaiting().length ? 'Paused: no signal. The clips so far are saved, and recording starts again by itself when a feed is back. Going' : 'Nothing to record until a feed has a picture (Settings → Recording → Record no signal). Going'} to ${S.settings.dvr_dir_now}. Click to stop. Folder and quality: Settings → Recording`;
    if (recBtn.title !== title) recBtn.title = title;
  }
  function recUpdate() {
    const d = S.state?.dvr;
    if (!d) return;
    // the app's count is whole seconds and arrives late: only take it when ours has drifted, so the seconds run evenly
    const mine = recAt.s + (recAt.go ? (performance.now() - recAt.t) / 1000 : 0), go = d.on && d.slots.length > 0;
    if (go !== recAt.go || Math.abs(mine - d.run_s) > 1.5) recAt = {s: d.run_s, t: performance.now(), go};
    recShow();
    recNote();
  }
  // A feed lost for longer than the wait: say (in the top bar, clear of the video) that its clip is saved and that
  // recording carries on by itself. Stays until it is closed or the feed is back.
  const note = $('#rec-note');
  let waited = null, noteSig = '';  // waited: the slots waiting last time
  function recNote() {
    const all = recWaiting(), list = all.filter(w => !recSeen.has(w.id)), d = S.state.dvr;
    const name = n => S.state.slots[n - 1]?.name || `Feed ${n}`;
    const back = (waited || []).filter(n => !all.some(w => w.slot === n) && d.slots.includes(n));
    waited = all.map(w => w.slot);
    if (back.length) toast(`${back.map(name).join(', ')} ${back.length > 1 ? 'are' : 'is'} back: recording a new clip`);
    const others = d.slots.some(n => !all.some(w => w.slot === n));  // (one just coming back is not another feed)
    const sig = list.map(w => `${w.id}/${name(w.slot)}`).join() + (others ? '+' : '');
    if (sig !== noteSig) {
      noteSig = sig;
      if (list.length) {
        const many = list.length > 1, s = list[0].after;
        $('b', note).innerHTML = `Recording paused<i class="who">: no signal from ${esc(list.map(w => name(w.slot)).join(', '))}</i>`;
        $('.long', note).textContent = `${s && list.every(w => w.after === s) ? `No signal for ${s} seconds: ` : ''}${many ? 'clips' : 'clip'} saved. A new one starts by itself when ${many ? 'a feed' : 'the feed'} is back.${others ? ' Other feeds are still recording.' : ''}`.replace(/^c/, 'C');
        $('.short', note).textContent = `${many ? 'Clips' : 'Clip'} saved. Resumes by itself.`;
        note.title = `${$('b', note).textContent}. ${$('.long', note).textContent}`;
        $('[data-n=stop]', note).textContent = others ? 'Save all recordings' : 'Save recording';
        $('[data-n=stop]', note).title = 'Stops recording. Every clip is saved';
      }
    }
    note.classList.toggle('hidden', !list.length);
  }
  note.onclick = e => {
    const b = e.target.closest('[data-n]');
    if (!b) return;
    if (b.dataset.n === 'stop') return recBtn.onclick();
    for (const w of recWaiting()) recSeen.add(w.id);
    recNote();
  };
  recBtn.onclick = async () => {
    const d = S.state?.dvr;
    if (!d) return;
    if (d.on && d.error) { location.hash = '#/settings/dvr'; return; }
    if (d.on && S.race?.running && !await ask({title: 'Stop recording during a race?', text: 'The rest of this race will have no replay.', ok: 'Stop recording', danger: true})) return;
    const len = recTime();
    recBtn.disabled = true;
    try {
      S.settings = await post('/api/settings', {dvr_on: !d.on});
      toast(d.on ? `Recording stopped and saved (${len})` + (isRx() ? '' : '. Races have no replay until you record again') : 'Recording every feed');
      await pollState();
    } catch { toast('Could not change recording'); }
    recBtn.disabled = false;
  };
  function hdUpdate() { hdBtn.classList.toggle('btn-primary', !!S.settings.hd); }
  function llUpdate() {
    const ll = S.state?.lowlat || {}, on = ll.slot || 0;
    llBtn.classList.toggle('hidden', !ll.supported);
    llBtn.classList.toggle('btn-primary', !!on);
    const s = on && usedSlots().find(x => x.slot === on);
    const txt = on ? `Low latency: ${s?.name || 'Feed ' + on} · stop` : 'Low latency';
    const span = llBtn.querySelector('span');
    if (span.textContent !== txt) span.textContent = txt;
    if (ll.error && !on) llBtn.title = 'Low latency: ' + ll.error;
    const stat = $('#live-llstat', el), solo = $('#live-llsolo', el), box = solo.querySelector('input');
    stat.classList.toggle('hidden', !on);
    const st = on ? (ll.age_ms ? `${ll.age_ms.toFixed(1)} ms in app · worst ${ll.age_max_ms.toFixed(1)}` : 'waiting for a picture') + (ll.fullscreen ? ' · full screen' : ' · windowed (F11 there)') : '';
    if (stat.textContent !== st) stat.textContent = st;
    solo.classList.toggle('hidden', !ll.supported);
    if (document.activeElement !== box) box.checked = !!ll.solo;
  }
  $('#live-llsolo input', el).onchange = async e => {
    try { await post('/api/lowlat', {solo: e.target.checked}); await pollState(); }
    catch { toast('Could not change it'); }
  };
  const addSel = $('#live-add', el);
  let addSig = '';
  function fillAdd() {
    const full = usedSlots().length >= 8;
    const sig = S.settings.bands.join('') + '/' + S.channels.length + '/' + full;
    if (sig === addSig || document.activeElement === addSel) return;
    addSig = sig;
    addSel.innerHTML = `<option value="">${full ? 'All 8 slots in use' : '+ Watch a channel…'}</option>` + (full ? '' : channelOptions(0).replace(/ selected/g, ''));
    addSel.value = '';
    addSel.disabled = full;
  }
  addSel.onchange = async () => {
    if (!addSel.value) return;
    const ch = chosen(addSel);
    addSel.value = '';
    addSel.blur();
    try { await post('/api/pilots', {name: '', pilot_id: 0, ...ch}); toast(`Watching ${ch.channel}`); await pollState(); }
    catch (err) { toast(err.status === 409 ? 'All 8 slots are in use' : 'Could not add the feed'); }
  };
  const tilesEl = $('#tiles', el), tiles = new Map();
  let stream = null, streamKey = '';  // one WebSocket for every tile, reopened when the pilots change
  const tileHtml = n => `<canvas></canvas><div class="tile-cap"><span class="tile-n">${n}</span><span class="tile-name"></span><span class="tile-ch"></span></div>
    <div class="tile-ctl"><select class="select tile-sel" title="Channel"></select>
      <button class="btn btn-icon tile-fs" title="Full screen (Esc to leave)"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><path d="M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5"/></svg></button></div>
    <div class="tile-laps"></div><div class="tile-msg"></div><div class="tile-foot"></div>`;

  function layout() {
    if (fsFocus && !document.body.classList.contains('immersive')) { fsFocus = false; focus = 0; return update(); }  // left full screen: back to every feed
    const shown = [...tiles.values()].filter(t => !t.hidden);
    const n = shown.length;
    if (!n) return;
    // full screen on one feed: it fills the screen edge to edge (the picture keeps its shape)
    const solo = document.body.classList.contains('immersive') && n === 1;
    tilesEl.classList.toggle('solo', solo);
    if (solo) { tilesEl.style.gridTemplateColumns = ''; tilesEl.style.width = ''; return; }
    const immersiveOn = document.body.classList.contains('immersive');
    // full screen: an 8 px edge all round, the same as the gap between feeds
    const W = immersiveOn ? innerWidth - 16 : tilesEl.clientWidth, H = (immersiveOn ? innerHeight - 16 : innerHeight - tilesEl.getBoundingClientRect().top - 24);
    let best = 1, bw = 0;
    const ar = shown.every(t => t.classList.contains('wide')) ? 16 / 9 : 4 / 3;  // every feed 16:9: wider tiles fit
    for (let c = 1; c <= n; c++) {
      const r = Math.ceil(n / c), w = Math.min((W - (c - 1) * 8) / c, ((H - (r - 1) * 8) / r) * ar);
      if (w > bw) { bw = w; best = c; }
    }
    // full screen, several feeds: a wall centred both ways, a short last row centred under the others
    tilesEl.classList.toggle('wall', immersiveOn);
    const tw = Math.floor(bw);
    if (immersiveOn) {
      tilesEl.style.gridTemplateColumns = '';
      tilesEl.style.width = `${best * tw + (best - 1) * 8}px`;
      tilesEl.style.setProperty('--tw', `${tw}px`);
      return;
    }
    tilesEl.style.width = '';
    tilesEl.style.gridTemplateColumns = `repeat(${best}, ${tw}px)`;
    tilesEl.style.justifyContent = 'center';
  }
  addEventListener('resize', layout);

  function update() {
    const slots = usedSlots();
    fillAdd();
    recUpdate();
    llUpdate();
    hdUpdate();
    antUpdate();
    shapeUpdate();
    $('#live-sub', el).textContent = slots.length ? `${slots.length} ${isRx() ? 'feed' : 'pilot'}${slots.length > 1 ? 's' : ''}` : '';
    const want = new Set(slots.map(s => s.slot));
    for (const [n, t] of tiles) if (!want.has(n)) { t.remove(); tiles.delete(n); }
    const key = [...want].join(',');
    if (key !== streamKey) {
      stream?.close();
      streamKey = key;
      stream = key ? video([...want], n => tiles.get(n)?.querySelector('canvas')) : null;
    }
    for (const s of slots) {
      let t = tiles.get(s.slot);
      if (!t) {
        t = document.createElement('div');
        t.className = 'tile';
        t.innerHTML = tileHtml(s.slot);
        t.onclick = () => { focus = focus === s.slot ? 0 : s.slot; update(); };
        const ctl = t.querySelector('.tile-ctl'), sel = t.querySelector('.tile-sel');
        ctl.onclick = e => e.stopPropagation();  // the controls: not "show this feed alone"
        sel.onchange = async () => {
          const ch = chosen(sel);
          sel.blur();
          try { await post(`/api/pilots/${s.slot}`, ch); toast(`Feed ${s.slot} → ${ch.channel}`); await pollState(); }
          catch { toast('Could not change the channel'); }
        };
        t.querySelector('.tile-fs').onclick = () => {
          if (document.body.classList.contains('immersive') && focus === s.slot) { immersive(false); layout(); return; }
          if (focus !== s.slot) fsFocus = true;  // the grid comes back when full screen ends
          focus = s.slot;
          immersive(true);
          update();
        };
        tiles.set(s.slot, t);
        tilesEl.append(t);
      }
      const sel = t.querySelector('.tile-sel'), selSig = s.channel + '/' + s.system + '/' + Math.round(s.mhz) + '/' + S.settings.bands.join('') + '/' + S.channels.length;
      if (sel.dataset.sig !== selSig && document.activeElement !== sel) { sel.dataset.sig = selSig; sel.innerHTML = channelOptions(s.mhz, s.channel, s.system === 'hdzero'); }
      t.hidden = focus && focus !== s.slot && want.has(focus);
      t.classList.toggle('wide', !!s.wide);  // a 16:9 camera: a 16:9 tile
      if (!t.querySelector('.tile-rec')) t.querySelector('.tile-cap').insertAdjacentHTML('beforeend', '<i class="rec-dot tile-rec" title="Being recorded"></i>');
      t.querySelector('.tile-rec').classList.toggle('hidden', !S.state.dvr?.slots.includes(s.slot));
      t.querySelector('.tile-name').textContent = s.name;
      t.querySelector('.tile-ch').textContent = `${s.channel} ${Math.round(s.mhz)}`;
      const msg = {analyser: 'PAUSED · SIGNAL ANALYSER', paused: 'PAUSED · LOW LATENCY', no_signal: 'NO SIGNAL', opening: 'OPENING ADAPTER', reconnecting: 'RECONNECTING', no_adapter: 'NO ADAPTER', error: 'ADAPTER ERROR', timing: 'TIMING ONLY', rotorhazard: 'ROTORHAZARD TIMING', usb_wait: 'NO USB PICTURE', usb_error: 'USB VIDEO ERROR'}[s.state] || '';
      // not locked, but pictures still arriving (a weak or breaking-up signal): don't cover them with "NO SIGNAL"
      const pics = performance.now() - Number(t.querySelector('canvas').dataset.at || -1e9) < 1500;
      const weak = s.state === 'no_signal' && pics;
      t.querySelector('.tile-msg').textContent = weak ? '' : msg;
      const r = raceOf(s.slot);
      // @league-begin
      t.querySelector('.tile-laps').innerHTML = r && (r.laps || r.holeshot_s || S.race.running)
        ? (r.laps ? `<span class="pill pill-accent plain">LAP ${r.laps}</span><span>${secs(r.last_s)}</span><span class="faint">best ${secs(r.best_s)}</span>`
                  : `<span class="pill plain">${r.holeshot_s ? 'HOLESHOT ' + secs(r.holeshot_s) : 'WAITING'}</span>`) : '';
      // @league-end
      const llPill = S.state?.lowlat?.slot === s.slot ? ' <span class="pill pill-accent plain" title="Also in the low latency window">LOW LATENCY</span>' : '';
      const still = weak && S.settings.show_static, foot = s.state === 'locked' ? `<span class="pill pill-good">${s.fps} fps</span>${llPill}` : still ? '<span class="pill pill-warn">No signal</span>' : weak ? '<span class="pill pill-warn" title="The receiver is not locked onto this picture: move closer, or check the channel">Weak signal</span>' : '';
      const paused = recWaiting().some(w => w.slot === s.slot) ? '<span class="pill" title="No signal: the clip so far is saved. A new one starts by itself when the feed is back">Recording paused</span>' : '';
      const fe = t.querySelector('.tile-foot');
      if (fe.dataset.h !== foot + paused) fe.dataset.h = foot + paused, fe.innerHTML = foot + paused;
    }
    if (!slots.length && !$('.empty', el)) tilesEl.insertAdjacentHTML('beforebegin',
      `<div class="card empty"><b>Nothing to watch yet</b>Pick a channel from <b>+ Watch a channel</b> (top right) to see it straight away, let the <a href="#/setup">guided setup</a> help, or set up named ${isRx() ? 'feeds on the <a href="#/pilots">Feeds</a>' : 'pilots on the <a href="#/pilots">Slots</a>'} page.</div>`);
    if (slots.length) $('.empty', el)?.remove();
    layout();
  }
  const off = onState(update);
  if (S.state) update();
  let alive = true;
  every(250, recShow, () => alive);
  return {unmount() { alive = false; off(); note.classList.add('hidden'); removeEventListener('resize', layout); stream?.close(); }};
};

// ---- virtual cameras (Windows): bit n of settings.vcam_mask lists slot n as "<product> Pilot n" in other programs
const vcamOk = () => !!S.state?.vcam?.supported;
const camName = n => `${S.state?.product || 'Play League'} Pilot ${n}`;
const camOn = n => !!((S.settings.vcam_mask || 0) >> n & 1);
async function setCam(n, on) {
  const m = on ? (S.settings.vcam_mask || 0) | 1 << n : (S.settings.vcam_mask || 0) & ~(1 << n);
  S.settings = await post('/api/settings', {vcam_mask: m});
  await pollState();
  const err = S.state?.vcam?.error;
  toast(err ? `Camera: ${err}` : on ? `“${camName(n)}” is now a camera: restart Discord / Trackside / OBS to see it` : `“${camName(n)}” removed from the camera list`);
}

// ---- Pilots: add, rename, change channel, remove; OBS URLs
views.pilots = el => {
  // Play RX calls them feeds, and sets each feed's gain here (it has no Timing page)
  const rx = isRx(), Noun = rx ? 'Feed' : 'Pilot', noun = Noun.toLowerCase();
  el.innerHTML = `
    <div class="view-head"><h1>${rx ? 'Feeds' : 'Slots'}</h1><span class="sub">${rx ? 'Each feed gets a slot, an adapter and an OBS feed of its own.'
      : 'Who flies on each adapter right now. Pick a pilot from your <a href="#/roster">pilot list</a> (or type a guest’s name); loading a heat from an <a href="#/events">event</a> fills them too. Each slot keeps its adapter, gate tuning and OBS feed.'}</span></div>
    <div class="card"><div class="card-b"><form class="row wide" id="add">
      ${rx ? '' : '<label class="field" style="flex:1;min-width:200px"><span>Pilot</span><select class="select" name="pid"></select></label>'}
      <label class="field ${rx ? '' : 'hidden'}" data-guest style="flex:1;min-width:180px"><span>${rx ? 'Feed name' : 'Guest name'}</span><input class="input" name="name" placeholder="${rx ? 'e.g. Alex, or Gate cam' : 'e.g. Sam'}" maxlength="40"></label>
      <label class="field"><span>Channel</span><select class="select" name="ch">${channelOptions(0)}</select></label>
      <div class="field"><span>&nbsp;</span><button class="btn btn-primary">Add ${noun}</button></div>
    </form></div></div>
    <div class="sl-list" id="rows"></div>
    <p class="hint">In OBS: Sources → + → <b>Browser</b>, paste a ${noun}'s URL, width 1280, height 960. A slot keeps its URL when
    the ${noun} in it changes, so set OBS up once.${rx ? ' Gain: start at 30 dB; <b>Auto</b> sets it from the strongest signal of the last 20 s (fly close to the antenna first).' : ' The race standings overlay is on the <a href="#/race">Race</a> page.'}</p>`;
  $('#add', el).onsubmit = async e => {
    e.preventDefault();
    const f = e.target;
    try {
      const pid = rx ? 0 : Number(f.pid.value) || 0;
      if (!rx && f.pid.value === '') return toast('Choose a pilot (or Guest)');
      await post('/api/pilots', {name: f.name.value.trim(), pilot_id: pid, ...chosen(f.ch)});
      f.name.value = '';
      if (!rx) f.pid.value = '';
      f.name.focus();
      pollState();
    } catch (err) { toast(err.status === 409 ? `All 8 ${noun} slots are in use` : `Could not add the ${noun}`); }
  };
  const rows = $('#rows', el);
  let sig = '', list = [];
  // the pilot list: a picker for each slot (choose who flies on that adapter) and for Add
  const pilotOpts = (id, inUse) => `${list.map(p => `<option value="${p.id}" ${p.id === id ? 'selected' : ''} ${inUse.has(p.id) && p.id !== id ? 'disabled' : ''}>${esc(p.name)}${p.callsign ? ` · ${esc(p.callsign)}` : ''}${inUse.has(p.id) && p.id !== id ? ' (in a slot)' : ''}</option>`).join('')}`;
  function fillAdd() {
    if (rx) return;
    const sel = $('#add [name=pid]', el), v = sel.value;
    const inUse = new Set(usedSlots().map(s => s.pilot_id).filter(Boolean));
    sel.innerHTML = `<option value="">Choose…</option>${pilotOpts(0, inUse)}<option value="0">Guest (type a name)</option>`;
    sel.value = v;
  }
  async function loadList() {
    if (rx) return;
    list = await get('/api/db/pilots').catch(() => []);  // @league-line
    sig = '';
    fillAdd();
    update();
  }
  if (!rx) {
    $('#add [name=pid]', el).onchange = e => {
      const f = e.target.form;
      $('[data-guest]', f).classList.toggle('hidden', e.target.value !== '0');
      const p = list.find(x => String(x.id) === e.target.value);
      if (p?.channel) for (const o of f.ch.options) if (o.value === p.channel) f.ch.value = p.channel;  // their usual channel
    };
  }
  function update() {
    const slots = usedSlots();
    // rebuild only when the set of pilots changes (and not while someone is typing in the table)
    const s = slots.map(p => p.slot + ':' + p.name + ':' + p.pilot_id + ':' + p.mhz + ':' + p.channel + ':' + p.system + ':' + p.gain_db + ':' + p.pin + ':' + (p.pin ? '' : p.adapter) + ':' + p.video + ':' + p.shape).join('|') + '/' + CAPTURES.map(c => c.id).join(',') + '/' + S.settings.bands.join('') + '/' + list.length +
      '/' + (S.state?.adapters || []).map(a => a.id + '=' + a.label).join(',');
    const inUse = new Set(slots.map(p => p.pilot_id).filter(Boolean));
    if (s !== sig && !editing(rows)) {
      sig = s;
      if (!editing($('#add', el))) fillAdd();
      // a card per slot: who (and their status) along the top, then Radio (channel, video, adapter, diversity),
      // Timing (quad) and Outputs (camera, OBS URL) side by side, stacking on a narrow window
      // every field: its name over one 30 px control, on the same rows in every section, so the controls line up across a card
      const fld = (label, html, title, tag = 'label') => `<${tag} class="sl-f"${title ? ` title="${title}"` : ''}><span>${label}</span>${html}</${tag}>`;
      rows.innerHTML = slots.length ? slots.map(p => `<div class="card sl-card${rx ? ' rx' : ''}" data-slot="${p.slot}">
        <div class="sl-head"><div class="sl-h1"><span class="rc-slot sl-n" title="Slot ${p.slot}">${p.slot}</span>
          <div class="sl-who">${rx ? `<input class="input" data-k="name" value="${esc(p.name)}" maxlength="40" title="Feed name">`
            : `<select class="select" data-k="pid" title="Who flies on this adapter">${pilotOpts(p.pilot_id, inUse)}
              <option value="0" ${p.pilot_id ? '' : 'selected'}>Guest</option></select>
              ${p.pilot_id ? '' : `<input class="input" data-k="name" value="${esc(p.name)}" maxlength="40" placeholder="Guest name">`}`}</div></div>
          <div class="sl-state" data-k="state"></div>
          <div class="sl-acts">${p.video ? '' : `<button class="btn btn-sm btn-ghost" data-act="record" title="Save ${recSecs(p)} second${recSecs(p) === 1 ? '' : 's'} of this slot's raw radio signal from both antennas (${recSecs(p) === 1 ? 'about 320' : 'about 480'} MB) to the rec folder. ${p.system === 'hdzero' ? 'For an HDZero quad that doesn&#39;t show a picture, for example: send us the files so we can teach the decoder its format.' : 'Press it while the picture is breaking up: the files let us compare ways of cleaning it up on your own signal.'}">Record signal</button>`}<button class="btn btn-sm" data-act="remove" title="Remove from slot ${p.slot}">Remove</button></div></div>
        <div class="sl-body">
          <section class="sl-sec sl-radio"><div class="rc-sec-h">Radio</div><div class="sl-grid">
            ${fld('System', `<select class="select" data-k="system"><option value="analog" ${p.system === 'hdzero' ? '' : 'selected'}>Analog</option><option value="hdzero" ${p.system === 'hdzero' ? 'selected' : ''}>HDZero</option></select>`, 'The video system the pilot flies. HDZero: Raceband channels only, decoded at 40 MS/s (about one CPU core per HDZero pilot).')}
            ${fld('Channel', `<select class="select" data-k="mhz">${channelOptions(p.mhz, p.channel, p.system === 'hdzero')}</select>`)}
            ${fld('Video', `<select class="select" data-k="video">${videoOpts(p)}</select>`, 'Video from the adapter, or from a USB video receiver / capture card (set its channel on the receiver itself). With USB video the adapter only times laps (none needed with RotorHazard).')}
            ${fld('Adapter', `<select class="select" data-k="adapter">${adapterOpts(p)}</select>`, 'Which adapter this slot uses. Auto: whichever is free. Name adapters on Adapters &amp; scan.')}
            ${fld('<span data-k="abhow">Diversity</span>', '<span class="sl-val" data-k="abinfo"></span>', 'Both antennas used together: Diversity, Fusion or fpvDROID, chosen on the Live page')}
            ${fld('Picture', `<select class="select" data-k="shape"><option value="0" ${p.shape ? '' : 'selected'}>Auto</option><option value="1" ${p.shape === 1 ? 'selected' : ''}>4:3</option><option value="2" ${p.shape === 2 ? 'selected' : ''}>16:9</option></select>`, 'The camera&#39;s picture shape. 16:9: a 16:9 camera squeezes its picture into the 4:3 frame; it is shown 16:9 with black bars above and below, in the same box. Auto: 16:9 when the camera sends the widescreen signal (PAL WSS / NTSC ID-1; HDZero transmitters always say). Many analog FPV cameras don&#39;t: then pick 16:9.')}
            ${rx ? fld('Gain', `<div class="row tight" style="flex-wrap:nowrap"><input class="input num" data-k="gain" type="number" min="0" max="45" step="1" value="${p.gain_db < 0 ? 30 : p.gain_db}" style="width:64px"><span class="faint">dB</span><button class="btn btn-sm btn-ghost" data-act="autogain" title="Set from the strongest signal of the last 20 s">Auto</button></div>`) : ''}
          </div></section>
          ${rx ? '' : `<section class="sl-sec"><div class="rc-sec-h">Timing</div><div class="sl-grid one">
            ${fld('Quad', p.pilot_id ? `<div class="sl-qp" data-qp-slot="${p.slot}"></div>` : '<span class="faint sl-val">Guest: no quads</span>', 'The quad this pilot flies: its gate timing (and RotorHazard levels) are kept with it', 'div')}
            ${fld('Gate', `<div class="sl-val"><a class="btn btn-sm" href="#/timing/${p.slot}">Tune gate</a></div>`, '', 'div')}</div></section>`}
          <section class="sl-sec"><div class="rc-sec-h">Outputs</div><div class="sl-grid one">
            ${fld('OBS browser source', `<div class="sl-val sl-url"><span class="mono" title="${esc(p.url)}">${esc(String(p.url).split('/').slice(3).map(x => '/' + x).join(''))}</span><button class="btn btn-sm" data-act="copy" title="Copy ${esc(p.url)}">Copy</button></div>`, '', 'div')}
            ${vcamOk() ? fld('Camera', '<div class="sl-val sl-cam"><input type="checkbox" class="switch" data-k="cam"><span class="faint" data-k="camname"></span></div>', `Listed as “${esc(camName(p.slot))}” in Discord, FPV Trackside, OBS and other programs (restart them to see a new one)`) : ''}</div></section>
        </div>
      </div>`).join('') : `<div class="card empty"><b>No ${noun}s</b>Add the first one above.</div>`;
      // each pilot's quad (their gate timing), picked here too
      for (const h of rows.querySelectorAll('[data-qp-slot]')) quadPicker(h, Number(h.dataset.qpSlot), {compact: true, minimal: true});  // @league-line
    }
    for (const p of slots) {
      const tr = rows.querySelector(`.sl-card[data-slot="${p.slot}"]`);
      if (!tr) continue;
      const gl = p.glitches, gh = statePill(p) + (p.video_error || p.video_format ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px;max-width:260px;white-space:normal">${esc(p.video_error || p.video_format)}</div>` : '') + (p.share_note ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px;max-width:260px;white-space:normal">${esc(p.share_note)}</div>` : '') + (gl && (gl.restarts || gl.rephases || gl.lost) ? `<div class="faint" style="font-size:var(--fs-xs);margin-top:2px" title="Since the adapter opened. USB restarts: the stream paused and restarted. Re-syncs: the picture jumped and the decoder caught up. Lost: the picture was lost and found again. Each shows as a brief tear or roll.">USB restarts ${gl.restarts} · re-syncs ${gl.rephases}${gl.lost ? ` · lost ${gl.lost}` : ''}</div>` : '');
      const sc = tr.querySelector('[data-k=state]');
      if (sc.innerHTML !== gh) sc.innerHTML = gh;
      const how = tr.querySelector('[data-k=abhow]'), hw = p.system === 'hdzero' ? 'Diversity' : ({fusion: 'Fusion', fpvdroid: 'fpvDROID'})[S.settings.antennas] || 'Diversity';
      if (how.textContent !== hw) how.textContent = hw;
      const ai = tr.querySelector('[data-k=abinfo]'), h = abInfo(p);
      if (ai.innerHTML !== h) ai.innerHTML = h;
      const ao = tr.querySelector('[data-k=shape] option[value="0"]'), at = p.wide_signal === 1 ? 'Auto · 16:9' : p.wide_signal === 0 ? 'Auto · 4:3' : 'Auto';
      if (ao && ao.textContent !== at) ao.textContent = at;  // what the camera's widescreen signal says
      const cam = tr.querySelector('[data-k=cam]');
      if (cam && document.activeElement !== cam) {
        cam.checked = camOn(p.slot);
        const t = cam.checked ? camName(p.slot) : 'Off', cn = tr.querySelector('[data-k=camname]');
        if (cn.textContent !== t) cn.textContent = t;
      }
    }
  }
  rows.addEventListener('change', async e => {
    const tr = e.target.closest('.sl-card'), k = e.target.dataset.k;
    if (!tr || !k) return;
    const n = tr.dataset.slot;
    if (k === 'gain') await post(`/api/gate/${n}`, {gain_db: Math.max(0, Math.min(45, Number(e.target.value) || 0))});
    else if (k === 'cam') {
      await setCam(Number(n), e.target.checked);
      e.target.blur();
    }
    else if (k === 'video') {
      await post(`/api/pilots/${n}`, {video: e.target.value});
      const c = CAPTURES.find(x => x.id === e.target.value);
      toast(!c ? `Slot ${n}: video from the adapter` : c.net ? `Slot ${n}: video and lap timing from feed node ${c.name} (it tunes to ${S.state.slots[n - 1].channel} itself)` : `Slot ${n}: video from ${c.name}. Set the receiver to ${S.state.slots[n - 1].channel} yourself.`);  // @league-line
      // @rx: toast(!c ? `Slot ${n}: video from the adapter` : c.net ? `Slot ${n}: video from feed node ${c.name} (it tunes to ${S.state.slots[n - 1].channel} itself)` : `Slot ${n}: video from ${c.name}. Set the receiver to ${S.state.slots[n - 1].channel} yourself.`);
    }
    else if (k === 'system') {
      await post(`/api/pilots/${n}`, {system: e.target.value});
      await pollState();
      const sl = S.state.slots[n - 1];
      toast(e.target.value === 'hdzero' ? `Slot ${n}: HDZero on ${sl.channel}` : `Slot ${n}: analog video`);
    }
    else if (k === 'shape') {
      await post(`/api/pilots/${n}`, {shape: Number(e.target.value)});
      toast(`Slot ${n}: picture ${['auto (16:9 when the camera says so)', '4:3', '16:9'][Number(e.target.value)]}`);
    }
    else if (k === 'adapter') {
      await post(`/api/pilots/${n}`, {adapter: e.target.value});
      toast(e.target.value ? `Slot ${n} uses ${adapterName(e.target.value)}` : `Slot ${n}: any free adapter`);
    }
    else if (k === 'pid') {
      const id = Number(e.target.value);
      const p = list.find(x => x.id === id), cur = S.state.slots[n - 1].channel;
      // their usual channel too, unless a heat is loaded (the heat planned the channels)
      const usual = p?.channel && p.channel !== cur && !S.state?.heat ? S.channels.find(c => c.name === p.channel) : null;
      await post(`/api/pilots/${n}`, usual ? {pilot_id: id, mhz: usual.mhz, channel: usual.name} : {pilot_id: id});
      if (p) toast(`${p.name} on slot ${n}${usual ? ` on their usual channel ${usual.name}` : p.channel && p.channel !== cur ? ` (their usual channel is ${p.channel})` : ''}`);
    }
    else await post(`/api/pilots/${n}`, k === 'mhz' ? chosen(e.target) : {name: e.target.value.trim()});
    sig = '';
    pollState();
  });
  rows.addEventListener('keydown', e => { if (e.key === 'Enter' && e.target.matches('input')) e.target.blur(); });
  // the device list again when a picker opens (a receiver plugged in since)
  rows.addEventListener('focusin', e => { if (e.target.dataset.k === 'video') loadCaptures().then(() => { const v = e.target.value; const p = S.state.slots[e.target.closest('.sl-card').dataset.slot - 1]; e.target.innerHTML = videoOpts(p); e.target.value = v; }); });
  rows.addEventListener('click', async e => {
    const b = e.target.closest('[data-act]');
    if (!b) return;
    const n = b.closest('.sl-card').dataset.slot, p = S.state.slots[n - 1];
    if (b.dataset.act === 'copy') copy(p.url);
    if (b.dataset.act === 'autogain') {
      const g = await post(`/api/gate/${n}/autogain`);
      toast(`${p.name}: gain ${g.gain_db} dB`);
      sig = '';
      setTimeout(pollState, 300);
    }
    if (b.dataset.act === 'record') {
      // raw IQ of both antennas (40 MS/s: ~160 MB a second each, 20 MS/s half of that) -> rec\pilotN-<time>.cs16 / _b.cs16 / .json, then show the folder
      let r;
      const secs = recSecs(p);
      try { r = await post(`/api/record/${n}`, {seconds: secs}); } catch { toast(`Slot ${n}: the adapter isn't receiving yet`); return; }
      b.disabled = true;
      b.textContent = 'Recording…';
      setTimeout(async () => {
        b.disabled = false;
        b.textContent = 'Record signal';
        toast(`Slot ${n}: signal saved as ${String(r.file).split('/').pop()} (+ _b.cs16 and .json) in ${r.folder}`);
        try { await post('/api/record/open'); } catch {}
      }, 3000 + 1000 * secs);
    }
    if (b.dataset.act === 'remove' && confirm(`Remove ${p.name} from slot ${n}?`)) {
      try { await post(`/api/pilots/${n}/remove`); } catch { toast('Wait until the adapter has finished opening'); }
      pollState();
    }
  });
  const off = onState(update), offL = onLeague(loadList);
  if (S.state) update();
  loadList();
  loadCaptures().then(() => { sig = ''; if (S.state) update(); });
  return {unmount() { off(); offL(); }};
};

// @league-begin
// ---- Timing: gate tuning for one pilot (signal graph, gate settings, spectrum, laps)
// ---- Timing: every pilot at once (the dashboard), or one pilot's gate in detail
views.timing = (el, arg) => {
  if (S.settings?.node_mode) return nodeTiming(el, arg);  // a feed node: view only (the race PC tunes and times)
  if (S.state?.rh?.on && arg !== 'adapters') return rhTiming(el);  // RotorHazard times the laps: its gate, not the adapters'
  if (arg === 'adapters') arg = 'all';
  const slots = usedSlots();
  if (arg === 'all' || (!arg && slots.length > 1)) return timingDashboard(el);
  let slot = Number(arg) || slots[0]?.slot || 0;
  if (!slot) {
    el.innerHTML = `<div class="view-head"><h1>Timing</h1></div><div class="card empty"><b>No pilots</b>Add a pilot first; each pilot's gate is tuned here.</div>`;
    return {};
  }
  el.innerHTML = `
    <div class="view-head"><h1>Gate tuning</h1><div class="tabs" id="ptabs"></div></div>
    <div class="grid-2 tp-grid"><div>
      <div class="card"><div class="card-h"><h3>Signal strength</h3><div class="spacer"></div>
        <div class="legend"><span><i style="background:var(--series-a)"></i>Path A · video</span><span><i style="background:var(--series-b)"></i>Path B · gate</span>
        <span><i style="background:var(--series-level)"></i>Timing level</span><span><i style="background:var(--series-enter)"></i>Enter</span>
        <span><i style="background:var(--series-exit)"></i>Exit</span><span><i style="background:var(--series-pass)"></i>Pass</span></div></div>
        <div class="card-b stack">
          <canvas class="graph" id="lv" style="height:320px"></canvas>
          <div class="row"><span class="hint">Drag the enter and exit lines. Fly through the gate a few times: put enter a little under the peaks,
          exit a few dB lower, both well above the level while the quad is elsewhere.</span><div class="spacer"></div>
          <div class="seg" id="win"><button data-v="10">10 s</button><button data-v="20">20 s</button><button data-v="30" class="on">30 s</button></div></div>
        </div></div>
      <div class="card"><div class="card-h"><h3>Spectrum</h3><span class="faint" id="spinfo"></span></div>
        <div class="card-b stack"><canvas class="graph" id="sp" style="height:190px"></canvas>
        <canvas class="graph" id="wf" style="height:150px;image-rendering:pixelated"></canvas></div></div>
    </div><div class="tp-side">
      <div class="card"><div class="card-h"><div class="tp-h"><h3>Quad</h3><span class="faint">the gate settings below are kept with the pilot's quad</span></div></div>
        <div class="card-b" id="qp"></div></div>
      <div class="card tune" id="tune"><div class="card-h"><div class="tp-h"><h3>Auto-tune</h3><span class="faint">sets the gain and the gate levels for you</span></div></div>
        <div class="card-b stack" id="tune-b"></div></div>
      <div class="card"><div class="card-h"><div class="tp-h"><h3>Gate settings</h3><span class="faint">set by Auto-tune; adjust by hand here</span></div><div class="spacer"></div><div class="stat" style="align-items:flex-end"><b id="now">–</b><span>dBFS now</span></div></div>
        <div class="card-b"><div class="form-grid tp-form">
          <label>Timing input</label><div class="seg tp-seg" id="path"><button data-v="2">Best of A/B</button><button data-v="1">B · gate</button><button data-v="0">A · video</button></div>
          <label>Thresholds</label><div class="seg tp-seg" id="mode"><button data-v="1">Relative</button><button data-v="0">Fixed</button></div>
          <label data-m="1" title="A pass starts this far over the background">Rise</label><div class="tp-ctl" data-m="1" title="A pass starts this far over the background"><input class="input num" id="rise" type="number" step="0.5" min="2"><span class="faint">dB over background</span></div>
          <label data-m="1">Hysteresis</label><div class="tp-ctl" data-m="1"><input class="input num" id="hyst" type="number" step="0.5" min="1"><span class="faint">dB</span></div>
          <label data-m="0">Enter</label><div class="tp-ctl" data-m="0"><input class="input num" id="enter" type="number" step="0.5"><span class="faint">dBFS</span></div>
          <label data-m="0">Exit</label><div class="tp-ctl" data-m="0"><input class="input num" id="exit" type="number" step="0.5"><span class="faint">dBFS</span></div>
          <label title="Passes closer than this to the last one are not laps">Min</label><div class="tp-ctl"><input class="input num" id="minlap" type="number" step="0.5" min="0.5"><span class="faint">s</span></div>
          <label>Smoothing</label><div class="tp-ctl"><input class="input num" id="smooth" type="number" step="1" min="0"><span class="faint">ms</span></div>
          <label>Gain mode</label><div class="seg tp-seg" id="gmode"><button data-v="fixed">Fixed</button><button data-v="auto">Chip AGC</button></div>
          <label>Gain</label><div class="tp-ctl"><input class="input num" id="gain" type="number" step="1" min="0" max="45"><span class="faint">dB</span>
            <button class="btn btn-sm" id="autogain" title="Set the gain so the strongest signal of the last 20 s sits at about -8 dBFS">Auto set</button></div>
        </div>
        <p class="hint" id="ghint"></p>
        <p class="hint"><b>Best of A/B</b> uses whichever antenna is stronger at each moment, which rides out the deep fades one
        antenna gets. <b>Relative</b> thresholds follow the background (dashed line), so a pass is "this far above normal" even as
        the level drifts. Fly a few laps, then <b>Auto set</b> the gain with the quad at its closest.</p></div></div>
      <div class="card"><div class="card-h"><h3>Laps</h3><div class="spacer"></div><span id="rstate"></span></div>
        <div class="card-b stack"><div class="row wide"><div class="stat"><b id="laps">0</b><span>Laps</span></div>
          <div class="stat"><b id="last">–</b><span>Last</span></div><div class="stat"><b id="best">–</b><span>Best</span></div></div>
          <table class="table" id="laptab"></table></div></div>
    </div></div>`;

  const tabs = () => setHtml($('#ptabs', el), timingTabs(slot));
  let cfg = null, W = 30, alive = true, gg = null;
  // another quad picked: its settings at once (not at the next refresh)
  quadPicker($('#qp', el), slot, {onChange: async () => { cfg = await get('/api/gate/' + slot); show(); }});
  const show = () => {
    $('#enter', el).value = cfg.enter_db; $('#exit', el).value = cfg.exit_db; $('#rise', el).value = cfg.rise_db; $('#hyst', el).value = cfg.hyst_db;
    $('#minlap', el).value = cfg.min_lap_s; $('#smooth', el).value = cfg.smooth_ms;
    $('#gain', el).value = cfg.gain_db < 0 ? 30 : cfg.gain_db; $('#gain', el).disabled = cfg.gain_db < 0; $('#autogain', el).disabled = cfg.gain_db < 0;
    $$('#path button', el).forEach(b => b.classList.toggle('on', Number(b.dataset.v) === cfg.path));
    $$('#mode button', el).forEach(b => b.classList.toggle('on', Number(b.dataset.v) === cfg.mode));
    $$('[data-m]', el).forEach(x => { x.style.display = Number(x.dataset.m) === cfg.mode ? '' : 'none'; });
    $$('#gmode button', el).forEach(b => b.classList.toggle('on', (b.dataset.v === 'auto') === (cfg.gain_db < 0)));
    $('#ghint', el).innerHTML = cfg.gain_db < 0
      ? '<span style="color:var(--warn)">The chip\'s AGC holds the level steady, so passes flatten out, and at 20 MS/s it causes black streaks. Use Fixed.</span>'
      : cfg.gain_suggest !== undefined && Math.abs(cfg.gain_suggest - cfg.gain_db) >= 4
        ? `Suggested gain from the last 20 s: <b>${cfg.gain_suggest} dB</b> (strongest signal at about −8 dBFS).` : '';
    if (S.settings.diversity && cfg.path === 1) $('#ghint', el).innerHTML += ' <span style="color:var(--warn)">Diversity is on (Settings), so B is a video antenna, not a gate antenna: use <b>Best of A/B</b>.</span>';
  };
  let saveGen = 0;  // bumped by every change made here: a refresh fetched meanwhile has the old settings
  const save = async () => { saveGen++; try { cfg = await post('/api/gate/' + slot, cfg); } finally { saveGen++; } show(); };
  for (const [id, k] of [['enter', 'enter_db'], ['exit', 'exit_db'], ['rise', 'rise_db'], ['hyst', 'hyst_db'], ['minlap', 'min_lap_s'], ['smooth', 'smooth_ms'], ['gain', 'gain_db']])
    $('#' + id, el).addEventListener('change', e => { cfg[k] = Number(e.target.value); save(); });
  const seg = (id, k) => { $('#' + id, el).onclick = e => { const b = e.target.closest('button'); if (b) { cfg[k] = Number(b.dataset.v); save(); } }; };
  seg('path', 'path'); seg('mode', 'mode');
  $('#gmode', el).onclick = e => { const b = e.target.closest('button'); if (b) { cfg.gain_db = b.dataset.v === 'auto' ? -1 : Number($('#gain', el).value) || 30; save(); } };
  $('#autogain', el).onclick = async () => { saveGen++; try { cfg = await post(`/api/gate/${slot}/autogain`); } finally { saveGen++; } show(); toast(`Gain set to ${cfg.gain_db} dB`); };
  // refresh the settings and the gain suggestion from the app (not while dragging a line or typing in a field): they
  // also change elsewhere (another screen, the phone, a restart), and nobody reloads a desktop window by hand
  const editing = () => gg?.dragging() || (el.contains(document.activeElement) && document.activeElement.matches('input'));
  every(3000, async () => {
    if (editing()) return;
    const gen = saveGen, j = await get('/api/gate/' + slot);
    if (gen === saveGen && !editing()) { cfg = j; show(); }
  }, () => alive);
  // ---- Auto-tune: the pilot flies through the gate; it sets a fixed gain from the strongest passes, the gate's
  // enter / exit from the rises seen, then checks with two more passes that every one is counted.
  const T = {step: 'idle', since: 0, round: 0, tries: 0, started: 0, c: null, msg: ''};
  const NEED = 3, CONFIRM = 2;
  const STEPS_T = [['gain', 'Gain'], ['levels', 'Gate levels'], ['confirm', 'Confirm']];
  function tuneShow() {
    const c = T.c, host = $('#tune-b', el), at = STEPS_T.findIndex(s => s[0] === T.step);
    const need = T.step === 'confirm' ? CONFIRM : NEED;
    const seen = c ? (T.step === 'confirm' ? c.passes : Math.max(c.passes, c.peaks)) : 0;
    const fin = T.step === 'done';
    const stepper = '<div class="steps">' + STEPS_T.map(([k, t], i) => '<span class="step ' + (fin || i < at ? 'done' : i === at ? 'now' : '') + '"><i>' +
      (fin || i < at ? '✓' : i + 1) + '</i>' + t + '</span>').join('') + '</div>';
    let body;
    if (T.step === 'idle') body = '<p class="hint" style="margin:0">Have the pilot fly through the start gate at race speed. Auto-tune watches ' + NEED +
      ' passes, sets the gain so the passes are strong but not overloaded, sets the gate levels just under the weakest pass, then confirms with ' +
      CONFIRM + ' more. About a minute.</p><div class="row"><div class="spacer"></div><button class="btn btn-primary" data-t="start">Start auto-tune</button></div>';
    else if (fin) body = stepper + '<div class="row"><span class="pill pill-good">Gate tuned</span><span class="faint">' + esc(T.msg) +
      '</span><div class="spacer"></div><button class="btn btn-sm btn-ghost" data-t="start">Run again</button></div>';
    else if (T.step === 'failed') body = stepper + '<div class="row"><span class="pill pill-bad">Not tuned</span></div><p class="reason">' + esc(T.msg) +
      '</p><div class="row"><div class="spacer"></div><button class="btn btn-sm btn-ghost" data-t="stop">Close</button><button class="btn btn-sm btn-primary" data-t="start">Try again</button></div>';
    else body = stepper + '<div class="row"><div class="passes">' + Math.min(seen, need) + '<small>/' + need + '</small></div><div><b>' +
      (T.step === 'confirm' ? 'Fly through the gate ' + CONFIRM + ' more times' : 'Fly through the gate ' + NEED + ' times') + '</b><div class="faint">' + esc(T.msg) +
      '</div></div><div class="spacer"></div>' + (c ? verdictPill(c.verdict) : '') + '</div><div class="row"><span class="faint">' +
      (c && c.base_db > -99 ? 'background ' + c.base_db.toFixed(0) + ' dBFS' + (c.peaks ? ' · passes peak at ' + c.peak_db.toFixed(0) : '') : '') +
      '</span><div class="spacer"></div><button class="btn btn-sm btn-ghost" data-t="stop">Stop</button></div>';
    if (host.innerHTML !== body) host.innerHTML = body;
    $('#tune', el).classList.toggle('on', !['idle', 'done', 'failed'].includes(T.step));
  }
  const tuneGo = (step, msg) => { T.step = step; T.since = 0; T.started = performance.now(); T.msg = msg || ''; T.c = null; tuneShow(); };
  async function tuneStart() {
    T.round = 0; T.tries = 0;
    if (cfg.gain_db < 0) { cfg.gain_db = 30; await save(); }  // timing needs a fixed gain
    tuneGo('gain', 'Watching the signal…');
  }
  const why = v => (VERDICT[v] || [])[2] || 'Could not work out the gate levels.';
  async function tuneTick() {
    if (['idle', 'done', 'failed'].includes(T.step)) return;
    const need = T.step === 'confirm' ? CONFIRM : NEED;
    if (!T.since) { const j0 = await get('/api/gate/' + slot + '/check?since=0'); T.since = j0.now; }
    const j = await get('/api/gate/' + slot + '/check?since=' + T.since + '&needed=' + need);
    const c = T.c = j.check;
    if ((performance.now() - T.started) > 90000 && !c.peaks)
      return tuneGo('failed', 'No passes seen in 90 s. Is the quad flying through the gate on ' + (S.state.slots[slot - 1]?.channel || 'its channel') + '? Is the gate antenna connected?');
    if (T.step === 'gain') {
      if (Math.max(c.passes, c.peaks) < NEED && !c.saturated) return tuneShow();
      const g = j.gain_suggest;
      if ((c.saturated || Math.abs(g - cfg.gain_db) > 3) && T.round < 3) {
        T.round++;
        cfg = await post('/api/gate/' + slot + '/autogain');
        show();
        return tuneGo('gain', 'Gain set to ' + cfg.gain_db + ' dB: ' + NEED + ' more passes to check it');
      }
      T.step = 'levels';  // the same passes set the gate levels: no need to fly them again
      T.msg = 'Gain ' + cfg.gain_db + ' dB is right. Working out the gate levels…';
      return tuneTick();
    }
    if (T.step === 'levels') {
      if (Math.max(c.passes, c.peaks) < NEED) return tuneShow();
      if (c.peaks && c.lowest_db - c.base_db < 8)
        return tuneGo('failed', 'The passes only rise ' + (c.lowest_db - c.base_db).toFixed(0) + ' dB over the background: too little to time reliably. Move the gate antenna closer to the gate, or check it is on input B.');
      const r = await post('/api/gate/' + slot + '/apply', {since: T.since, needed: NEED});
      if (!r.applied && c.verdict !== 'good') return tuneGo('failed', why(c.verdict));
      cfg = r.gate; show();
      return tuneGo('confirm', r.applied ? 'Gate levels set: enter ' + r.check.enter_now.toFixed(0) + ', exit ' + r.check.exit_now.toFixed(0) + ' dBFS' : 'The gate levels already fit');
    }
    if (T.step === 'confirm') {
      if (c.passes >= CONFIRM && c.verdict === 'good') return tuneGo('done', 'gain ' + cfg.gain_db + ' dB · every pass counted');
      if ((c.peaks > c.passes && c.peaks >= CONFIRM) || c.verdict === 'marginal') {
        if (++T.tries > 2) return tuneGo('failed', 'Passes keep being missed. Check the gate antenna, then try again or set the levels by hand below.');
        const r = await post('/api/gate/' + slot + '/apply', {since: T.since, needed: Math.max(1, c.peaks)});
        if (r.applied) { cfg = r.gate; show(); }
        return tuneGo('confirm', 'Some passes were missed: levels lowered, ' + CONFIRM + ' more passes');
      }
      tuneShow();
    }
  }
  $('#tune', el).onclick = e => {
    const t = e.target.closest('[data-t]')?.dataset.t;
    if (t === 'start') tuneStart();
    else if (t === 'stop') tuneGo('idle');
  };
  every(500, () => tuneTick().catch(() => {}), () => alive);
  tuneShow();
  $('#win', el).onclick = e => { const b = e.target.closest('button'); if (b) { W = Number(b.dataset.v); $$('#win button', el).forEach(x => x.classList.toggle('on', x === b)); } };

  // signal graph
  gg = gateGraph($('#lv', el), slot, {win: () => W, cfg: () => cfg, changed: show, commit: save, alive: () => alive,
                                      level: v => { $('#now', el).textContent = v.toFixed(1); }});

  // spectrum + waterfall
  let peak = null, spSeq = -1;
  const wf = $('#wf', el);
  const colour = v => {
    const st = [[4, 6, 24], [10, 60, 150], [0, 190, 220], [250, 225, 40], [255, 255, 255]];
    const x = Math.max(0, Math.min(.999, v)) * (st.length - 1), i = Math.floor(x), f = x - i;
    return st[i].map((q, k) => Math.round(q + (st[i + 1][k] - q) * f));
  };
  function drawSpectrum(j) {
    const sp = $('#sp', el), d = fit(sp), g = sp.getContext('2d'), w = sp.width, h = sp.height, n = j.db.length, lo = -110, hi = -10, padB = 20 * d;
    if (!peak || peak.length !== n) peak = j.db.slice();
    for (let i = 0; i < n; i++) peak[i] = Math.max(j.db[i], peak[i] - .3);
    const X = i => i / (n - 1) * w, Y = v => (hi - v) / (hi - lo) * (h - padB);
    g.clearRect(0, 0, w, h);
    g.font = `${11 * d}px ${cssVar('--font')}`; g.fillStyle = cssVar('--text-3'); g.strokeStyle = '#26262a';
    for (let v = lo + 20; v <= hi; v += 20) { g.beginPath(); g.moveTo(0, Y(v)); g.lineTo(w, Y(v)); g.stroke(); g.fillText(v, 4 * d, Y(v) - 3 * d); }
    const f0 = j.centre_mhz - j.fs_mhz / 2;
    for (let m = Math.ceil(f0 / 5) * 5; m <= f0 + j.fs_mhz; m += 5) { const x = (m - f0) / j.fs_mhz * w, tw = g.measureText(String(m)).width; g.fillText(m, Math.max(2 * d, Math.min(w - tw - 2 * d, x - tw / 2)), h - 5 * d); }  // centred, kept inside the edges
    const px = (j.pilot_mhz - f0) / j.fs_mhz * w;
    g.strokeStyle = cssVar('--series-enter'); g.setLineDash([4 * d, 4 * d]); g.beginPath(); g.moveTo(px, 0); g.lineTo(px, h - padB); g.stroke(); g.setLineDash([]);
    const tr = (arr, col) => { g.strokeStyle = col; g.lineWidth = d; g.beginPath(); arr.forEach((v, i) => i ? g.lineTo(X(i), Y(v)) : g.moveTo(X(i), Y(v))); g.stroke(); };
    tr(peak, '#52525b'); tr(j.db, cssVar('--series-b'));
    $('#spinfo', el).textContent = `${f0.toFixed(0)}–${(f0 + j.fs_mhz).toFixed(0)} MHz · pilot ${j.pilot_mhz.toFixed(0)} MHz`;
    if (wf.width !== n) { wf.width = n; wf.height = 150; }
    const wg = wf.getContext('2d');
    wg.drawImage(wf, 0, 0, n, wf.height - 1, 0, 1, n, wf.height - 1);
    const row = wg.createImageData(n, 1);
    for (let i = 0; i < n; i++) row.data.set([...colour((j.db[i] - lo) / (hi - lo)), 255], i * 4);
    wg.putImageData(row, 0, 0);
  }

  const stops = [
    gg.stop,
    every(100, async () => {
      const j = await get('/api/spectrum/' + slot);
      if (j.db?.length && j.seq !== spSeq) { spSeq = j.seq; drawSpectrum(j); }
    }, () => alive),
  ];
  function update() {
    tabs();
    const r = raceOf(slot);
    if (!r) return;
    $('#rstate', el).innerHTML = S.race.running ? '<span class="pill pill-good pill-live">Racing</span>' : '<span class="pill plain">Not racing</span>';
    $('#laps', el).textContent = r.laps; $('#last', el).textContent = secs(r.last_s); $('#best', el).textContent = secs(r.best_s);
    $('#laptab', el).innerHTML = [...r.lap_times.map((t, i) => `<tr><td>Lap ${i + 1}</td><td class="r">${t.toFixed(2)}</td></tr>`).reverse(),
      r.holeshot_s > 0 ? `<tr><td class="faint">Holeshot</td><td class="r faint">${r.holeshot_s.toFixed(2)}</td></tr>` : ''].join('');
  }
  const off = onState(update);
  if (S.state) update();
  get('/api/gate/' + slot).then(j => { cfg = j; show(); });
  return {unmount() { alive = false; off(); stops.forEach(s => s()); }};
};

// ---- a feed node's Timing page, view only: the race PC times the laps and tunes the gate (its gain runs this
// node's adapter), so this shows what the adapter receives and the gain it was given, for peace of mind
function nodeTiming(el, arg) {
  const slots = usedSlots();
  const slot = Number(arg) || (slots.find(s => s.node_lent) || slots[0])?.slot || 0;
  if (!slot) {
    el.innerHTML = `<div class="view-head"><h1>Timing</h1></div><div class="card empty"><b>No pilots yet</b>When the race PC flies a pilot on this node's adapters, its signal shows here.</div>`;
    return {};
  }
  el.innerHTML = `
    <div class="view-head"><h1>Timing</h1><div class="tabs" id="ptabs"></div></div>
    <div class="card"><div class="card-h"><h3>Signal strength</h3><span class="faint">what this node's adapter receives, as the race PC sees it</span><div class="spacer"></div>
      <div class="legend"><span><i style="background:var(--series-a)"></i>Path A · video</span><span><i style="background:var(--series-b)"></i>Path B · gate</span>
      <span><i style="background:var(--series-level)"></i>Timing level</span></div>
      <div class="stat" style="align-items:flex-end;margin-left:var(--s4)"><b id="now">–</b><span>dBFS now</span></div></div>
      <div class="card-b stack"><canvas class="graph" id="lv" style="height:320px"></canvas>
        <div class="row"><span class="hint" id="nt-hint"></span><div class="spacer"></div>
        <div class="seg" id="win"><button data-v="10">10 s</button><button data-v="20">20 s</button><button data-v="30" class="on">30 s</button></div></div></div></div>
    <div class="card"><div class="card-h"><h3>Set by the race PC</h3><span class="faint">view only</span></div>
      <div class="card-b"><div class="form-grid" id="nt-info"></div>
      <p class="hint">The race PC times the laps and tunes the gate. Change the gain, the gate levels or run Auto-tune on <b>its</b> Timing page:
      its gain is sent here and runs this adapter.</p></div></div>`;
  let W = 30, alive = true, gain = null;
  $('#win', el).onclick = e => { const b = e.target.closest('button'); if (b) { W = Number(b.dataset.v); $$('#win button', el).forEach(x => x.classList.toggle('on', x === b)); } };
  const gg = gateGraph($('#lv', el), slot, {win: () => W, cfg: () => null, nopass: true, alive: () => alive,
                                            level: v => { $('#now', el).textContent = v.toFixed(1); }});
  const pollGain = () => get('/api/gate/' + slot).then(j => { gain = j.gain_db; update(); }).catch(() => {});
  const stopGain = every(2000, pollGain, () => alive);
  function update() {
    setHtml($('#ptabs', el), usedSlots().map(s => `<a class="tab ${s.slot === slot ? 'on' : ''}" href="#/timing/${s.slot}">${s.slot} · ${esc(s.name)}</a>`).join(''));
    const s = (S.state?.slots || [])[slot - 1];
    if (!s) return;
    const lab = STATE_LABEL[s.state] || [s.state, ''];
    const race = !s.node_lent ? '<span class="pill plain">Not lent</span>' : s.node_streams ? '<span class="pill pill-good plain">Sending</span>' : '<span class="pill plain">Not sent</span>';
    setHtml($('#nt-info', el), `
      <label>Pilot</label><b>${esc(s.name)}</b>
      <label>Channel</label><span>${esc(s.channel || '–')}</span>
      <label>Gain</label><span>${gain === null ? '–' : gain < 0 ? 'Chip AGC' : gain + ' dB'}</span>
      <label>Adapter</label><span><span class="pill ${lab[1]}">${esc(lab[0])}</span></span>
      <label>Race PC</label><span>${race}</span>`);
    $('#nt-hint', el).textContent = s.node_lent ? '' : 'This is one of this PC\'s own pilots, not one the race PC is flying.';
  }
  const off = onState(update);
  if (S.state) update();
  return {unmount() { alive = false; off(); gg.stop(); stopGain(); }};
}

// set an element's HTML only when it changed: rewriting it on every state update eats clicks on its links
// @league-end
function setHtml(box, html) { if (box.dataset.html !== html) { box.dataset.html = html; box.innerHTML = html; } }

// @league-begin
// the Timing page's tabs: All pilots, then each pilot
function timingTabs(on) {
  const sl = usedSlots();
  return (sl.length > 1 ? `<a class="tab ${on === 'all' ? 'on' : ''}" href="#/timing/all">All pilots</a>` : '') +
    sl.map(s => `<a class="tab ${s.slot === on ? 'on' : ''}" href="#/timing/${s.slot}">${s.slot} · ${esc(s.name)}</a>`).join('');
}

// ---- Timing dashboard: every pilot's gate at once; drag each pilot's enter / exit lines, or type the levels
function timingDashboard(el) {
  el.innerHTML = `
    <div class="view-head"><h1>Gate tuning</h1><div class="tabs" id="ptabs"></div></div>
    <div class="row" style="margin-bottom:var(--s3)">
      <div class="legend"><span><i style="background:var(--series-a)"></i>A · video</span><span><i style="background:var(--series-b)"></i>B · gate</span>
        <span><i style="background:var(--series-level)"></i>Timing level</span><span><i style="background:var(--series-enter)"></i>Enter</span>
        <span><i style="background:var(--series-exit)"></i>Exit</span><span><i style="background:var(--series-pass)"></i>Pass</span></div>
      <div class="tm-right"><span class="hint">Drag a pilot's enter / exit lines, or type them. Each pilot keeps their own.</span>
      <div class="seg" id="win"><button data-v="10">10 s</button><button data-v="20">20 s</button><button data-v="30" class="on">30 s</button></div></div></div>
    <div class="dash-grid" id="dash"></div>`;
  let W = 30, alive = true, built = null;  // built: the slots the cards were made for
  const cards = new Map();  // slot -> {el, cfg, gg}
  $('#win', el).onclick = e => { const b = e.target.closest('button'); if (b) { W = Number(b.dataset.v); $$('#win button', el).forEach(x => x.classList.toggle('on', x === b)); } };
  function fill(cd) {  // the number fields from the pilot's config (not while one is being typed in)
    const cfg = cd.cfg, root = cd.el;
    if (!cfg) return;
    for (const [k, v] of [['rise_db', cfg.rise_db], ['hyst_db', cfg.hyst_db], ['enter_db', cfg.enter_db], ['exit_db', cfg.exit_db], ['min_lap_s', cfg.min_lap_s]]) {
      const i = $(`[data-g="${k}"]`, root);
      if (i && document.activeElement !== i) i.value = v;
    }
    $$('[data-gm]', root).forEach(x => { x.style.display = Number(x.dataset.gm) === cfg.mode ? '' : 'none'; });
  }
  function build() {
    const want = usedSlots();
    const sig = want.map(s => s.slot).join(',');
    if (built === sig) return;
    built = sig;
    for (const [n, cd] of cards) if (!want.some(s => s.slot === n)) { cd.alive = false; cd.gg?.stop(); cd.el.remove(); cards.delete(n); }
    for (const s of want) {
      if (cards.has(s.slot)) continue;
      const card = document.createElement('div');
      card.className = 'card dash-card';
      card.innerHTML = `<div class="card-h"><b data-k="name"></b><span class="faint" data-k="ch"></span><span data-k="pill"></span><span class="faint tm-laps" data-k="laps"></span><div class="spacer"></div>
          <div class="stat" style="align-items:flex-end"><b data-k="now">–</b><span>dBFS now</span></div></div>
        <div class="card-b stack"><canvas class="graph" style="height:300px"></canvas>
          <div class="dash-tools">
            <label class="sl-f tf-n" data-gm="1" title="A pass starts this far above the background"><span>Rise <i>dB</i></span><input class="input num" data-g="rise_db" type="number" step="0.5" min="2"></label>
            <label class="sl-f tf-n" data-gm="1" title="How far the level must fall again to end a pass"><span>Hysteresis <i>dB</i></span><input class="input num" data-g="hyst_db" type="number" step="0.5" min="1"></label>
            <label class="sl-f tf-n" data-gm="0" title="A pass starts above this"><span>Enter <i>dBFS</i></span><input class="input num" data-g="enter_db" type="number" step="0.5"></label>
            <label class="sl-f tf-n" data-gm="0" title="A pass ends below this"><span>Exit <i>dBFS</i></span><input class="input num" data-g="exit_db" type="number" step="0.5"></label>
            <label class="sl-f tf-n" title="Passes closer than this to the last one are not laps"><span>Min <i>s</i></span><input class="input num" data-g="min_lap_s" type="number" step="0.5" min="0.5"></label>
            <div class="sl-f tf-q"><span>Quad</span><div data-k="qp"></div></div>
            <div class="sl-f tf-r"><span>&nbsp;</span><div class="sl-val"><a class="btn btn-sm" href="#/timing/${s.slot}">Details</a></div></div></div></div>`;
      $('#dash', el).append(card);
      const cd = {el: card, cfg: null, gg: null, alive: true, gen: 0};  // gen: counts saves
      cards.set(s.slot, cd);
      // the pilot's quad: another one picked puts its settings in at once
      quadPicker($('[data-k=qp]', card), s.slot, {compact: true, onChange: async () => { cd.cfg = await get('/api/gate/' + s.slot); fill(cd); }});
      const save = async () => { cd.gen++; try { cd.cfg = await post('/api/gate/' + s.slot, cd.cfg); } finally { cd.gen++; } fill(cd); };
      for (const i of $$('[data-g]', card)) i.addEventListener('change', () => { if (cd.cfg) { cd.cfg[i.dataset.g] = Number(i.value); save(); } });
      cd.gg = gateGraph($('canvas', card), s.slot, {win: () => W, cfg: () => cd.cfg, changed: () => fill(cd), commit: save, compact: true, poll: 200,
                                                    alive: () => alive && cd.alive, level: v => { $('[data-k="now"]', card).textContent = v.toFixed(1); }});
      get('/api/gate/' + s.slot).then(j => { cd.cfg = j; fill(cd); });
    }
  }
  function update() {
    setHtml($('#ptabs', el), timingTabs('all'));
    build();
    for (const s of usedSlots()) {
      const cd = cards.get(s.slot);
      if (!cd) continue;
      $('[data-k="name"]', cd.el).textContent = `${s.slot} · ${s.name}`;
      $('[data-k="ch"]', cd.el).textContent = `${s.channel} ${Math.round(s.mhz)}`;
      setHtml($('[data-k="pill"]', cd.el), statePill(s));
      const r = raceOf(s.slot);
      $('[data-k="laps"]', cd.el).textContent = r && (r.laps || S.race.running) ? `${r.laps} laps · last ${secs(r.last_s)} · best ${secs(r.best_s)}` : '';
    }
  }
  const off = onState(update);
  if (S.state) update();
  // a pilot's config changed elsewhere (auto-tune on the pilot page, another device): refresh every few seconds
  const stop = every(3000, async () => {
    for (const [n, cd] of cards) {
      if (cd.gg?.dragging() || editing(cd.el)) continue;
      const gen = cd.gen, j = await get('/api/gate/' + n);
      if (gen !== cd.gen || cd.gg?.dragging() || editing(cd.el)) continue;  // saved or touched meanwhile: keep the user's values
      cd.cfg = j; fill(cd);
    }
  }, () => alive);
  return {unmount() { alive = false; off(); stop(); for (const cd of cards.values()) cd.gg?.stop(); }};
}

// ---- RotorHazard's gate: what each RotorHazard node sees (RSSI, ~10 a second), its enter / exit levels (drag
// them, or type them: they are set on RotorHazard), its crossings and passes. One card per node.
function rhTiming(el) {
  el.innerHTML = `
    <div class="view-head"><h1>Gate tuning</h1><span class="sub">RotorHazard times the laps: this is its gate.</span><div class="spacer"></div>
      <a class="btn btn-sm" href="#/timing/adapters" title="The adapters' own signal graphs (not used for laps while RotorHazard times)">Adapter signals</a></div>
    <div class="row" style="margin-bottom:var(--s3)">
      <div class="legend"><span><i style="background:var(--series-b)"></i>RSSI</span><span><i style="background:var(--series-enter)"></i>Enter</span>
        <span><i style="background:var(--series-exit)"></i>Exit</span><span><i style="background:var(--series-pass)"></i>Pass</span>
        <span><i style="background:var(--accent);opacity:.35"></i>In the gate</span></div>
      <div class="tm-right"><span class="hint" id="rh-hint"></span>
      <div class="seg" id="win"><button data-v="10">10 s</button><button data-v="20">20 s</button><button data-v="30" class="on">30 s</button></div></div></div>
    <div id="rh-warn"></div>
    <div class="dash-grid" id="dash"></div>`;
  let W = 30, alive = true, nowT = 0, lastT = 0, built = '', hold = 0;
  const N = [];  // per node: {t, v, enter, exit, cross, marks, slot, freq, crossing, card, drag}
  $('#win', el).onclick = e => { const b = e.target.closest('button'); if (b) { W = Number(b.dataset.v); $$('#win button', el).forEach(x => x.classList.toggle('on', x === b)); } };
  const slotOf = s => (S.state?.slots || [])[s - 1];
  async function setLevels(n, enter, exit) {
    hold = performance.now() + 1500;  // RotorHazard reads them back: keep ours meanwhile
    await post('/api/rh/levels', {node: n, enter, exit});
  }
  function build() {
    const sig = N.map(d => d.node + ':' + d.slot).join(',');
    if (sig === built) return;
    built = sig;
    const box = $('#dash', el);
    box.innerHTML = '';
    for (const d of N) {
      const card = document.createElement('div');
      card.className = 'card dash-card';
      card.innerHTML = `<div class="card-h"><b data-k="name"></b><span class="faint" data-k="ch"></span><span data-k="pill"></span><span class="faint tm-laps" data-k="laps"></span><div class="spacer"></div>
          <div class="stat" style="align-items:flex-end"><b data-k="now">–</b><span>RSSI now</span></div></div>
        <div class="card-b stack"><canvas class="graph" style="height:260px"></canvas>
          <div class="dash-tools">
            <label class="sl-f tf-n" title="A pass starts above this (set on RotorHazard)"><span>Enter</span><input class="input num" data-l="enter" type="number" step="1" min="0"></label>
            <label class="sl-f tf-n" title="A pass ends below this (set on RotorHazard)"><span>Exit</span><input class="input num" data-l="exit" type="number" step="1" min="0"></label>
            ${d.slot ? '<label class="sl-f tf-n" title="Passes closer than this to the last one are not laps"><span>Min <i>s</i></span><input class="input num" data-g="min_lap_s" type="number" step="0.5" min="0.5"></label>' : ''}
            ${d.slot ? '<div class="sl-f tf-q"><span>Quad</span><div data-k="qp"></div></div>' : ''}</div></div>`;
      box.append(card);
      d.card = card;
      if (d.slot) quadPicker($('[data-k=qp]', card), d.slot, {compact: true});  // these levels are kept with the pilot's quad
      d.cv = $('canvas', card);
      for (const i of $$('[data-l]', card)) i.addEventListener('change', () => {
        const v = Math.max(0, Math.round(Number(i.value)));
        if (i.dataset.l === 'enter') { d.enter = Math.max(v, d.exit ?? 0); setLevels(d.node, d.enter, -1); }
        else { d.exit = Math.min(v, d.enter ?? v); setLevels(d.node, -1, d.exit); }
      });
      const ml = $('[data-g="min_lap_s"]', card);
      if (ml && d.slot) {
        get('/api/gate/' + d.slot).then(c => { d.cfg = c; ml.value = c.min_lap_s; });
        ml.addEventListener('change', async () => { if (d.cfg) { d.cfg.min_lap_s = Number(ml.value); d.cfg = await post('/api/gate/' + d.slot, d.cfg); } });
      }
      grab(d);
    }
  }
  // drag the enter / exit lines (enter stays at or above exit)
  function grab(d) {
    const c = d.cv;
    c.style.touchAction = 'none';
    const valueAt = ev => { const r = c.getBoundingClientRect(); return d.yr[1] - (ev.clientY - r.top) / (r.height - 20) * (d.yr[1] - d.yr[0]); };
    const lineAt = ev => {
      if (d.enter == null || !d.yr) return null;
      const r = c.getBoundingClientRect(), py = v => (d.yr[1] - v) / (d.yr[1] - d.yr[0]) * (r.height - 20) + r.top;
      const tol = ev.pointerType === 'touch' ? 16 : 8, de = Math.abs(ev.clientY - py(d.enter)), dx = Math.abs(ev.clientY - py(d.exit));
      if (Math.min(de, dx) > tol) return null;
      return de <= dx ? 'enter' : 'exit';
    };
    c.addEventListener('pointerdown', ev => { const w = lineAt(ev); if (w) { d.drag = w; c.setPointerCapture(ev.pointerId); } });
    c.addEventListener('pointermove', ev => {
      if (!d.drag) { c.style.cursor = lineAt(ev) ? 'ns-resize' : ''; return; }
      const v = Math.max(0, Math.round(valueAt(ev)));
      if (d.drag === 'enter') d.enter = Math.max(v, d.exit); else d.exit = Math.min(v, d.enter);
      fill(d);
    });
    const end = () => { if (!d.drag) return; d.drag = null; setLevels(d.node, d.enter, d.exit); };
    c.addEventListener('pointerup', end); c.addEventListener('pointercancel', end);
  }
  function fill(d) {
    for (const i of $$('[data-l]', d.card)) if (document.activeElement !== i) i.value = d[i.dataset.l] ?? '';
  }
  function draw() {
    if (!alive) return;
    for (const d of N) {
      if (!d.cv || !d.cv.isConnected) continue;
      const c = d.cv, dp = fit(c), g = c.getContext('2d'), w = c.width, h = c.height, padL = 32 * dp, padB = 20 * dp;
      if (!d.drag) {  // a fixed scale while dragging
        let lo = 1e9, hi = 0;
        for (let i = 0; i < d.t.length; i++) if (d.t[i] > nowT - W) { lo = Math.min(lo, d.v[i]); hi = Math.max(hi, d.v[i]); }
        if (d.enter != null) { lo = Math.min(lo, d.exit); hi = Math.max(hi, d.enter); }
        if (lo > hi) { lo = 0; hi = 100; }
        d.yr = [Math.max(0, Math.floor((lo - 10) / 10) * 10), Math.ceil((hi + 10) / 10) * 10];
      }
      const yr = d.yr, X = t => padL + (t - (nowT - W)) / W * (w - padL), Y = v => (yr[1] - v) / (yr[1] - yr[0]) * (h - padB);
      g.clearRect(0, 0, w, h);
      g.font = `${10 * dp}px ${cssVar('--font')}`; g.fillStyle = cssVar('--text-3'); g.strokeStyle = '#26262a'; g.lineWidth = 1;
      const step = yr[1] - yr[0] > 120 ? 20 : 10;
      for (let v = Math.ceil(yr[0] / step) * step; v <= yr[1]; v += step) { g.beginPath(); g.moveTo(padL, Y(v)); g.lineTo(w, Y(v)); g.stroke(); g.fillText(v, 4 * dp, Math.max(Y(v) + 4 * dp, 10 * dp)); }
      for (let s = 0; s <= W; s += 5) { const last = s === W; g.textAlign = last ? 'right' : 'left'; g.fillText(last ? 'now' : `-${W - s}s`, last ? w - 2 * dp : X(nowT - W + s) - 10 * dp, h - 5 * dp); }
      g.textAlign = 'left';
      g.fillStyle = cssVar('--accent'); g.globalAlpha = .18;  // in the gate
      for (const [a, b] of d.cross) if (b > nowT - W) g.fillRect(X(Math.max(a, nowT - W)), 0, Math.max(2 * dp, X(b) - X(Math.max(a, nowT - W))), h - padB);
      g.globalAlpha = 1;
      g.strokeStyle = cssVar('--series-b'); g.lineWidth = 1.4 * dp; g.beginPath(); let on = false;
      for (let i = 0; i < d.t.length; i++) { if (d.t[i] < nowT - W - .2) continue; const x = X(d.t[i]), y = Y(d.v[i]); on ? g.lineTo(x, y) : g.moveTo(x, y); on = true; }
      g.stroke();
      g.setLineDash([5 * dp, 4 * dp]); g.strokeStyle = cssVar('--series-pass'); g.lineWidth = 1.5 * dp;
      for (const t of d.marks) if (t > nowT - W) { g.beginPath(); g.moveTo(X(t), 0); g.lineTo(X(t), h - padB); g.stroke(); }
      g.setLineDash([]);
      if (d.enter != null) for (const [v, col] of [[d.enter, cssVar('--series-enter')], [d.exit, cssVar('--series-exit')]]) {
        g.strokeStyle = col; g.lineWidth = 2 * dp; g.beginPath(); g.moveTo(padL, Y(v)); g.lineTo(w, Y(v)); g.stroke();
        g.fillStyle = col; g.fillText(String(v), w - 30 * dp, Y(v) - 5 * dp);
      }
    }
    requestAnimationFrame(draw);
  }
  function update() {
    const r = S.state?.rh || {};
    $('#rh-hint', el).textContent = !r.connected ? '' : 'Drag the enter and exit lines, or type them: they are set on RotorHazard.';
    setHtml($('#rh-warn', el), !r.on ? '' : !r.connected
      ? `<div class="card empty"><b>RotorHazard not connected</b>${esc(r.status || '')} · check the address in Settings → RotorHazard.</div>`
      : r.untimed ? `<p class="hint" style="color:var(--warn);margin:0 0 var(--s3)">${r.untimed} pilot${r.untimed > 1 ? 's are' : ' is'} not on a RotorHazard node and won't get laps: ${
        S.settings.rh_sync ? 'RotorHazard has fewer nodes than there are pilots.' : 'no node is on their channel (or turn on Set RotorHazard\'s frequencies in Settings).'}</p>` : '');
    for (const d of N) {
      if (!d.card) continue;
      const s = d.slot ? slotOf(d.slot) : null;
      $('[data-k="name"]', d.card).textContent = `Node ${d.node + 1}` + (s ? ` · ${s.name}` : '');
      $('[data-k="ch"]', d.card).textContent = d.freq ? `${s?.channel ? s.channel + ' ' : ''}${d.freq} MHz` : 'off';
      setHtml($('[data-k="pill"]', d.card), d.crossing ? '<span class="pill pill-good">In the gate</span>' : s ? '' : '<span class="pill plain">No pilot</span>');
      const v = d.v[d.v.length - 1];
      $('[data-k="now"]', d.card).textContent = v == null ? '–' : v;
      const rr = d.slot ? raceOf(d.slot) : null;
      $('[data-k="laps"]', d.card).textContent = rr && (rr.laps || S.race.running) ? `${rr.laps} laps · last ${secs(rr.last_s)} · best ${secs(rr.best_s)}` : '';
    }
  }
  const stop = every(200, async () => {
    const j = await get('/api/rh/levels?since=' + lastT);
    nowT = j.now;
    j.nodes.forEach((x, i) => {
      const d = N[i] || (N[i] = {node: x.node, t: [], v: []});
      d.node = x.node; d.slot = x.slot; d.freq = x.freq; d.crossing = x.crossing; d.cross = x.cross; d.marks = x.marks;
      const lastD = d.t[d.t.length - 1] ?? 0;
      for (let k = 0; k < x.t.length; k++) if (x.t[k] > lastD) { d.t.push(x.t[k]); d.v.push(x.v[k]); if (x.t[k] > lastT) lastT = x.t[k]; }
      let cut = 0; while (cut < d.t.length && d.t[cut] < nowT - 41) cut++;
      if (cut) { d.t.splice(0, cut); d.v.splice(0, cut); }
      if (!d.drag && performance.now() > hold) { d.enter = x.enter; d.exit = x.exit; }
    });
    N.length = j.nodes.length;
    build();
    for (const d of N) if (d.card) fill(d);
    update();
  }, () => alive);
  const off = onState(update);
  draw();
  return {unmount() { alive = false; stop(); off(); }};
}

// ---- Pilots: the pilot list (kept across events)
views.roster =(el, arg) => (arg ? pilotView(el, Number(arg)) : rosterList(el));
function rosterList(el) {
  el.innerHTML = `
    <div class="view-head"><h1>Pilots</h1><span class="sub">Everyone who races, kept across events. Add them to an event, and heats put them in the slots.</span>
      <div class="spacer"></div><label class="btn" title="A CSV with name, callsign, club (and optionally bands) columns">Import CSV<input type="file" accept=".csv,text/csv" id="pimport" hidden></label>
      <button class="btn" id="pexport">Export CSV</button></div>
    <div class="card"><div class="card-b"><form class="row wide" id="add">
      <label class="field" style="flex:1;min-width:160px"><span>Name</span><input class="input" name="name" placeholder="e.g. Alex Smith" maxlength="40" required></label>
      <label class="field"><span>Callsign</span><input class="input" name="callsign" placeholder="e.g. Blaze" maxlength="40"></label>
      <label class="field"><span>Club</span><input class="input" name="club" maxlength="40"></label>
      <div class="field"><span>&nbsp;</span><button class="btn btn-primary">Add pilot</button></div>
    </form></div></div>
    <div class="card"><div class="card-b flush"><table class="table">
      <thead><tr><th>Name</th><th>Callsign</th><th>Club</th><th>Video transmitter bands</th><th class="r">Races</th><th></th></tr></thead>
      <tbody id="rows"></tbody></table></div></div>
    <p class="hint">Transmitter bands: what each pilot's VTX can tune to. Heats only give a pilot a channel they can reach; leave it at "Any band" if unsure.</p>`;
  const rows = $('#rows', el);
  let alive = true;
  async function load() {
    if (!alive) return;
    if (S.state && !S.state.league_db) {
      rows.innerHTML = `<tr><td colspan="6"><div class="empty"><b>The league database is not available</b>${esc(S.state.league_error || '')}</div></td></tr>`;
      return;
    }
    if (editing(rows)) return;
    const list = await get('/api/db/pilots');
    rows.innerHTML = list.length ? list.map(p => `<tr data-id="${p.id}">
      <td><input class="input inline" data-k="name" value="${esc(p.name)}" maxlength="40"></td>
      <td><input class="input inline" data-k="callsign" value="${esc(p.callsign)}" maxlength="40" placeholder="–"></td>
      <td><input class="input inline" data-k="club" value="${esc(p.club)}" maxlength="40" placeholder="–"></td>
      <td><div data-k="bands"></div></td><td class="r faint">${p.races}</td>
      <td><div class="row tight" style="flex-wrap:nowrap"><a class="btn btn-sm" href="#/roster/${p.id}">Profile</a><button class="btn btn-sm btn-ghost" data-act="remove">Remove</button></div></td></tr>`).join('')
      : `<tr><td colspan="6"><div class="empty"><b>No pilots yet</b>Add the first one above.</div></td></tr>`;
    for (const p of list) {
      const host = $(`tr[data-id="${p.id}"] [data-k=bands]`, rows);
      multiSelect(host, {
        options: BANDS, selected: p.bands.split('').filter(Boolean), min: 0,
        summary: sel => (!sel.length || sel.length === BANDS.length ? 'Any band' : sel.join(' ')),
        onChange: sel => post(`/api/db/pilots/${p.id}`, {bands: sel.length === BANDS.length ? '' : sel.join('')}),
      });
      host.style.minWidth = '150px';
    }
  }
  $('#add', el).onsubmit = async e => {
    e.preventDefault();
    const f = e.target;
    try {
      await post('/api/db/pilots', {name: f.name.value.trim(), callsign: f.callsign.value.trim(), club: f.club.value.trim()});
      f.reset();
      f.name.focus();
      load();
    } catch (err) { toast(err.body?.error || 'Could not add the pilot'); }
  };
  $('#pexport', el).onclick = async () => {
    const list = await get('/api/db/pilots');
    download('pilots.csv', toCsv([['Name', 'Callsign', 'Club', 'VTX bands', 'Races'], ...list.map(p => [p.name, p.callsign, p.club, p.bands, p.races])]));
  };
  $('#pimport', el).onchange = async e => {
    const f = e.target.files[0];
    e.target.value = '';
    if (!f) return;
    const rows = parseCsv(await f.text());
    if (!rows.length) return toast('That file has no rows');
    // a header row names the columns; without one: name, callsign, club, bands
    const head = rows[0].map(h => h.trim().toLowerCase());
    const has = head.includes('name');
    const col = k => (has ? head.findIndex(h => h === k || h.startsWith(k)) : ['name', 'callsign', 'club', 'vtx'].indexOf(k));
    const ci = {name: col('name'), callsign: col('callsign'), club: col('club'), bands: has ? head.findIndex(h => h.includes('band')) : 3};
    const known = new Set((await get('/api/db/pilots')).map(p => p.name.trim().toLowerCase()));
    let added = 0, skipped = 0;
    for (const r of rows.slice(has ? 1 : 0)) {
      const v = k => (ci[k] >= 0 ? (r[ci[k]] || '').trim() : '');
      const name = v('name');
      if (!name || known.has(name.toLowerCase())) { skipped++; continue; }
      const bands = v('bands').toUpperCase().replace(/[^ABEFRL]/g, '');
      await post('/api/db/pilots', {name, callsign: v('callsign'), club: v('club'), bands});
      known.add(name.toLowerCase());
      added++;
    }
    toast(`${added} pilot${added === 1 ? '' : 's'} added${skipped ? `, ${skipped} skipped (already listed or no name)` : ''}`);
    load();
  };
  rows.addEventListener('change', e => {
    const k = e.target.dataset.k, tr = e.target.closest('tr[data-id]');
    if (!tr || !['name', 'callsign', 'club'].includes(k)) return;
    post(`/api/db/pilots/${tr.dataset.id}`, {[k]: e.target.value.trim()}).catch(() => toast('Not saved: a pilot needs a name'));
  });
  rows.addEventListener('click', e => {
    const tr = e.target.closest('tr[data-id]');
    if (tr && e.target.closest('[data-act=remove]') && confirm('Remove this pilot from the list? Their past results are kept.'))
      post(`/api/db/pilots/${tr.dataset.id}/remove`).then(load);
  });
  const off = onLeague(() => load().catch(() => {}));
  load().catch(() => {});
  return {unmount() { alive = false; off(); }};
}

// ---- one pilot: details, totals, events and every result
function pilotView(el, id) {
  let alive = true, P = null, leagueData = [], evFilter = '', lgTab = 0;
  el.innerHTML = `<div class="hero"><a class="btn btn-sm btn-ghost" href="#/roster">← Pilots</a><div class="hero-badge" id="pbadge"></div>
      <div><h1 id="pname"></h1><span class="sub" id="psub"></span></div>
      <div class="spacer"></div><button class="btn" id="pcsv">Export CSV</button></div>
    <div class="stat-row" id="ptot"></div>
    <div class="card"><div class="card-h"><h3>League points</h3><div class="spacer"></div><span class="faint" id="plsub"></span></div><div class="card-b" id="pleagues"></div></div>
    <div class="grid-2">
      <div class="card"><div class="card-h"><h3>Events</h3><div class="spacer"></div><span class="faint" id="pevsub"></span></div><div class="card-b flush" id="pev"></div></div>
      <div class="card"><div class="card-h"><h3>Recent form</h3><div class="spacer"></div><span class="faint">last 12 races, newest right</span></div><div class="card-b stack" id="pform"></div></div>
    </div>
    <div class="card"><div class="card-h"><h3>Race history</h3><div class="spacer"></div><select class="select" id="pfilter"></select></div><div class="card-b flush" id="pres"></div></div>`;
  const heatName = r => r.bracket_label || (r.kind ? `${r.kind === 'main' ? 'Main' : r.kind === 'practice' ? 'Practice' : r.kind === 'round' ? 'Round' : 'Qualifying'} ${r.round} · Heat ${r.number}` : 'Quick race');
  const nth = n => n + (n % 100 >= 11 && n % 100 <= 13 ? 'th' : ['th', 'st', 'nd', 'rd'][n % 10] || 'th');
  const stat = (v, l, s = '') => `<div class="card"><div class="card-b stat"><b>${v}</b><span>${l}</span>${s ? `<small>${s}</small>` : ''}</div></div>`;

  function renderLeagues() {
    const box = $('#pleagues', el);
    if (!leagueData.length) {
      box.innerHTML = `<div class="empty" style="padding:var(--s3)">Not in a league yet. Events that count toward a league add points here.</div>`;
      $('#plsub', el).textContent = '';
      return;
    }
    lgTab = Math.min(lgTab, leagueData.length - 1);
    const L = leagueData[lgTab], me = L.standings.find(s => s.pilot_id === id);
    $('#plsub', el).textContent = `${leagueData.length} league${leagueData.length === 1 ? '' : 's'}`;
    box.innerHTML = (leagueData.length > 1 ? `<div class="tabs">${leagueData.map((l, i) => `<button data-lg="${i}" class="${i === lgTab ? 'on' : ''}">${esc(l.league.name)}${l.league.season ? ' · ' + esc(l.league.season) : ''}</button>`).join('')}</div>` : '') +
      `<div class="row wide" style="margin-bottom:var(--s3)"><div class="stat"><b>${me ? nth(me.position) : '–'}</b><span>of ${L.standings.length} in <a href="#/leagues/${L.league.id}">${esc(L.league.name)}</a></span></div>
        <div class="stat"><b>${me?.points ?? 0}</b><span>points</span></div>
        <div class="stat"><b>${me ? (L.standings[0].points - me.points) || '–' : '–'}</b><span>${me?.position === 1 ? 'leading' : 'behind the leader'}</span></div>
        <div class="stat"><b>${me?.wins ?? 0}</b><span>wins</span></div><div class="stat"><b>${me?.bonuses ?? 0}</b><span>fastest-lap bonuses</span></div></div>
      <div id="pchart"></div><p class="hint">Points after each ${L.league.basis === 'heat' ? 'heat' : 'event'}. This pilot is highlighted; click any line or name to compare.</p>`;
    pointsChart($('#pchart', box), {units: L.units, series: L.standings.map(s => ({id: s.pilot_id, name: s.name, per_unit: s.per_unit})), focus: id, height: 240,
      empty: 'No points yet in this league'});
  }

  function render() {
    const p = P.pilot, t = P.totals, R = P.results;
    $('#pbadge', el).textContent = (p.callsign || p.name).replace(/[^\p{L}\p{N}]/gu, '').slice(0, 2).toUpperCase() || '?';
    $('#pname', el).textContent = p.name;
    $('#psub', el).textContent = [p.callsign, p.club, p.bands ? `VTX ${p.bands.split('').join(' ')}` : '', p.channel ? `usually ${p.channel}` : '', p.created ? `since ${p.created.slice(0, 10)}` : ''].filter(Boolean).join(' · ');
    const raced = R.filter(r => r.status === 'ok').length;
    $('#ptot', el).innerHTML = stat(t.races || 0, 'races') + stat(t.wins || 0, 'wins', raced ? `${Math.round(100 * (t.wins || 0) / raced)}% of races` : '') +
      stat(t.podiums || 0, 'podiums') + stat(P.events.length, 'events', P.events.filter(e => e.place === 1 && e.final).length ? `${P.events.filter(e => e.place === 1 && e.final).length} won` : '') +
      stat(secs(t.best_s || 0), 'best lap') + stat(secs(t.best3_s || 0), 'best 3 laps') + stat(t.laps || 0, 'laps flown');
    // events: place plus this pilot's numbers there
    const byEv = {};
    for (const r of R) if (r.event_id) {
      const e = byEv[r.event_id] ||= {races: 0, wins: 0, best: 0};
      e.races++;
      if (r.status === 'ok' && r.position === 1) e.wins++;
      if (r.best_s > 0 && (!e.best || r.best_s < e.best)) e.best = r.best_s;
    }
    $('#pevsub', el).textContent = `${P.events.length} entered`;
    $('#pev', el).innerHTML = P.events.length ? `<table class="table"><thead><tr><th>Event</th><th class="r">Place</th><th class="r">Races</th><th class="r">Wins</th><th class="r">Best lap</th></tr></thead><tbody>${P.events.map(e => {
        const s = byEv[e.event_id] || {};
        return `<tr><td><a href="#/events/${e.event_id}"><b>${esc(e.name)}</b></a><div class="faint" style="font-size:var(--fs-xs)">${esc(e.date)}</div></td>
        <td class="r">${e.place ? `${e.place <= 3 && e.final ? `<span class="pill plain" style="background:var(--p${e.place});color:#111">${nth(e.place)}</span>` : `<b>${nth(e.place)}</b>`}<span class="faint"> of ${e.of}</span>${e.final ? '' : ' <span class="faint" title="from qualifying; the bracket is not decided yet">(qual.)</span>'}` : '<span class="faint">–</span>'}</td>
        <td class="r">${s.races || 0}</td><td class="r">${s.wins || 0}</td><td class="r mono">${secs(s.best || 0)}</td></tr>`;
      }).join('')}</tbody></table>`
      : `<div class="empty" style="padding:var(--s4)">Not entered in an event yet.</div>`;
    // recent form: positions of the last 12 races, and the best lap per race as a small trend
    const last = R.slice(0, 12).reverse();
    const laps = R.filter(r => r.best_s > 0).slice(0, 20).reverse();
    let spark = '';
    if (laps.length > 1) {
      const lo = Math.min(...laps.map(r => r.best_s)), hi = Math.max(...laps.map(r => r.best_s)), W = 300, Hh = 60;
      const X = i => 4 + i * (W - 8) / (laps.length - 1), Y = v => hi === lo ? Hh / 2 : 6 + (v - lo) / (hi - lo) * (Hh - 12);
      spark = `<div><div class="faint" style="font-size:var(--fs-xs);margin-bottom:4px">Best lap, last ${laps.length} races (lower is faster): ${secs(laps[laps.length - 1].best_s)} latest · ${secs(lo)} best</div>
        <svg viewBox="0 0 ${W} ${Hh}" style="width:100%;height:${Hh}px" preserveAspectRatio="none"><path d="${laps.map((r, i) => `${i ? 'L' : 'M'}${X(i).toFixed(1)} ${Y(r.best_s).toFixed(1)}`).join('')}" fill="none" stroke="var(--accent)" stroke-width="2" vector-effect="non-scaling-stroke"/>
        ${laps.map((r, i) => `<circle cx="${X(i)}" cy="${Y(r.best_s)}" r="3" fill="${r.best_s === lo ? 'var(--accent)' : 'var(--surface-3)'}" stroke="var(--accent)" vector-effect="non-scaling-stroke"><title>${esc(r.event || 'Quick race')} · ${esc(heatName(r))}: ${secs(r.best_s)}</title></circle>`).join('')}</svg></div>`;
    }
    $('#pform', el).innerHTML = last.length ? `<div class="form-strip">${last.map(r => `<i class="${r.status === 'ok' && r.position === 1 ? 'w' : r.status === 'ok' && r.position <= 3 ? 'p' : ''}" title="${esc(r.event || 'Quick race')} · ${esc(heatName(r))}">${r.status !== 'ok' ? esc(r.status.slice(0, 3).toUpperCase()) : r.position}</i>`).join('')}</div>${spark}`
      : `<div class="empty" style="padding:var(--s3)">No races yet.</div>`;
    // the full race history, filterable by event
    const evs = [...new Map(R.filter(r => r.event_id).map(r => [r.event_id, r.event])).entries()];
    const f = $('#pfilter', el);
    f.innerHTML = `<option value="">All races (${R.length})</option>${evs.map(([i, n]) => `<option value="${i}">${esc(n)}</option>`).join('')}<option value="quick">Quick races</option>`;
    f.value = evFilter;
    const rows = R.filter(r => !evFilter || (evFilter === 'quick' ? !r.event_id : String(r.event_id) === evFilter));
    $('#pres', el).innerHTML = rows.length ? `<table class="table"><thead><tr><th>Date</th><th>Event</th><th>Heat</th><th class="r">Pos</th><th class="r">Laps</th>
        <th class="r">Best</th><th class="r">Best 3</th><th class="r">Total</th></tr></thead><tbody>${rows.map(r => `<tr>
        <td class="faint" style="font-size:var(--fs-xs);white-space:nowrap">${esc((r.confirmed || '').slice(0, 16))}</td>
        <td>${r.event_id ? `<a href="#/events/${r.event_id}">${esc(r.event)}</a>` : '<span class="faint">Quick race</span>'}</td>
        <td class="faint">${esc(heatName(r))}</td>
        <td class="r"><b>${r.status !== 'ok' ? r.status.toUpperCase() : r.position}</b><span class="faint">/${r.pilots}</span></td>
        <td class="r">${r.laps}</td><td class="r mono">${secs(r.best_s)}</td><td class="r mono">${secs(r.best3_s)}</td><td class="r mono">${secs(r.total_s)}</td></tr>`).join('')}</tbody></table>`
      : `<div class="empty"><b>No results yet</b>Confirmed races show up here.</div>`;
    renderLeagues();
  }
  async function load() {
    if (!alive) return;
    P = await get(`/api/db/pilots/${id}`);
    const ls = await get('/api/leagues').catch(() => []);
    leagueData = (await Promise.all(ls.map(l => get(`/api/leagues/${l.id}`).catch(() => null))))
      .filter(L => L && L.standings.some(s => s.pilot_id === id));
    render();
  }
  $('#pfilter', el).onchange = e => { evFilter = e.target.value; render(); };
  el.addEventListener('click', e => { const b = e.target.closest('[data-lg]'); if (b) { lgTab = Number(b.dataset.lg); renderLeagues(); } });
  $('#pcsv', el).onclick = () => {
    if (!P) return;
    download(`${fileName(P.pilot.name)} results.csv`, toCsv([
      ['Date', 'Event', 'Heat', 'Position', 'Pilots', 'Laps', 'Best lap', 'Best 3 laps', 'Total', 'Status'],
      ...P.results.map(r => [(r.confirmed || '').slice(0, 10), r.event || '', heatName(r), r.position, r.pilots, r.laps,
        r.best_s > 0 ? r.best_s.toFixed(3) : '', r.best3_s > 0 ? r.best3_s.toFixed(3) : '', r.total_s > 0 ? r.total_s.toFixed(3) : '', r.status])]));
  };
  const off = onLeague(() => load().catch(() => {}));
  load().catch(() => { el.innerHTML = '<div class="card empty"><b>Pilot not found</b><a href="#/roster">Back to pilots</a></div>'; });
  return {unmount() { alive = false; off(); }};
}

// ---- event and league exports
function eventOrder(ev) {  // the final order: bracket places once decided, then qualifying (round robin: points)
  if (ev.event.format === 'round_robin') return ev.rr.map(p => ({...p, from: `${p.points} points`}));
  const out = [], seen = new Set();
  const rk = Object.fromEntries(ev.ranking.map(p => [p.pilot_id, p]));
  if (ev.bracket_complete) for (const p of ev.places) { out.push({...rk[p.pilot_id], ...p, from: 'bracket'}); seen.add(p.pilot_id); }
  for (const p of ev.ranking.filter(x => x.races)) if (!seen.has(p.pilot_id)) out.push({...p, from: 'qualifying'});
  return out;
}
const heatTitle = h => h.heat.bracket_label || `${h.heat.kind === 'main' ? 'Main' : h.heat.kind === 'practice' ? 'Practice' : 'Qualifying'} ${h.heat.round} · Heat ${h.heat.number}`;
const t3 = v => (v > 0 ? v.toFixed(3) : '');
function eventCsv(ev) {
  const order = eventOrder(ev);
  const rows = [[ev.event.name, ev.event.date], [], ['Final order'], ['Place', 'Pilot', 'Callsign', 'Best 3 laps', 'Best lap', 'Decided by'],
    ...order.map((p, i) => [i + 1, p.name, p.callsign || '', t3(p.best3_s), t3(p.best_s), p.from]),
    [], ['Heat results'], ['Heat', 'Position', 'Pilot', 'Channel', 'Laps', 'Best lap', 'Best 3 laps', 'Total', 'Penalty', 'Status']];
  for (const h of ev.heats) for (const r of h.result)
    rows.push([heatTitle(h), r.position, r.name, r.channel, r.laps, t3(r.best_s), t3(r.best3_s), t3(r.total_s), r.penalty_s || '', r.status]);
  download(`${fileName(ev.event.name)} ${ev.event.date}.csv`, toCsv(rows));
}
function eventReport(ev) {
  const order = eventOrder(ev), e = ev.event;
  const tbl = (head, rows) => `<table><thead><tr>${head.map(h => `<th${h[1] ? ' class="r"' : ''}>${esc(h[0])}</th>`).join('')}</tr></thead>
    <tbody>${rows.map(r => `<tr>${r.map((c, i) => `<td${head[i][1] ? ' class="r"' : ''}>${c}</td>`).join('')}</tr>`).join('')}</tbody></table>`;
  let html = `<h1>${esc(e.name)}</h1><div class="sub">${esc(e.date)}${ev.league ? ` · ${esc(ev.league.name)}` : ''} · qualifying: ${esc(MODES[e.qual_mode] || e.qual_mode)}
    · mains: first to ${e.main_laps} laps</div>`;
  html += `<h2>${ev.bracket_complete ? 'Final order' : 'Standings (qualifying)'}</h2>` +
    tbl([['Place'], ['Pilot'], ['Best 3 laps', 1], ['Best lap', 1]], order.map((p, i) => [i + 1, `<b>${esc(p.name)}</b>${p.callsign ? ` ${esc(p.callsign)}` : ''}`, secs(p.best3_s || 0), secs(p.best_s || 0)]));
  for (const h of ev.heats.filter(x => x.result.length))
    html += `<h2>${esc(heatTitle(h))}</h2>` + tbl([['Pos'], ['Pilot'], ['Channel'], ['Laps', 1], ['Best', 1], ['Best 3', 1], ['Total', 1]],
      h.result.map(r => [r.status !== 'ok' ? r.status.toUpperCase() : r.position, esc(r.name), esc(r.channel), r.laps, secs(r.best_s), secs(r.best3_s), secs(r.total_s)]));
  printReport(`${e.name} · ${e.date}`, html);
}
function leagueCsv(L) {
  const byEvent = L.league.basis === 'event';
  download(`${fileName(L.league.name)}${L.league.season ? ' ' + fileName(L.league.season) : ''} standings.csv`, toCsv([
    ['Position', 'Pilot', 'Callsign', ...(byEvent ? L.units : []), 'Wins', 'Podiums', 'Fastest-lap bonuses', 'Best lap', 'Points'],
    ...L.standings.map(p => [p.position, p.name, p.callsign, ...(byEvent ? p.per_unit : []), p.wins, p.podiums, p.bonuses, t3(p.best_s), p.points])]));
}
function leagueReport(L) {
  const l = L.league, byEvent = l.basis === 'event' && L.units.length <= 10;
  const html = `<h1>${esc(l.name)}</h1><div class="sub">${esc(l.season || '')}${l.season ? ' · ' : ''}points ${esc(l.points)}${l.fastest_bonus ? ` · +${l.fastest_bonus} fastest lap` : ''}
      · ${L.events.length} event${L.events.length === 1 ? '' : 's'}</div>
    <table><thead><tr><th>Pos</th><th>Pilot</th>${byEvent ? L.units.map(u => `<th class="r">${esc(u)}</th>`).join('') : ''}
      <th class="r">Wins</th><th class="r">Podiums</th><th class="r">Best lap</th><th class="r">Points</th></tr></thead><tbody>
    ${L.standings.map(p => `<tr><td>${p.position}</td><td><b>${esc(p.name)}</b>${p.callsign ? ` ${esc(p.callsign)}` : ''}</td>
      ${byEvent ? p.per_unit.map(v => `<td class="r">${v || '–'}</td>`).join('') : ''}<td class="r">${p.wins}</td><td class="r">${p.podiums}</td>
      <td class="r">${secs(p.best_s)}</td><td class="r"><b>${p.points}</b></td></tr>`).join('')}</tbody></table>
    <h2>Events</h2><table><tbody>${L.events.map(e => `<tr><td>${esc(e.name)}</td><td>${esc(e.date)}</td><td class="r">${e.heats_done} / ${e.heats} heats</td></tr>`).join('')}</tbody></table>`;
  printReport(`${l.name}${l.season ? ' · ' + l.season : ''}`, html);
}

// ---- Events: race days (list, and one event: format, entrants, heats, results)
views.events = (el, arg) => (arg ? eventView(el, Number(arg)) : eventList(el));

// Delete an event (asks first; says why when it can't)
async function deleteEvent(e, after) {
  const what = e.name ? `"${esc(e.name)}"` : 'this event';
  const raced = e.heats_done ?? null;
  if (!await ask({title: 'Delete this event?', text: `${what}, its heats${raced ? ` and the results of ${raced} raced heat${raced === 1 ? '' : 's'}` : ' and their results'} will be deleted. League tables no longer count it. This cannot be undone (backups in Settings keep older copies).`,
                  ok: 'Delete event', danger: true})) return;
  try {
    await post(`/api/events/${e.id}/remove`);
    toast('Event deleted');
    after?.();
  } catch (err) { toast(err.body?.error || 'Could not delete the event'); }
}

function eventList(el) {
  el.innerHTML = `
    <div class="view-head"><h1>Events</h1><span class="sub">A race day: who is entered, the heats, and their results.</span></div>
    <div class="card"><div class="card-b"><form class="row wide" id="add">
      <label class="field" style="flex:1;min-width:200px"><span>Event name</span><input class="input" name="name" placeholder="e.g. Club night, March" maxlength="40" required></label>
      <label class="field"><span>Date</span><input class="input" name="date" type="date"></label>
      <label class="field"><span>Type</span><select class="select" name="format"><option value="standard">Qualifying + bracket</option><option value="round_robin">Round robin (points)</option><option value="duel">1v1 duels</option></select></label>
      <label class="field"><span>Pilots per heat</span><select class="select" name="heat_size">${[2, 3, 4, 5, 6, 7, 8].map(n => `<option ${n === 4 ? 'selected' : ''}>${n}</option>`).join('')}</select></label>
      <div class="field"><span>&nbsp;</span><button class="btn btn-primary">Create event</button></div>
    </form></div></div>
    <div class="card"><div class="card-b flush"><table class="table">
      <thead><tr><th>Event</th><th>Date</th><th class="r">Pilots</th><th class="r">Heats</th><th class="r">Per heat</th><th></th></tr></thead>
      <tbody id="rows"></tbody></table></div></div>`;
  const f = $('#add', el);
  f.date.value = new Date().toISOString().slice(0, 10);
  const rows = $('#rows', el);
  async function load() {
    if (S.state && !S.state.league_db) {
      rows.innerHTML = `<tr><td colspan="6"><div class="empty"><b>The league database is not available</b>${esc(S.state.league_error || '')}</div></td></tr>`;
      return;
    }
    list = await get('/api/events');
    rows.innerHTML = list.length ? list.map(e => `<tr data-id="${e.id}" style="cursor:pointer">
      <td><b>${esc(e.name)}</b></td><td class="faint">${esc(e.date)}</td><td class="r">${e.entrants}</td>
      <td class="r">${e.heats_done}<span class="faint"> / ${e.heats}</span></td><td class="r">${e.heat_size}</td>
      <td class="r"><div class="row tight" style="justify-content:flex-end;flex-wrap:nowrap"><a class="btn btn-sm" href="#/events/${e.id}">Open</a><button class="btn btn-sm btn-ghost" data-del="${e.id}" title="Delete this event">Delete</button></div></td></tr>`).join('')
      : `<tr><td colspan="6"><div class="empty"><b>No events yet</b>Create one above, then add pilots and generate heats.</div></td></tr>`;
  }
  let list = [];
  rows.addEventListener('click', e => {
    const d = e.target.closest('[data-del]');
    if (d) return deleteEvent(list.find(x => String(x.id) === d.dataset.del) || {id: d.dataset.del}, () => load());
    const tr = e.target.closest('tr[data-id]');
    if (tr) location.hash = `#/events/${tr.dataset.id}`;
  });
  f.onsubmit = async e => {
    e.preventDefault();
    try {
      const j = await post('/api/events', {name: f.name.value.trim(), date: f.date.value, heat_size: Number(f.heat_size.value), format: f.format.value});
      location.hash = `#/events/${j.id}`;
    } catch (err) { toast(err.body?.error || 'Could not create the event'); }
  };
  const off = onLeague(() => load().catch(() => {}));
  load().catch(() => {});
  return {unmount: off};
}

function eventView(el, id) {
  let ev = null, roster = [], leagues = [], alive = true;
  const boardUrl = `${location.origin}/overlay/board?event=${id}`;
  const st = {pending: ['Not run', ''], done: ['Done', 'pill-good']};
  // race control: the day's stages across the top; on the left what is loaded now and what flies next; on the
  // right the stage's own panel (setup, the qualifying heats and ranking, the bracket, the results)
  el.innerHTML = `<div class="view-head"><a class="btn btn-sm btn-ghost" href="#/events">← Events</a><h1 id="ename"></h1><span class="sub" id="edate"></span>
      <div class="spacer"></div><button class="btn" id="ecsv">Export CSV</button><button class="btn" id="eprint">Print report</button>
      <button class="btn btn-ghost" id="eremove">Delete event</button></div>
    <div class="stages" id="stages"></div>
    <div class="rctl">
      <div class="rctl-side"><div class="card rctl-now" id="now"></div><div class="card" id="upnext"></div></div>
      <div class="rctl-main">
        <section data-panel="setup"><div class="grid-2">
          <div class="card"><div class="card-h"><h3>Format</h3></div><div class="card-b stack" id="fmt"></div></div>
          <div class="card"><div class="card-h"><h3>Pilots in this event</h3><div class="spacer"></div><span class="faint" id="ecount"></span></div><div class="card-b stack" id="entrants"></div></div>
        </div></section>
        <section data-panel="qual"><div class="grid-2 rctl-qual"><div id="heats"></div><div>
          <div class="card"><div class="card-h"><h3 id="rktitle">Qualifying ranking</h3><div class="spacer"></div>
            <button class="btn btn-sm btn-ghost" id="cpboard" title="${esc(boardUrl)}">Copy overlay URL</button></div><div class="card-b flush" id="ranking"></div></div>
          <div class="card" id="practice-card"><div class="card-h"><h3>Practice</h3><span class="faint">fastest laps</span></div><div class="card-b flush" id="practice"></div></div>
        </div></div></section>
        <section data-panel="bracket"><div id="bracket"></div></section>
        <section data-panel="results"><div class="card"><div class="card-h"><h3 id="restitle">Final order</h3><div class="spacer"></div><span class="faint" id="resnote"></span></div>
          <div class="card-b flush" id="results"></div></div></section>
      </div></div>`;
  $('#cpboard', el).onclick = () => copy(boardUrl).then(() => toast('Overlay URL copied: OBS Browser source, 1920 × 1080'));

  // ---- stages: Pilots → Qualifying (round robin: Rounds) → Bracket → Results
  let tabSel = null, lastStage = null;
  function stageInfo() {
    const rr = ev.event.format === 'round_robin', duel = ev.event.format === 'duel' || ev.event.heat_size < 4;
    const qh = ev.heats.filter(h => h.heat.kind === (rr ? 'round' : 'qualifying')), bh = ev.heats.filter(h => h.heat.places);
    const qdone = qh.filter(h => h.heat.status === 'done').length, bdone = bh.filter(h => h.heat.status === 'done').length;
    const list = [
      {k: 'setup', t: 'Pilots', sub: `${ev.entrants.length} entered`, done: ev.entrants.length >= 2},
      {k: 'qual', t: rr ? 'Rounds' : 'Qualifying', sub: qh.length ? `${qdone} / ${qh.length} heats` : 'not made yet', done: qh.length > 0 && qdone === qh.length},
      ...(rr ? [] : [{k: 'bracket', t: duel ? 'Duels' : 'Bracket', sub: bh.length ? `${bdone} / ${bh.length} heats` : 'not made yet', done: !!ev.bracket_complete}]),
      {k: 'results', t: 'Results', sub: ev.bracket_complete ? 'decided' : rr ? 'points so far' : 'so far', done: !!ev.bracket_complete}];
    const cur = list.find(s => !s.done && s.k !== 'results')?.k || 'results';
    // entering pilots doesn't move the page on by itself: Pilots stays open until the first round is made
    const auto = cur === 'qual' && !qh.length ? 'setup' : cur;
    return {list, cur, rr, auto};
  }
  function renderStages() {
    const {list, cur, auto} = stageInfo();
    if (auto !== lastStage) { lastStage = auto; tabSel = null; }  // the day moved on: follow it
    const show = tabSel || auto;
    $('#stages', el).innerHTML = list.map((s, i) => `${i ? '<span class="stage-arrow">›</span>' : ''}<button class="stage${s.done ? ' done' : ''}${s.k === cur ? ' cur' : ''}${s.k === show ? ' on' : ''}" data-stage="${s.k}">
      <i>${s.done ? '✓' : i + 1}</i><span><b>${s.t}</b><small>${esc(s.sub)}</small></span></button>`).join('');
    $$('[data-panel]', el).forEach(p => p.classList.toggle('hidden', p.dataset.panel !== show));
  }
  $('#stages', el).addEventListener('click', e => {
    const b = e.target.closest('[data-stage]');
    if (!b) return;
    tabSel = b.dataset.stage;
    renderStages();
  });

  // ---- now: the loaded heat of this event, live; up next: what flies after it
  const PHASE = {video: 'Checks', gate: 'Checks', review: 'Checks', staging: 'Staging', countdown: 'Racing', racing: 'Racing', results: 'Review'};
  const nextHeats = () => {
    const kind = {qual: stageInfo().rr ? 'round' : 'qualifying', bracket: 'main'}[stageInfo().cur];
    return ev.heats.filter(h => h.pilots.length && h.heat.status !== 'done' && h.heat.id !== ev.loaded_heat)
      .sort((a, b) => (a.heat.kind !== kind) - (b.heat.kind !== kind));  // the stage's own heats first, else in flying order
  };
  let nowSig = '';
  function renderNow() {
    if (!ev) return;
    const hd = S.state?.heat, mine = hd && hd.event_id === id, ph = S.flow?.phase || 'idle';
    const h = mine && ev.heats.find(x => x.heat.id === hd.id);
    const live = h && ['racing', 'countdown', 'results'].includes(ph) ? (S.race?.pilots || []).filter(p => p.in) : null;
    const sig = JSON.stringify([mine && hd.id, ph, h && [h.heat.status, h.races, h.pilots.map(p => p.pilot_id + p.channel)], live && live.map(p => [p.name, p.position, p.laps, p.status])]);
    if (sig === nowSig) return;
    nowSig = sig;
    const host = $('#now', el);
    if (!h) {
      const nx = nextHeats()[0];
      host.innerHTML = `<div class="card-h"><span class="faint">Now</span></div><div class="card-b">
        <p class="hint" style="margin:0 0 var(--s3)">${mine ? 'The loaded heat is no longer in this event.' : hd ? `Loaded: ${esc(hd.label)} (${esc(hd.event)}).` : 'No heat is loaded.'}</p>
        ${nx ? `<button class="btn btn-primary" data-act="load" data-heat="${nx.heat.id}">Load ${esc(heatTitle(nx))}</button>` : ''}</div>`;
      return;
    }
    const done = h.heat.status === 'done', idle = ph === 'idle' || ph === 'finished';
    const pill = !idle ? `<span class="pill ${ph === 'results' ? 'pill-warn' : 'pill-good pill-live'} plain">${PHASE[ph] || ph}</span>`
      : done ? '<span class="pill pill-good plain">Done</span>' : `<span class="pill pill-accent plain">${h.heat.ace && h.races ? `Race ${h.races + 1}` : 'Ready'}</span>`;
    const rows = live ? [...live].sort((a, b) => (a.position || 99) - (b.position || 99)).map(p => `<div class="now-row"><span class="now-pos">${p.status !== 'ok' ? p.status.toUpperCase() : p.position || ''}</span>
        <b>${esc(p.name)}</b><span class="mono faint">${p.laps} lap${p.laps === 1 ? '' : 's'}</span></div>`).join('')
      : h.pilots.map(p => `<div class="now-row"><span class="now-pos">${p.slot}</span><b>${esc(p.name)}</b><span class="faint">${esc(p.channel)}</span></div>`).join('');
    const btn = ph === 'results' ? '<a class="btn btn-lg btn-primary" href="#/race">Review and confirm</a>'
      : !idle ? '<a class="btn btn-lg btn-primary" href="#/race">Open race view</a>'
      : done ? '<button class="btn btn-lg" data-act="start">Race it again</button>'
      : '<button class="btn btn-lg btn-good" data-act="start">Start race</button>';
    host.innerHTML = `<div class="card-h"><span class="faint">Now</span><b>${esc(heatTitle(h))}</b><div class="spacer"></div>${pill}</div>
      <div class="card-b"><div class="now-rows">${rows}</div><div class="row" style="margin-top:var(--s3)">${btn}</div></div>`;
  }
  function renderUpNext() {
    const {cur, rr} = stageInfo(), list = nextHeats(), busy = S.flow && !['idle', 'finished'].includes(S.flow.phase);
    const waiting = ev.heats.filter(h => h.heat.places && !h.pilots.length && h.heat.status !== 'done');
    const qn = ev.event.qual_rounds || 3;
    let act = '';
    if (cur === 'setup') act = `<p class="hint">Enter the pilots (at least 2), set the format, then make the ${rr ? 'rounds' : 'qualifying rounds'}.</p>`;
    if ((cur === 'qual' || cur === 'setup') && !ev.heats.some(h => h.heat.kind === (rr ? 'round' : 'qualifying')) && ev.entrants.length >= 2)
      act = `<button class="btn btn-primary" data-act="gen" data-kind="${rr ? 'round' : 'qualifying'}" data-rounds="${qn}">Make ${qn} ${rr ? 'round' : 'qualifying round'}${qn === 1 ? '' : 's'}</button>
        <p class="hint">${ev.entrants.length} pilots in heats of up to ${ev.event.heat_size}, opponents mixed from round to round. Change the number in Pilots → Format.</p>`;
    if (cur === 'bracket' && !ev.heats.some(h => h.heat.places))
      act = `<button class="btn btn-primary" data-stage-go="bracket">Make the bracket</button><p class="hint">Qualifying is done: the ranking seeds it.</p>`;
    if (cur === 'results') act = `<p class="hint">${rr ? '' : 'The bracket is decided. '}<a href="#" data-stage-go="results">See the results</a>.</p>`;
    $('#upnext', el).innerHTML = `<div class="card-h"><span class="faint">Up next</span></div><div class="card-b flush">
      ${list.slice(0, 5).map(h => `<div class="next-row" data-heat="${h.heat.id}"><div><b>${esc(heatTitle(h))}</b><div class="faint">${h.pilots.map(p => esc(p.name)).join(' · ')}</div></div>
        <button class="btn btn-sm" data-act="load" ${busy ? 'disabled' : ''}>Load</button></div>`).join('')}
      ${waiting.slice(0, Math.max(0, 5 - list.length)).map(h => `<div class="next-row wait"><div><b>${esc(heatTitle(h))}</b><div class="faint">waits for ${h.sources.filter(s => s.from_number).map(s => esc(s.from_label)).filter((v, i, a) => a.indexOf(v) === i).join(' and ') || 'qualifying'}</div></div></div>`).join('')}
      ${!list.length && !waiting.length && !act ? '<div class="empty" style="padding:var(--s4)">Nothing left to fly.</div>' : ''}
      ${act ? `<div style="padding:var(--s3)">${act}</div>` : ''}</div>`;
  }
  el.addEventListener('click', e => {
    const g = e.target.closest('[data-stage-go]');
    if (!g) return;
    e.preventDefault();
    tabSel = g.dataset.stageGo;
    renderStages();
  });
  // after making heats: load the first one to fly, unless a heat still to race is loaded or a race is on
  async function autoLoad() {
    const idle = !S.flow || ['idle', 'finished'].includes(S.flow.phase), cur = ev.heats.find(h => h.heat.id === S.state?.heat?.id);
    if (!idle || (cur && cur.heat.status !== 'done')) return;
    ev = await get(`/api/events/${id}`);
    const nx = nextHeats()[0];
    if (!nx) return;
    await post(`/api/heats/${nx.heat.id}/load`);
    toast(`${heatTitle(nx)} loaded: the slots retune`);
    pollState();
  }
  function renderResults() {
    const rr = ev.event.format === 'round_robin', order = eventOrder(ev);
    $('#restitle', el).textContent = ev.bracket_complete || rr ? 'Final order' : 'Order so far';
    $('#resnote', el).textContent = ev.bracket_complete ? 'decided by the bracket' : rr ? 'by points' : 'from qualifying until the bracket is decided';
    $('#results', el).innerHTML = order.length ? `<table class="table"><thead><tr><th>Place</th><th>Pilot</th><th class="r">Best 3 laps</th><th class="r">Best lap</th><th>Decided by</th></tr></thead><tbody>
      ${order.map((p, i) => `<tr><td class="slot-n">${i < 3 ? `<span class="pill plain" style="background:var(--p${i + 1});color:#111">${i + 1}</span>` : i + 1}</td>
        <td><b>${esc(p.name)}</b>${p.callsign ? ` <span class="faint">${esc(p.callsign)}</span>` : ''}</td><td class="r">${secs(p.best3_s || 0)}</td><td class="r">${secs(p.best_s || 0)}</td>
        <td class="faint">${esc(p.from)}</td></tr>`).join('')}</tbody></table>
      ${ev.league ? `<div class="hint" style="padding:var(--s3)">Counts toward <a href="#/leagues/${ev.league.id}">${esc(ev.league.name)}</a>.</div>` : ''}`
      : '<div class="empty" style="padding:var(--s4)">Results appear here as heats are confirmed.</div>';
  }

  const save = body => post(`/api/events/${id}`, body).then(load).catch(e => toast(e.body?.error || 'Not saved'));
  function renderFormat() {
    const e = ev.event;
    $('#fmt', el).innerHTML = `
      <div class="form-grid">
        <label>Name</label><input class="input" data-f="name" value="${esc(e.name)}" maxlength="40">
        <label>Date</label><input class="input" data-f="date" type="date" value="${esc(e.date)}">
        <label>Type</label><select class="select" data-f="format"><option value="standard" ${e.format === 'standard' ? 'selected' : ''}>Qualifying + bracket</option><option value="round_robin" ${e.format === 'round_robin' ? 'selected' : ''}>Round robin (points)</option><option value="duel" ${e.format === 'duel' ? 'selected' : ''}>1v1 duels</option></select>
        <label>Pilots per heat</label><select class="select" data-f="heat_size">${[1, 2, 3, 4, 5, 6, 7, 8].map(n => `<option ${n === e.heat_size ? 'selected' : ''}>${n}</option>`).join('')}</select>
        ${e.format === 'round_robin' ? '' : `<label>Qualifying</label><select class="select" data-f="qual_mode">${['laps', 'best3', 'timed', 'practice'].map(m => `<option value="${m}" ${m === e.qual_mode ? 'selected' : ''}>${MODES[m]}</option>`).join('')}</select>
        <label>Time window</label><div class="tp-ctl"><input class="input num" data-f="qual_time_s" type="number" min="10" max="900" step="10" value="${Math.round(e.qual_time_s)}"><span class="faint">seconds</span></div>`}
        <label>${e.format === 'round_robin' ? 'Rounds' : 'Qualifying rounds'}</label><select class="select" data-f="qual_rounds" title="How many are made at once; opponents are mixed from round to round">${[1, 2, 3, 4, 5, 6, 8, 10].map(n => `<option ${n === (e.qual_rounds || 3) ? 'selected' : ''}>${n}</option>`).join('')}</select>
        <label>${e.format === 'round_robin' ? 'Each heat' : e.format === 'duel' ? 'Each duel' : 'Mains'}: first to</label><div class="tp-ctl"><input class="input num" data-f="main_laps" type="number" min="1" max="20" value="${e.main_laps}"><span class="faint">laps</span></div>
        ${e.format === 'round_robin' ? `<label>Points per heat</label><input class="input mono" data-f="rr_points" value="${esc(e.rr_points)}" title="1st, 2nd, 3rd ... in each heat">` : ''}
        <label>League</label><div class="row tight"><select class="select" data-f="league_id" style="flex:1"><option value="0">None</option>
          ${leagues.map(l => `<option value="${l.id}" ${l.id === e.league_id ? 'selected' : ''}>${esc(l.name)}${l.season ? ' · ' + esc(l.season) : ''}</option>`).join('')}</select>
          ${e.league_id ? `<a class="btn btn-sm btn-ghost" href="#/leagues/${e.league_id}">Table</a>` : ''}</div>
      </div>
      <p class="hint">${e.format === 'round_robin'
        ? `Round robin: each round reshuffles the heats so pilots meet as many rivals as possible. Every heat is first to ${e.main_laps} laps and scores points by finishing place (${esc(e.rr_points)}); most points wins.`
        : e.format === 'duel'
        ? `1v1: qualifying (fastest 3 consecutive laps) seeds a bracket of head-to-head duels, first to ${e.main_laps} laps; the winner goes through. Byes go through on their own.`
        : e.heat_size < 4
        ? `Qualifying ranks pilots by their fastest 3 consecutive laps; with ${e.heat_size} pilots per heat the mains are a bracket of head-to-head duels (first to ${e.main_laps} laps, the winner goes through). Brackets of 4-pilot heats need 4 or more pilots per heat.`
        : `MultiGP style: qualifying ranks pilots by their fastest 3 consecutive laps in the time window; the mains bracket is first to ${e.main_laps} laps.`}</p>`;
  }
  function renderEntrants() {
    const ids = ev.entrants.map(p => String(p.id));
    $('#ecount', el).textContent = `${ids.length} pilot${ids.length === 1 ? '' : 's'}`;
    const host = $('#entrants', el);
    // the picker is made once (and again only when the pilot list changes): rebuilding it on every update closed
    // it after each pilot picked
    const rkey = roster.map(p => p.id + p.name + (p.callsign || '')).join('|');
    if (!pick || pick.key !== rkey || !host.contains(pick.host)) {
      host.innerHTML = '<div id="pick"></div><div id="echips"></div>';
      const ph = $('#pick', host);
      pick = {key: rkey, host: ph, ctl: multiSelect(ph, {
        options: roster.map(p => ({value: String(p.id), label: p.name, hint: p.callsign})), selected: ids, min: 0,
        summary: sel => (sel.length ? `${sel.length} entered · change…` : 'Choose pilots…'),
        onChange: sel => post(`/api/events/${id}/entrants`, {pilots: sel.map(Number)}).then(load),
      })};
      ph.style.width = '100%';
    } else if (!pick.host.classList.contains('open')) pick.ctl.set(ids);
    $('#echips', host).innerHTML = `
      <div class="row tight">${ev.entrants.map(p => `<button class="pill plain${p.dq ? ' pill-bad' : ''}" style="border:0;cursor:pointer${p.dq ? ';text-decoration:line-through' : ''}" data-act="dq" data-pilot="${p.id}" title="${p.dq ? 'Disqualified from this event: click to reinstate' : 'Click to disqualify from the whole event'}">${esc(p.name)}${p.callsign ? ` <span class="faint">${esc(p.callsign)}</span>` : ''}${p.dq ? ' · DQ' : ''}</button>`).join('') || '<span class="faint">Nobody entered yet.</span>'}</div>
      ${roster.length ? '' : '<p class="hint">Add pilots on the <a href="#/roster">Pilots</a> page first.</p>'}`;
  }
  let pick = null;
  function renderPractice() {
    const r = ev.practice || [];
    $('#practice', el).innerHTML = r.length ? `<table class="table"><thead><tr><th>Pos</th><th>Pilot</th><th class="r">Best lap</th><th class="r">Best 3</th><th class="r">Laps</th></tr></thead><tbody>
      ${r.map((p, i) => `<tr><td class="slot-n">${i + 1}</td><td><b>${esc(p.name)}</b></td><td class="r"><b>${secs(p.best_s || 0)}</b></td>
        <td class="r">${secs(p.best3_s || 0)}</td><td class="r faint">${p.laps}</td></tr>`).join('')}</tbody></table>`
      : `<div class="empty" style="padding:var(--s4)">Practice rounds list everyone's fastest laps here.</div>`;
  }
  function renderRanking() {
    $('#rktitle', el).textContent = ev.event.format === 'round_robin' ? 'Standings (points)' : 'Qualifying ranking';
    if (ev.event.format === 'round_robin') {
      $('#ranking', el).innerHTML = ev.rr.length ? `<table class="table"><thead><tr><th>Pos</th><th>Pilot</th><th class="r">Heats</th><th class="r">Wins</th><th class="r">Best lap</th><th class="r">Points</th></tr></thead><tbody>
        ${ev.rr.map(p => `<tr><td class="slot-n">${p.position}</td><td><b>${esc(p.name)}</b></td><td class="r">${p.heats}</td><td class="r">${p.wins}</td>
          <td class="r">${secs(p.best_s || 0)}</td><td class="r"><b>${p.points}</b></td></tr>`).join('')}</tbody></table>`
        : `<div class="empty" style="padding:var(--s4)">Points appear here as round heats are confirmed.</div>`;
      return;
    }
    const r = ev.ranking.filter(p => p.races);
    $('#ranking', el).innerHTML = r.length ? `<table class="table"><thead><tr><th>Pos</th><th>Pilot</th><th class="r">Best 3 laps</th><th class="r">Best lap</th></tr></thead><tbody>
      ${r.map((p, i) => `<tr><td class="slot-n">${i + 1}</td><td><b>${esc(p.name)}</b></td><td class="r"><b>${secs(p.best3_s || 0)}</b></td><td class="r">${secs(p.best_s || 0)}</td></tr>`).join('')}</tbody></table>`
      : `<div class="empty" style="padding:var(--s4)">Results appear here as qualifying heats are confirmed.</div>`;
  }
  function renderHeats() {
    const loaded = ev.loaded_heat, busy = S.flow && !['idle', 'finished'].includes(S.flow.phase);
    const groups = {};
    for (const h of ev.heats) if (!h.heat.places) (groups[`${h.heat.kind}|${h.heat.round}`] ||= []).push(h);
    const KIND = {qualifying: 'Qualifying', main: 'Main', practice: 'Practice', round: 'Round robin'};
    const rr = ev.event.format === 'round_robin';
    $('#heats', el).innerHTML = `
      <div class="row" style="margin-bottom:var(--s3)"><h2 style="margin-right:auto">Heats</h2>
        <button class="btn" data-act="gen" data-kind="practice">Practice round</button>
        ${(() => { const k = rr ? 'round' : 'qualifying', any = ev.heats.some(h => h.heat.kind === k), n = ev.event.qual_rounds || 3;
          return any ? `<button class="btn" data-act="gen" data-kind="${k}" data-rounds="1">Add a ${rr ? 'round' : 'qualifying round'}</button>`
            : `<button class="btn btn-primary" data-act="gen" data-kind="${k}" data-rounds="${n}">Make ${n} ${rr ? 'round' : 'qualifying round'}${n === 1 ? '' : 's'}</button>`; })()}</div>
      ${Object.keys(groups).length ? Object.entries(groups).map(([k, hs]) => `<h3 style="margin:var(--s4) 0 var(--s2)">${KIND[hs[0].heat.kind]} round ${hs[0].heat.round}</h3>
        <div class="heat-grid">${hs.map(h => heatCard(h, loaded, busy)).join('')}</div>`).join('')
      : ev.heats.length ? '' : `<div class="card empty"><b>No heats yet</b>${ev.entrants.length ? `Generate a round: ${ev.entrants.length} pilots in heats of up to ${ev.event.heat_size}, each with a channel.` : 'Enter pilots first (right), then generate a round.'}</div>`}`;
  }
  // ---- the bracket (mains): as a tournament tree, or round by round with every place editable
  const ord = n => n + (['th', 'st', 'nd', 'rd'][n % 100 > 10 && n % 100 < 14 ? 0 : Math.min(n % 10, 4) % 4] || 'th');
  let bview = 'tree', bro = null;
  try { bview = localStorage.getItem('bracket.view') || 'tree'; } catch { /* private window */ }
  // a heat whose pilots can still change by hand: a bracket heat not raced yet, with its places known
  const editable = h => h.heat.places && h.races === 0 && (h.pilots.length > 0 || h.heat.status === 'done');
  function renderBracket() {
    const host = $('#bracket', el), bh = ev.heats.filter(h => h.heat.places), duel = ev.event.format === 'duel' || ev.event.heat_size < 4;  // heats of 2-3: head-to-head duels
    bro?.disconnect();
    if (ev.event.format === 'round_robin' && !bh.length) { host.innerHTML = ''; return; }
    const ranked = ev.ranking.filter(p => p.races).length, busy = S.flow && !['idle', 'finished'].includes(S.flow.phase);
    if (!bh.length) {
      host.innerHTML = ranked >= 2 ? `<div class="card"><div class="card-h"><h3>${duel ? 'Duel bracket' : 'Mains bracket'}</h3><div class="spacer"></div>
          <select class="select" id="btype" style="height:30px"><option value="double">Double elimination (MultiGP)</option><option value="single">Single elimination</option></select>
          <select class="select" id="bsize" style="height:30px"><option value="0">Top ${duel ? Math.min(32, 2 ** Math.ceil(Math.log2(Math.max(2, ranked)))) : Math.min(16, ranked <= 4 ? 4 : ranked <= 8 ? 8 : 16)} (all that fit)</option>
            ${(duel ? [2, 4, 8, 16, 32] : [4, 8, 16]).map(n => `<option value="${n}">Top ${n}</option>`).join('')}</select>
          <label class="row tight" title="${duel ? 'Each duel is first to 2 wins' : 'The final is flown again until a pilot has won it twice'}"><input type="checkbox" class="check" id="bace" ${duel ? '' : 'checked'}>${duel ? 'Best of 3 duels' : 'Chase the ace final'}</label>
          <button class="btn btn-primary" data-act="bracket">Make bracket</button></div>
        <div class="card-b hint">Seeded from the qualifying ranking (${ranked} pilot${ranked === 1 ? '' : 's'} so far). ${duel ? 'Duels of 2, the winner goes through; a seed with no rival gets a bye.' : 'Heats of 4, the top 2 go through;'} Each heat fills in as the ones before it are confirmed. You can change any heat's pilots by hand before it is raced.</div></div>`
        : `<div class="card"><div class="card-h"><h3>${duel ? 'Duel bracket' : 'Mains bracket'}</h3><div class="spacer"></div>
            <button class="btn btn-primary" disabled>Make bracket</button></div>
          <div class="card-b hint">The bracket is seeded from the qualifying ranking, so it can be made once at least 2 pilots have a confirmed qualifying result
            (${ranked} so far). Generate a qualifying round below, race it, confirm the results, then come back here. The bracket then shows as a tournament tree
            (or round by round), and you can change any heat's pilots by hand before it is raced.</div></div>`;
      return;
    }
    const loaded = ev.loaded_heat, byNumber = Object.fromEntries(bh.map(h => [h.heat.number, h]));
    const bt = ev.event.bracket_type || '', tree = bview !== 'list';
    // where each pilot sits in the heats still to fly (shown when picking a pilot: picking them swaps them over)
    const where = {};
    for (const h of bh) if (h.races === 0) for (const p of h.pilots) where[p.pilot_id] = h.heat.bracket_label;
    // "heat:place" of the places that go on in the same bracket (or to the final): those pilots are the winners
    const side = h => (h.heat.final ? 'final' : /^lower/i.test(h.heat.bracket_label) ? 'lower' : 'upper');
    const byId = Object.fromEntries(bh.map(h => [h.heat.id, h])), adv = new Set();
    for (const h of bh) for (const s of h.sources) {
      const f = byId[s.from_heat];
      if (f && (side(f) === side(h) || side(h) === 'final')) adv.add(`${s.from_heat}:${s.from_pos}`);
    }
    const ctx = {loaded, busy, byNumber, where, tree, adv};
    const rounds = {};
    for (const h of bh) (rounds[h.heat.round] ||= []).push(h);
    const body = tree ? bracketTree(bh, h => bracketHeat(h, ctx))
      : Object.keys(rounds).sort((a, b) => a - b).map(r => `<div class="bround-h">Round ${r}</div><div class="bround">${rounds[r].map(h => bracketHeat(h, ctx)).join('')}</div>`).join('');
    host.innerHTML = `<div class="card"><div class="card-h"><h3>${duel ? 'Duel bracket' : 'Mains bracket'}</h3>
        <span class="faint">${/single/.test(bt) ? 'Single elimination' : /final/.test(bt) ? 'Final' : 'Double elimination'} · first to ${ev.event.main_laps} laps${bh.some(h => h.heat.ace) ? (duel ? ' · best of 3' : ' · chase the ace final') : ''}</span>
        <div class="spacer"></div>
        <div class="seg" id="bview"><button data-v="tree" class="${tree ? 'on' : ''}">Bracket</button><button data-v="list" class="${tree ? '' : 'on'}">By round</button></div>
        ${tree ? '<button class="btn btn-sm" id="bfull" title="The bracket on its own, full screen (Esc to leave)">Full screen</button>' : ''}
        <button class="btn btn-sm" id="cpbracket">Copy overlay URL</button>
        <button class="btn btn-sm btn-ghost" data-act="rmbracket">Remove bracket</button></div>
      <div class="card-b"><div class="bracket-wrap">${body}</div>
      <div class="hint" style="margin-top:var(--s2)">${tree ? 'Drag a pilot onto another to swap them (heats not raced yet), or switch to By round to pick pilots from a list.' : 'Pick who flies each place: choosing a pilot who is already in another heat swaps the two. ✎ marks a place set by hand; Reset puts the bracket\'s own pilots back.'}</div>
      ${ev.places.length ? `<div class="places">${ev.places.map(p => `<span class="pill plain" ${p.place <= 3 ? `style="background:var(--p${p.place});color:#111"` : ''}>${ord(p.place)} · ${esc(p.name)}</span>`).join('')}
        ${ev.bracket_complete ? '<span class="faint">Final places decided: league points use them.</span>' : ''}</div>` : ''}
      ${(() => { const lh = bLaps && bh.find(h => h.heat.id === bLaps); return lh ? `<div class="blaps" data-heat="${lh.heat.id}"><div class="row tight"><b>${esc(lh.heat.bracket_label)}</b><span class="faint">lap by lap</span><div class="spacer"></div><button class="btn btn-sm btn-ghost" data-act="laps">Close</button></div><div class="heat-laps">${lapsHtml(lh, renderBracket)}</div></div>` : ''; })()}</div></div>`;
    $('#cpbracket', host).onclick = () => copy(`${location.origin}/overlay/bracket?event=${id}`).then(() => toast('Bracket overlay URL copied: OBS Browser source, 1920 × 1080'));
    $$('#bview button', host).forEach(b => b.onclick = () => {
      bview = b.dataset.v;
      try { localStorage.setItem('bracket.view', bview); } catch { /* private window */ }
      renderBracket();
    });
    if (tree) {
      const wrap = $('.bracket-wrap', host);
      $('#bfull', host).onclick = () => wrap.requestFullscreen?.().catch(() => toast('Full screen is not available here'));
      bro = new ResizeObserver(() => bracketLines(wrap, bh));
      bro.observe(wrap);
      bro.observe($('.bt', wrap));
      bracketLines(wrap, bh);
    }
  }
  function pilotOptions(cur, label) {
    const pool = ev.entrants.filter(p => !p.dq || p.id === cur).sort((a, b) => a.name.localeCompare(b.name));
    return `<option value="0" ${cur ? '' : 'selected'}>— nobody —</option>` + pool.map(p => {
      const at = label.where[p.id];
      return `<option value="${p.id}" ${p.id === cur ? 'selected' : ''}>${esc(p.name)}${at && p.id !== cur ? ` · in ${esc(at)}` : ''}</option>`;
    }).join('');
  }
  // one heat in the tree: a caption (name, then Load/Start; Load again/Edit show on hover) over a box of pilot
  // rows in slot order, the winner(s) marked, the rest dimmed with the place they finished the event in
  function treeHeat(h, c) {
    const on = h.heat.id === c.loaded, done = h.heat.status === 'done', places = h.heat.places.split(',').map(Number);
    const raced = h.races > 0, bye = done && h.heat.walkover && !raced, wins = Object.fromEntries(h.wins.map(w => [w.pilot_id, w.wins]));
    const pos = Object.fromEntries(h.result.map(r => [r.pilot_id, r]));
    const ready = h.pilots.length > 0, edit = editable(h);
    const hand = new Set(h.sources.filter(s => s.hand > 0).map(s => s.hand)), anyHand = h.sources.some(s => s.hand != null);
    const src = x => x.seed ? `Seed ${x.seed}` : `${esc(c.byNumber[x.from_number]?.heat.bracket_label || 'Heat ' + x.from_number)} · ${ord(x.from_pos)}`;
    const main = !ready || bye || (done && !on) ? '' : on ? `<button class="btn btn-sm btn-primary" data-act="start" ${c.busy ? 'disabled' : ''}>Start</button>`
      : `<button class="btn btn-sm btn-primary" data-act="load" ${c.busy ? 'disabled' : ''}>Load</button>`;
    const more = (done && !bye && !on ? `<button class="btn btn-sm btn-ghost" data-act="load" ${c.busy ? 'disabled' : ''}>Load again</button>` : '')
      + (raced && (h.race_ids || []).length ? `<button class="btn btn-sm ${bLaps === h.heat.id ? '' : 'btn-ghost'}" data-act="laps" title="Every lap: time to the gate, each lap's time, who led each lap">Laps</button>` : '')
      + (raced ? '<button class="btn btn-sm btn-ghost" data-act="reopen" title="Edit the confirmed result">Edit</button>' : '')
      + (anyHand && !raced ? '<button class="btn btn-sm btn-ghost" data-act="breset" title="Back to the pilots the bracket gives">Reset</button>' : '');
    let rows = ready || edit ? h.pilots.map(p => {
        const r = pos[p.pilot_id], P = r?.position, out = done && P && places[P - 1];
        const win = done && P && (c.adv.has(`${h.heat.id}:${P}`) || places[P - 1] === 1), drop = done && P && !out && !win;
        const note = r && r.status !== 'ok' ? r.status.toUpperCase() : out ? ord(places[P - 1]) : drop ? 'to lower' : '';
        return `<div class="bh-row${win ? ' win' : ''}${out ? ' out' : ''}" data-pilot="${p.pilot_id}" ${edit ? 'draggable="true"' : ''}>
          <span class="bh-name">${esc(p.name)}${hand.has(p.pilot_id) ? '<span class="bh-hand" title="Set by hand">✎</span>' : ''}${h.heat.ace && wins[p.pilot_id] ? ` <span class="bh-ace">${'★'.repeat(wins[p.pilot_id])}</span>` : ''}</span>
          <span class="bh-note">${note}</span></div>`;
      }).join('')
      : h.sources.map(x => `<div class="bh-row tbd" data-pilot=""><span class="bh-name">${x.hand > 0 ? `${esc(x.hand_name)}<span class="bh-hand" title="Set by hand (in place of ${src(x)})">✎</span>` : x.hand != null ? `<s>${src(x)}</s>` : src(x)}</span><span></span></div>`).join('');
    for (let i = h.pilots.length; (ready || edit) && i < h.sources.length; i++)
      rows += `<div class="bh-row vacant" data-pilot="0"><span class="bh-name">${bye ? 'bye' : 'empty'}</span><span></span></div>`;
    return `<div class="bheat tree${on ? ' on' : ''}${h.heat.final ? ' final' : ''}${bye ? ' bye' : ''}" data-heat="${h.heat.id}">
      <div class="bh-cap"><b title="${esc(h.heat.bracket_label)}">${esc(bracketCaption(h))}</b>${h.heat.ace && raced && !done ? `<span class="bh-race">race ${h.races + 1}</span>` : ''}
        <span class="spacer"></span>${more ? `<span class="bh-more">${more}</span>` : ''}${on && !main ? '<span class="bh-live">Loaded</span>' : ''}${main}</div>
      <div class="bt-box">${rows}</div></div>`;
  }
  function bracketHeat(h, c) {
    if (c.tree) return treeHeat(h, c);
    const on = h.heat.id === c.loaded, done = h.heat.status === 'done', places = h.heat.places.split(',').map(Number);
    const raced = h.races > 0, wins = Object.fromEntries(h.wins.map(w => [w.pilot_id, w.wins]));
    const pos = Object.fromEntries(h.result.map(r => [r.pilot_id, r]));
    const ready = h.pilots.length > 0, edit = editable(h);
    const hand = new Set(h.sources.filter(s => s.hand > 0).map(s => s.hand)), anyHand = h.sources.some(s => s.hand != null);
    const src = x => x.seed ? `Seed ${x.seed}` : `${esc(c.byNumber[x.from_number]?.heat.bracket_label || 'Heat ' + x.from_number)} · ${ord(x.from_pos)}`;
    const ace = h.heat.ace && raced && !done ? `<span class="pill pill-accent plain">Race ${h.races + 1}</span>` : '';
    const btn = !ready || (done && h.heat.walkover && !raced) ? '' : on ? `<button class="btn btn-sm btn-primary" data-act="start" ${c.busy ? 'disabled' : ''}>Start</button>`
      : `<button class="btn btn-sm ${done ? '' : 'btn-primary'}" data-act="load" ${c.busy ? 'disabled' : ''}>${done ? 'Load again' : 'Load'}</button>`;
    const mark = id => hand.has(id) ? '<span class="bh-hand" title="Set by hand">✎</span>' : '';
    let rows = ready || edit ? [...h.pilots].sort((a, b) => (raced ? (pos[a.pilot_id]?.position || 9) - (pos[b.pilot_id]?.position || 9) : 0)).map(p => {
        const r = pos[p.pilot_id], P = r?.position, out = done && P && places[P - 1];
        const name = edit && !c.tree ? `<select class="select bh-pick" data-k="pick" data-was="${p.pilot_id}">${pilotOptions(p.pilot_id, c)}</select>`
          : `${esc(p.name)}${mark(p.pilot_id)}${h.heat.ace && wins[p.pilot_id] ? ` <span class="bh-ace">${'★'.repeat(wins[p.pilot_id])}</span>` : ''}`;
        return `<div class="bh-row${done && P && !places[P - 1] ? ' through' : ''}${out ? ' out' : ''}" data-pilot="${p.pilot_id}" ${edit ? 'draggable="true"' : ''}>
          <span class="bh-pos">${P ? (r.status !== 'ok' ? r.status.toUpperCase() : P) : edit && !c.tree ? mark(p.pilot_id) : ''}</span>
          <span class="bh-name">${name}</span>
          ${raced ? `<span class="bh-note">${out ? ord(places[P - 1]) : done && P ? '↑' : ''}</span>` : c.tree ? '<span></span>' : `<select class="select bh-ch" data-k="ch">${channelOptions(S.channels.find(x => x.name === p.channel)?.mhz || 0, p.channel)}</select>`}</div>`;
      }).join('')
      : h.sources.map(x => `<div class="bh-row tbd"><span class="bh-pos"></span><span class="bh-name">${x.hand > 0 ? `${esc(x.hand_name)}<span class="bh-hand" title="Set by hand (in place of ${src(x)})">✎</span>` : x.hand != null ? `<s>${src(x)}</s>` : src(x)}</span></div>`).join('');
    // places left empty (a bye, or a pilot taken out by hand): a pilot can be put in
    if (edit) for (let i = h.pilots.length; i < h.sources.length; i++)
      rows += `<div class="bh-row vacant" data-pilot="0"><span class="bh-pos"></span><span class="bh-name">${c.tree ? 'empty' : `<select class="select bh-pick" data-k="pick" data-was="0">${pilotOptions(0, c)}</select>`}</span><span></span></div>`;
    return `<div class="bheat${on ? ' on' : ''}${h.heat.final ? ' final' : ''}" data-heat="${h.heat.id}">
      <div class="bh-head"><b>${esc(h.heat.bracket_label)}</b>${ace}<span class="spacer"></span>${done ? (h.heat.walkover && !raced ? '<span class="pill plain">Bye</span>' : '<span class="pill pill-good plain">Done</span>') : on ? '<span class="pill pill-accent plain">Loaded</span>' : ''}${btn}${raced && (h.race_ids || []).length ? `<button class="btn btn-sm ${bLaps === h.heat.id ? '' : 'btn-ghost'}" data-act="laps" title="Every lap: time to the gate, each lap's time, who led each lap">Laps</button>` : ''}${raced ? '<button class="btn btn-sm btn-ghost" data-act="reopen" title="Edit the confirmed result">Edit</button>' : ''}${anyHand && !raced ? '<button class="btn btn-sm btn-ghost" data-act="breset" title="Back to the pilots the bracket gives">Reset</button>' : ''}</div>
      ${rows}</div>`;
  }
  // a pilot changed by hand in a bracket heat (a swap when they were already in another heat)
  async function swapPilot(heatId, replace, withId) {
    if (replace === withId) return;
    try {
      await post(`/api/heats/${heatId}/bracket_pilot`, {replace, with: withId});
      const at = withId && ev.heats.find(h => h.heat.id != heatId && h.races === 0 && h.heat.places && h.pilots.some(p => p.pilot_id === withId));
      const nm = i => ev.entrants.find(p => p.id === i)?.name || 'nobody';
      const reload = ev.heats.some(h => h.heat.id === ev.loaded_heat && (h.heat.id == heatId || h === at));
      toast((at && replace ? `${nm(withId)} and ${nm(replace)} swapped` : withId ? `${nm(withId)} is in` : `${nm(replace)} taken out`)
        + (reload ? ': load the heat again to retune the slots' : ''));
    } catch (err) { toast(err.body?.error || 'Not possible right now'); }
    load();
  }
  // dragging a pilot onto another (or onto an empty place) in the heats still to fly
  let drag = null;
  el.addEventListener('dragstart', e => {
    const row = e.target.closest?.('.bh-row[draggable=true]');
    if (!row) return;
    drag = {heat: row.closest('[data-heat]').dataset.heat, pilot: Number(row.dataset.pilot)};
    e.dataTransfer.effectAllowed = 'move';
    e.dataTransfer.setData('text/plain', String(drag.pilot));
  });
  const dropRow = e => {
    const row = e.target.closest?.('.bh-row[draggable=true], .bh-row.vacant');
    return drag && row && row.closest('[data-heat]').dataset.heat !== drag.heat ? row : null;
  };
  el.addEventListener('dragover', e => {
    const row = dropRow(e);
    $$('.bh-row.drop-on', el).forEach(r => r !== row && r.classList.remove('drop-on'));
    if (!row) return;
    e.preventDefault();
    row.classList.add('drop-on');
  });
  el.addEventListener('dragend', () => { drag = null; $$('.bh-row.drop-on', el).forEach(r => r.classList.remove('drop-on')); });
  el.addEventListener('drop', e => {
    const row = dropRow(e);
    if (!row) return;
    e.preventDefault();
    const d = drag;
    drag = null;
    swapPilot(row.closest('[data-heat]').dataset.heat, Number(row.dataset.pilot), d.pilot);
  });
  // a heat's lap breakdown (Laps): each saved race of the heat, lap by lap, as on the OBS result
  const lapsOpen = new Set(), raceCache = new Map();
  let bLaps = 0;  // the bracket heat whose laps show under the bracket
  function lapsHtml(h, after = renderHeats) {
    const ids = (h.race_ids || []).map(x => x.id);
    const missing = ids.filter(i => !raceCache.has(i));
    if (missing.length) {
      Promise.all(missing.map(i => get(`/api/races/${i}`).then(d => raceCache.set(i, d)).catch(() => raceCache.set(i, null)))).then(after);
      return '<div class="faint" style="padding:8px 12px">Loading the laps…</div>';
    }
    return ids.map((i, k) => {
      const d = raceCache.get(i);
      if (!d) return '';
      return `${ids.length > 1 ? `<div class="heat-laps-k">Race ${k + 1}</div>` : ''}<div class="rt rt-app">${resultTable(savedRace(d), {app: true})}</div>`;
    }).join('');
  }
  function heatCard(h, loaded, busy) {
    const on = h.heat.id === loaded, res = h.result, [stT, stC] = on ? [h.heat.status === 'done' ? 'Done · loaded' : 'Loaded', 'pill-accent'] : st[h.heat.status] || [h.heat.status, ''];
    const byPilot = Object.fromEntries(res.map(r => [r.pilot_id, r]));
    const mode = h.heat.kind === 'main' || h.heat.kind === 'round' ? 'laps' : h.heat.kind === 'practice' ? 'practice' : ev.event.qual_mode;
    return `<div class="card heat-card${on ? ' on' : ''}${lapsOpen.has(h.heat.id) ? ' wide' : ''}" data-heat="${h.heat.id}"><div class="card-h">
        <b>Heat ${h.heat.number}</b><span class="pill ${stC}">${stT}</span><div class="spacer"></div>
        ${on ? `<button class="btn btn-sm btn-primary" data-act="start" ${busy ? 'disabled' : ''}>Start race</button>`
             : `<button class="btn btn-sm ${h.heat.status === 'done' ? '' : 'btn-primary'}" data-act="load" ${busy ? 'disabled' : ''}>${h.heat.status === 'done' ? 'Load again' : 'Load heat'}</button>`}
        ${res.length && (h.race_ids || []).length ? `<button class="btn btn-sm ${lapsOpen.has(h.heat.id) ? '' : 'btn-ghost'}" data-act="laps" title="Every lap: time to the gate, each lap's time, who led each lap">Laps</button>` : ''}
        ${res.length ? '<button class="btn btn-sm btn-ghost" data-act="reopen" title="Edit the confirmed result: laps, DNS / DNF / DQ, penalties">Edit result</button>' : ''}
        <button class="btn btn-sm btn-ghost" data-act="edit">Pilots</button>
        <button class="btn btn-sm btn-ghost" data-act="rmheat" title="Delete heat">✕</button></div>
      <div class="card-b flush"><table class="table heat-table"><colgroup><col style="width:30px"><col><col style="width:128px"><col style="width:44px"><col class="heat-res" style="width:136px"></colgroup><tbody>
        ${h.pilots.map(p => { const r = byPilot[p.pilot_id]; return `<tr data-pilot="${p.pilot_id}">
          <td class="slot-n">${p.slot}</td><td><b>${esc(p.name)}</b>${p.callsign ? ` <span class="faint">${esc(p.callsign)}</span>` : ''}</td>
          <td><select class="select" data-k="ch" style="height:28px;width:100%">${channelOptions(S.channels.find(c => c.name === p.channel)?.mhz || 0, p.channel)}</select></td>
          <td class="r">${r ? (r.status !== 'ok' ? `<span class="pill pill-bad plain">${r.status.toUpperCase()}</span>` : `P${r.position}`) : ''}</td>
          <td class="r mono">${r ? (mode === 'best3' ? secs(r.best3_s) : mode === 'laps' ? `${r.laps} laps · ${secs(r.total_s)}` : `${r.laps} laps`) : ''}</td></tr>`; }).join('')
        || '<tr><td colspan="5"><span class="faint">No pilots in this heat.</span></td></tr>'}
      </tbody></table>${lapsOpen.has(h.heat.id) ? `<div class="heat-laps">${lapsHtml(h)}</div>` : ''}<div class="heat-edit hidden" style="padding:var(--s3)"><div data-k="pick"></div></div></div></div>`;
  }

  async function load() {
    if (!alive) return;
    // typing in a field: wait. The pilot picker's ticks don't count (it is kept open across a redraw)
    if (el.contains(document.activeElement) && document.activeElement.matches('input:not(.dd-item input)')) return;
    [ev, roster, leagues] = await Promise.all([get(`/api/events/${id}`), get('/api/db/pilots'), get('/api/leagues')]);
    $('#ename', el).textContent = ev.event.name;
    $('#edate', el).textContent = ev.event.date;
    renderFormat(); renderEntrants(); renderBracket(); renderHeats(); renderRanking(); renderPractice(); renderResults();
    nowSig = '';
    renderStages(); renderNow(); renderUpNext();
  }

  // the rules once heats exist: changing them part way through re-ranks, re-plans or hides what was raced, so ask
  const RULES = {format: 'Event type', heat_size: 'Pilots per heat', qual_mode: 'Qualifying format', qual_time_s: 'Time window',
                 qual_rounds: 'Number of rounds', main_laps: 'Laps per race', rr_points: 'Points per heat'};
  const RULE_EFFECT = {
    format: 'Heats made for the old type stop counting toward the new one: rounds, rankings and the bracket start over under the new type.',
    heat_size: 'Heats already made keep their pilots; new rounds and the bracket are planned with the new size, so they may not match what was raced.',
    qual_mode: 'Every qualifying result already raced is ranked again with the new format, so the order (and the bracket seeding) can change.',
    qual_time_s: 'Heats already raced keep the window they had; heats still to race use the new one, so pilots qualify under different rules.',
    qual_rounds: 'Rounds already made or raced are kept; the number only changes how many are made from now on.',
    main_laps: 'Races already run keep their result; races still to run use the new lap count.',
    rr_points: 'Every heat already raced is scored again with the new points, so the standings can change.',
  };
  el.addEventListener('change', async e => {
    const f = e.target.dataset.f;
    if (f) {
      const v = e.target.type === 'number' || f === 'heat_size' || f === 'league_id' || f === 'qual_rounds' ? Number(e.target.value) : e.target.value;
      const made = ev.heats.length, raced = ev.heats.filter(h => h.heat.status === 'done').length;
      if (RULES[f] && made && String(ev.event[f]) !== String(v)) {
        const ok = await ask({
          title: `Change "${RULES[f]}" mid-event?`,
          text: `This event is under way: ${raced} of ${made} heat${made === 1 ? '' : 's'} raced. ${RULE_EFFECT[f]} Results already saved are not deleted.`,
          ok: 'Change it', cancel: 'Keep the current rules', danger: true});
        if (!ok) { renderFormat(); return; }
      }
      return save({[f]: v});
    }
    const card = e.target.closest('[data-heat]');
    if (card && e.target.dataset.k === 'pick') {
      e.target.blur();
      return swapPilot(card.dataset.heat, Number(e.target.dataset.was), Number(e.target.value));
    }
    if (card && e.target.dataset.k === 'ch') {
      const h = ev.heats.find(x => x.heat.id == card.dataset.heat);
      const chans = $$('[data-k=ch]', card).map(s => s.value);
      post(`/api/heats/${h.heat.id}`, {pilots: h.pilots.map(p => p.pilot_id), channels: chans}).then(r => {
        // the pilot's channel from now on: their other heats not yet raced follow, a loaded heat retunes
        const bits = [r?.carried ? `${r.carried} other heat${r.carried > 1 ? 's' : ''} updated` : '', r?.retuned ? 'slots retuned' : '', r?.later ? 'the slots retune after this race' : ''].filter(Boolean);
        toast('Channel saved' + (bits.length ? ': ' + bits.join(', ') : ''));
        return load();
      }).then(pollState);
    }
  });
  el.addEventListener('click', async e => {
    const b = e.target.closest('[data-act]');
    if (!b) return;
    const card = b.closest('[data-heat]'), hid = card?.dataset.heat, a = b.dataset.act;
    try {
      if (a === 'laps') {
        const k = Number(hid), hh = ev.heats.find(y => y.heat.id === k);
        for (const x of hh?.race_ids || []) raceCache.delete(x.id);  // a result edited since: fetch again
        if (hh?.heat.places) { bLaps = bLaps === k ? 0 : k; renderBracket(); if (bLaps) $('.blaps', el)?.scrollIntoView({block: 'nearest', behavior: 'smooth'}); return; }
        lapsOpen.has(k) ? lapsOpen.delete(k) : lapsOpen.add(k);
        renderHeats();
        return;
      } else if (a === 'reopen') {
        await post(`/api/heats/${hid}/reopen`);
        pollState();
        location.hash = '#/race';
        return;
      } else if (a === 'dq') {
        const p = ev.entrants.find(x => String(x.id) === b.dataset.pilot);
        if (!confirm(p.dq ? `Reinstate ${p.name} in this event?` : `Disqualify ${p.name} from the whole event? They drop out of the final order and league points, and bracket heats not yet raced go on without them.`)) return;
        await post(`/api/events/${id}/dq`, {pilot: p.id, on: !p.dq});
        toast(p.dq ? `${p.name} reinstated` : `${p.name} disqualified`);
      } else if (a === 'bracket') {
        const j = await post(`/api/events/${id}/bracket`, {type: $('#btype', el).value, size: Number($('#bsize', el).value), ace: $('#bace', el).checked});
        toast(`Bracket made: ${j.heats} heat${j.heats === 1 ? '' : 's'}`);
        await autoLoad();
      } else if (a === 'breset') {
        await post(`/api/heats/${hid}/bracket_reset`);
        toast('Back to the bracket\'s own pilots');
      } else if (a === 'rmbracket') {
        if (!confirm('Remove the bracket? Only possible before any of its heats has been raced.')) return;
        await post(`/api/events/${id}/bracket/remove`);
      } else if (a === 'gen') {
        const j = await post(`/api/events/${id}/generate`, {kind: b.dataset.kind, rounds: Number(b.dataset.rounds || 1)});
        toast(`${j.heats} heat${j.heats === 1 ? '' : 's'} made`);
        await autoLoad();
      } else if (a === 'load') {
        await post(`/api/heats/${hid || b.dataset.heat}/load`);
        toast('Heat loaded: the slots are retuning');
        pollState();
      } else if (a === 'start') {
        await post('/api/flow/start');
        pollState();
        location.hash = '#/race';
      } else if (a === 'rmheat') {
        if (!confirm('Delete this heat? Its results stay saved.')) return;
        await post(`/api/heats/${hid}/remove`);
      } else if (a === 'edit') {
        const box = $('.heat-edit', card), h = ev.heats.find(x => x.heat.id == hid);
        box.classList.toggle('hidden');
        if (!box.classList.contains('hidden') && !box.dataset.ready) {
          box.dataset.ready = 1;
          const pool = ev.entrants.length ? ev.entrants : roster;
          multiSelect($('[data-k=pick]', box), {
            options: pool.map(p => ({value: String(p.id), label: p.name, hint: p.callsign})), selected: h.pilots.map(p => String(p.pilot_id)), min: 0,
            summary: sel => `${sel.length} pilot${sel.length === 1 ? '' : 's'} · change…`,
            onChange: sel => {
              if (sel.length > ev.event.heat_size) return toast(`At most ${ev.event.heat_size} pilots per heat`);
              post(`/api/heats/${hid}`, {pilots: sel.map(Number)}).then(load);  // channels planned afresh
            },
          });
        }
        return;
      }
      load();
    } catch (err) { toast(err.body?.error || 'Not possible right now'); }
  });
  $('#ecsv', el).onclick = () => ev && eventCsv(ev);
  $('#eprint', el).onclick = () => ev && eventReport(ev);
  $('#eremove', el).onclick = () => deleteEvent(ev?.event || {id}, () => { location.hash = '#/events'; });
  const off = onLeague(() => load().catch(() => {}));
  let loadedSeen;
  const offState = onState(() => {
    if (!ev) return;
    const busy = S.flow && !['idle', 'finished'].includes(S.flow.phase);
    $$('[data-act=load],[data-act=start]', el).forEach(b => { if (!b.closest('#now')) b.disabled = busy; });
    // another heat got loaded (e.g. the next one after a confirm): re-read the event; else just the live card
    if (S.state?.heat?.id !== loadedSeen) { loadedSeen = S.state?.heat?.id; load().catch(() => {}); } else renderNow();
  });
  load().catch(() => { el.innerHTML = '<div class="card empty"><b>Event not found</b><a href="#/events">Back to events</a></div>'; });
  return {unmount() { alive = false; off(); offState(); bro?.disconnect(); }};
}

// ---- Leagues: a season of events, points and standings
views.leagues = (el, arg) => (arg ? leagueView(el, Number(arg)) : leagueList(el));

function leagueList(el) {
  el.innerHTML = `
    <div class="view-head"><h1>Leagues</h1><span class="sub">A season of events. Pilots earn points for where they finish, plus a bonus for the fastest lap.</span></div>
    <div class="card"><div class="card-b"><form class="row wide" id="add">
      <label class="field" style="flex:1;min-width:200px"><span>League name</span><input class="input" name="name" placeholder="e.g. Club league" maxlength="40" required></label>
      <label class="field"><span>Season</span><input class="input" name="season" placeholder="e.g. ${new Date().getFullYear()}" maxlength="40"></label>
      <div class="field"><span>&nbsp;</span><button class="btn btn-primary">Create league</button></div>
    </form></div></div>
    <div class="card"><div class="card-b flush"><table class="table">
      <thead><tr><th>League</th><th>Season</th><th class="r">Events</th><th>Points</th><th></th></tr></thead>
      <tbody id="rows"></tbody></table></div></div>`;
  const rows = $('#rows', el), f = $('#add', el);
  async function load() {
    if (S.state && !S.state.league_db) {
      rows.innerHTML = `<tr><td colspan="5"><div class="empty"><b>The league database is not available</b>${esc(S.state.league_error || '')}</div></td></tr>`;
      return;
    }
    const list = await get('/api/leagues');
    rows.innerHTML = list.length ? list.map(l => `<tr data-id="${l.id}" style="cursor:pointer">
      <td><b>${esc(l.name)}</b></td><td class="faint">${esc(l.season)}</td><td class="r">${l.events}</td>
      <td class="mono faint">${esc(l.points)}${l.fastest_bonus ? ` · +${l.fastest_bonus} fastest lap` : ''}</td>
      <td class="r"><a class="btn btn-sm" href="#/leagues/${l.id}">Open</a></td></tr>`).join('')
      : `<tr><td colspan="5"><div class="empty"><b>No leagues yet</b>Create one, then pick it on each event that counts toward it.</div></td></tr>`;
  }
  rows.addEventListener('click', e => { const tr = e.target.closest('tr[data-id]'); if (tr) location.hash = `#/leagues/${tr.dataset.id}`; });
  f.onsubmit = async e => {
    e.preventDefault();
    try {
      const j = await post('/api/leagues', {name: f.name.value.trim(), season: f.season.value.trim()});
      location.hash = `#/leagues/${j.id}`;
    } catch (err) { toast(err.body?.error || 'Could not create the league'); }
  };
  const off = onLeague(() => load().catch(() => {}));
  load().catch(() => {});
  return {unmount: off};
}

function leagueView(el, id) {
  let L = null, alive = true;
  const overlay = `${location.origin}/overlay/board?league=${id}`;
  el.innerHTML = `<div class="hero"><a class="btn btn-sm btn-ghost" href="#/leagues">← Leagues</a><div class="hero-badge">🏆</div>
      <div><h1 id="lname"></h1><span class="sub" id="lseason"></span></div>
      <div class="spacer"></div><button class="btn" id="lpin"></button><button class="btn" id="lcsv">Export CSV</button><button class="btn" id="lprint">Print report</button>
      <button class="btn btn-ghost" id="lremove">Delete league</button></div>
    <div class="stat-row" id="lstats"></div>
    <div id="lpodium"></div>
    <div class="card"><div class="card-h"><h3>Points race</h3><div class="spacer"></div><span class="faint" id="lchsub"></span></div><div class="card-b" id="lchart"></div></div>
    <div class="grid-2" style="grid-template-columns:minmax(0,1.6fr) minmax(0,1fr)"><div>
      <div class="card"><div class="card-h"><h3>Standings</h3><div class="spacer"></div><span class="faint" id="lsub"></span></div><div class="card-b flush" id="standings"></div></div>
    </div><div>
      <div class="card"><div class="card-h"><h3>Events</h3></div><div class="card-b flush" id="levents"></div></div>
      <div class="card"><div class="card-h"><h3>Points</h3></div><div class="card-b stack" id="rules"></div></div>
      <div class="card"><div class="card-h"><h3>Broadcast overlay</h3></div><div class="card-b stack">
        <div class="row tight"><span class="mono" style="word-break:break-all">${esc(overlay)}</span><button class="btn btn-sm btn-ghost" id="cp">Copy</button></div>
        <p class="hint">OBS: Browser source, 1920 × 1080, transparent. The league table, updated as results are confirmed.</p>
        <a class="btn btn-sm" href="/overlay/board?league=${id}" target="_blank">Preview</a></div></div>
    </div></div>`;
  $('#cp', el).onclick = () => copy(overlay);
  const save = body => post(`/api/leagues/${id}`, body).then(load).catch(e => toast(e.body?.error || 'Not saved'));
  const pinBtn = () => { $('#lpin', el).textContent = pinnedLeague() === id ? '★ Pinned to dashboard' : '☆ Pin to dashboard'; };
  $('#lpin', el).onclick = () => { setPinnedLeague(pinnedLeague() === id ? 0 : id); pinBtn(); toast(pinnedLeague() ? 'Pinned: the Dashboard shows this league' : 'Unpinned'); };
  pinBtn();

  function render() {
    const l = L.league, byEvent = l.basis === 'event', S2 = L.standings;
    $('#lname', el).textContent = l.name;
    $('#lseason', el).textContent = [l.season, `${l.points}${l.fastest_bonus ? ` · +${l.fastest_bonus} fastest lap` : ''}`].filter(Boolean).join(' · ');
    const done = L.events.reduce((a, e) => a + e.heats_done, 0), all = L.events.reduce((a, e) => a + e.heats, 0);
    const stat = (v, t, s = '') => `<div class="card"><div class="card-b stat"><b>${v}</b><span>${t}</span>${s ? `<small>${s}</small>` : ''}</div></div>`;
    const lead = S2[0], gap = S2[1] ? lead.points - S2[1].points : 0;
    $('#lstats', el).innerHTML = stat(L.events.length, 'events', L.events.filter(e => e.heats && e.heats_done === e.heats).length + ' finished') +
      stat(S2.length, 'pilots scoring') + stat(done, 'heats raced', all > done ? `${all - done} to go` : '') +
      stat(lead ? esc(lead.name) : '–', 'leader', lead ? `${lead.points} pts${S2[1] ? `, ${gap} ahead` : ''}` : '') +
      stat(secs((() => { const b = S2.map(s => s.best_s).filter(v => v > 0); return b.length ? Math.min(...b) : 0; })()), 'fastest lap', (() => { const f = S2.filter(s => s.best_s > 0).sort((a, b) => a.best_s - b.best_s)[0]; return f ? esc(f.name) : ''; })());
    // podium: 2nd, 1st, 3rd
    $('#lpodium', el).innerHTML = S2.length >= 3 ? `<div class="podium">${[1, 0, 2].map(i => `<div class="p${i + 1}"><div class="pl">${i + 1}</div>
        <a href="#/roster/${S2[i].pilot_id}"><b>${esc(S2[i].name)}</b></a><span>${S2[i].points} pts · ${S2[i].wins} win${S2[i].wins === 1 ? '' : 's'}</span></div>`).join('')}</div>` : '';
    $('#lchsub', el).textContent = `cumulative points after each ${byEvent ? 'event' : 'heat'} · click a pilot to highlight`;
    pointsChart($('#lchart', el), {units: L.units, series: S2.map(s => ({id: s.pilot_id, name: s.name, per_unit: s.per_unit})), height: 300,
      empty: L.events.length ? 'Points appear as results are confirmed.' : 'Pick this league on an event to count it here.'});
    $('#lsub', el).textContent = `${L.events.length} event${L.events.length === 1 ? '' : 's'} · points per ${byEvent ? 'event finish' : 'heat finish'}`;
    if (!editing(el.querySelector('#rules'))) $('#rules', el).innerHTML = `<div class="form-grid">
        <label>Name</label><input class="input" data-f="name" value="${esc(l.name)}" maxlength="40">
        <label>Season</label><input class="input" data-f="season" value="${esc(l.season)}" maxlength="40">
        <label>Points</label><input class="input mono" data-f="points" value="${esc(l.points)}" title="1st, 2nd, 3rd, ... separated by commas">
        <label>Fastest lap bonus</label><div class="tp-ctl"><input class="input num" data-f="fastest_bonus" type="number" min="0" max="100" value="${l.fastest_bonus}"><span class="faint">points</span></div>
        <label>Points for</label><select class="select" data-f="basis"><option value="event" ${byEvent ? 'selected' : ''}>Where pilots finish each event</option><option value="heat" ${byEvent ? '' : 'selected'}>Where pilots finish each heat</option></select>
      </div>
      <p class="hint">Points go 1st, 2nd, 3rd … left to right; places past the list score nothing. The fastest lap of each ${byEvent ? 'event' : 'heat'}
      earns the bonus. An event's finishing order is its qualifying ranking until brackets decide the mains. Brackets themselves never use points.</p>`;
    const units = L.units, showUnits = byEvent && units.length > 0 && units.length <= 6, top = Math.max(1, S2[0]?.points || 1);
    $('#standings', el).innerHTML = S2.length ? `<table class="table"><thead><tr><th>Pos</th><th>Pilot</th>
        ${showUnits ? units.map(u => `<th class="r" title="${esc(u)}">${esc(u.length > 10 ? u.slice(0, 9) + '…' : u)}</th>`).join('') : ''}
        <th class="r">Wins</th><th class="r">Podiums</th><th class="r">Best lap</th><th class="r">Points</th><th style="width:90px"></th></tr></thead><tbody>
      ${S2.map((p, i) => `<tr><td>${p.position <= 3 ? `<span class="pill plain" style="background:var(--p${p.position});color:#111">${p.position}</span>` : `<span class="pill plain">${p.position}</span>`}</td>
        <td style="white-space:nowrap"><span class="swatch" style="background:${i < SERIES.length ? SERIES[i] : 'var(--border-strong)'}"></span><a href="#/roster/${p.pilot_id}"><b>${esc(p.name)}</b></a>${p.callsign ? ` <span class="faint">${esc(p.callsign)}</span>` : ''}</td>
        ${showUnits ? p.per_unit.map(v => `<td class="r ${v ? '' : 'faint'}">${v || '–'}</td>`).join('') : ''}
        <td class="r">${p.wins}</td><td class="r">${p.podiums}</td><td class="r mono">${secs(p.best_s)}</td>
        <td class="r"><b>${p.points}</b>${p.bonuses ? ` <span class="faint" title="fastest-lap bonuses">(${p.bonuses}★)</span>` : ''}</td>
        <td><div class="pts-bar" title="${p.points} of the leader's ${top}"><i style="width:${Math.round(100 * p.points / top)}%"></i></div></td></tr>`).join('')}</tbody></table>`
      : `<div class="empty"><b>No points yet</b>${L.events.length ? 'Points appear as results are confirmed in these events.' : 'Pick this league on an event (its Format card) to count it here.'}</div>`;
    $('#levents', el).innerHTML = L.events.length ? `<table class="table"><tbody>${L.events.map(e => `<tr><td><a href="#/events/${e.id}"><b>${esc(e.name)}</b></a><div class="faint" style="font-size:var(--fs-xs)">${esc(e.date)}</div></td>
        <td class="r">${e.heats && e.heats_done === e.heats ? '<span class="pill pill-good">Done</span>' : e.heats_done ? '<span class="pill pill-accent">Under way</span>' : '<span class="pill">Upcoming</span>'}
        <div class="faint" style="font-size:var(--fs-xs)">${e.heats_done} / ${e.heats} heats</div></td></tr>`).join('')}</tbody></table>`
      : `<div class="empty" style="padding:var(--s4)">No events in this league yet.</div>`;
  }
  async function load() {
    if (!alive) return;
    L = await get(`/api/leagues/${id}`);
    render();
  }
  el.addEventListener('change', e => {
    const f = e.target.dataset.f;
    if (f) save({[f]: e.target.type === 'number' ? Number(e.target.value) : e.target.value});
  });
  $('#lcsv', el).onclick = () => L && leagueCsv(L);
  $('#lprint', el).onclick = () => L && leagueReport(L);
  $('#lremove', el).onclick = async () => {
    if (!await ask({title: 'Delete this league?', text: 'Its events and results stay; they just stop counting toward it.', ok: 'Delete league', danger: true})) return;
    await post(`/api/leagues/${id}/remove`);
    if (pinnedLeague() === id) setPinnedLeague(0);
    location.hash = '#/leagues';
  };
  const off = onLeague(() => load().catch(() => {}));
  load().catch(() => { el.innerHTML = '<div class="card empty"><b>League not found</b><a href="#/leagues">Back to leagues</a></div>'; });
  return {unmount() { alive = false; off(); }};
}

// @league-end
// ---- Adapters & scan
views.analyser = el => analyserView(el, {S, onState, usedSlots, isRx, adapterName});

views.adapters = (el, sub) => {
  const driverHelp = S.state?.platform === 'windows';
  el.innerHTML = `
    <div class="view-head"><h1>Adapters &amp; scan</h1></div>
    <div class="grid-2"><div>
      <div class="card"><div class="card-h"><h3>Adapters</h3><div class="spacer"></div><button class="btn btn-sm" id="rescan">Rescan USB</button></div>
        <div class="card-b flush"><table class="table"><thead><tr><th>USB port</th><th>Name</th><th>Adapter</th><th>Link</th><th>Used by</th></tr></thead><tbody id="ad"></tbody></table></div></div>
      <div class="card"><div class="card-h"><h3>Find transmitters</h3><span class="faint">sweeps 5.3–6.0 GHz on a spare adapter</span><div class="spacer"></div>
        <button class="btn btn-sm btn-primary" id="scan">Scan the bands</button></div>
        <div class="card-b flush"><table class="table"><thead><tr><th>Channel</th><th class="r">MHz</th><th>Video</th><th class="r">SNR</th><th></th></tr></thead><tbody id="found"></tbody></table></div></div>
    </div><div class="card"><div class="card-h"><h3>Setting up an adapter</h3></div><div class="card-b hint" style="line-height:1.7">
      <b style="color:var(--text)">RTL8812BU only</b> (e.g. TP-Link Archer T4U v3). Plug it into a <b style="color:var(--text)">USB 3</b> port, at most two per USB controller.<br><br>
      Each adapter needs the <b style="color:var(--text)">WinUSB</b> driver. Plug the adapters in and run <b style="color:var(--text)">${esc(S.state?.product || 'Play League')} - Set up adapters</b> from the Start menu, then unplug them, plug them back in and Rescan USB. It lists what it found and asks before it changes anything.<br><br>
      ${driverHelp ? `<b style="color:var(--text)">Not working?</b> The steps for each problem are at the bottom of this page.<br><br>` : ''}
      Antenna 1 (path A) feeds the picture. Antenna 2 (path B) is the gate antenna for lap timing.<br><br><!-- @league-line -->
      <!-- @rx: Antenna 1 (path A) feeds the picture; with Diversity on (Settings → Receivers) antenna 2 (path B) joins it.<br><br> -->
      <b style="color:var(--text)">Names</b> (e.g. "Gate left") make the adapter picker in Slots easy to read. Windows tells adapters apart only by<!-- @league-line -->
      <!-- @rx: <b style="color:var(--text)">Names</b> (e.g. "Desk left") make the adapter picker on the Feeds page easy to read. Windows tells adapters apart only by -->
      the USB port they are plugged into, so a name belongs to the port: keep each adapter in the same port.</div></div></div>
    ${driverHelp ? `<div class="card"><div class="card-h"><h3>Adapter not working?</h3><span class="faint">open what you see, then do the steps in order</span></div>
      <div class="card-b flush" id="ad-help">
        <details class="drv-sec"><summary>No adapter is listed</summary><div class="drv-help">${simpleSteps(S).none}</div></details>
        <details class="drv-sec"><summary>USB 2 · too slow, or a black picture</summary><div class="drv-help">${simpleSteps(S).slow}</div></details>
        <details class="drv-sec" id="drv-help"><summary>Wrong driver, or it stopped working after a Windows update</summary><div class="drv-help" id="drv-body"></div></details></div></div>` : ''}`;
  if (driverHelp) $('#ad-help', el).addEventListener('click', copyClick);
  $('#rescan', el).onclick = () => post('/api/adapters/rescan').then(pollState);
  // naming an adapter (a USB port: the name stays with the port, whichever adapter is plugged into it)
  $('#ad', el).addEventListener('change', async e => {
    const id = e.target.dataset.name;
    if (id === undefined) return;
    await post('/api/adapters/name', {id, name: e.target.value.trim()});
    toast(e.target.value.trim() ? `Port ${id}: "${e.target.value.trim()}"` : `Port ${id}: name cleared`);
    pollState();
  });
  $('#ad', el).addEventListener('keydown', e => { if (e.key === 'Enter' && e.target.matches('input')) e.target.blur(); });
  $('#scan', el).onclick = () => post('/api/scan').then(pollState);
  $('#found', el).addEventListener('click', async e => {
    const b = e.target.closest('[data-mhz]');
    if (!b) return;
    const name = prompt((isRx() ? 'Feed' : 'Pilot') + ' name for ' + b.dataset.name + '?', '');
    if (name === null) return;
    try { await post('/api/pilots', {name, mhz: Number(b.dataset.mhz), channel: b.dataset.ch}); toast(isRx() ? 'Feed added' : 'Pilot added'); pollState(); } catch { toast('All 8 slots are in use'); }
  });
  function update() {
    const st = S.state;
    if (driverHelp) showDriverSteps($('#drv-body', el), S);
    const adSig = JSON.stringify(st.adapters) + st.usb_busy;
    if ($('#ad', el).dataset.sig !== adSig && !editing($('#ad', el))) {
    $('#ad', el).dataset.sig = adSig;
    $('#ad', el).innerHTML = st.adapters.length ? st.adapters.map(a => `<tr><td class="mono">${esc(a.id)}</td>
      <td><input class="input inline" data-name="${esc(a.id)}" value="${esc(a.label || '')}" placeholder="e.g. Gate left" maxlength="40" style="min-width:120px"></td><td>${esc(a.name)}</td><!-- @league-line -->
      <!-- @rx: <td><input class="input inline" data-name="${esc(a.id)}" value="${esc(a.label || '')}" placeholder="e.g. Desk left" maxlength="40" style="min-width:120px"></td><td>${esc(a.name)}</td> -->
      <td>${a.driver ? `<span class="pill pill-bad" title="Windows Update put its Wi-Fi driver (${esc(a.driver)}) on this adapter: the steps to fix it are further down this page">Wrong driver</span>`
        : a.usb3 ? '<span class="pill pill-good">USB 3</span>' : '<span class="pill pill-bad">USB 2 · too slow</span>'}</td>
      <td>${a.user === 'free' ? '<span class="faint">free</span>' : esc(a.user)}</td></tr>`).join('')
      : `<tr><td colspan="5"><div class="empty"><b>${st.usb_busy ? 'Looking for adapters…' : 'No adapter found'}</b>${st.usb_busy ? '' : 'Check the WinUSB driver and the USB 3 port, then Rescan.'}</div></td></tr>`;
    }
    $('#rescan', el).disabled = st.usb_busy;
    const sc = st.scan;
    const btn = $('#scan', el);
    btn.disabled = sc.running || !sc.spare;
    btn.textContent = sc.running ? `Scanning ${sc.step + 1} / ${sc.steps || '…'}` : 'Scan the bands';
    btn.title = sc.spare ? '' : 'Every adapter is in use by a pilot';
    $('#found', el).innerHTML = sc.found.length ? sc.found.map(f => `<tr><td><b>${esc(f.name || '?')}</b></td><td class="r">${f.mhz.toFixed(1)}</td>
      <td>${esc(f.std)}</td><td class="r">${f.snr.toFixed(0)} dB</td>
      <td class="r"><button class="btn btn-sm" data-mhz="${f.mhz}" data-ch="${esc(f.name)}" data-name="${esc(f.name || f.mhz.toFixed(0))}">${isRx() ? 'Add feed' : 'Add pilot'}</button></td></tr>`).join('')
      : `<tr><td colspan="5"><div class="empty">${sc.running ? 'Scanning…' : sc.spare ? 'No scan yet.' : 'Scanning needs an adapter that no pilot is using.'}</div></td></tr>`;
  }
  const off = onState(update);
  if (S.state) update();
  if (sub === 'driver') openDriverHelp();
  return {unmount: off};
};

// @league-begin
// ---- Race start: video check -> gate check -> review -> staging -> countdown
const VERDICT = {
  waiting: ['Waiting for passes', '', 'Fly through the start gate.'],
  good: ['Gate confirmed', 'pill-good', 'Clear passes, well above the enter level.'],
  marginal: ['Marginal', 'pill-warn', 'Passes only just clear the enter level: laps could be missed. Apply the suggestion or lower enter.'],
  not_detected: ['Not detected', 'pill-bad', 'The gate saw the quad, but the rise never reached the enter level. Apply the suggestion.'],
  weak: ['Weak signal', 'pill-bad', 'The rise is small: check the gate antenna is connected and near the gate (input B).'],
  overloaded: ['Overloaded', 'pill-warn', 'Passes reach 0 dBFS. Lower the gain so the peaks stay clear of the top.'],
  auto_gain: ['Auto gain on', 'pill-warn', 'Timing needs a fixed gain: the chip\'s auto gain flattens passes.'],
};
const verdictPill = v => { const [t, c] = VERDICT[v] || [v, '']; return `<span class="pill ${c}">${esc(t)}</span>`; };
const verdictCls = (v, manual) => (manual ? '' : v === 'good' ? 'ok' : ['marginal', 'overloaded', 'auto_gain'].includes(v) ? 'warn' : ['not_detected', 'weak'].includes(v) ? 'bad' : '');

// ---- Race: one page for the whole race. What's racing (an event heat, a quick race, the slots as they are),
// the race start steps (with Back), a card per pilot (live video, position, laps, gate check, marshalling),
// standings, and the result to confirm.
const STEPS = [['video', 'Video check'], ['gate', 'Gate check'], ['review', 'Review'], ['staging', 'Staging'], ['racing', 'Race'], ['results', 'Result']];
function gapOf(p, lead, r) {  // behind the leader at the same lap (laps / timed); best 3 laps; best lap (practice)
  // the fun modes: what decides them
  if (r.mode === 'koth') return `${p.king ? '<span class="pill pill-accent plain">King</span> ' : ''}${p.crown_s > 0 ? clock(p.crown_s) : '–'}`;
  if (r.mode === 'target') return p.target_s > 0 ? (p.laps ? `±${p.score_s.toFixed(2)}` : '–') : 'no target';
  if (r.mode === 'consistency') return p.laps > 1 ? p.score_s.toFixed(2) : '–';
  if (r.mode === 'streak') return p.streak ? `${p.streak} best${p.streak_now ? ` · ${p.streak_now} now` : ''}` : '–';
  if (r.mode === 'missout' || (r.mode === 'elimination' && !(r.every_s > 0))) return p.out_lap ? `out, lap ${p.out_lap}` : 'in';
  if (r.mode === 'clock') return p.out_lap ? `out, lap ${p.out_lap}` : `next under ${p.limit_next}`;
  if (r.mode === 'mirror') return p.leader ? '<span class="pill pill-accent plain">Leader</span>' : p.compared ? `±${p.score_s.toFixed(2)}` : '–';
  if (r.mode === 'pitstop' && p.in_pits) return '<span class="pill pill-warn plain">In the pits</span>';
  if (r.mode === 'pitstop') return p.pit_lap ? `${p.stop_s.toFixed(1)} s${p.stop_pen_s > 0 ? ` (+${p.stop_pen_s.toFixed(1)})` : ''}` : p.finished ? 'no stop' : '–';
  if (r.mode === 'relay' || r.mode === 'pursuit') return p.team_done ? clock(p.team_s) : r.mode === 'relay'
    ? `${['waiting', 'flying', 'done'][p.leg] || '–'}${r.rounds > 1 && p.leg !== 2 ? ` · round ${Math.min(r.rounds, p.legs_done + 1)}/${r.rounds}` : ''}` : `${p.team_laps} team laps`;
  if (r.mode === 'best3') return p.best3_s ? p.best3_s.toFixed(2) : '–';
  if (isOpen(r.mode)) return secs(p.best_s);
  if (r.mode === 'elimination') return p.out_round ? `out R${p.out_round}` : `${p.round_laps} this round`;
  if (!lead || p === lead) return p.laps ? 'Leader' : '–';
  const at = x => (x.passes || []).filter(q => q.counted).map(q => q.t);
  const a = at(p), b = at(lead);
  if (!p.laps || a.length < 2) return '–';
  const k = a.length - 1;
  return k < b.length ? `+${(a[k] - b[k]).toFixed(2)}` : '–';
}

// A pilot's laps from /api/race, in order: each lap's time (pass to pass), when it ended (s since the start), its
// number, and the pass that ended it (to void it). Voided laps are in too (void: true; Restore counts them again).
// Unlimited: a pass after a break (landed, took off again) starts again: no lap.
function lapList(p) {
  const ps = p.passes || [], lt = p.lap_times || [];
  const at = p.lap_at || ps.filter(q => q.counted && !q.removed).slice(1).map(q => q.t);  // (saved / demo races: no lap_at)
  const out = [];
  let prev = null;
  ps.forEach((q, i) => {
    if (q.removed) {
      if (!q.early && prev != null) out.push({void: true, i, at: q.t, t: q.t - prev, manual: q.manual});
      return;
    }
    if (!q.counted) return;
    const k = at.findIndex(x => Math.abs(x - q.t) < 0.002);
    if (k >= 0 && lt[k] != null) out.push({n: k + 1, t: lt[k], at: q.t, i, manual: q.manual});
    prev = q.t;
  });
  return out;
}
// ---- the pilot's quad (Slots, Timing, Race): which of their quads they fly now, picked from a list; + New quad
// (starting from the timing now), Save (the timing now into it), Rename, Delete, and when it was last saved. The
// gate timing (and RotorHazard node levels) of the quad picked goes onto the pilot's slot; changes made anywhere
// are saved into it by themselves a moment later. Re-reads itself every few seconds while on screen.
function quadPicker(host, slot, o = {}) {
  let last = '', busy = false, dirty = false;
  // what the status says: unsaved changes (Save lit), or when it was saved
  const st = cur => dirty ? '<span class="qp-dirty">unsaved changes</span>' : cur ? `saved ${when(cur.updated)}` : 'not saved yet';
  const saveCls = cur => dirty || !cur ? 'btn-primary' : 'btn-ghost';
  const when = s => (s ? String(s).slice(11, 16) : '');
  async function draw(force) {
    if (!host.isConnected || busy) return;
    const d = await get(`/api/quads/${slot}`).catch(() => null);
    if (!d || !host.isConnected) return;
    dirty = !!d.dirty;
    const key = JSON.stringify([d.pilot_id, d.quad, d.dirty, d.quads.map(x => [x.id, x.name, x.updated])]);
    if (!force && (key === last || host.contains(document.activeElement))) return;
    last = key;
    if (!d.pilot_id) {
      host.innerHTML = `<span class="faint qp-none">${o.compact || o.inline ? 'Guest: no quads' : 'A guest (typed-in name): pick the pilot from the pilot list to keep their quads.'}</span>`;
      return;
    }
    const cur = d.quads.find(x => x.active);
    const opts = `${cur ? '' : '<option value="0" selected>No quad yet</option>'}${d.quads.map(x => `<option value="${x.id}" ${x.active ? 'selected' : ''}>${esc(x.name)}</option>`).join('')}<option value="new">+ New quad…</option>`;
    if (o.inline) {  // a race card: Quad, the list and Save on one line (rename / delete on the Timing page)
      host.innerHTML = `<div class="row tight qp-inline"><span class="faint">Quad</span><select class="select qp-sel" title="The quad this pilot flies: its gate timing is used">${opts}</select>
          <button class="btn btn-sm ${saveCls(cur)}" data-qp="save" title="Save the gate timing now into ${cur ? esc(cur.name) : 'a new quad'}">Save</button>
          ${dirty ? '<span class="qp-dirty">unsaved</span>' : ''}</div>`;
      return;
    }
    if (o.minimal) {  // the Slots table: the list and Save; rename / delete on the Timing and Race pages
      host.innerHTML = `<div class="qp-min"><div class="row tight" style="flex-wrap:nowrap"><select class="select qp-sel" title="The quad this pilot flies: its gate timing is used">${opts}</select>
          <button class="btn btn-sm ${saveCls(cur)}" data-qp="save" title="Save the gate timing now into ${cur ? esc(cur.name) : 'a new quad'}">Save</button></div>
        <span class="faint qp-st">${st(cur)}</span></div>`;
      return;
    }
    host.innerHTML = `<div class="qp row tight"><span class="faint">Quad</span>
        <select class="select qp-sel" title="The quad this pilot flies: its gate timing is used">${cur ? '' : '<option value="0" selected>No quad yet</option>'}
          ${d.quads.map(x => `<option value="${x.id}" ${x.active ? 'selected' : ''}>${esc(x.name)}</option>`).join('')}<option value="new">+ New quad…</option></select>
        <button class="btn btn-sm ${saveCls(cur)}" data-qp="save" title="Save the gate timing now into ${cur ? esc(cur.name) : 'a new quad'}">Save</button>
        ${cur ? `<button class="btn btn-sm btn-ghost" data-qp="ren" title="Rename ${esc(cur.name)}">Rename</button><button class="btn btn-sm btn-ghost" data-qp="del" title="Delete ${esc(cur.name)}">Delete</button>` : ''}
        <span class="faint qp-st">${st(cur)}</span></div>`;
  }
  const act = async (verb, body) => {
    busy = true;
    try { await post(`/api/quads/${slot}/${verb}`, body); } catch (e) { toast(e.body?.error || 'Not possible right now'); } finally { busy = false; }
    await draw(true);
    o.onChange?.();
  };
  host.addEventListener('change', async e => {
    if (!e.target.matches('.qp-sel')) return;
    const v = e.target.value;
    if (v === 'new') {
      const n = (host.querySelectorAll('.qp-sel option').length - 1);
      const name = await ask({title: 'A new quad', text: 'It starts with the timing set now. Name:', input: `Quad ${n + (host.querySelector('.qp-sel option[value="0"]') ? 0 : 1)}`, ok: 'Add'});
      if (name) await act('new', {name});
      else draw(true);
      return;
    }
    if (Number(v) > 0) {
      const to = e.target.selectedOptions[0].textContent;
      if (dirty && !await ask({title: `Switch to ${to}?`, text: 'The timing has changes not saved to the quad flying now: they are lost. Press <b>Save</b> first to keep them.', ok: `Switch to ${to}`})) return draw(true);
      await act('use', {quad: Number(v)});
      toast('Timing from ' + to);
    }
  });
  host.addEventListener('click', async e => {
    const b = e.target.closest('[data-qp]');
    if (!b) return;
    const sel = host.querySelector('.qp-sel'), id = Number(sel?.value) || 0, name = sel?.selectedOptions[0]?.textContent || '';
    if (b.dataset.qp === 'save') { await act('save', {}); toast(id ? `Saved to ${name}` : 'Saved to a new quad'); }
    else if (b.dataset.qp === 'ren' && id) { const nm = await ask({title: 'Rename the quad', input: name, ok: 'Rename'}); if (nm) await act('rename', {quad: id, name: nm}); }
    else if (b.dataset.qp === 'del' && id && await ask({title: `Delete ${name}?`, text: 'Its saved timing goes; the slot keeps the settings it has now.', ok: 'Delete', danger: true})) await act('delete', {quad: id});
  });
  draw(true);
  const stop = every(2000, () => draw(false), () => host.isConnected);
  return {refresh: () => draw(true), stop};
}
const isOpen = m => m === 'practice' || m === 'unlimited';  // no finish: ranked by best lap
const SESSION = {unlimited: 'Unlimited', elimination: 'Elimination'};
// elimination: "one out every 2:00" | "one out every lap" / "every 2 laps", and the grace laps
const elimText = s => `Elimination · one out every ${s.by_laps ? (s.out_every > 1 ? `${s.out_every} laps` : 'lap') : clock(s.every_s).replace(/\.\d$/, '')}${s.grace > 0 ? ` · ${s.grace} grace lap${s.grace === 1 ? '' : 's'}` : ''}`;
const sessionText = s => (s?.kind === 'elimination' ? elimText({by_laps: s.elim_by === 'laps', out_every: s.out_every, every_s: s.every_s, grace: s.grace}) : s?.kind === 'unlimited' ? 'Unlimited · pilots come and go'
  : FUN[s?.kind] ? formatText({mode: s.kind, laps: s.laps, time_s: s.time_s, rounds: s.rounds, limit_s: s.limit_s, step_s: s.step_s, need: s.need}) : '');

views.race = el => {
  let alive = true, stream = null, streamKey = '', cardSig = '', setupTab = null, sigs = {};
  const heatList = {id: 0, key: '', show: null};  // the Event heat tab's list (redrawn as the day moves on)
  const graphs = {};  // each card's gate graph (drag the enter / exit lines): slot -> {gg, cfg, gen, on}
  el.innerHTML = `
    <div class="view-head"><a class="btn btn-sm btn-ghost hidden" id="rback" title="Back to race control for this event"></a><h1>Race</h1><span class="sub" id="rlabel"></span><div class="spacer"></div>
      <span class="pill" id="rphase"></span><span class="race-clock" id="rclock" style="font-size:var(--fs-xl)"></span></div>
    <details class="card rc-setup" id="rsetup"><summary class="card-h"><h3>What's racing</h3><span class="faint" id="rnow"></span>
      <div class="spacer"></div><span class="faint rc-change">Change</span></summary>
      <div class="card-b stack">
        <div class="seg seg-wrap" id="rtabs"><button data-t="heat">Event heat</button><button data-t="quick">Quick race</button><button data-t="unlimited">Unlimited</button>
          <button data-t="elimination">Elimination</button>${Object.entries(FUN).map(([k, x]) => `<button data-t="${k}">${esc(x.name)}</button>`).join('')}</div>
        <div id="rtab" class="stack"></div></div></details>
    <div class="actionbar rc-bar" id="rbar"></div>
    <div class="rc-grid" id="rgrid"></div>
    <div class="card hidden" id="radd"></div>
    <div class="rc-cols">
      <div class="card" id="rstand-card"><div class="card-h"><h3 id="rstand-t">Standings</h3><div class="spacer"></div><span class="faint" id="rfmt"></span></div>
        <div class="card-b flush"><table class="table rc-stand"><thead><tr><th class="c">Pos</th><th>Pilot</th><th class="r" id="rlapk">Laps</th><th class="r" title="From the start tone to the first gate pass">Gate</th><th class="r">Last</th><th class="r">Best</th>
          <th class="r" id="rkey">Gap</th><th class="r">Lap times <span class="faint">newest right</span></th></tr></thead><tbody id="rstand"></tbody></table></div></div>
      <div class="card" id="rlog-card"><div class="card-h"><h3>Lap log</h3><span class="faint">newest first</span><div class="spacer"></div>
        <span class="rc-key"><i class="k-pb"></i>pilot's best <i class="k-fast"></i>fastest</span></div><div class="card-b flush rc-log" id="rlog"></div></div>
    </div>
    <div class="card hidden" id="rrh-card"><div class="card-h"><h3>RotorHazard</h3><span id="rrh-st"></span><div class="spacer"></div><a class="btn btn-sm btn-ghost" href="#/timing/rh">Tune RotorHazard</a></div>
      <div class="card-b flush" id="rrh"></div></div>
    <details class="card"><summary class="card-h"><h3>Broadcast overlays (OBS)</h3></summary><div class="card-b stack">
      <div class="row tight"><span class="mono">${esc(location.origin)}/overlay/auto</span><button class="btn btn-sm btn-ghost" data-copy="/overlay/auto">Copy</button>
        <span class="faint">one source for the day: up next, countdown, timing tower, result (?only=hud ...)</span></div>
      <div class="row tight"><span class="mono">${esc(location.origin)}/overlay/race</span><button class="btn btn-sm btn-ghost" data-copy="/overlay/race">Copy</button>
        <span class="faint">standings only</span></div>
      <p class="hint">OBS: Sources → + → Browser, 1920 × 1080, above the video feeds (transparent). Pilot cameras: the Slots page.</p></div></details>`;
  for (const b of $$('[data-copy]', el)) b.onclick = e => { e.preventDefault(); copy(location.origin + b.dataset.copy).then(() => toast('Copied')); };
  const act = (a, body) => post('/api/flow/' + a, body).then(j => { S.flow = j; update(true); }).catch(() => toast('Not possible right now'));
  const edit = (verb, slot, body) => post(`/api/result/${verb}/${slot}`, body).then(j => { S.race = j; update(true); })
    .catch(e => toast(e.body?.error || 'Not possible right now'));

  // ---------------- what's racing
  // a fun mode (each its own tab): its laps or time, and each pilot's team (relay, pursuit) or called lap time (target)
  function funForm(host, cur) {
    const ss = S.state?.session || {};
    const on = ss.kind === cur, f = FUN[cur];
    const laps = ss.laps || 3, time = Math.round(ss.time_s || 180);
    const times = [60, 90, 120, 180, 240, 300, 420, 600];
    // a new row's team: the one the slot had, else A, B, A, B ...
    const extra = f.teams ? (k, i) => `<div class="seg" data-team style="align-self:end">${TEAMS.map((tn, t) => `<button data-tv="${t + 1}" class="${((ss.team?.[k] > 0 ? ss.team[k] : (i % 2) + 1) === t + 1) ? 'on' : ''}">Team ${tn}</button>`).join('')}</div>`
      : cur === 'target' ? k => `<label class="field"><span>Target lap (s)</span><input class="input num" type="number" min="1" max="600" step="0.1" data-target value="${ss.target?.[k] > 0 ? ss.target[k] : ''}" placeholder="e.g. 22.5" style="width:100px"></label>`
      : cur === 'mirror' ? k => `<div class="seg" data-leadseg style="align-self:end"><button data-lead class="${(ss.leader || 1) === k ? 'on' : ''}" title="The pilot the others copy">Leader</button></div>`
      : () => '';
    // each mode's own settings
    const num = (id, label, v, min, max, step, w = 80, title = '') => `<label class="field"><span${title ? ` title="${esc(title)}"` : ''}>${label}</span><input class="input num" id="${id}" type="number" min="${min}" max="${max}" step="${step}" value="${v}" style="width:${w}px"></label>`;
    const lapsF = (label = 'Laps') => num('flaps', label, laps, 1, 20, 1, 70);
    const timeF = `<label class="field"><span>Race length</span><select class="select" id="ftime">${times.map(s => `<option value="${s}" ${s === time ? 'selected' : ''}>${clock(s).replace(/\.\d$/, '')}</option>`).join('')}
        ${times.includes(time) ? '' : `<option value="${time}" selected>${time} s</option>`}</select></label>`;
    const lim = ss.limit_s || 30, step = ss.step_s ?? 1;
    const fields = {
      koth: timeF,
      streak: timeF + num('flimit', 'Lap time to beat (s)', lim, 1, 600, 0.5, 90, 'A lap faster than this adds to the streak'),
      relay: `${lapsF('Laps per leg')}${num('frounds', 'Rounds', ss.rounds || 1, 1, 10, 1, 70, 'How many times each pilot flies a leg: 2 = A, B, A, B')}
        <span class="faint" id="frelay" style="align-self:end;padding-bottom:9px"></span>`,
      pitstop: lapsF() + num('flimit', 'Longest stop (s)', lim, 1, 600, 1, 90, 'Battery out for longer than this (video off) costs the extra seconds'),
      clock: num('flimit', 'Lap 1 limit (s)', lim, 1, 600, 0.5, 90) + num('fstep', 'Shrinks each lap (s)', step, 0, 60, 0.1, 90)
        + '<span class="faint" id="fclock" style="align-self:end;padding-bottom:9px"></span>',
      gauntlet: lapsF('Laps a race') + `<label class="field"><span title="Wins in a row the champion needs to take the gauntlet">To win</span><select class="select" id="fneed">
          <option value="0">Beat everyone in a row</option>${[1, 2, 3, 4, 5].map(n => `<option value="${n}" ${ss.need === n ? 'selected' : ''}>${n} in a row</option>`).join('')}</select></label>`,
    }[cur] ?? lapsF();
    host.innerHTML = `<p class="hint" style="margin:0">${esc(f.what)}</p>
      ${cur === 'gauntlet' && ss.kind === 'gauntlet' ? gauntletSummary(ss) : ''}
      ${pilotRows({min: f.teams || cur === 'gauntlet' || cur === 'mirror' ? 2 : 1, max: 8, pre: slotRows(), count: 4, extra})}
      <div class="row">${fields}
        <div class="spacer"></div>${on && cur === 'gauntlet' ? '<button class="btn btn-ghost" data-r="sess" data-kind="gauntlet" data-restart style="align-self:end">Start again</button>' : ''}${on ? `<span class="pill pill-accent plain" style="align-self:end">${esc(f.name)} is set</span><button class="btn btn-ghost" data-r="sessoff" style="align-self:end">Turn off</button>` : ''}
        <button class="btn ${on ? '' : 'btn-primary'}" data-r="sess" data-kind="${cur}" style="align-self:end">${on ? 'Save' : `Use ${esc(f.name)}`}</button></div>`;
    pilotRowsInit(host);
    if (cur === 'relay') {  // the plan in words: "Each pilot flies 2 laps, twice (4 laps each)"
      const say = () => {
        const l = Math.max(1, Number($('#flaps', host).value) || 1), n = Math.max(1, Number($('#frounds', host).value) || 1);
        const times = n === 1 ? 'once' : n === 2 ? 'twice' : `${n} times`;
        $('#frelay', host).textContent = `Each pilot flies ${l} lap${l === 1 ? '' : 's'} ${times}${n > 1 ? ` (${l * n} laps each)` : ''}`;
      };
      $('#flaps', host).oninput = $('#frounds', host).oninput = say;
      say();
    }
    if (cur === 'clock') {  // the limits in words: "30, 29, 28 ... s"
      const say = () => {
        const a = Math.max(1, Number($('#flimit', host).value) || 30), d = Math.max(0, Number($('#fstep', host).value) || 0);
        const l = [0, 1, 2].map(k => Math.max(1, a - k * d)).map(x => Number(x.toFixed(1)));
        $('#fclock', host).textContent = `Laps under ${l.join(', ')} … s`;
      };
      $('#flimit', host).oninput = $('#fstep', host).oninput = say;
      say();
    }
  }
  // the gauntlet so far: the champion with their run, who is next, everyone's wins
  function gauntletSummary(ss) {
    const g = ss.gauntlet || {}, q = g.queue || [], nm = s => usedSlots().find(x => x.slot === s)?.name || `Slot ${s}`;
    if (q.length < 2) return '';
    const champ = q[0];
    return `<div class="rc-casual"><div class="row" style="gap:var(--s5);flex-wrap:wrap">
      ${g.winner ? `<span class="pill pill-accent plain">${esc(nm(g.winner))} won the gauntlet</span>` : `<div><span class="faint">Champion</span> <b>${esc(nm(champ.slot))}</b> <span class="faint">${champ.run} in a row of ${g.need}</span></div>
        <div><span class="faint">Next up</span> <b>${esc(nm(q[1].slot))}</b></div>`}
      <div class="spacer"></div><span class="faint">${g.races} race${g.races === 1 ? '' : 's'} · wins: ${q.map(p => `${esc(nm(p.slot))} ${p.wins}`).join(', ')}</span></div></div>`;
  }
  async function tab(t) {
    setupTab = t;
    $$('#rtabs button', el).forEach(b => b.classList.toggle('on', b.dataset.t === t));
    const host = $('#rtab', el);
    if (t === 'quick') return quickForm(host);
    if (FUN[t]) return funForm(host, t);
    if (t === 'unlimited' || t === 'elimination') {
      const ss = S.state?.session || {}, on = ss.kind === t, unl = t === 'unlimited';
      const every = Math.round(ss.every_s || 120), gap = Math.round(ss.max_lap_s ?? 60);
      host.innerHTML = `<p class="hint" style="margin:0">${unl
          ? 'Open flying with no time or lap limit. No race start: lap times are called out from the first pass. Add or remove pilots at any time while it runs (the red × on a card or <b>Add a pilot</b> below the cards).'
          : 'Everyone below races, down to one winner. <b>By time:</b> after each round the pilot with the fewest laps <b>in that round</b> hears the buzzer and is out. <b>By laps</b> (miss and out): the last pilot to complete the lap is out. Either way the voice says who ("Alex, you are eliminated. 3 pilots left."). Grace laps: nobody goes out until the first pilot has flown them.'}</p>
        ${pilotRows({min: unl ? 1 : 2, max: 8, pre: slotRows(), count: 4})}
        <div class="row">${unl
          ? `<label class="field"><span title="A longer gap between two passes is a break (landed and took off again), not a lap">Break after (s)</span>
              <input class="input num" id="sgap" type="number" min="0" max="600" step="5" value="${gap}" style="width:90px"></label>`
          : `<label class="field"><span>Who goes out</span><select class="select" id="sby">
              <option value="time" ${ss.elim_by !== 'laps' ? 'selected' : ''}>Fewest laps in a round (by time)</option>
              <option value="laps" ${ss.elim_by === 'laps' ? 'selected' : ''}>Last to finish the lap (by laps)</option></select></label>
            <label class="field" id="severyf"><span>One out every</span><select class="select" id="severy">${[60, 90, 120, 150, 180, 240, 300, 360, 420, 480, 540, 600].map(s => `<option value="${s}" ${s === every ? 'selected' : ''}>${clock(s).replace(/\.\d$/, '')}</option>`).join('')}
              ${[60, 90, 120, 150, 180, 240, 300, 360, 420, 480, 540, 600].includes(every) ? '' : `<option value="${every}" selected>${every} s</option>`}</select></label>
            <label class="field" id="soutf"><span>One out every</span><select class="select" id="sout">${[1, 2, 3, 4, 5].map(n => `<option value="${n}" ${n === (ss.out_every || 1) ? 'selected' : ''}>${n === 1 ? 'lap' : `${n} laps`}</option>`).join('')}</select></label>
            <label class="field"><span title="Laps nobody can go out in, counted by the first pilot to fly them">Grace laps</span><select class="select" id="sgrace">${[0, 1, 2, 3].map(n => `<option value="${n}" ${n === (ss.grace || 0) ? 'selected' : ''}>${n === 0 ? 'None' : n}</option>`).join('')}</select></label>`}
          <div class="spacer"></div>${on ? `<span class="pill pill-accent plain">${SESSION[t]} is set</span><button class="btn btn-ghost" data-r="sessoff" style="align-self:end">Turn off</button>` : ''}
          <button class="btn ${on ? '' : 'btn-primary'}" data-r="sess" data-kind="${t}" style="align-self:end">${on ? 'Save' : `Use ${SESSION[t]}`}</button></div>`;
      pilotRowsInit(host);
      const by = $('#sby', host);
      if (by) (by.onchange = () => { $('#severyf', host).classList.toggle('hidden', by.value === 'laps'); $('#soutf', host).classList.toggle('hidden', by.value !== 'laps'); })();
      return;
    }
    // event heat: pick an event, then a heat
    const evs = await get('/api/events').catch(() => []);
    let evId = (() => { try { return Number(localStorage.getItem('race.event')); } catch { return 0; } })() || S.state?.heat?.event_id || evs[0]?.id;
    if (!evs.some(e => e.id === evId)) evId = evs[0]?.id;
    host.innerHTML = evs.length ? `<div class="row"><label class="field" style="min-width:240px"><span>Event</span><select class="select" id="revent">
        ${evs.map(e => `<option value="${e.id}" ${e.id === evId ? 'selected' : ''}>${esc(e.name)} · ${esc(e.date)}</option>`).join('')}</select></label>
        <a class="btn btn-ghost" href="#/events/${evId}" id="reventlink" style="align-self:end">Open event</a></div><div id="rheats" class="stack"></div>`
      : `<p class="hint">No events yet: <a href="#/events">create one</a>, or use a quick race.</p>`;
    // the loaded heat and the heats still to fly first (the same order as Load next: the loaded heat's kind first),
    // then bracket heats still waiting for their pilots, then the flown ones folded away. Redrawn as the day moves on.
    const showHeats = async id => {
      try { localStorage.setItem('race.event', id); } catch { /* private window */ }
      heatList.id = id;
      $('#reventlink', el).href = `#/events/${id}`;
      const ev = await get(`/api/events/${id}`);
      if (!alive || setupTab !== 'heat' || heatList.id !== id || !$('#rheats', el)) return;
      const loaded = ev.heats.find(h => h.heat.id === ev.loaded_heat), kind = loaded?.heat.kind;
      const open = ev.heats.filter(h => h.pilots.length && h.heat.status !== 'done' && h !== loaded)
        .sort((a, b) => (a.heat.kind !== kind) - (b.heat.kind !== kind));
      const next = open[0], flown = ev.heats.filter(h => h.pilots.length && h.heat.status === 'done' && h !== loaded);
      const waiting = ev.heats.filter(h => h.heat.places && !h.pilots.length && h.heat.status !== 'done');
      const card = h => {
        const on = h === loaded, done = h.heat.status === 'done';
        return `<div class="rc-heat${on ? ' on' : ''}${h === next ? ' next' : ''}"><div><b>${esc(heatTitle(h))}</b>
          ${on ? `<span class="pill pill-accent plain">Loaded${done ? ' · done' : ''}</span>` : done ? '<span class="pill pill-good plain">Done</span>' : h === next ? '<span class="pill plain">Next</span>' : ''}</div>
          <div class="faint">${h.pilots.map(p => esc(p.name)).join(' · ')}</div>
          ${on ? '' : `<button class="btn btn-sm ${h === next ? 'btn-primary' : ''}" data-heat="${h.heat.id}">${done ? 'Load again' : 'Load'}</button>`}</div>`;
      };
      const wait = h => `<div class="rc-heat wait"><div><b>${esc(heatTitle(h))}</b></div>
        <div class="faint">waits for ${h.sources.filter(s => s.from_number).map(s => esc(s.from_label)).filter((v, i, a) => a.indexOf(v) === i).join(' and ') || 'qualifying'}</div></div>`;
      const wasOpen = $('#rflown', el)?.open;
      const top = [loaded, ...open].filter(Boolean);
      $('#rheats', el).innerHTML = top.length || flown.length || waiting.length
        ? `${top.length ? `<div class="rc-heats">${top.map(card).join('')}</div>` : '<p class="hint" style="margin:0">Every heat with pilots is flown.</p>'}
          ${waiting.length ? `<div class="rc-heats">${waiting.map(wait).join('')}</div>` : ''}
          ${flown.length ? `<details id="rflown" ${wasOpen ? 'open' : ''}><summary class="faint" style="cursor:pointer">Flown (${flown.length}): load one again</summary>
            <div class="rc-heats" style="margin-top:var(--s2)">${flown.map(card).join('')}</div></details>` : ''}`
        : `<p class="hint">This event has no heats with pilots yet: <a href="#/events/${id}">generate a round</a>.</p>`;
    };
    heatList.show = showHeats;
    if (evId) {
      $('#revent', el).onchange = e => showHeats(Number(e.target.value));
      showHeats(evId);
    }
  }
  // ---------------- the pilots of a race: the same rows for every kind of race (Quick race, Unlimited, Elimination,
  // the fun modes): a pilot from the pilot list or a guest, a channel (Auto: planned around the others), + Add a
  // pilot and × between `min` and `max` pilots. Row k goes into slot k. pre: the rows to start with ({id, name,
  // channel}); extra(k, i): more fields on a row (a team, a target lap). rowsBody() reads them back for the server.
  function pilotRows({min = 1, max = 8, pre = [], count = 0, extra = () => '', single = false}) {
    const pilots = quickForm.pilots || [];
    if (!quickForm.pilots && !pilotRows.loading) {  // the pilot list, once: then this form again
      pilotRows.loading = true;
      get('/api/db/pilots').then(p => { quickForm.pilots = p; pilotRows.loading = false; if (setupTab) tab(setupTab); }).catch(() => { pilotRows.loading = false; });
    }
    const chOpts = '<option value="">Auto channel</option>' + channelOptions(0).replace(/ selected/g, '');
    const row = (k, p = {}) => {
      const guest = !!p.name && !p.id;
      return `<div class="row" data-k="${k}" data-pre-c="${esc(p.channel || '')}"><label class="field" style="flex:0 1 240px;min-width:160px"><span>${single ? 'Pilot' : `Pilot ${k}`}</span>
        <select class="select" data-q="p"><option value="">Choose…</option>${pilots.map(x => `<option value="${x.id}" ${p.id && x.id === p.id ? 'selected' : ''}>${esc(x.name)}${x.callsign ? ` · ${esc(x.callsign)}` : ''}</option>`).join('')}
        <option value="guest" ${guest ? 'selected' : ''}>Guest (type a name)</option></select></label>
      <label class="field${guest ? '' : ' hidden'}" data-guest style="flex:0 1 180px;min-width:120px"><span>Guest name</span><input class="input" data-q="n" maxlength="40" value="${guest ? esc(p.name) : ''}"></label>
      <label class="field"><span>Channel</span><select class="select" data-q="c">${chOpts}</select></label>
      ${extra(k, k - 1)}${max > min ? '<button class="btn btn-ghost" data-qrm title="Take this pilot out of the race" style="align-self:end">×</button>' : ''}</div>`;
    };
    quickForm.row = k => row(k);  // + Add a pilot
    const n = Math.min(max, Math.max(min, pre.length || count || min));
    return `<div id="qrows" class="stack" data-min="${min}" data-max="${max}">${Array.from({length: n}, (_, i) => row(i + 1, pre[i])).join('')}</div>
      ${max > min ? '<div class="row"><button class="btn btn-sm" data-qadd>+ Add a pilot</button><span class="faint" id="qcount"></span></div>' : ''}`;
  }
  // after the rows are on the page: each row's channel as it was, the count and the buttons
  function pilotRowsInit(host) {
    for (const r of $$('#qrows [data-k]', host)) if (r.dataset.preC) $('[data-q=c]', r).value = r.dataset.preC;
    qRenumber();
  }
  // the rows as the server takes them: count, p1 (pilot id), n1 (guest name), c1 (channel), ...
  function rowsBody(host) {
    const rows = $$('#qrows [data-k]', host), body = {count: rows.length};
    rows.forEach((row, i) => {
      const k = i + 1, p = $('[data-q=p]', row).value;
      body[`p${k}`] = p && p !== 'guest' ? Number(p) : 0;
      body[`n${k}`] = p === 'guest' ? $('[data-q=n]', row).value.trim() : '';
      body[`c${k}`] = $('[data-q=c]', row).value;
    });
    return body;
  }
  // the pilots in the slots now, as rows to start from
  const slotRows = () => usedSlots().map(s => ({id: s.pilot_id || 0, name: s.name, channel: s.channel}));
  function quickForm(host) {
    const mode = quickForm.mode || S.state?.casual?.mode || 'solo';
    const c = S.state?.casual;
    const pre = c?.on && c.mode === mode ? c.pilots.map(p => ({id: p.id || 0, name: p.name, channel: p.channel})) : [];
    const lim = mode === 'race' ? {min: 2, max: 8, count: 4} : mode === 'duel' ? {min: 2, max: 2} : {min: 1, max: 1, single: true};
    host.innerHTML = `<div id="qsum"></div><div class="seg" id="qmode"><button data-m="solo" class="${mode === 'solo' ? 'on' : ''}">Solo</button><button data-m="duel" class="${mode === 'duel' ? 'on' : ''}">1v1</button>
        <button data-m="race" class="${mode === 'race' ? 'on' : ''}">Race</button></div>
      ${pilotRows({...lim, pre})}
      <div class="row"><label class="field"><span>Format</span><select class="select" id="qfmt"><option value="laps">First to N laps</option>
        <option value="best3">Fastest 3 consecutive laps</option><option value="timed">Most laps in the time</option><option value="practice">Practice (no finish)</option></select></label>
        <label class="field"><span>Laps</span><input class="input num" id="qlaps" type="number" min="1" max="20" value="3" style="width:70px"></label>
        <label class="field"><span>Time (s)</span><input class="input num" id="qtime" type="number" min="10" max="900" step="10" value="120" style="width:80px"></label>
        <label class="row tight faint" style="align-self:end;height:36px" title="First to N laps: the race also stops at the time; anyone not finished is placed by laps done"><input type="checkbox" class="check" id="qcap"> Time limit</label>
        ${mode === 'duel' ? '<label class="field"><span>Series</span><select class="select" id="qbo"><option value="1">One race</option><option value="3">Best of 3</option><option value="5">Best of 5</option></select></label>' : ''}
        <div class="spacer"></div><button class="btn btn-primary" data-r="quick" style="align-self:end">Put in the slots</button></div>`;
    pilotRowsInit(host);
    casualSummary();
  }
  // the pilot rows: numbered 1..N (the slots), the count, Add off at the most, × off at the fewest
  function qRenumber() {
    const box = $('#qrows', el);
    if (!box) return;
    const rows = $$('[data-k]', box), min = Number(box.dataset.min || 1), max = Number(box.dataset.max || 8);
    rows.forEach((r, i) => { r.dataset.k = i + 1; if (max > 1) $('.field span', r).textContent = `Pilot ${i + 1}`; });
    const add = $('[data-qadd]', el);
    if (add) add.disabled = rows.length >= max;
    $$('[data-qrm]', el).forEach(b => { b.disabled = rows.length <= min; });
    if ($('#qcount', el)) $('#qcount', el).textContent = `${rows.length} pilot${rows.length === 1 ? '' : 's'}${rows.length >= 8 ? ' (every slot)' : ''}`;
  }
  function casualSummary() {
    const host = $('#qsum', el), c = S.state?.casual;
    if (!host) return;
    let html = '';
    if (c?.on) {
      const need = Math.floor(c.best_of / 2) + 1;
      html = `<div class="rc-casual"><div class="row" style="gap:var(--s5)">${c.pilots.map((p, i) => `${i ? `<span class="faint">${c.mode === 'race' ? '·' : 'v'}</span>` : ''}<div>
          <b>${esc(p.name)}</b> <span class="faint">${esc(p.channel)}${p.pb ? ` · PB ${p.pb.toFixed(2)}` : ''}</span>
          ${(c.mode === 'duel' && c.best_of > 1) || (c.mode === 'race' && c.races) ? `<span class="rc-wins${c.mode === 'duel' && p.wins >= need ? ' won' : ''}" title="Wins">${p.wins}</span>` : ''}</div>`).join('')}
        <div class="spacer"></div><span class="faint">${esc(formatText({mode: c.fmt, laps: c.laps, time_s: c.time_s, cap_s: c.cap_s}))}${c.mode === 'duel' && c.best_of > 1 ? ` · best of ${c.best_of}` : ''}</span></div>
        ${c.winner ? `<span class="pill pill-accent plain">${esc(c.winner)} ${c.best_of > 1 ? 'wins the series' : 'wins'}</span>` : ''}
        <div class="row tight">${c.mode !== 'solo' && c.races ? '<button class="btn btn-sm btn-ghost" data-qa="reset">Reset score</button>' : ''}
          <button class="btn btn-sm btn-ghost" data-qa="end">End quick race</button><span class="faint">or set up a new one below</span></div></div>`;
    }
    if (host.innerHTML !== html) host.innerHTML = html;
  }
  el.addEventListener('click', async e => {
    const qa = e.target.closest('[data-qa]')?.dataset.qa;
    if (qa) { await post('/api/casual/' + qa); pollState(); return; }
    // Race: pilot rows added / taken out in place (what is already chosen stays), then numbered again
    if (e.target.closest('[data-qadd]')) {
      const box = $('#qrows', el);
      if ($$('[data-k]', box).length < Number(box.dataset.max || 8)) box.insertAdjacentHTML('beforeend', quickForm.row($$('[data-k]', box).length + 1));
      return qRenumber();
    }
    if (e.target.closest('[data-qrm]')) {
      if ($$('#qrows [data-k]', el).length > Number($('#qrows', el).dataset.min || 1)) e.target.closest('[data-k]').remove();
      return qRenumber();
    }
    const ld = e.target.closest('[data-lead]');  // mirror: the leader (one)
    if (ld) { $$('[data-lead]', el).forEach(x => x.classList.toggle('on', x === ld)); return; }
    const tv = e.target.closest('[data-tv]');  // a pilot's team (relay, pursuit)
    if (tv) { $$('[data-tv]', tv.parentElement).forEach(x => x.classList.toggle('on', x === tv)); return; }
    const m = e.target.closest('#qmode [data-m]');
    if (m) { quickForm.mode = m.dataset.m; quickForm($('#rtab', el)); return; }
    const t = e.target.closest('#rtabs [data-t]');
    if (t) { tab(t.dataset.t); return; }
    const h = e.target.closest('[data-heat]');
    if (h && e.target.closest('#rheats')) {
      try { await post(`/api/heats/${h.dataset.heat}/load`); toast('Heat loaded: the slots retune'); pollState(); tab('heat'); }
      catch (err) { toast(err.body?.error || 'Could not load the heat'); }
      return;
    }
    const r = e.target.closest('[data-r]')?.dataset.r;
    if (r === 'sess' || r === 'sessoff') {
      const kind = r === 'sessoff' ? '' : e.target.closest('[data-r]').dataset.kind, host = $('#rtab', el);
      const body = {kind};
      if (kind && $('#qrows', host)) Object.assign(body, rowsBody(host));  // the pilots, as Quick race picks them
      if ($('#severy', host)) body.every_s = Number($('#severy', host).value);
      if ($('#sby', host)) body.elim_by = $('#sby', host).value;
      if ($('#sout', host)) body.out_every = Number($('#sout', host).value);
      if ($('#sgrace', host)) body.grace = Number($('#sgrace', host).value);
      if ($('#sgap', host)) body.max_lap_s = Number($('#sgap', host).value) || 0;
      if (FUN[kind]) {  // a fun mode: laps or time, teams, targets (by slot)
        if ($('#flaps', host)) body.laps = Math.min(20, Math.max(1, Number($('#flaps', host).value) || 3));
        if ($('#ftime', host)) body.time_s = Number($('#ftime', host).value);
        if ($('#frounds', host)) body.rounds = Math.min(10, Math.max(1, Number($('#frounds', host).value) || 1));
        if ($('#flimit', host)) body.limit_s = Number($('#flimit', host).value) || 30;
        if ($('#fstep', host)) body.step_s = Math.max(0, Number($('#fstep', host).value) || 0);
        if ($('#fneed', host)) body.need = Number($('#fneed', host).value) || 0;
        const lead = $$('#qrows [data-k]', host).findIndex(row => $('[data-lead].on', row));
        if (kind === 'mirror') body.leader = lead >= 0 ? lead + 1 : 1;
        if (e.target.closest('[data-restart]')) body.restart = true;
        const team = Array(9).fill(0), target = Array(9).fill(0);  // by slot: row k is slot k
        $$('#qrows [data-k]', host).forEach((row, i) => {
          team[i + 1] = Number($('[data-team] button.on', row)?.dataset.tv || 0);
          target[i + 1] = Number($('[data-target]', row)?.value) || 0;
        });
        const n = $$('#qrows [data-k]', host).length;
        if (FUN[kind].teams) {
          body.team = team;
          if (new Set(team.filter(x => x)).size < 2 && n > 1) body.warn = ' (tip: put pilots in at least two teams)';
        }
        if (kind === 'target') {
          body.target = target;
          if (target.slice(1, n + 1).some(x => !(x > 0))) body.warn = ' (some pilots have no target lap time yet)';
        }
      }
      try {
        await post('/api/session', body);
        toast(kind === 'unlimited' ? 'Unlimited: press Start Unlimited' : kind === 'elimination' ? 'Elimination: Start race when ready' : FUN[kind] ? `${FUN[kind].name}: Start race when ready${body.warn || ''}` : 'Turned off');
        await pollState();
        tab(setupTab);
      } catch (err) { toast(err.body?.error || 'Not possible right now'); }
    } else if (r === 'quick') {
      const host = $('#rtab', el), mode = quickForm.mode || 'solo';
      const body = {mode, fmt: $('#qfmt', host).value, laps: Number($('#qlaps', host).value), time_s: Number($('#qtime', host).value), best_of: Number($('#qbo', host)?.value || 1), cap: !!$('#qcap', host)?.checked, ...rowsBody(host)};
      try { await post('/api/casual', body); toast('Pilots in the slots: retuning'); pollState(); }
      catch (err) { toast(err.body?.error || 'Could not set it up'); }
    }
  });
  el.addEventListener('change', e => {
    if (e.target.dataset.q === 'p') {
      const row = e.target.closest('[data-k]');
      $('[data-guest]', row).classList.toggle('hidden', e.target.value !== 'guest');
      const p = (quickForm.pilots || []).find(x => String(x.id) === e.target.value);
      if (p?.channel) $('[data-q=c]', row).value = p.channel;
    }
  });

  // ---------------- the step bar
  // the loaded heat's event: is that heat done, and which heat comes next (re-read after each confirmed race)
  let nextHeat = {key: '', event: 0, next: null, done: false};
  const nextKey = () => `${S.state?.heat?.id}|${S.flow.phase}|${S.race?.phase}|${S.race?.saved || ''}`;
  async function findNext() {
    const key = nextKey(), hd = S.state?.heat;
    if (nextHeat.loading === key || !hd) return;
    nextHeat.loading = key;
    try {
      const ev = await get(`/api/events/${hd.event_id}`), cur = ev.heats.find(h => h.heat.id === hd.id);
      const open = ev.heats.filter(h => h.pilots.length && h.heat.status !== 'done' && h.heat.id !== hd.id);
      // the same kind of heat first (the next bracket heat after a bracket heat), in the order they are flown
      const next = open.find(h => h.heat.kind === cur?.heat.kind) || open[0] || null;
      // nothing left to load: qualifying all flown and no bracket yet -> make it; the bracket decided -> results
      const qh = ev.heats.filter(h => h.heat.kind === 'qualifying');
      const then = next ? '' : ev.event.format !== 'round_robin' && qh.length && qh.every(h => h.heat.status === 'done') && !ev.heats.some(h => h.heat.places) ? 'bracket'
        : ev.bracket_complete || (ev.event.format === 'round_robin' && ev.heats.length && ev.heats.every(h => h.heat.status === 'done')) ? 'results' : '';
      nextHeat = {key, event: hd.event_id, next, then, done: cur?.heat.status === 'done'};
    } catch { nextHeat.loading = ''; return; }
    if (alive) bar();
  }
  function bar() {
    const f = S.flow, ph = f.phase, r = S.race, review = ph === 'results', editing = review && r.reopened;
    const guided = f.guided, order = STEPS.map(s => s[0]);
    const at = ph === 'countdown' ? order.indexOf('staging') : order.indexOf(ph);
    const hd = S.state?.heat, nx = hd && nextHeat.event === hd.event_id ? nextHeat : null;
    // Unlimited (set up, or running): no race start steps
    const unl = ['racing', 'results'].includes(ph) ? r.mode === 'unlimited' : !hd && !S.state?.casual?.on && S.state?.session?.kind === 'unlimited';
    const steps = unl ? '' : STEPS.filter(s => guided || !['video', 'gate', 'review'].includes(s[0]))
      .map(([k, t], i) => { const j = order.indexOf(k); return `<span class="step ${at >= 0 && j < at ? 'done' : j === at ? 'now' : ''}"><i>${at >= 0 && j < at ? '✓' : i + 1}</i>${t}</span>`; }).join('');
    let btns = '';
    const n = usedSlots().length;
    if ((ph === 'idle' || ph === 'finished') && hd) {  // an event heat: back to the event (its bracket), or on to the next heat
      if (!nx || nextHeat.key !== nextKey()) findNext();
      btns = `<span class="faint">${nx?.done ? `<b>${esc(hd.label)}</b> is done.` : `<b>${esc(hd.label)}</b> is loaded.`}</span><div class="spacer"></div>
        <button class="btn btn-lg" data-a="toevent">Back to ${esc(hd.event)}</button>
        ${nx?.next ? `<button class="btn btn-lg ${nx.done ? 'btn-primary' : ''}" data-a="nextheat" data-heat-id="${nx.next.heat.id}">Load next: ${esc(heatTitle(nx.next))}</button>`
          : nx?.then === 'bracket' ? `<button class="btn btn-lg ${nx.done ? 'btn-primary' : ''}" data-a="toevent" title="Qualifying is done: the ranking seeds the bracket">Make the bracket →</button>`
          : nx?.then === 'results' ? `<button class="btn btn-lg ${nx.done ? 'btn-primary' : ''}" data-a="toevent">See the results →</button>` : ''}
        <button class="btn btn-lg ${nx?.done ? '' : 'btn-good'}" data-a="start" ${n ? '' : 'disabled'} style="min-width:150px">${nx?.done ? 'Race it again' : 'Start race'}</button>`;
    } else if ((ph === 'idle' || ph === 'finished') && unl) btns = `<span class="faint">${n ? `${n} pilot${n > 1 ? 's' : ''} in the slots.` : 'Nobody in the slots yet: add pilots below.'}
        Unlimited has no race start: lap times are called out from each pilot's first pass. Pilots can join and leave while it runs.</span><div class="spacer"></div>
      <button class="btn btn-lg btn-good" data-a="start" style="min-width:180px">Start Unlimited</button>`;
    else if (ph === 'idle' || ph === 'finished') btns = `<span class="faint">${n ? `${n} pilot${n > 1 ? 's' : ''} in the slots.` : 'Nobody in the slots: choose what races above.'}
        ${(S.state?.session?.kind === 'elimination' || FUN[S.state?.session?.kind]) && !hd && !S.state?.casual?.on ? `<b>${esc(sessionText(S.state.session))}.</b> ` : ''}${guided ? 'Start race walks through a video check, a gate check and staging.' : 'Start race: pilots land at the start gate, then Pilots ready.'}</span><div class="spacer"></div>
      <button class="btn btn-lg btn-good" data-a="start" ${n ? '' : 'disabled'} style="min-width:180px">Start race</button>`;
    else if (ph === 'video') btns = `<button class="btn btn-lg btn-ghost" data-a="abort">Cancel</button><span class="faint">Every card should show a picture and turn green.</span>
      <div class="spacer"></div><button class="btn btn-lg" data-a="skip">Skip gate check</button><button class="btn btn-lg btn-primary" data-a="next">Continue to gate check</button>`;
    else if (ph === 'gate') btns = `<button class="btn btn-lg btn-ghost" data-a="back">← Back</button><span class="faint">Each pilot flies through the start gate ${f.passes_needed === 1 ? 'once' : f.passes_needed + ' times'}.
        ${!f.auto_gate ? '' : f.auto_go_at > 0 ? '<b>All good: on to staging…</b>' : f.auto_hold ? 'Auto tuning waits: Recheck a pilot or Continue.' : 'Clear fixes are applied and the check moves on by itself.'}</span>
      <div class="spacer"></div><label class="row tight faint" title="Automatic gate tuning: applies clear-cut suggestions and continues to staging when every pilot is good. Off: all by hand (also in Settings → Race)">
        Auto tuning <input type="checkbox" class="switch" data-a="autogate" ${f.auto_gate ? 'checked' : ''}></label>
      <button class="btn btn-lg" data-a="skip">Skip</button><button class="btn btn-lg btn-primary" data-a="next">Continue to review</button>`;
    else if (ph === 'review') btns = `<button class="btn btn-lg btn-ghost" data-a="back">← Back</button><span class="faint">Apply the suggestions where needed; Back returns to the gate check.</span>
      <div class="spacer"></div><button class="btn btn-lg" data-a="apply_all">Apply all suggestions</button><button class="btn btn-lg btn-primary" data-a="next">Confirm tuning</button>`;
    else if (ph === 'staging') btns = `<button class="btn btn-lg btn-ghost" data-a="back">← Back</button><span class="faint"><b>Pilots, land at the start gate.</b> Press Pilots ready once everyone has landed:
        then "Arm your quads", "Ready", and the buzzer after a random hold.</span>
      <div class="spacer"></div><button class="btn btn-lg btn-ghost" data-a="abort">Cancel</button><button class="btn btn-lg btn-good" data-a="go" style="min-width:200px">Pilots ready</button>`;
    else if (ph === 'countdown') btns = `<b style="font-size:var(--fs-xl)" id="rcount">${f.ready_at - f.now > 0 ? 'Arm your quads…' : f.go_at - f.now > 0 ? 'Ready…' : 'GO!'}</b><span class="faint">Start on the buzzer. The hold after Ready is random.</span>
      <div class="spacer"></div><button class="btn btn-lg btn-ghost" data-a="back">← Back to staging</button>`;
    else if (ph === 'racing' && r.mode === 'unlimited') btns = `<span class="pill pill-good pill-live">Unlimited</span><span class="faint">${(r.pilots || []).filter(p => p.in && p.flying).length} flying.
        Add pilots below the cards or take them out with the red ×, any time; Void a lap in the lap log or on a card.</span>
      <div class="spacer"></div><button class="btn btn-lg btn-bad" data-a="abort">Stop Unlimited</button>`;
    else if (ph === 'racing' && r.mode === 'elimination') btns = `<span class="pill pill-good pill-live">${r.every_s > 0 ? `Round ${r.round}` : 'Elimination'}</span><span class="faint">${(r.pilots || []).filter(p => p.in && p.status === 'ok' && !p.out_round && !p.out_lap).length} still in.
        ${r.round_t0 < 0 ? `Grace laps: nobody goes out until the first pilot has flown ${r.grace}.` : r.every_s > 0 ? 'Next out in <b class="mono" id="relim"></b> · laps count from the start of each round.' : `The last to finish ${r.laps_target > 1 ? `every ${r.laps_target} laps` : 'each lap'} is out.`}</span>
      <div class="spacer"></div><button class="btn btn-lg btn-bad" data-a="abort">Stop race</button>`;
    else if (ph === 'racing') btns = `<span class="pill pill-good pill-live">Racing</span><span class="faint">${r.mode === 'laps' && r.cap_s > 0 ? 'Time left <b class="mono" id="rcap"></b> · ' : ''}Void a lap in the lap log or on a card, or set DNF / DQ; + Lap adds a lap the gate missed.</span>
      <div class="spacer"></div><button class="btn btn-lg btn-bad" data-a="abort">Stop race</button>`;
    else if (review) btns = `<span class="faint">${r.recovered && !editing ? '<b>Recovered after the app restarted:</b> every pass up to then is here. ' : ''}${editing ? 'Editing a confirmed result.' : 'Check the result: strike a pass, add a missed lap (at its time), DNS / DNF / DQ, penalties.'}</span>
      <div class="spacer"></div><button class="btn btn-lg" data-a="discard">${editing ? 'Cancel' : 'Discard'}</button>
      <button class="btn btn-lg btn-primary" data-a="confirm">${editing ? 'Save changes' : 'Confirm result'}</button>`;
    const html = `<div class="steps">${steps}</div>${btns}`;
    if (sigs.bar !== html) { sigs.bar = html; $('#rbar', el).innerHTML = html; }
  }

  // ---------------- pilot cards
  function cardPilots() {
    const ph = S.flow.phase;
    if (PRE.has(ph)) return S.flow.pilots.map(p => ({slot: p.slot, name: p.name, channel: p.channel}));
    if (['racing', 'results'].includes(ph))  // unlimited: the pilots flying now (those who left are in the standings)
      return S.race.pilots.filter(p => p.in && (ph !== 'racing' || S.race.mode !== 'unlimited' || p.flying)).map(p => ({slot: p.slot, name: p.name, channel: p.channel}));
    return usedSlots().map(s => ({slot: s.slot, name: s.name, channel: s.channel}));
  }
  function cards() {
    const ps = cardPilots(), ph = S.flow.phase;
    const sig = ph + '|' + ps.map(p => p.slot + p.name).join(',');
    if (sig !== cardSig) {
      cardSig = sig;
      sigs = {bar: sigs.bar};
      for (const n of Object.keys(graphs)) graphOff(n);  // the cards are made again: their graphs with them
      // a card: the pilot's name bar above the picture (place, slot, name, channel), then two sections: their laps
      // (or the check before the race) and their timing (quad, signal graph, gate levels)
      $('#rgrid', el).innerHTML = ps.length ? ps.map(p => `<div class="card rc-card" data-slot="${p.slot}">
          <div class="rc-head"><span class="rc-pos" data-k="pos"></span><span class="rc-slot" title="Slot ${p.slot}">${p.slot}</span>
            <b class="rc-name" title="${esc(p.name)}">${esc(p.name)}</b><div class="rc-chrow" data-k="chrow"><span class="rc-ch">${esc(p.channel)}</span></div></div>
          <div class="rc-video"><canvas></canvas><div class="rc-msg" data-k="msg"></div><div class="rc-fps" data-k="fps"></div></div>
          <div class="rc-body"><section class="rc-sec"><div class="rc-sec-h" data-k="h1"></div><div class="rc-stats" data-k="stats"></div><div class="rc-extra" data-k="extra"></div></section>
            <section class="rc-sec" data-k="tsec"><div class="rc-sec-h">Timing</div><div data-k="tune"></div><div class="rc-graph" data-k="graph"></div></section></div></div>`).join('')
        : `<div class="card empty"><b>Nobody to race yet</b>Load an event heat or set up a quick race above, or add pilots on the <a href="#/pilots">Slots</a> page.</div>`;
      const key = ps.map(p => p.slot).join(',');
      if (key !== streamKey) {
        stream?.close();
        streamKey = key;
        stream = key ? video(ps.map(p => p.slot), s => $(`.rc-card[data-slot="${s}"] canvas`, el)) : null;
      }
    }
    const r = S.race, lead = order()[0];
    for (const p of ps) {
      const root = $(`.rc-card[data-slot="${p.slot}"]`, el);
      if (!root) continue;
      const set = (k, h) => { const e = $(`[data-k="${k}"]`, root); if (e && e.innerHTML !== h) e.innerHTML = h; };
      const slot = S.state.slots[p.slot - 1] || {}, fp = S.flow.pilots.find(x => x.slot === p.slot), rp = r.pilots?.[p.slot - 1];
      const inRace = rp?.in && ['racing', 'results'].includes(ph);
      set('msg', {no_signal: S.settings.show_static && performance.now() - Number($('canvas', root)?.dataset.at || -1e9) < 1500 ? '' : 'NO SIGNAL', opening: 'OPENING ADAPTER', reconnecting: 'RECONNECTING', no_adapter: 'NO ADAPTER', error: 'ADAPTER ERROR', timing: 'TIMING ONLY', rotorhazard: 'ROTORHAZARD TIMING', usb_wait: 'NO USB PICTURE', usb_error: 'USB VIDEO ERROR'}[slot.state] || '');
      set('fps', slot.state === 'locked' ? `<span class="pill pill-good">${slot.fps} fps</span>` : '');
      set('pos', inRace && rp.position ? (rp.status !== 'ok' ? rp.status.toUpperCase() : rp.position) : '');
      root.querySelector('.rc-pos').className = 'rc-pos' + (inRace && rp.position && rp.status === 'ok' ? ` p${Math.min(rp.position, 4)}` : '');
      let cls = 'card rc-card';
      if (ph === 'video' && fp) cls += fp.video_ok ? ' ok' : fp.state === 'no_signal' ? ' bad' : '';
      if ((ph === 'gate' || ph === 'review') && fp) cls += ' ' + verdictCls(fp.check.verdict, fp.manual);
      if (root.className !== cls) root.className = cls;
      // the channel: changed here (an event heat: in the heat too) before the race, or any time in Unlimited
      const canCh = !!slot.used && (['idle', 'finished'].includes(ph) || (['video', 'staging'].includes(ph) && !S.state.heat) || (ph === 'racing' && r.mode === 'unlimited'));
      // in the name bar: the channel picker (and remove) when it can change, else just the channel
      const chSig = canCh ? `${slot.channel}|${slot.mhz}|${slot.system}|${ph === 'racing'}` : `-${slot.channel || p.channel}`;
      const chHost = $('[data-k=chrow]', root);
      if (chHost.dataset.sig !== chSig && !editing(chHost)) {
        chHost.dataset.sig = chSig;
        chHost.innerHTML = canCh ? `<select class="select" data-ch title="Channel">${channelOptions(slot.mhz, slot.channel, slot.system === 'hdzero')}</select>
          <button class="btn btn-sm btn-ghost rc-x" data-leave title="${ph === 'racing' ? 'Remove this pilot (their laps are kept)' : 'Remove this pilot from the slots'}">×</button>`
          : `<span class="rc-ch">${esc(slot.channel || p.channel || '')}</span>`;
      }
      tuneRow(root, p.slot, slot);
      if (inRace || (rp?.in && rp.name === p.name && ph === 'finished' && S.race.phase === 'confirmed' && !stale())) {
        const target = r.mode === 'laps' ? `<small>/${r.laps_target}</small>` : '';
        const elim = r.mode === 'elimination', out = elim && rp.out_round;
        set('h1', 'Laps');
        set('stats', elim
          ? `<div><b>${out ? 'OUT' : rp.round_laps}</b><span>${out ? `in round ${rp.out_round}` : 'round'}</span></div><div><b>${rp.laps}</b><span>total</span></div><div><b>${secs(rp.last_s)}</b><span>last</span></div>
            <div><b>${secs(rp.best_s)}</b><span>best</span></div><div><b>${rp.position || '–'}</b><span>place</span></div>`
          : `<div><b>${rp.laps}${target}${rp.finished && r.mode === 'laps' ? ' ✓' : ''}</b><span>laps</span></div>${r.mode === 'unlimited' ? `<div><b>${secs(rp.best3_s)}</b><span>best 3</span></div>` : `<div title="From the start tone to the first gate pass"><b>${secs(rp.holeshot_s)}</b><span>gate</span></div>`}<div><b>${secs(rp.last_s)}</b><span>last</span></div>
          <div><b>${secs(rp.best_s)}</b><span>best</span></div><div><b>${gapOf(rp, lead, r)}</b><span>${r.mode === 'best3' ? 'best 3' : isOpen(r.mode) ? 'best' : 'gap'}</span></div>`);
        marshal(root, rp, ph);
      } else if (ph === 'gate' && fp) {
        const c = fp.check;
        set('h1', 'Gate check');
        set('stats', `<div><b>${fp.manual ? '–' : `${Math.min(c.passes, S.flow.passes_needed)}<small>/${S.flow.passes_needed}</small>`}</b><span>gate passes</span></div>
          <div style="grid-column:span 3">${fp.manual ? '<span class="pill plain">Manual laps</span>' : verdictPill(c.verdict)}</div>`);
        if (!root.querySelector('[data-k=reason]')) set('extra', `<div class="reason" data-k="reason"></div>
          <div class="row tight"><button class="btn btn-sm" data-g="recheck">Recheck</button><button class="btn btn-sm btn-ghost" data-g="manual"></button>
          <span data-k="fix"></span><a class="btn btn-sm btn-ghost" href="#/timing/${p.slot}">Tune</a></div>`);
        set('reason', fp.manual ? 'Left out of the gate check: laps by hand.' : (fp.auto_applied ? `<b>Adjusted automatically${fp.auto_applied > 1 ? ' twice' : ''}.</b> ` : '')
          + (fp.auto_applied >= 2 && ['not_detected', 'marginal'].includes(c.verdict) ? 'Still not right after two goes: check it by hand. ' : '') + (VERDICT[c.verdict] || [, , ''])[2]);
        set('fix', !fp.manual && c.verdict === 'auto_gain' ? '<button class="btn btn-sm" data-g="fixgain">Fixed gain</button>'
          : !fp.manual && ['not_detected', 'marginal'].includes(c.verdict) && c.can_suggest ? '<button class="btn btn-sm" data-g="apply">Apply suggestion</button>' : '');
        const mb = root.querySelector('[data-g=manual]');
        if (mb) mb.textContent = fp.manual ? 'Use gate' : 'Manual laps';
      } else if (ph === 'review' && fp) {
        const c = fp.check;
        set('h1', 'Gate check');
        set('stats', `<div><b>${c.base_db > -99 ? c.base_db.toFixed(0) : '–'}</b><span>background</span></div><div><b>${c.peaks ? c.lowest_db.toFixed(0) : '–'}</b><span>weakest pass</span></div>
          <div><b>${fp.gate.enter_db.toFixed(0)}/${fp.gate.exit_db.toFixed(0)}</b><span>enter / exit</span></div>
          <div><b>${!c.can_suggest ? '–' : fp.gate.mode ? `+${c.sug_rise.toFixed(0)}` : c.sug_enter.toFixed(0)}</b><span>suggested</span></div>`);
        set('extra', `<div class="row tight">${fp.manual ? '<span class="pill plain">Manual laps</span>' : verdictPill(c.verdict)}<div class="spacer"></div>
          <button class="btn btn-sm" data-g="apply" ${c.can_suggest && !fp.manual ? '' : 'disabled'}>Apply</button><button class="btn btn-sm btn-ghost" data-g="recheck">Recheck</button>
          <a class="btn btn-sm btn-ghost" href="#/timing/${p.slot}">Tune</a></div>`);
      } else if ((ph === 'staging' || ph === 'countdown') && fp) {
        set('h1', 'Status');
        set('stats', `<div style="grid-column:1 / -1">${statePill(slot)} <span class="faint">${esc(fp.channel)} ${Math.round(fp.mhz)}</span>
          ${fp.manual ? '<span class="pill plain">Manual laps</span>' : ''}</div>`);
        set('extra', '');
      } else if (ph === 'video' && fp) {
        set('h1', 'Video check');
        set('stats', `<div style="grid-column:1 / -1">${fp.video_ok ? '<span class="pill pill-good">Video good</span>' : statePill(fp)}</div>`);
        set('extra', fp.video_ok ? '' : `<div class="reason">${fp.state === 'no_signal' ? `No picture: is the quad powered, and on ${esc(fp.channel)}?` : fp.state === 'no_adapter' ? 'No adapter for this pilot.' : ''}</div>`);
      } else {
        set('h1', 'Status');
        set('stats', `<div style="grid-column:1 / -1">${statePill(slot)} <span class="faint">${esc(slot.channel || '')} ${slot.mhz ? Math.round(slot.mhz) : ''}</span></div>`);
        set('extra', '');
      }
      // the pilot's timing signal, live, always (a missed lap shows here): drag the lines to tune, Save puts it in
      // the quad. With RotorHazard timing it is their RotorHazard node's signal and levels (those count the laps)
      const gs = $('[data-k=graph]', root), rh = rhTimes();
      const want = !!slot.used && (rh || !['no_adapter', 'usb_wait', 'usb_error'].includes(slot.state));
      if (graphs[p.slot] && (!want || graphs[p.slot].rh !== rh)) { graphOff(p.slot); gs.innerHTML = ''; }
      if (want && !graphs[p.slot]) graphOn(p.slot, gs, rh);
      if (graphs[p.slot]) gbar(p.slot);
      $('[data-k=tsec]', root).hidden = !graphs[p.slot] && !$('[data-k=tune]', root).innerHTML;
    }
  }
  function graphOn(n, gs, rh) {
    gs.innerHTML = `<div class="rc-gwrap"><canvas class="mini" title="Drag the enter (upper) and exit (lower) lines to tune this pilot's gate. Scroll to zoom in on a spot, drag sideways to look back"></canvas>
      <div class="rc-gctl"><span class="rc-gz" data-k="gz">${RC_WIN} s</span><button class="rc-gp" data-gp title="Pause the graph (timing carries on)">❚❚</button></div></div><div class="rc-gbar" data-k="gbar"></div>`;
    const G = graphs[n] = {gg: null, cfg: null, gen: 0, on: true, host: gs, rh, hold: 0, win: RC_WIN, pt: null, ref: null};
    if (rh) { G.gg = rhGraph($('canvas', gs), n, G); graphNav(n, $('canvas', gs)); graphRefresh(n); return; }
    const save = async () => {
      G.gen++;
      try { G.cfg = await post('/api/gate/' + n, G.cfg); } catch { toast('Not saved'); } finally { G.gen++; }
      gbar(n);
    };
    G.gg = gateGraph($('canvas', gs), n, {win: () => G.win, frozen: () => G.pt, ref: () => G.ref, cfg: () => G.cfg, changed: () => gbar(n), commit: save, compact: true, poll: 200,
                                         alive: () => alive && G.on});
    graphNav(n, $('canvas', gs));
    graphRefresh(n);
  }
  // the pilot's gate config again (another quad picked, changed elsewhere)
  function graphRefresh(n) {
    const G = graphs[n];
    if (!G) return;
    const gen = G.gen;
    get('/api/gate/' + n).then(j => { if (G.on && gen === G.gen && !G.gg?.dragging()) { G.cfg = j; gbar(n); } }).catch(() => {});
  }
  // the zoom and pause shown on a card's graph
  function graphCtl(n) {
    const G = graphs[n];
    if (!G) return;
    const w = $('.rc-gwrap', G.host), b = $('[data-gp]', G.host);
    w.classList.toggle('paused', G.pt != null);
    $('[data-k=gz]', G.host).textContent = (G.pt != null ? 'Paused · ' : '') + G.win + ' s';
    b.textContent = G.pt != null ? '▶' : '❚❚';
    b.title = G.pt != null ? 'Back to live' : 'Pause the graph (timing carries on)';
  }
  function graphPause(n) {
    const G = graphs[n];
    if (!G) return;
    if (G.pt != null) G.pt = G.ref = null;
    else G.pt = G.ref = graphNow(G);
    graphCtl(n);
  }
  const graphNow = G => G.rh ? rhNow : (G.gg?.now?.() ?? 0);  // the live engine time of a card's graph
  // looking around a card's graph: scroll zooms in / out around the pointer (the time under it stays put); drag
  // sideways (not on a line) to slide back through the last 40 s. Either one away from now pauses the graph; back
  // at now (or ▶) it is live again
  function graphNav(n, c) {
    const G = graphs[n], PADL = 32;  // the graphs' left margin (the level labels)
    const frac = ev => { const r = c.getBoundingClientRect(); return Math.min(1, Math.max(0, (ev.clientX - r.left - PADL) / (r.width - PADL))); };
    const setRight = right => {
      const now = graphNow(G);
      right = Math.max(right, now - RC_KEEP + G.win);
      if (right >= now - .05) G.pt = G.ref = null;
      else { G.ref = Math.max(G.ref ?? now, right); G.pt = right; }
      graphCtl(n);
    };
    c.addEventListener('wheel', ev => {
      ev.preventDefault();
      const i = RC_ZOOM.indexOf(G.win), j = Math.max(0, Math.min(RC_ZOOM.length - 1, i + (ev.deltaY > 0 ? 1 : -1)));
      if (j === i) return;
      const right = G.pt ?? graphNow(G), f = frac(ev), t = right - G.win + f * G.win;
      G.win = RC_ZOOM[j];
      if (G.pt == null && f > .9) return graphCtl(n);  // at the right end of a live graph: stays live
      setRight(t + (1 - f) * G.win);
    }, {passive: false});
    let pan = null;
    c.addEventListener('pointerdown', ev => {
      if (ev.button !== 0 || G.gg?.dragging()) return;  // on a line: the graph drags the line
      pan = {x: ev.clientX, right: G.pt ?? graphNow(G), w: c.getBoundingClientRect().width - PADL, moved: false};
      c.setPointerCapture(ev.pointerId);
    });
    c.addEventListener('pointermove', ev => {
      if (!pan) return;
      const dx = ev.clientX - pan.x;
      if (!pan.moved && Math.abs(dx) < 4) return;
      pan.moved = true; c.style.cursor = 'grabbing';
      setRight(pan.right - dx / pan.w * G.win);
    });
    const end = () => { if (pan) { pan = null; c.style.cursor = ''; } };
    c.addEventListener('pointerup', end); c.addEventListener('pointercancel', end);
  }
  function graphOff(n) { const G = graphs[n]; if (!G) return; G.on = false; G.gg?.stop(); delete graphs[n]; }
  // RotorHazard's signal for the pilot's node (one poll for every card), its enter / exit lines (drag them: set on
  // RotorHazard), the time in the gate and its passes
  const RC_WIN = 30;  // seconds of signal a race card's graph shows (scroll zooms in to 5)
  const RC_ZOOM = [3, 5, 7, 10, 15, 20, 30];
  const RC_KEEP = 40;  // seconds of signal there is to look back through (the engine keeps 40)
  const rhN = {};  // slot -> {node, t, v, enter, exit, cross, marks, drag}
  let rhNow = 0, rhLast = 0;
  const stopRh = every(200, async () => {
    if (!Object.values(graphs).some(G => G.rh)) return;
    const j = await get('/api/rh/levels?since=' + rhLast).catch(() => null);
    if (!j) return;
    rhNow = j.now;
    const seen = new Set();
    for (const x of j.nodes || []) {
      if (!x.slot) continue;
      seen.add(x.slot);
      const d = rhN[x.slot] && rhN[x.slot].node === x.node ? rhN[x.slot] : (rhN[x.slot] = {node: x.node, t: [], v: []});
      d.cross = x.cross || []; d.marks = x.marks || [];
      const lastD = d.t[d.t.length - 1] ?? 0;
      for (let k = 0; k < x.t.length; k++) if (x.t[k] > lastD) { d.t.push(x.t[k]); d.v.push(x.v[k]); if (x.t[k] > rhLast) rhLast = x.t[k]; }
      let cut = 0; while (cut < d.t.length && d.t[cut] < rhNow - 42) cut++;  // 40 s kept: a paused graph still has its window
      if (cut) { d.t.splice(0, cut); d.v.splice(0, cut); }
      const G = graphs[x.slot];
      if (!d.drag && !(G?.hold > performance.now())) { d.enter = x.enter; d.exit = x.exit; }
      if (G?.rh) gbar(x.slot);
    }
    for (const s of Object.keys(rhN)) if (!seen.has(Number(s))) delete rhN[s];  // no longer on a node
  }, () => alive);
  function rhGraph(c, n, G) {
    let yr = [0, 100];
    const valueAt = ev => { const r = c.getBoundingClientRect(); return yr[1] - (ev.clientY - r.top) / (r.height - 20) * (yr[1] - yr[0]); };
    const lineAt = ev => {
      const d = rhN[n];
      if (!d || d.enter == null) return null;
      const r = c.getBoundingClientRect(), py = v => (yr[1] - v) / (yr[1] - yr[0]) * (r.height - 20) + r.top;
      const tol = ev.pointerType === 'touch' ? 16 : 8, de = Math.abs(ev.clientY - py(d.enter)), dx = Math.abs(ev.clientY - py(d.exit));
      if (Math.min(de, dx) > tol) return null;
      return de <= dx ? 'enter' : 'exit';
    };
    c.style.touchAction = 'none';
    c.addEventListener('pointerdown', ev => { const w = lineAt(ev); if (w) { rhN[n].drag = w; c.setPointerCapture(ev.pointerId); } });
    c.addEventListener('pointermove', ev => {
      const d = rhN[n];
      if (!d?.drag) { c.style.cursor = lineAt(ev) ? 'ns-resize' : ''; return; }
      const v = Math.max(0, Math.round(valueAt(ev)));
      if (d.drag === 'enter') d.enter = Math.max(v, d.exit); else d.exit = Math.min(v, d.enter);
      gbar(n);
    });
    const end = async () => {
      const d = rhN[n];
      if (!d?.drag) return;
      d.drag = null; G.hold = performance.now() + 1500;  // RotorHazard reads them back: keep ours meanwhile
      try { await post('/api/rh/levels', {node: d.node, enter: d.enter, exit: d.exit}); } catch { toast('Not set on RotorHazard'); }
    };
    c.addEventListener('pointerup', end); c.addEventListener('pointercancel', end);
    function draw() {
      if (!alive || !G.on) return;
      const W = G.win, rhAt = G.pt ?? rhNow;  // the window (zoom) and its right edge (now, or the paused time)
      const d = rhN[n];
      if (c.isConnected) {
        const dp = fit(c), g = c.getContext('2d'), w = c.width, h = c.height, padL = 32 * dp, padB = 20 * dp;
        g.clearRect(0, 0, w, h);
        g.font = `${10 * dp}px ${cssVar('--font')}`; g.fillStyle = cssVar('--text-3');
        if (!d) g.fillText('Not on a RotorHazard node', padL, h / 2);
        else {
          if (!d.drag) {  // a fixed scale while dragging
            let lo = 1e9, hi = 0;
            for (let i = 0; i < d.t.length; i++) if (d.t[i] > rhAt - W && d.t[i] <= rhAt) { lo = Math.min(lo, d.v[i]); hi = Math.max(hi, d.v[i]); }
            const any = lo <= hi;
            if (d.enter != null) { lo = Math.min(lo, d.exit); hi = Math.max(hi, d.enter); }
            if (lo > hi) { lo = 0; hi = 100; }
            if (any || !G.yrSet) yr = (G.yrSet = any, [Math.max(0, Math.floor((lo - 10) / 10) * 10), Math.ceil((hi + 10) / 10) * 10]);
          }
          const X = t => padL + (t - (rhAt - W)) / W * (w - padL), Y = v => (yr[1] - v) / (yr[1] - yr[0]) * (h - padB);
          g.strokeStyle = '#26262a'; g.lineWidth = 1;
          const step = yr[1] - yr[0] > 120 ? 40 : 20;
          for (let v = Math.ceil(yr[0] / step) * step; v <= yr[1]; v += step) { g.beginPath(); g.moveTo(padL, Y(v)); g.lineTo(w, Y(v)); g.stroke(); g.fillText(v, 4 * dp, Math.max(Y(v) + 4 * dp, 10 * dp)); }
          const st = W > 10 ? 5 : W > 5 ? 2 : 1, ref = Math.max(G.ref ?? rhNow, rhAt);  // labels count back from now (paused: from then)
          for (let k = Math.max(0, Math.ceil((ref - rhAt) / st - 1e-6)); ref - k * st >= rhAt - W - 1e-6; k++) {
            const x = X(ref - k * st), edge = x > w - 24 * dp;
            g.textAlign = edge ? 'right' : 'left'; g.fillText(k ? `-${k * st}s` : 'now', edge ? w - 2 * dp : Math.max(padL, x - 10 * dp), h - 5 * dp);
          }
          g.textAlign = 'left';
          g.fillStyle = cssVar('--accent'); g.globalAlpha = .18;  // in the gate
          for (const [a, b] of d.cross) if (b > rhAt - W) g.fillRect(X(Math.max(a, rhAt - W)), 0, Math.max(2 * dp, X(b) - X(Math.max(a, rhAt - W))), h - padB);
          g.globalAlpha = 1;
          g.strokeStyle = cssVar('--series-b'); g.lineWidth = 1.4 * dp; g.beginPath(); let on = false;
          for (let i = 0; i < d.t.length; i++) { if (d.t[i] < rhAt - W - .2) continue; const x = X(d.t[i]), y = Y(d.v[i]); on ? g.lineTo(x, y) : g.moveTo(x, y); on = true; }
          g.stroke();
          g.setLineDash([5 * dp, 4 * dp]); g.strokeStyle = cssVar('--series-pass'); g.lineWidth = 1.5 * dp;
          for (const t of d.marks) if (t > rhAt - W) { g.beginPath(); g.moveTo(X(t), 0); g.lineTo(X(t), h - padB); g.stroke(); }
          g.setLineDash([]);
          if (d.enter != null) for (const [v, col] of [[d.enter, cssVar('--series-enter')], [d.exit, cssVar('--series-exit')]]) {
            g.strokeStyle = col; g.lineWidth = 2 * dp; g.beginPath(); g.moveTo(padL, Y(v)); g.lineTo(w, Y(v)); g.stroke();
            g.fillStyle = col; g.fillText(String(v), w - 30 * dp, Y(v) - 5 * dp);
          }
        }
      }
      requestAnimationFrame(draw);
    }
    draw();
    return {stop() {}, dragging: () => !!rhN[n]?.drag || G.hold > performance.now()};
  }
  // under the graph: the gate levels and the minimum lap as boxes (type them; dragging the lines fills them in)
  function gbar(n) {
    const G = graphs[n], host = G && $('[data-k=gbar]', G.host);
    if (!host) return;
    const c = G.cfg, d = rhN[n];
    if (!c && !G.rh) return;
    // three boxes side by side, each its name (and unit) over it
    const box = (k, label, unit, step, min, title) => `<label class="rc-f" title="${title}"><span>${label}${unit ? ` <i>${unit}</i>` : ''}</span><input class="input num" data-f="${k}" type="number" step="${step}"${min != null ? ` min="${min}"` : ''}></label>`;
    const sig = G.rh ? 'rh' : 'm' + c.mode;
    if (host.dataset.sig !== sig) {
      host.dataset.sig = sig;
      host.innerHTML = (G.rh ? box('rh_enter', 'Enter', '', 1, 0, 'A pass starts above this (set on RotorHazard)') + box('rh_exit', 'Exit', '', 1, 0, 'A pass ends below this (set on RotorHazard)')
        : c.mode === 1 ? box('rise_db', 'Rise', 'dB', 0.5, 2, 'A pass starts this far above the background') + box('hyst_db', 'Hyst', 'dB', 0.5, 1, 'How far the level must fall again to end a pass')
        : box('enter_db', 'Enter', 'dBFS', 0.5, null, 'A pass starts above this') + box('exit_db', 'Exit', 'dBFS', 0.5, null, 'A pass ends below this'))
        + box('min_lap_s', 'Min', 's', 0.5, 0.5, 'Passes closer than this to the last one are not laps (logged so the marshal can use them)');
    }
    const val = {rh_enter: d?.enter, rh_exit: d?.exit, ...(c || {})};
    for (const i of $$('[data-f]', host)) {
      if (document.activeElement === i) continue;
      const v = val[i.dataset.f];
      const t = v == null ? '' : String(v);
      if (i.value !== t) i.value = t;
    }
  }
  // a pilot's gate changed elsewhere (the Timing panel's sliders, the gate check's tuning, another screen)
  const stopGraphs = every(2000, async () => {
    for (const [n, G] of Object.entries(graphs)) {
      if (G.gg?.dragging() || editing(G.host)) continue;
      const gen = G.gen, j = await get('/api/gate/' + n).catch(() => null);
      if (j && G.on && gen === G.gen && !G.gg?.dragging() && !editing(G.host)) { G.cfg = j; gbar(Number(n)); }
    }
  }, () => alive);
  // ---------------- timing on the card: the pilot's quad (its gate timing is kept for them) with Save; the gate's
  // levels and minimum lap are the boxes under the graph, changed here at any time (in a race too)
  const rhTimes = () => !!(S.state?.rh ? S.state.rh.on : S.settings?.rh_on);  // the live state: follows a change in Settings
  function tuneRow(root, n, slot) {
    const host = $('[data-k=tune]', root);
    if (!host) return;
    const show = !!slot.used && (slot.state !== 'no_adapter' || rhTimes());
    const sig = show ? `${slot.pilot_id}` : '';
    if (host.dataset.sig === sig) return;
    host.dataset.sig = sig;
    if (!show) { host.innerHTML = ''; return; }
    host.innerHTML = '<div class="rc-f rc-tune"><span>Quad</span><div class="sl-qp" data-k="qp"></div></div>';
    // another quad picked: its settings in the boxes and on the graph at once
    quadPicker($('[data-k=qp]', host), n, {minimal: true, onChange: () => graphRefresh(n)});
  }
  // a box under the graph changed: the gate (or the RotorHazard node's levels) set at once
  $('#rgrid', el).addEventListener('change', async e => {
    const k = e.target.dataset.f, card = e.target.closest('.rc-card');
    if (!k || !card) return;
    const n = Number(card.dataset.slot), G = graphs[n], v = Number(e.target.value);
    if (!G || !Number.isFinite(v)) return;
    if (k === 'rh_enter' || k === 'rh_exit') {
      const d = rhN[n];
      if (!d) return;
      const x = Math.max(0, Math.round(v));
      if (k === 'rh_enter') d.enter = Math.max(x, d.exit ?? 0); else d.exit = Math.min(x, d.enter ?? x);
      G.hold = performance.now() + 1500;  // RotorHazard reads them back: keep ours meanwhile
      gbar(n);
      try { await post('/api/rh/levels', {node: d.node, enter: d.enter, exit: d.exit}); } catch { toast('Not set on RotorHazard'); }
      return;
    }
    if (!G.cfg) return;
    G.cfg[k] = v;
    G.gen++;
    try { G.cfg = await post('/api/gate/' + n, G.cfg); } catch { toast('Not saved'); } finally { G.gen++; }
    gbar(n);
  });
  // a pilot's gate passes as chips: click one to strike it out / count it again. An early pass (the gate saw it
  // inside the minimum lap time: not a lap) shows how long after the pass before it; clicking it uses it instead
  // of that pass, so a near miss and the pilot's second go through the gate make one lap.
  // Each lap as a chip with its lap TIME (the timestamp is in the tooltip): click to void it / count it again. The
  // pilot's best lap is highlighted. HS: the holeshot (start to the first gate pass). An early pass (the gate saw it
  // inside the minimum lap time: not a lap) shows how long after the pass before it; clicking it uses it instead
  // of that pass, so a near miss and the pilot's second go through the gate make one lap.
  const MAX_CHIPS = 12;  // the newest 12 under a card (three rows of four); every lap stays in the lap log
  const CHIPS_FOLDED = 4;  // folded: one row (the gate + 3 laps fits); the toggle opens all three rows
  const chipsOpen = new Set();  // slots whose lap chips are opened out
  const chipsToggle = (open, hidden) => open ? '▴' : hidden > 0 ? `+${hidden} ▾` : '▾';
  function passChips(p, live, unl) {
    const laps = lapList(p), byPass = new Map(laps.map(l => [l.i, l])), best = p.best_s;
    let prev = null, first = true;
    const chips = (p.passes || []).map((x, i) => {
      const after = prev != null ? x.t - prev : null, l = byPass.get(i), early = x.early && x.removed;
      let label, title, cls = '';
      if (early) {
        label = `+${after != null ? after.toFixed(1) : x.t.toFixed(1)}`;
        title = `Gate pass at ${x.t.toFixed(2)} s${after != null ? `, ${after.toFixed(2)} s after the last counted pass` : ''}: inside the minimum lap time, so not counted. Click to use it instead of that pass (a missed gate, then back through)`;
      } else if (l && l.void) {
        label = `×${l.t.toFixed(2)}`;
        title = `Voided lap (${l.t.toFixed(2)} s, ended ${x.t.toFixed(2)} s in): click to count it again`;
      } else if (l) {
        label = `L${l.n} ${l.t.toFixed(2)}`;
        title = `Lap ${l.n}: ${l.t.toFixed(2)} s (ended ${x.t.toFixed(2)} s in): click to void it`;
        if (best > 0 && Math.abs(l.t - best) < 0.0005) cls = ' best';
      } else if (!x.removed && x.counted) {
        label = first && !unl ? `HS ${x.t.toFixed(2)}` : 'Start';
        title = first && !unl ? `Holeshot: ${x.t.toFixed(2)} s from the start tone to the first gate pass` : `Timing started at ${x.t.toFixed(2)} s (first pass, or back after a break)`;
      } else {
        label = x.t.toFixed(1);
        title = `Pass at ${x.t.toFixed(2)} s${x.removed ? ' · struck out: click to count it again' : ' (after the finish)'}`;
      }
      if (!x.removed) { prev = x.t; first = false; }
      return `<button class="pass-chip${x.removed ? ' struck' : ''}${x.manual ? ' manual' : ''}${x.early ? ' early' : ''}${!x.counted && !x.removed ? ' late' : ''}${cls}"
        data-i="${i}" ${live ? '' : 'disabled'} title="${title}">${label}</button>`;
    });
    // the rest of the 12 places: blank laps still to fly. Folded, only one row of four shows (the newest four, or
    // the first four places: the gate and 3 laps); the other two rows are marked .more and open with the toggle
    const cells = chips.slice(-MAX_CHIPS).concat(Array(Math.max(0, MAX_CHIPS - chips.length)).fill('<span class="pass-chip blank">---</span>'));
    const from = Math.max(0, Math.min(chips.length, MAX_CHIPS) - CHIPS_FOLDED);
    return cells.map((c, k) => k >= from && k < from + CHIPS_FOLDED ? c : c.replace('class="pass-chip', 'class="pass-chip more')).join('');
  }
  // the laps (with the best one pinned) and marshalling controls under a pilot's card (racing and review)
  function marshal(root, p, ph) {
    const review = ph === 'results', racing = ph === 'racing', unl = S.race.mode === 'unlimited';
    const sig = JSON.stringify([ph, p.status, p.penalty_s, p.passes, p.lap_times]);
    const host = $('[data-k="extra"]', root);
    if (host.dataset.sig === sig || editing(host)) return;
    host.dataset.sig = sig;
    const STAT = ['ok', 'dnf', 'dns', 'dq'].map(v => `<option value="${v}" ${p.status === v ? 'selected' : ''}>${v === 'ok' ? 'OK' : v.toUpperCase()}</option>`).join('');
    const open = chipsOpen.has(p.slot), hidden = Math.max(0, Math.min((p.passes || []).length, MAX_CHIPS) - CHIPS_FOLDED);
    const laps = lapList(p).filter(l => !l.void), pin = p.best_s > 0 ? laps.find(l => Math.abs(l.t - p.best_s) < 0.0005) : null;
    host.innerHTML = `<div class="rc-pin">${pin ? `<span class="rc-pin-k">Best lap</span><b class="mono">${pin.t.toFixed(2)}</b><span class="faint">lap ${pin.n}</span>` : '<span class="faint">No laps yet</span>'}
        ${p.best3_s > 0 && !unl ? `<span class="faint">· best 3 ${p.best3_s.toFixed(2)}</span>` : ''}
        ${(p.passes || []).length > MAX_CHIPS ? `<span class="faint" title="Older passes are in the lap log">· ${p.passes.length - MAX_CHIPS} earlier</span>` : ''}
        <button class="btn btn-sm btn-ghost rc-more" data-chips data-hidden="${hidden}" title="Show or hide the other two rows of laps">${chipsToggle(open, hidden)}</button></div>
      <div class="passes-row rc-chips${open ? ' open' : ''}">${passChips(p, racing || review, unl)}</div>
      ${racing || review ? `<div class="rc-mrow${review ? ' review' : ''}">
        ${racing ? '<button class="btn btn-sm" data-m="lap" title="A lap the gate missed: counts now">+ Lap</button>' : ''}
        ${review ? '<div class="rc-addlap"><input class="input num" data-m="t" type="number" min="0" step="0.1" placeholder="at s" title="A missed lap: the race time it ended (s)"><button class="btn btn-sm" data-m="lapat">+ Lap</button></div>' : ''}
        <select class="select" data-m="status" title="Result status">${STAT}</select>
        ${review ? `<label class="rc-pen" title="Penalty (seconds added)"><span>+</span><input class="input num" data-m="pen" type="number" min="0" step="1" value="${p.penalty_s || 0}"><span>s</span></label>` : ''}</div>` : ''}`;
  }
  el.addEventListener('click', e => {
    const card = e.target.closest('.rc-card');
    const a = e.target.closest('[data-a]')?.dataset.a;
    if (a) {
      if (a === 'toevent') {
        try { sessionStorage.setItem('event.scroll', 'bracket'); } catch { /* private window */ }
        location.hash = `#/events/${S.state.heat.event_id}`;
      } else if (a === 'nextheat') post(`/api/heats/${e.target.closest('[data-a]').dataset.heatId}/load`)
        .then(() => { toast('Next heat loaded: the slots retune'); pollState(); }).catch(err => toast(err.body?.error || 'Could not load the heat'));
      else if (a === 'start') post('/api/flow/start').then(pollState).catch(() => toast('Could not start'));
      else if (a === 'autogate') {
        const on = e.target.closest('[data-a]').checked;
        post('/api/settings', {auto_gate: on}).then(() => { S.flow.auto_gate = on; toast(on ? 'Automatic gate tuning on' : 'Automatic gate tuning off: tune by hand'); pollState(); })
          .catch(() => toast('Could not change automatic gate tuning'));
      }
      else if (a === 'confirm') {
        const evId = S.state?.heat?.event_id || S.race?.heat?.event_id;  // an event heat: back to race control
        // stays here (race control): the next heat comes up with this race's result below it
        post('/api/result/confirm').then(j => {
          S.race = j;
          toast(j.saved ? `Result saved${evId ? ': the next heat is loaded' : ''}` : 'Result confirmed');
          pollState();
        }).catch(err => toast(err.body?.error || 'Could not confirm'));
      }
      else if (a === 'discard') { if (S.race.reopened || confirm(S.race.recovered ? 'Discard this recovered race? Its passes are lost for good.' : 'Discard this race? Its result is not saved.')) post('/api/result/discard').then(pollState); }
      else act(a);
      return;
    }
    if (e.target.closest('[data-gp]') && card) return graphPause(Number(card.dataset.slot));  // pause / live
    const tg = e.target.closest('[data-chips]');  // a card's lap chips: open out to three rows / fold to one
    if (tg && card) {
      const n = Number(card.dataset.slot), open = !chipsOpen.has(n);
      open ? chipsOpen.add(n) : chipsOpen.delete(n);
      $('.rc-chips', card)?.classList.toggle('open', open);
      tg.textContent = chipsToggle(open, Number(tg.dataset.hidden));
      return;
    }
    const lv = e.target.closest('[data-lv]');  // the lap log: void / count again
    if (lv) {
      const s = Number(lv.dataset.slot), i = Number(lv.dataset.i), x = S.race.pilots[s - 1]?.passes?.[i];
      if (x) edit('pass', s, {i, removed: !x.removed});
      return;
    }
    if (e.target.closest('[data-addp]')) return addPilot();
    if (!card) return;
    const n = card.dataset.slot, g = e.target.closest('[data-g]')?.dataset.g;
    if (e.target.closest('[data-leave]')) {
      const nm = S.state.slots[n - 1]?.name || `Pilot ${n}`;
      const racing = S.flow?.phase === 'racing';
      post(`/api/pilots/${n}/remove`).then(() => { toast(racing ? `${nm} left: their laps are kept` : `${nm} removed`); pollState(); }).catch(() => toast('Could not remove the pilot'));
      return;
    }
    if (g === 'recheck') act('recheck/' + n);
    else if (g === 'apply') act('apply/' + n).then(() => toast('Suggested settings applied: Recheck to confirm'));
    else if (g === 'manual') act('manual/' + n, {on: !S.flow.pilots.find(p => p.slot == n).manual});
    else if (g === 'fixgain') post('/api/gate/' + n, {gain_db: 30}).then(() => toast('Fixed gain 30 dB: Recheck in a moment'));
    const chip = e.target.closest('.pass-chip');
    if (chip && !chip.disabled && !chip.classList.contains('blank')) {
      const i = Number(chip.dataset.i), x = S.race.pilots[n - 1].passes[i];
      if (x.early && x.removed) edit('use', n, {i});
      else edit('pass', n, {i, removed: !x.removed});
    }
    const m = e.target.closest('[data-m]')?.dataset.m;
    if (m === 'lap') edit('lap', n);
    else if (m === 'lapat') {
      const t = Number($('[data-m=t]', card).value);
      if (!(t > 0)) return toast('When was the lap? Seconds since the start');
      edit('lap', n, {t});
    }
  });
  // a pilot's channel from their card: an event heat pilot's through the heat (theirs from now on, the event's
  // other heats follow), anyone else's on the slot
  async function setChannel(slot, sel) {
    const ch = chosen(sel), hd = S.state.heat, s = S.state.slots[slot - 1] || {};
    const hp = hd?.pilots?.find(x => x.slot === slot);
    try {
      if (hd && hp?.pilot_id && hd.pilots.every(x => x.pilot_id)) {
        const j = await post(`/api/heats/${hd.id}`, {pilots: hd.pilots.map(x => x.pilot_id), channels: hd.pilots.map(x => (x.slot === slot ? ch.channel : x.channel))});
        toast(j.later ? `${ch.channel}: the slot retunes after this race` : `${s.name} on ${ch.channel}${j.carried ? ` (and in ${j.carried} more heat${j.carried > 1 ? 's' : ''})` : ''}`);
      } else {
        await post(`/api/pilots/${slot}`, ch);
        toast(`${s.name} on ${ch.channel}`);
      }
    } catch (err) { toast(err.body?.error || 'Could not change the channel'); }
    pollState();
  }
  // Unlimited: a pilot joins (from the pilot list, or a guest) on a channel
  let roster = null;
  async function addPilot() {
    const box = $('#radd', el), pid = $('[data-ap=p]', box).value, sel = $('[data-ap=c]', box);
    const p = roster?.find(x => String(x.id) === pid), name = pid === 'guest' ? $('[data-ap=n]', box).value.trim() : p?.name || '';
    if (!name) return toast(pid === 'guest' ? 'Type the guest\'s name' : 'Choose a pilot');
    try {
      const j = await post('/api/pilots', {name, pilot_id: p ? p.id : 0, ...chosen(sel)});
      if (!j.slot) throw new Error();
      toast(`${name} joined on ${sel.value}`);
      sigs.add = '';
      pollState();
    } catch { toast('All 8 slots are in use'); }
  }
  function addBox() {
    const ph = S.flow.phase, r = S.race;
    const show = (ph === 'racing' && r.mode === 'unlimited') || (['idle', 'finished'].includes(ph) && !S.state.heat && !S.state.casual?.on && S.state.session?.kind === 'unlimited');
    const box = $('#radd', el);
    box.classList.toggle('hidden', !show);
    if (!show) return;
    if (!roster) { roster = []; get('/api/db/pilots').then(l => { roster = l; sigs.add = ''; update(); }).catch(() => {}); }
    const inSlots = new Set(usedSlots().map(s => s.pilot_id).filter(Boolean));
    const sig = JSON.stringify([roster.map(p => p.id), [...inSlots], S.settings.bands]);
    if (sigs.add === sig || editing(box)) return;
    sigs.add = sig;
    box.innerHTML = `<div class="card-b row"><b>Add a pilot</b><select class="select" data-ap="p"><option value="">Choose…</option>
        ${roster.filter(p => !inSlots.has(p.id)).map(p => `<option value="${p.id}" data-ch="${esc(p.channel || '')}">${esc(p.name)}${p.callsign ? ` · ${esc(p.callsign)}` : ''}</option>`).join('')}
        <option value="guest">Guest (type a name)</option></select><input class="input hidden" data-ap="n" maxlength="40" placeholder="Guest name">
      <select class="select" data-ap="c">${channelOptions(0)}</select><button class="btn btn-primary" data-addp>Add</button>
      <span class="faint">${ph === 'racing' ? 'They join straight away: timing starts at their first pass.' : 'Pilots can also join once it runs.'}</span></div>`;
  }
  el.addEventListener('change', e => {
    if (e.target.matches('[data-ch]')) return setChannel(Number(e.target.closest('.rc-card').dataset.slot), e.target);
    if (e.target.dataset.ap === 'p') {
      const box = $('#radd', el);
      $('[data-ap=n]', box).classList.toggle('hidden', e.target.value !== 'guest');
      const c = e.target.selectedOptions[0]?.dataset.ch;
      if (c && [...$('[data-ap=c]', box).options].some(o => o.value === c)) $('[data-ap=c]', box).value = c;
      return;
    }
    const card = e.target.closest('.rc-card'), m = e.target.dataset.m;
    if (!card || !m) return;
    if (m === 'status') edit('status', card.dataset.slot, {status: e.target.value});
    else if (m === 'pen') edit('penalty', card.dataset.slot, {s: Number(e.target.value) || 0});
  });

  // ---------------- standings
  function order() {
    const r = S.race;
    return (r.pilots || []).filter(p => p.in).sort((a, b) => (a.position || 99) - (b.position || 99));
  }

  const stale = raceStale;
  // the race's standings; once the next heat is loaded, the race before it stays here as "Previous race" (the
  // cards above show who is up next)
  function standings() {
    const r = S.race, rows = order(), has = rows.length && r.phase && !['none', 'discarded'].includes(r.phase);
    $('#rstand-card', el).classList.toggle('hidden', !has);
    if (!has) return;
    const elim = r.mode === 'elimination', past = (r.past || []).filter(p => p.in);
    $('#rstand-t', el).textContent = stale() ? `Previous race${r.heat ? ` · ${r.heat}` : ''}` : 'Standings';
    $('#rfmt', el).textContent = elim ? elimText({by_laps: !(r.every_s > 0), out_every: r.laps_target, every_s: r.every_s, grace: r.grace}) : r.mode === 'unlimited' ? 'Unlimited · ranked by best lap' : formatText({mode: r.mode, laps: r.laps_target, time_s: r.time_s, cap_s: r.cap_s, rounds: r.rounds, limit_s: r.limit_s, step_s: r.step_s});
    $('#rkey', el).textContent = r.mode === 'best3' || r.mode === 'unlimited' ? 'Best 3' : r.mode === 'practice' ? 'Best' : elim ? 'Status'
      : {koth: 'Time as king', target: 'Off by (avg)', consistency: 'Spread', relay: 'Team', pursuit: 'Team', streak: 'Streak', missout: 'Status', clock: 'Status', mirror: 'Off by (avg)', pitstop: 'Pit stop'}[r.mode] || 'Gap';
    $('#rlapk', el).textContent = elim && r.every_s > 0 ? 'This round' : 'Laps';
    const lead = rows[0];
    const row = (p, left) => `<tr class="${left || (elim && p.out_round) ? 'faint' : ''}"><td class="c">${left ? '<span class="pill plain">left</span>' : p.status !== 'ok' ? `<span class="pill pill-bad plain">${p.status.toUpperCase()}</span>`
        : p.position <= 3 ? `<span class="pill plain" style="background:var(--p${p.position});color:#111">${p.position}</span>` : `<span class="pill plain">${p.position}</span>`}</td>
      <td class="rc-who"><b>${esc(p.name)}</b> <span class="faint">${esc(p.channel)}</span>${p.team_name ? ` <span class="pill plain">${esc(p.team_name)}</span>` : ''}${r.mode === 'target' && p.target_s > 0 ? ` <span class="faint">→ ${p.target_s.toFixed(1)}</span>` : ''}${p.penalty_s ? ` <span class="pill pill-warn plain">+${p.penalty_s} s</span>` : ''}${r.mode === 'unlimited' && r.running && !p.flying && !left ? ' <span class="faint">(landed)</span>' : ''}</td>
      <td class="r"><b>${elim ? (p.out_round ? '–' : p.round_laps) : p.laps}</b>${['laps', 'target', 'consistency', 'relay', 'pursuit', 'mirror', 'pitstop'].includes(r.mode) ? `<span class="faint">/${r.laps_target * (r.mode === 'relay' ? r.rounds || 1 : 1)}</span>` : elim ? `<span class="faint"> · ${p.laps}</span>` : ''}</td>
      <td class="r">${r.mode === 'unlimited' ? '–' : secs(p.holeshot_s)}</td><td class="r">${secs(p.last_s)}</td><td class="r">${secs(p.best_s)}</td>
      <td class="r">${r.mode === 'unlimited' ? secs(p.best3_s) : gapOf(p, lead, r)}</td><td class="rc-ltimes"><div>${lapList(p).filter(l => !l.void).slice(-12).reverse().map(l => `<span class="${Math.abs(l.t - p.best_s) < 0.0005 ? 'pb' : ''}">${l.t.toFixed(2)}</span>`).join('')}</div></td></tr>`;
    const html = rows.map(p => row(p, false)).join('') + past.map(p => row(p, true)).join('');
    if (sigs.stand !== html) { sigs.stand = html; $('#rstand', el).innerHTML = html; }
  }

  // ---------------- lap log: every lap of the race, newest first; the pilot's best and the race's fastest marked;
  // Void strikes a lap out (Restore counts it again). Elimination: grouped by round, the eliminated pilot noted.
  function lapLog() {
    const r = S.race, ph = S.flow.phase, rows = order(), past = r.past || [];
    const has = rows.length && r.phase && !['none', 'discarded'].includes(r.phase);
    $('#rlog-card', el).classList.toggle('hidden', !has);
    if (!has) return;
    const live = ['racing', 'review'].includes(r.phase) && ['racing', 'results'].includes(ph) && !stale();
    const all = [];
    for (const p of rows) for (const l of lapList(p)) all.push({...l, p, edit: live});
    for (const p of past) for (const l of lapList(p)) all.push({...l, p, edit: false});
    const fastest = Math.min(...all.filter(l => !l.void && l.p.status === 'ok').map(l => l.t));
    all.sort((a, b) => b.at - a.at);
    const t0 = Math.max(0, r.round_t0 || 0);  // rounds count from the end of the grace laps
    const elim = r.mode === 'elimination' && r.every_s > 0 && r.round_t0 >= 0, roundOf = t => Math.max(1, Math.ceil((t - t0) / r.every_s - 1e-9));
    // the column names inside the list (pinned at its top): the same columns as the rows, scrollbar or not
    let html = all.length ? '<div class="lg-row lg-h"><span>Time</span><span>Pilot</span><span class="r">Lap</span><span></span><span></span></div>' : '', round = 0;
    for (const l of all.slice(0, 150)) {
      if (elim && roundOf(l.at) !== round) {
        round = roundOf(l.at);
        const out = rows.find(p => p.out_round === round);
        html += `<div class="lg-round">Round ${round}${out ? ` · <b>${esc(out.name)}</b> eliminated` : round === r.round && r.running ? ' · flying now' : ''}</div>`;
      }
      const pb = !l.void && l.p.best_s > 0 && Math.abs(l.t - l.p.best_s) < 0.0005, fast = !l.void && Math.abs(l.t - fastest) < 0.0005;
      html += `<div class="lg-row${l.void ? ' void' : ''}${pb ? ' pb' : ''}${fast ? ' fast' : ''}"><span class="mono faint">${clock(l.at).replace(/\.\d$/, '')}</span>
        <span class="lg-who"><b>${esc(l.p.name)}</b><span class="faint">${l.void ? 'voided' : `lap ${l.n}`}${l.manual ? ' · hand' : ''}</span></span>
        <span class="lg-t mono">${l.t.toFixed(2)}</span><span class="lg-tag">${fast ? 'Fastest' : pb ? 'Best' : ''}</span>
        ${l.edit ? `<button class="btn btn-sm btn-ghost" data-lv data-slot="${l.p.slot}" data-i="${l.i}">${l.void ? 'Restore' : 'Void'}</button>` : '<span></span>'}</div>`;
    }
    html ||= `<div class="empty" style="padding:var(--s4)">${r.running ? 'Laps show here as they are flown.' : 'No laps.'}</div>`;
    if (sigs.log !== html) { sigs.log = html; $('#rlog', el).innerHTML = html; }
  }

  // ---------------- RotorHazard: the link, each node's pilot, signal and latest laps (race or not)
  function rhPanel() {
    const rh = S.state?.rh, card = $('#rrh-card', el);
    card.classList.toggle('hidden', !rh?.on);
    if (!rh?.on) return;
    $('#rrh-st', el).innerHTML = rh.connected ? `<span class="pill pill-good plain">Connected</span><span class="faint"> ${rh.mode === 'laps' ? 'RotorHazard\'s laps' : 'its gate crossings'}${rh.untimed ? ` · ${rh.untimed} pilot${rh.untimed > 1 ? 's' : ''} on no node` : ''}</span>`
      : `<span class="pill pill-bad plain">${esc(rh.status || 'Not connected')}</span>${rh.note ? ` <span class="faint">${esc(rh.note)}</span>` : ''}`;
    const nodes = rh.nodes || [];
    const html = nodes.length ? `<table class="table"><thead><tr><th>Node</th><th>Pilot</th><th class="r">Freq</th><th class="r" title="Signal now (enter / exit levels)">RSSI</th>
        <th class="r">Last pass</th><th class="r">Last lap</th><th class="r">Best</th><th class="r">Recent laps <span class="faint">newest right</span></th></tr></thead><tbody>
      ${nodes.map(n => { const b = n.laps.length ? Math.min(...n.laps) : 0; return `<tr><td class="slot-n">${n.node + 1}${n.crossing ? ' <span class="pill pill-good plain">●</span>' : ''}</td>
        <td>${n.name ? `<b>${esc(n.name)}</b>` : '<span class="faint">none</span>'}</td><td class="r mono">${n.freq || '–'}</td>
        <td class="r mono">${n.rssi ?? '–'}<span class="faint">${n.enter != null ? ` · ${n.enter}/${n.exit}` : ''}</span></td>
        <td class="r mono faint">${n.pass_ago != null ? `${n.pass_ago < 60 ? n.pass_ago.toFixed(0) + ' s' : clock(n.pass_ago).replace(/\.\d$/, '')} ago` : '–'}</td>
        <td class="r mono"><b>${n.laps.length ? n.laps.at(-1).toFixed(2) : '–'}</b></td><td class="r mono">${b ? b.toFixed(2) : '–'}</td>
        <td class="rc-ltimes"><div>${[...n.laps].reverse().map(t => `<span class="${t === b ? 'pb' : ''}">${t.toFixed(2)}</span>`).join('')}</div></td></tr>`; }).join('')}</tbody></table>`
      : `<div class="empty" style="padding:var(--s4)">${rh.connected ? 'Waiting for RotorHazard\'s nodes…' : 'Not connected: check the address in Settings → RotorHazard.'}</div>`;
    if (sigs.rh !== html) { sigs.rh = html; $('#rrh', el).innerHTML = html; }
  }

  // ---------------- header, setup panel, everything
  function update() {
    if (!S.flow || !S.state || !S.race) return;
    const ph = S.flow.phase, st = S.state, r = S.race, active = PRE.has(ph) || ph === 'racing' || ph === 'results';
    const label = st.heat ? `${st.heat.event} · ${st.heat.label}` : st.casual?.on ? `Quick race · ${st.casual.label}` : st.session?.kind ? sessionText(st.session) : '';
    $('#rlabel', el).textContent = label;
    const back = $('#rback', el);  // back to the event (race control) when an event heat is loaded
    back.classList.toggle('hidden', !st.heat);
    if (st.heat && back.dataset.ev !== String(st.heat.event_id)) { back.dataset.ev = st.heat.event_id; back.href = `#/events/${st.heat.event_id}`; back.textContent = `← ${st.heat.event}`; }
    $('#rnow', el).textContent = label ? `· ${label}` : '· nothing chosen yet';
    const pill = $('#rphase', el);
    pill.className = 'pill ' + (ph === 'racing' ? 'pill-bad pill-live' : PRE.has(ph) ? 'pill-accent pill-live' : ph === 'results' ? 'pill-warn' : 'plain');
    pill.textContent = ph === 'racing' ? 'Racing' : PRE.has(ph) ? PHASE_LABEL[ph] : ph === 'results' ? 'Result to confirm' : r.id && !raceStale() ? 'Finished' : 'Ready';
    liveClock('racepage', $('#rclock', el), raceStale() ? 0 : r.elapsed_s || 0, r.running);
    const setup = $('#rsetup', el);
    if (setup.dataset.active !== String(active)) {  // open while choosing, folded away during a race
      setup.dataset.active = String(active);
      setup.open = !active;
    }
    if (setupTab === 'quick') casualSummary();
    if (!setupTab) tab(st.heat ? 'heat' : st.casual?.on ? 'quick' : st.session?.kind || 'heat');
    // the event's heat list follows the day: another heat loaded, a race confirmed, the bracket filled in
    const hk = `${st.heat?.id}|${ph}|${r.phase}|${r.saved || ''}|${st.heat?.label || ''}`;
    if (setupTab === 'heat' && heatList.id && heatList.key !== hk) { heatList.key = hk; heatList.show?.(heatList.id); }
    bar();
    cards();
    addBox();
    standings();
    lapLog();
    rhPanel();
    const rc = $('#rcap', el);  // first to N laps with a time limit: the time left
    if (rc) liveClock('rcap', rc, r.elapsed_s || 0, r.running, x => clock(Math.max(0, r.cap_s - x)).replace(/.d$/, ''));
    const re = $('#relim', el);  // elimination: the time to the next buzzer
    if (re) liveClock('relim', re, r.elapsed_s || 0, r.running, x => clock(Math.max(0, (r.round_t0 || 0) + r.round * r.every_s - x)).replace(/\.\d$/, ''));
  }

  const stopFlow = every(250, async () => { if (PRE.has(S.flow?.phase)) { S.flow = await get('/api/flow'); update(); } }, () => alive);
  const off = onState(update);
  update();
  return {unmount() { alive = false; off(); stopGraphs(); stopRh(); for (const n of Object.keys(graphs)) graphOff(n); stopFlow(); stream?.close(); }};
};
views.start = () => { location.hash = '#/race'; };
views.quick = () => { location.hash = '#/race'; };


// @league-end
// ---- Settings
// ---- OBS: every source Play League offers (what it is, its size, a copy button, a live preview), and the scenes
// (switch from here; automatic switching follows the race). Scene control needs the Play League window on the race
// PC (it alone can read the saved OBS password).
views.obs = el => {
  const rx = isRx(), base = location.origin;
  let alive = true, lists = {events: [], leagues: []}, current = '', sig = '';  // @league-line
  // @rx: let alive = true, current = '', sig = '';
  el.innerHTML = `
    <!-- @rx: <div class="view-head"><h1>OBS</h1><span class="sub">Everything to put in OBS: each feed as a source.</span></div> -->
    <!-- @league-begin -->
    <div class="view-head"><h1>OBS</h1><span class="sub">Everything to put in OBS, and its scenes.</span><div class="spacer"></div>
      <span class="pill" id="o-status"></span><button class="btn btn-sm" id="o-connect">Connect</button>
      <a class="btn btn-sm btn-ghost" href="#/settings/obs">Connection settings</a></div>
    <div class="card"><div class="card-h"><h3>Scenes</h3><div class="spacer"></div>
        <label class="row tight league-only" title="Pre-race, race and results scenes are picked in Settings → OBS"><span class="faint">Switch automatically with the race</span>
        <input type="checkbox" class="switch" id="o-auto"></label>
        </div>
      <div class="card-b"><div class="o-scenes" id="o-scenes"></div><p class="hint" id="o-hint"></p></div></div>
    <div class="card league-only"><div class="card-h"><div><h3>Demo race</h3><div class="faint">Watch every source and scene work with a made-up race and generated footage: no pilots or adapters needed.</div></div>
        <div class="spacer"></div>
        <label class="row tight" title="The program view below and the previews in Sources show the demo race"><span class="faint">Show the demo</span><input type="checkbox" class="switch" id="dm-on"></label>
        <label class="row tight" title="Every Browser Source in OBS shows the demo race too, so you can build and check your scenes. Switches itself off when a real race starts."><span class="faint">In OBS too</span><input type="checkbox" class="switch" id="dm-obs"></label></div>
      <div class="card-b stack hidden" id="dm-body">
        <div class="dm-top"><span class="pill pill-bad" id="dm-scene"></span><b id="dm-phase"></b><span class="faint" id="dm-what"></span><div class="spacer"></div>
          <button class="btn btn-sm" id="dm-play">Pause</button><button class="btn btn-sm btn-ghost" id="dm-restart">Restart</button></div>
        <div class="dm-stage" id="dm-stage"><div class="dm-canvas" id="dm-canvas"></div></div>
        <div class="dm-tl" id="dm-tl"></div>
        <div class="row" style="flex-wrap:wrap"><p class="hint" style="margin:0;flex:1 1 360px">What OBS would show at each moment, with the scene the app cuts to
          (Settings → OBS → Scenes). The layouts here are an example: build your own in OBS from the sources below. Click the timeline to jump.</p>
          <label class="row tight" title="While the demo runs in OBS, cut your real OBS scenes with it (pre-race, race, results, replay)"><span class="faint">Cut my OBS scenes with it</span><input type="checkbox" class="switch" id="dm-cut"></label></div>
      </div></div>
    <div class="card league-only"><div class="card-h"><h3>Replay</h3><div class="spacer"></div><a class="btn btn-sm btn-ghost" href="#/replay">Open Replay</a></div>
      <div class="card-b"><p class="hint" style="margin:0">Put the replay source (below, under Overlays) in a scene of its own and pick that scene in
      Settings → OBS → Replay. On the Replay page, the <b>OBS</b> switch sends what you are watching to it, and <b>On air</b> cuts to that scene.
      As soon as a race is open on the Replay page, the source loads every pilot's footage in the background, so it shows at once.
      For that, in the source's OBS properties leave <b>Shutdown source when not visible</b> and <b>Refresh browser when scene becomes active</b> off.</p></div></div>
    <!-- @league-end -->
    <div class="card"><div class="card-h"><h3>Sources</h3><div class="spacer"></div><span class="faint">OBS: Sources → + → Browser, paste the URL, set the size shown</span></div>
      <div class="card-b flush" id="o-src"></div></div>
    <p class="hint">Raw video (<span class="mono">/feed/N.mjpg</span>) is 720 × 480 with non-square pixels (an HDZero pilot's is 960 × 720, already 4:3): in OBS, right-click it → Transform →
    Edit Transform → Bounding Box Type <b>Stretch to bounds</b>, 4:3. For every source, right-click → Scale Filtering → <b>Lanczos</b>.</p>`;

  // @league-begin
  // ---------------- scenes
  const status = () => {
    const p = $('#o-status', el);
    p.className = 'pill ' + (OBS.ready ? 'pill-good' : /Wrong|Not reach|Bad/.test(OBS.status) ? 'pill-bad' : '');
    p.textContent = OBS.ready ? 'Connected' : OBS.status;
    $('#o-auto', el).checked = !!S.settings.obs_on;  // @league-line
    $('#o-hint', el).innerHTML = !isAppWindow() ? 'Scene control works from the Play League window on the race PC (it holds the OBS password).'  // @league-line
    // @rx: $('#o-hint', el).innerHTML = !isAppWindow() ? 'Scene control works from the Play RX window (it holds the OBS password).'
      : !OBS.ready ? 'Not connected: turn on OBS\'s WebSocket server (Tools → WebSocket Server Settings), then Connect.'
      : 'Click a scene to put it on air.';
    const scenes = OBS.ready ? OBS.scenes : [];
    const html = scenes.length ? scenes.map(s => `<button class="o-scene${s === current ? ' live' : ''}" data-scene="${esc(s)}">
        ${s === current ? '<span class="o-live">ON AIR</span>' : ''}<b>${esc(s)}</b>
        <span class="faint">${[['scene_pre', 'pre-race'], ['scene_race', 'race'], ['scene_results', 'results']].filter(([k]) => S.settings[k] === s).map(([, t]) => t).join(' · ')}</span></button>`).join('')
      : '<div class="empty" style="padding:var(--s4);grid-column:1 / -1">No scenes yet: connect to OBS (Connection settings) to list its scenes here.</div>';
    const host = $('#o-scenes', el);
    if (host.innerHTML !== html) host.innerHTML = html;
  };
  obsShow = status;
  const pollScene = async () => {
    if (!OBS.ready) return status();
    try {
      const r = await obsRequest('GetCurrentProgramScene');
      current = r.currentProgramSceneName || r.sceneName || '';
      const l = await obsRequest('GetSceneList');
      OBS.scenes = l.scenes.map(x => x.sceneName).reverse();
    } catch { /* OBS busy */ }
    status();
  };
  every(1500, pollScene, () => alive);
  $('#o-connect', el).onclick = async () => {
    if (!isAppWindow()) return toast('Scene control runs in the Play League window on the race PC');  // @league-line
    // @rx: if (!isAppWindow()) return toast('Scene control runs in the Play RX window');
    if (await obsConnect()) { toast(`OBS connected: ${OBS.scenes.length} scene${OBS.scenes.length === 1 ? '' : 's'}`); pollScene(); }
  };
  $('#o-scenes', el).addEventListener('click', async e => {
    const b = e.target.closest('[data-scene]');
    if (!b) return;
    try {
      await obsRequest('SetCurrentProgramScene', {sceneName: b.dataset.scene});
      current = b.dataset.scene;
      status();
    } catch (err) { toast(`OBS: ${err.message}`); }
  });
  $('#o-auto', el).onchange = async e => {
    S.settings = await post('/api/settings', {obs_on: e.target.checked});
    if (e.target.checked && isAppWindow() && !OBS.ready) obsConnect();
    toast(e.target.checked ? 'OBS follows the race: pre-race, race and results scenes' : 'Automatic scene switching off');
  };
  if (isAppWindow() && !OBS.ready && S.settings.obs_on) obsConnect().then(pollScene);
  else pollScene();

  // ---------------- the demo race (web/demo.js): a program view of the scenes, its clock shared with every source
  let dmShow = false, dmSrv = {on: false, t0: 0, pause: -1}, dmScene = '', dmCut = false;
  try { dmShow = localStorage.getItem('obs.demo') === '1'; dmCut = localStorage.getItem('obs.demo.cut') === '1'; } catch { /* private window */ }
  const SCENE_T = {scene_pre: 'Pre-race', scene_race: 'Race', scene_results: 'Results', scene_replay: 'Replay'};
  const SCENE_WHAT = {
    scene_pre: 'Pilot feeds dimmed behind the race-day overlay: up next, on the start, the countdown.',
    scene_race: 'Every pilot feed (name tag, lap counter) with the race-day overlay\'s live timing tower.',
    scene_results: 'The result card over the feeds (provisional until confirmed).',
    scene_replay: 'The replay source: the winner\'s last lap at half speed, with lap times.',
  };
  function dmBuild() {
    $('#dm-canvas', el).innerHTML = `
      <div class="dm-layer dm-feeds">${[1, 2, 3, 4].map(n => `<div class="dm-cell"><iframe src="/pilot/${n}?demo=1" title="Pilot ${n}"></iframe></div>`).join('')}</div>
      <div class="dm-layer dm-auto"><iframe src="/overlay/auto?demo=1" title="Race day overlay"></iframe></div>
      <div class="dm-layer dm-replay"><iframe src="/replay/out?demo=1" title="Replay"></iframe></div>`;
    $('#dm-tl', el).innerHTML = demo.PHASES.map((p, i) => {
      const to = (demo.PHASES[i + 1]?.[0] ?? demo.CYCLE);
      return `<button class="dm-seg ${p[2]}" data-at="${p[0]}" style="flex:${to - p[0]}" title="${esc(p[3])} · ${esc(SCENE_T[p[2]])} scene"><span>${esc(p[3])}</span></button>`;
    }).join('') + '<div class="dm-head" id="dm-head"></div>';
    dmFit();
  }
  function dmFit() {
    const st = $('#dm-stage', el), c = $('#dm-canvas', el);
    if (st && c) c.style.transform = `scale(${st.clientWidth / 1920})`;
  }
  const ro = new ResizeObserver(dmFit);
  ro.observe($('#dm-stage', el));
  async function dmSend(next) {  // the shared clock (and "in OBS too") to the server; every source follows within a moment
    dmSrv = {...dmSrv, ...next};
    demo.set(dmSrv);
    try { dmSrv = await post('/api/demo', dmSrv); demo.set(dmSrv); } catch { toast('Could not reach the app'); }
    dmTick();
  }
  function dmShowIt(on) {
    dmShow = on;
    try { localStorage.setItem('obs.demo', on ? '1' : '0'); } catch { /* private window */ }
    $('#dm-on', el).checked = on;
    $('#dm-body', el).classList.toggle('hidden', !on);
    if (on && !$('#dm-canvas iframe', el)) dmBuild();
    if (!on) $('#dm-canvas', el).innerHTML = '';
    sig = '';
    drawSources();
  }
  function dmTick() {
    if (!alive) return;
    $('#dm-obs', el).checked = !!dmSrv.on;
    $('#dm-cut', el).checked = dmCut;
    if (!dmShow) return;
    const t = demo.now(), ph = demo.phaseAt(t);
    $('#dm-play', el).textContent = dmSrv.pause >= 0 ? 'Play' : 'Pause';
    $('#dm-phase', el).textContent = ph.name;
    const real = S.settings[ph.scene];
    $('#dm-scene', el).textContent = `${SCENE_T[ph.scene]} scene${real ? ` · OBS “${real}”` : ''}`;
    $('#dm-what', el).textContent = SCENE_WHAT[ph.scene];
    const head = $('#dm-head', el);
    if (head) head.style.left = `${t / demo.CYCLE * 100}%`;
    for (const b of $$('.dm-seg', el)) b.classList.toggle('on', Number(b.dataset.at) === ph.from);
    const c = $('#dm-canvas', el);
    if (c && c.dataset.scene !== ph.scene) {
      c.dataset.scene = ph.scene;
      // cut the real OBS with it (only while the demo is on in OBS, and only to scenes picked in Settings)
      if (dmCut && dmSrv.on && real && OBS.ready && dmScene && dmScene !== ph.scene) obsRequest('SetCurrentProgramScene', {sceneName: real}).catch(() => {});
      dmScene = ph.scene;
    }
  }
  every(250, dmTick, () => alive);
  every(3000, async () => { try { dmSrv = await get('/api/demo'); demo.set(dmSrv); } catch { /* app busy */ } }, () => alive);
  $('#dm-on', el).onchange = e => dmShowIt(e.target.checked);
  $('#dm-obs', el).onchange = async e => {
    if (e.target.checked && !await ask({title: 'Show the demo race in OBS?', ok: 'Show it in OBS',
      text: 'Every Play League Browser Source in OBS (pilot feeds, overlays, replay) shows the made-up race instead of the real one, '
        + 'so you can build and check your scenes. <b>Anyone watching your stream would see it.</b><br><br>It switches itself off when a real race starts; switch it off here when you are done.'})) {
      e.target.checked = false;
      return;
    }
    await dmSend({on: e.target.checked});
    if (e.target.checked && !dmShow) dmShowIt(true);
    toast(e.target.checked ? 'OBS sources now show the demo race' : 'OBS sources back to the real race');
  };
  $('#dm-cut', el).onchange = e => {
    dmCut = e.target.checked;
    try { localStorage.setItem('obs.demo.cut', dmCut ? '1' : '0'); } catch { /* private window */ }
    if (dmCut && !OBS.ready) toast('Connect to OBS first (top of this page)');
    else if (dmCut && !dmSrv.on) toast('Cuts happen while the demo is on in OBS ("In OBS too")');
  };
  $('#dm-play', el).onclick = () => {
    const t = demo.now();
    dmSend(dmSrv.pause >= 0 ? {t0: Date.now() - dmSrv.pause * 1000, pause: -1} : {pause: +t.toFixed(2)});
  };
  $('#dm-restart', el).onclick = () => dmSend(dmSrv.pause >= 0 ? {pause: 0} : {t0: Date.now(), pause: -1});
  $('#dm-tl', el).addEventListener('click', e => {
    const tl = $('#dm-tl', el), r = tl.getBoundingClientRect(), at = Math.max(0, Math.min(demo.CYCLE - 0.1, (e.clientX - r.left) / r.width * demo.CYCLE));
    dmSend(dmSrv.pause >= 0 ? {pause: +at.toFixed(2)} : {t0: Date.now() - at * 1000, pause: -1});
  });
  get('/api/demo').then(j => { dmSrv = j; demo.set(j); dmShowIt(dmShow || !!j.on); }).catch(() => dmShowIt(dmShow));

  // @league-end
  // ---------------- sources
  // @league-begin
  const evOpts = (cur) => `<option value="current" ${cur === 'current' ? 'selected' : ''}>The loaded event (follows each race day)</option>
    ${lists.events.map(e => `<option value="${e.id}" ${String(cur) === String(e.id) ? 'selected' : ''}>${esc(e.name)} · ${esc(e.date)}</option>`).join('')}`;
  const lgOpts = (cur) => `<option value="current" ${cur === 'current' ? 'selected' : ''}>The loaded event's league</option>
    ${lists.leagues.map(l => `<option value="${l.id}" ${String(cur) === String(l.id) ? 'selected' : ''}>${esc(l.name)}${l.season ? ` · ${esc(l.season)}` : ''}</option>`).join('')}`;
  const pick = {bracket: 'current', board: 'current', boardKind: 'event', top: 10};
  // @league-end
  // @rx: const pick = {};
  try { Object.assign(pick, JSON.parse(localStorage.getItem('obs.pick') || '{}')); } catch { /* none */ }
  // what each source shows (the options build its URL; OBS needs the URL copied again after a change)
  const qs = o => { const s = Object.entries(o).filter(([, v]) => v != null).map(([k, v]) => `${k}=${v}`).join('&'); return s ? '?' + s : ''; };
  const pilotOpts = () => qs({name: pick.pname === false ? 0 : null, laps: pick.plaps === false ? 0 : null, slot: pick.pslot ? 1 : null});
  const chk = (k, label, on) => `<label class="row tight"><input type="checkbox" class="switch" data-pick="${k}" ${on ? 'checked' : ''}><span>${label}</span></label>`;
  const sources = () => {
    const out = [];
    const feeds = usedSlots().length || !dmShow ? usedSlots() : demo.pilots();  // no pilots yet: the demo's, to see what a feed looks like  // @league-line
    // @rx: const feeds = usedSlots();
    for (const s of feeds) out.push({group: rx ? 'Feeds' : 'Pilot feeds', key: 'p' + s.slot, title: `${esc(s.name)} <span class="faint">${esc(s.channel)}</span>`,
      what: rx ? 'This feed\'s video.' : 'This slot\'s video, with the pilot\'s name tag and lap counter. The URL stays with the slot when the pilot changes.',
      path: `/pilot/${s.slot}${rx ? '' : pilotOpts()}`, size: '1440 × 1080', aspect: '4 / 3',
      opt: rx ? '' : `<div class="row" style="gap:6px 16px;flex-wrap:wrap">${chk('pname', 'Name tag', pick.pname !== false)}${chk('plaps', 'Lap counter', pick.plaps !== false)}${chk('pslot', 'Slot number', !!pick.pslot)}
        <span class="faint">(all pilot feeds)</span></div>`});
    // @league-begin
    if (!rx) {
      // layouts from the layout editor (/overlay/editor): saved ones, then the presets
      const lays = [...(lists.layouts || []).map(x => [x.id, x.name || x.id]), ['preset-grid', 'Preset: Race day (all pilots)'], ['preset-auto', 'Preset: Race day (transparent)']];
      const lay = lays.some(x => x[0] === pick.layout) ? pick.layout : lays[0][0];
      out.push({group: 'Your layouts', key: 'custom', title: 'Custom layout',
        what: 'A source you design yourself in the layout editor: put any widget (pilot video, heat title, up next, timing tower, result, bracket, text, logos, shapes, other sources) anywhere, choose which scenes each one shows in, set the timing between scenes after a race and between races, and give it your own colours and fonts. Saving in the editor updates OBS at once.',
        path: `/overlay/custom?layout=${encodeURIComponent(lay)}`, size: '1920 × 1080',
        opt: `<div class="row" style="gap:6px 12px;flex-wrap:wrap"><select class="select" data-pick="layout">${lays.map(([v, t]) => `<option value="${esc(v)}" ${v === lay ? 'selected' : ''}>${esc(t)}</option>`).join('')}</select>
          <a class="btn btn-sm btn-primary" href="/overlay/editor?layout=${encodeURIComponent(lay)}" target="_blank" data-editor="${esc(lay)}">Open the layout editor</a>
          <span class="faint">The editor also opens in any browser at <span class="mono">${esc(location.origin)}/overlay/editor</span></span></div>`});
      out.push({group: 'Race day with video', key: 'grid', title: 'Race day (all pilots)',
        what: 'Every pilot\'s video in one source, laid out by how many fly, with the whole race day on it: up next over the feeds, the countdown, each pilot\'s position, lap, lap timer, last / best / gap, then the final places stamped and the result lap by lap over dimmed feeds, and the bracket between bracket heats. Tiles follow race position (arrows when someone moves up or down); P1 glows. Transparent around the tiles: put your own background under it in OBS.',
        path: '/overlay/grid' + qs({order: pick.gstable ? 'slot' : null, blur: pick.gblur === false ? 0 : null, bracket: pick.gbracket === false ? 0 : null}), size: '1920 × 1080',
        opt: `<div class="row" style="gap:6px 16px;flex-wrap:wrap">${chk('gstable', 'Keep the order stable (slot order)', !!pick.gstable)}${chk('gblur', 'Blur the feeds under the cards', pick.gblur !== false)}
          ${chk('gbracket', 'Show the bracket between bracket heats', pick.gbracket !== false)}</div>`});
      const parts = [['', 'Everything'], ['next', 'Up next only'], ['countdown', 'Countdown only'], ['hud', 'Timing tower only'], ['result', 'Result only'], ['bracket', 'Bracket only']];
      out.push({group: 'Overlays', key: 'auto', title: 'Race day (all-in-one)', what: 'One transparent source for the whole day: up next, the countdown, the live timing tower, the result (the scene under it darkened), the bracket after a bracket heat, then up next again. Pick one part to place the parts separately (one source each).',
        path: '/overlay/auto' + qs({only: pick.only || null, dim: pick.adim === false ? 0 : null, bracket: pick.abracket === false ? 0 : null}), size: '1920 × 1080',
        opt: `<div class="row" style="gap:6px 16px;flex-wrap:wrap"><select class="select" data-pick="only">${parts.map(([v, t]) => `<option value="${v}" ${(pick.only || '') === v ? 'selected' : ''}>${t}</option>`).join('')}</select>
          ${chk('adim', 'Darken the scene under the result', pick.adim !== false)}${chk('abracket', 'Show the bracket between bracket heats', pick.abracket !== false)}</div>`});
      out.push({group: 'Overlays', key: 'replay', title: 'Replay', what: 'The race the Replay page is showing (its OBS switch on): the pilots picked there (one, or up to four side by side), with a REPLAY badge and the race clock. Empty otherwise.', path: '/replay/out', size: '1920 × 1080', aspect: '16 / 9'});
      out.push({group: 'Overlays', key: 'race', title: 'Race standings', what: 'The race clock and live standings (laps, last, best). Transparent.', path: '/overlay/race', size: '1920 × 1080'});
      out.push({group: 'Overlays', key: 'bracket', title: 'Bracket', what: 'The event\'s mains bracket: heats fill in as results are confirmed, the loaded heat is outlined.',
        path: `/overlay/bracket?event=${pick.bracket}`, size: '1920 × 1080', opt: `<select class="select" data-pick="bracket">${evOpts(pick.bracket)}</select>`});
      out.push({group: 'Overlays', key: 'board', title: 'Leaderboard', what: 'An event\'s qualifying ranking, or a league table (points). Updates as results are confirmed.',
        path: pick.boardKind === 'league' ? `/overlay/board?league=${pick.board}&top=${pick.top}` : `/overlay/board?event=${pick.board}&top=${pick.top}`, size: '1920 × 1080',
        opt: `<div class="row tight"><select class="select" data-pick="boardKind"><option value="event" ${pick.boardKind === 'event' ? 'selected' : ''}>Event</option>
          <option value="league" ${pick.boardKind === 'league' ? 'selected' : ''}>League</option></select>
          <select class="select" data-pick="board">${pick.boardKind === 'league' ? lgOpts(pick.board) : evOpts(pick.board)}</select>
          <label class="row tight"><span class="faint">top</span><input class="input num" type="number" min="3" max="32" value="${pick.top}" data-pick="top" style="width:56px"></label></div>`});
    }
    // @league-end
    for (const s of usedSlots()) out.push({group: 'Raw video', key: 'r' + s.slot, title: `${esc(s.name)} <span class="faint">${esc(s.channel)}</span>`,
      what: 'The picture only, as Motion JPEG (for an OBS Media Source or other software). <span class="mono">/snapshot/' + s.slot + '.jpg</span> is one frame.',
      path: `/feed/${s.slot}.mjpg`, size: '720 × 480 → stretch to 4:3', raw: true});
    return out;
  };
  const open = new Set();
  function drawSources() {
    const list = sources();
    const s = list.map(x => x.key + x.path).join('|') + [...open].join(',') + dmShow;  // @league-line
    // @rx: const s = list.map(x => x.key + x.path).join('|') + [...open].join(',');
    if (s === sig) return;
    sig = s;
    let html = '', g = '';
    for (const x of list) {
      if (x.group !== g) { g = x.group; html += `<div class="o-group">${esc(g)}</div>`; }
      const url = base + x.path;
      html += `<div class="o-src" data-key="${x.key}"><div class="o-main"><div class="o-t">${x.title}</div><div class="o-what">${x.what}</div>
          ${x.opt ? `<div class="o-opt">${x.opt}</div>` : ''}
          <div class="o-url"><span class="mono o-urlbox" title="${esc(url)}">${esc(url)}</span><span class="o-size">${x.size}</span><button class="btn btn-sm" data-copy="${esc(url)}">Copy</button>
            ${x.raw ? '' : `<button class="btn btn-sm btn-ghost" data-prev="${x.key}">${open.has(x.key) ? 'Hide preview' : 'Preview'}</button>`}</div></div>
        ${open.has(x.key) ? `<div class="o-prev${x.aspect ? ' feed' : ''}">${dmShow ? '<span class="o-demo">DEMO</span>' : ''}<iframe src="${esc(x.path + (dmShow ? (x.path.includes('?') ? '&' : '?') + 'demo=1' : ''))}" title="preview" loading="lazy"></iframe></div>` : ''}</div>`;  // @league-line
        // @rx: ${open.has(x.key) ? `<div class="o-prev${x.aspect ? ' feed' : ''}"><iframe src="${esc(x.path)}" title="preview" loading="lazy"></iframe></div>` : ''}</div>`;
    }
    $('#o-src', el).innerHTML = html || '<div class="empty" style="padding:var(--s4)">No sources yet: add a ' + (rx ? 'feed on the Feeds' : 'pilot on the Slots') + ' page.</div>';
  }
  $('#o-src', el).addEventListener('click', e => {
    const ed = e.target.closest('[data-editor]');  // @league-line
    // the Mac app window opens no second window: the editor in the Mac's default browser  // @league-line
    if (ed && S.state?.platform === 'mac') { e.preventDefault(); post('/api/open-editor', {layout: ed.dataset.editor}).then(() => toast('The layout editor opens in your browser')).catch(() => {}); return; }  // @league-line
    const c = e.target.closest('[data-copy]');
    if (c) { copy(c.dataset.copy).then(() => toast('Copied: paste it into an OBS Browser Source')); return; }
    const p = e.target.closest('[data-prev]');
    if (p) { open.has(p.dataset.prev) ? open.delete(p.dataset.prev) : open.add(p.dataset.prev); drawSources(); }
  });
  $('#o-src', el).addEventListener('change', e => {
    const k = e.target.dataset.pick;
    if (!k) return;
    pick[k] = e.target.type === 'checkbox' ? e.target.checked : k === 'top' ? Math.max(3, Math.min(32, Number(e.target.value) || 10)) : e.target.value;
    if (k === 'boardKind') pick.board = 'current';  // @league-line
    try { localStorage.setItem('obs.pick', JSON.stringify(pick)); } catch { /* private window */ }
    drawSources();
  });
  // @league-begin
  Promise.all([get('/api/events').catch(() => []), get('/api/leagues').catch(() => []), get('/api/layouts').catch(() => [])]).then(([e, l, y]) => {
    lists = {events: e, leagues: l, layouts: y};
    sig = '';
    drawSources();
  });
  // back from the layout editor (its own window): the saved layouts again
  const onFocus = () => {
    if (!alive) { removeEventListener('focus', onFocus); return; }
    get('/api/layouts').then(y => { lists = {...lists, layouts: y}; sig = ''; drawSources(); }).catch(() => {});
  };
  addEventListener('focus', onFocus);
  // @league-end
  const off = onState(drawSources);
  drawSources();
  return {unmount() { alive = false; off(); ro.disconnect(); obsShow = () => {}; }};  // @league-line
  // @rx: return {unmount() { alive = false; off(); obsShow = () => {}; }};
};

// @league-begin
// ---- Replay: a race's footage from the DVR, every pilot in step with the race clock, the laps on a timeline;
// void a lap or DQ from here (with what it changes spelled out first); its own OBS output (/replay/out).
const RP = {pick: null};  // the race picked (kept while moving between pages)
// the race list's filters, kept for this session of the app (until it is closed); by default the running events
const RP_FILTER0 = {event: 'running', kind: '', day: '', pilot: ''};
function rpFilter() {
  try { return {...RP_FILTER0, ...JSON.parse(sessionStorage.getItem('replay.filter') || '{}')}; } catch { return {...RP_FILTER0}; }
}
function rpFilterSave(f) { try { sessionStorage.setItem('replay.filter', JSON.stringify(f)); } catch { /* private window */ } }
function raceStartMs(started) {
  const t = Date.parse(String(started || '').replace(' ', 'T'));  // "2026-11-13 12:05:01.123", local time
  return Number.isFinite(t) ? t : 0;
}
const heatName = r => r.bracket_label || (r.kind === 'main' ? 'Main' : r.kind === 'practice' ? 'Practice' : r.kind === 'round' ? 'Round' : r.kind ? 'Qualifying' : '')
  + (r.kind && !r.bracket_label ? ` ${r.round ?? ''} · Heat ${r.number ?? ''}` : '');
views.replay = el => {
  let alive = true, R = null, segs = [], view = 0, rt = -2, playing = false, rate = 1, clockAt = 0, clockRt = 0, air = [], obsOut = false, lastPost = 0;
  const vids = new Map();  // slot -> {v, seg, box}: the videos on the page now
  // every pilot's <video>, kept while the page is open: a redraw (a lap voided, another view) moves them into the
  // new boxes with what they have loaded, instead of loading the footage all over again
  const pool = new Map();  // slot -> {v, seg, loadedAt, reloads}
  const MAX_AIR = 4;  // pilots on the OBS replay at once
  const show = {laps: true, timer: true, name: true};  // what the OBS replay shows on the picture
  // the race director's view: one big main feed (view = its slot) with the others as thumbnails beside it, or every
  // feed in a grid (view = 'all'); the race list can be folded away to give the player the page
  const lsGet = k => { try { return localStorage.getItem(k); } catch { return null; } }, lsSet = (k, v) => { try { localStorage.setItem(k, v); } catch { /* private window */ } };
  if (lsGet('replay.grid') === '1') view = 'all';
  let fold = lsGet('replay.fold') === '1';
  let fsOn = false, fsWin = false;  // the player full screen; the window (or browser) put full screen for it
  try { Object.assign(show, JSON.parse(localStorage.getItem('replay.show') || '{}')); } catch { /* none saved */ }
  el.innerHTML = `
    <div class="view-head"><h1>Replay</h1><span class="sub">Every race is recorded: watch it back, check a lap, put it on stream.</span>
      <div class="spacer"></div><button class="btn btn-sm" data-act="recs" title="Every recording on this PC: sizes, keep, delete">Recordings &amp; disk space</button>
      <a class="btn btn-sm btn-ghost" href="#/settings/dvr">Recording settings</a></div>
    <div class="rp-layout${fold ? ' fold' : ''}" id="rp-layout">
      <div class="card rp-list"><div class="card-h"><h3>Races</h3><div class="spacer"></div><span class="faint" id="rp-count"></span></div>
        <div class="rp-filters" id="rp-filt"></div>
        <div class="card-b flush" id="rp-races"></div></div>
      <div class="rp-main" id="rp-main"><div class="card empty"><b>Pick a race</b>Its footage, every lap and the result.</div></div>
    </div>`;

  // ---------------- the race list: the race now (live / in review) and the confirmed ones
  let list = [];
  const filt = rpFilter();
  async function loadList() {
    const races = await get('/api/races?limit=500').catch(() => []);
    list = races.map(r => ({key: 'db' + r.id, id: r.id, title: (r.heat_id && r.kind && heatName(r)) || (r.event ? 'Race' : 'Quick race'), event: r.event || 'Quick race',
      pilots: r.pilots || '', started: r.started, confirmed: r.confirmed, event_status: r.event_status, heat_id: r.heat_id, latest: r.latest,
      event_id: r.event_id || 0, kind: r.event_id ? r.kind || 'race' : 'quick', day: String(r.started || '').slice(0, 10)}));
    drawFilters();
    drawList();
  }
  // ---------------- filters: event (running ones by default), kind of race, day, pilot
  const KIND_T = {qualifying: 'Qualifying', main: 'Mains', practice: 'Practice', round: 'Round robin', quick: 'Quick races', race: 'Other races'};
  const running = x => x.event_id && x.event_status && x.event_status !== 'done';
  function passes(x, f = filt) {
    if (f.event === 'running' && !running(x)) return false;
    if (f.event === 'quick' && x.event_id) return false;
    if (f.event && !['running', 'all', 'quick'].includes(f.event) && String(x.event_id) !== f.event) return false;
    if (f.kind && x.kind !== f.kind) return false;
    if (f.day && x.day !== f.day) return false;
    if (f.pilot && !x.pilots.toLowerCase().includes(f.pilot.toLowerCase())) return false;
    return true;
  }
  function drawFilters() {
    // events, newest first; a name used by more than one gets its first race's day and time added
    const evs = [...new Map(list.filter(x => x.event_id).map(x => [x.event_id, x])).values()];
    const same = n => evs.filter(x => x.event === n).length > 1;
    const evName = x => same(x.event) ? `${x.event} (${String(list.filter(y => y.event_id === x.event_id).at(-1).started).slice(5, 16).replace('-', '/')})` : x.event;
    const kinds = [...new Set(list.map(x => x.kind))], days = [...new Set(list.map(x => x.day).filter(Boolean))];
    const opt = (v, t, cur) => `<option value="${esc(v)}" ${cur === v ? 'selected' : ''}>${esc(t)}</option>`;
    const fmtDay = d => new Date(d + 'T12:00').toLocaleDateString(undefined, {weekday: 'short', day: 'numeric', month: 'short'});
    const html = `<select class="select" data-f="event" title="Which races">${opt('running', 'Running events', filt.event)}${opt('all', 'All races', filt.event)}${opt('quick', 'Quick races', filt.event)}
        ${evs.map(x => opt(String(x.event_id), evName(x), filt.event)).join('')}</select>
      <div class="row tight"><select class="select" data-f="kind">${opt('', 'Any heat', filt.kind)}${kinds.map(k => opt(k, KIND_T[k] || k, filt.kind)).join('')}</select>
        <select class="select" data-f="day">${opt('', 'Any day', filt.day)}${days.map(d => opt(d, fmtDay(d), filt.day)).join('')}</select></div>
      <div class="row tight"><input class="input" data-f="pilot" placeholder="Pilot" value="${esc(filt.pilot)}" style="flex:1">
        <button class="btn btn-sm btn-ghost" data-act="fclear" title="Back to the running events, nothing else filtered" ${JSON.stringify(filt) === JSON.stringify(RP_FILTER0) ? 'disabled' : ''}>Reset</button></div>`;
    const host = $('#rp-filt', el);
    if (host.dataset.h !== html && !host.contains(document.activeElement)) { host.dataset.h = html; host.innerHTML = html; }
  }
  function setFilter(k, v) {
    filt[k] = v;
    rpFilterSave(filt);
    drawFilters();
    drawList();
  }
  $('#rp-filt', el).addEventListener('change', e => { const k = e.target.dataset.f; if (k && k !== 'pilot') setFilter(k, e.target.value); });
  $('#rp-filt', el).addEventListener('input', e => { if (e.target.dataset.f === 'pilot') { filt.pilot = e.target.value; rpFilterSave(filt); drawList(); } });
  $('#rp-filt', el).addEventListener('click', e => {
    if (e.target.closest('[data-act="fclear"]')) { Object.assign(filt, RP_FILTER0); rpFilterSave(filt); $('#rp-filt', el).dataset.h = ''; drawFilters(); drawList(); }
  });
  function current() {
    const r = S.race;
    if (!r || !r.id || r.phase === 'none' || r.phase === 'discarded' || !r.started) return null;
    const live = r.phase === 'racing', review = S.flow?.phase === 'results';
    if (!live && !review) return null;
    return {key: 'cur', cur: true, title: r.heat || 'Race', event: r.event || 'Practice', started: r.started, live, review, reopened: r.reopened,
      db_id: r.db_id, heat_id: r.heat_id, pilots: r.pilots.filter(p => p.in).map(p => p.name).join(' v ')};
  }
  function drawList() {
    const c = current(), shown = list.filter(x => !(c && c.reopened && x.id === c.db_id) && passes(x));
    const items = (c ? [c] : []).concat(shown);  // the race now: always on top, whatever the filters
    $('#rp-count', el).textContent = list.length ? (shown.length === list.length ? `${list.length} confirmed` : `${shown.length} of ${list.length}`) : '';
    const html = items.length ? items.map(x => {
      const pill = x.cur ? (x.live ? '<span class="pill pill-bad pill-live">Live</span>' : x.reopened ? '<span class="pill pill-warn">Editing</span>' : '<span class="pill pill-warn">To confirm</span>')
        : x.event_status && x.event_status !== 'done' && x.heat_id ? '<span class="pill plain" title="Its event is still running">Running</span>' : '';
      const when = String(x.started || '').slice(5, 16).replace('-', '/');
      return `<button class="rp-race${RP.pick === x.key ? ' on' : ''}" data-key="${x.key}"><div class="row tight"><b>${esc(x.title)}</b>${pill}</div>
        <div class="faint">${esc(x.event)} · ${esc(when)}</div><div class="rp-pilots">${esc(x.pilots)}</div></button>`;
    }).join('') : list.length ? `<div class="empty" style="padding:var(--s4)">${filt.event === 'running' ? 'No races in a running event.' : 'No races match.'}
        <button class="btn btn-sm" data-act="fall" style="margin-top:var(--s2)">Show all races</button></div>`
      : '<div class="empty" style="padding:var(--s4)">No races yet. Every race is recorded from now on.</div>';
    const host = $('#rp-races', el);
    if (host.innerHTML !== html) host.innerHTML = html;
  }
  $('#rp-races', el).addEventListener('click', e => {
    if (e.target.closest('[data-act="fall"]')) return setFilter('event', 'all');
    const b = e.target.closest('[data-key]');
    if (b) pick(b.dataset.key);
  });

  // ---------------- one race: its pilots, passes and footage
  async function pick(key, keepTime) {
    RP.pick = key;
    drawList();
    let r;
    if (key === 'cur') {
      const c = current();
      if (!c) { RP.pick = null; return; }
      const x = S.race;
      r = {key, title: c.title, event: c.event, started: x.started, live: c.live, review: c.review, reopened: x.reopened, heat_id: x.heat_id, db_id: x.db_id,
        mode: x.mode, length_s: x.elapsed_s, editable: true,
        pilots: x.pilots.filter(p => p.in).map(p => ({slot: p.slot, name: p.name, channel: p.channel, position: p.position, laps: p.laps, status: p.status,
          passes: (p.passes || []).map((q, i) => ({t: q.t, removed: q.removed, manual: q.manual, early: !!q.early, counted: q.counted, i}))}))};
    } else {
      const it = list.find(x => x.key === key);
      if (!it) return;
      const d = await get(`/api/races/${it.id}`).catch(() => null);
      if (!d) return toast('That race is gone');
      const passes = d.passes;
      r = {key, title: it.title, event: it.event, started: d.race.started, event_status: d.race.event_status, heat_id: d.race.heat_id, db_id: it.id,
        latest: d.race.latest, mode: d.race.mode, editable: false,
        pilots: d.results.map(p => ({slot: p.slot, name: p.name, channel: p.channel, position: p.position, laps: p.laps, status: p.status,
          passes: passes.filter(q => q.slot === p.slot).map((q, i) => ({t: q.t, removed: !!q.removed, manual: !!q.manual, early: !!q.early, counted: !q.removed, i}))}))};
      // the race as flown: up to a few seconds after the last gate pass (not the format's time limit, and not the
      // recording that carries on after it)
      const last = Math.max(0, ...passes.map(q => q.t));
      r.length_s = Math.max(10, last + 4);
    }
    r.start_ms = raceStartMs(r.started);
    R = r;
    if (!keepTime) rt = -2, playing = false;
    const from = r.start_ms - 15000, to = r.start_ms + ((r.live ? 3600 : r.length_s) + 20) * 1000;
    segs = r.start_ms ? await get(`/api/dvr/segments?from=${from}&to=${to}`).catch(() => []) : [];
    air = air.filter(s => R.pilots.some(p => p.slot === s));
    if (!air.length && R.pilots[0]) air = [R.pilots[0].slot];
    drawRace();
  }
  // a confirmed race that can be changed: a quick race, or a heat's latest result (later heats came from it)
  const changeable = () => !R.editable && R.db_id && (!R.heat_id || !R.latest || R.latest === R.db_id);
  const segFor = (slot, epoch) => segs.find(s => s.slot === slot && epoch >= s.start_ms - 200 && (!s.end_ms || epoch <= s.end_ms + 200));
  const statusInfo = () => {
    if (R.live) return ['pill-bad pill-live', 'Live', 'The race is running: a lap voided or a DQ applies straight away, and the race goes on.'];
    if (R.reopened) return ['pill-warn', 'Editing a confirmed result', 'Changes are saved only when you press <b>Save changes</b>; until then the old result stands.'];
    if (R.review && S.race?.recovered) return ['pill-warn', 'Recovered: result to confirm', 'The app stopped during this race (a crash, a power cut). Every gate pass up to then was kept: add any lap flown after it by hand, then press <b>Confirm result</b>.'];
    if (R.review) return ['pill-warn', 'Result to confirm', 'Changes apply to the result in review; press <b>Confirm result</b> when it is right.'];
    if (!R.heat_id) return ['pill-good', 'Confirmed · quick race', 'Void a lap or DQ right here: the result is changed and saved straight away.'];
    if (R.latest && R.latest !== R.db_id) return ['plain', 'Confirmed (raced again later)', 'This heat was raced again later: only its latest result can be changed.'];
    return [R.event_status === 'done' ? 'plain' : 'pill-good', R.event_status === 'done' ? 'Confirmed · event finished' : 'Confirmed · event still running',
      'Void a lap or DQ right here: the result is changed and saved straight away, and positions, bracket progress and league points follow.'];
  };
  function drawRace() {
    const main = $('#rp-main', el);
    if (!R) return;
    vids.clear();
    const [pc, pt, note] = statusInfo();
    const canReopen = changeable();
    if (view !== 'all' && !R.pilots.some(p => p.slot === view)) view = R.pilots[0]?.slot ?? 'all';
    const grid = view === 'all', shown = R.pilots, focus = grid ? null : R.pilots.find(p => p.slot === view);
    const noFootage = !segs.length;
    const tile = (p, kind) => `<div class="rp-vid${air.includes(p.slot) ? ' air' : ''}" data-slot="${p.slot}" title="${kind === 'big' ? 'Click: play / pause (Space). Ctrl-click: add to / take off the OBS replay' : kind === 'thumb' ? `Click: watch ${esc(p.name)} big. Ctrl-click: add to / take off the OBS replay` : `Click: only ${esc(p.name)} on the OBS replay. Shift-click: add them to it`}">
              <div class="rp-cap"><b>${esc(p.name)}</b><span class="faint">${esc(p.channel)}</span>${p.status !== 'ok' ? `<span class="pill pill-bad plain">${esc(p.status.toUpperCase())}</span>` : ''}<span class="pill rp-onobs">On OBS</span></div>
              <div class="rp-nofeed hidden">No footage at this moment</div></div>`;
    const others = focus ? R.pilots.filter(p => p !== focus) : [];
    const held = p => `<div class="rp-vid rp-held${air.includes(p.slot) ? ' air' : ''}" data-held="${p.slot}" title="${esc(p.name)} is in the player. Ctrl-click: add to / take off the OBS replay"><div class="rp-cap"><b>${esc(p.name)}</b><span class="faint">${esc(p.channel)}</span><span class="pill rp-onobs">On OBS</span></div><div class="rp-heldt">In the player</div></div>`;
    main.innerHTML = `
      <div class="card"><div class="card-h"><div><h3>${esc(R.title)}</h3><div class="faint">${esc(R.event)} · ${esc(String(R.started).slice(0, 19))}</div></div>
          <span class="pill ${pc}" style="margin-left:var(--s3)">${pt}</span><div class="spacer"></div>
          <button class="btn btn-sm" data-act="fold" title="Give the player the whole page (or bring the race list back)">${fold ? 'Show races' : 'Hide races'}</button>
          ${R.reopened ? '<button class="btn btn-sm" data-act="cancel">Cancel</button><button class="btn btn-sm btn-primary" data-act="save">Save changes</button>' : ''}
          ${R.review && !R.reopened ? '<button class="btn btn-sm btn-primary" data-act="confirm">Confirm result</button>' : ''}
          ${canReopen ? '<button class="btn btn-sm" data-act="reopen">Edit this result</button>' : ''}</div>
        <div class="card-b stack">
          <p class="hint" style="margin:0">${note}</p>
          <div class="rp-viewbar"><div class="seg" id="rp-view" title="The feed to watch big (keys 1–${R.pilots.length})">${R.pilots.map((p, k) => `<button data-v="${p.slot}" class="${view === p.slot ? 'on' : ''}"><small>${k + 1}</small> ${esc(p.name)}</button>`).join('')}
            <button data-v="all" class="${grid ? 'on' : ''}" title="Every feed the same size (G)">Grid</button></div>
            ${noFootage ? '' : '<button class="btn btn-sm" data-ctl="full" title="The player full screen (F); Esc to come back">Full screen</button>'}</div>
          <div class="rp-player" id="rp-player" style="--lanes:${R.pilots.length}">
          ${noFootage ? `<div class="card empty"><b>No footage for this race</b>${R.start_ms ? 'It was raced before recording was on, or its files have been deleted to make room.' : 'This race has no start time saved (raced before the DVR existed).'}</div>`
            : grid ? `<div class="rp-vids grid">${shown.map(p => tile(p, 'grid')).join('')}</div>`
            : `<div class="rp-stage${others.length ? '' : ' solo'}"><div class="rp-big">${tile(focus, 'big')}</div>${others.length ? `<div class="rp-thumbs">${R.pilots.map(p => p === focus ? held(p) : tile(p, 'thumb')).join('')}</div>` : ''}</div>`}
          <div class="rp-controls">
            <button class="btn btn-sm" data-ctl="back5" title="5 s back">−5 s</button><button class="btn btn-sm" data-ctl="prev" title="One frame back (←)">◀︎ frame</button>
            <button class="btn btn-primary" data-ctl="play" id="rp-play" style="min-width:90px">${playing ? 'Pause' : 'Play'}</button>
            <button class="btn btn-sm" data-ctl="next" title="One frame on (→)">frame ▶︎</button><button class="btn btn-sm" data-ctl="fwd5" title="5 s on">+5 s</button>
            <select class="select" id="rp-rate" style="width:80px">${[0.25, 0.5, 1, 2].map(x => `<option value="${x}" ${x === rate ? 'selected' : ''}>${x}×</option>`).join('')}</select>
            <span class="race-clock" id="rp-clock"></span><div class="spacer"></div>
            <button class="btn btn-sm rp-fsx" data-ctl="full" title="Back to the page (Esc)">Exit full screen</button>
            <label class="row tight"><span class="faint">OBS</span><input type="checkbox" class="switch" id="rp-obs" ${obsOut ? 'checked' : ''} title="Send this replay to the OBS replay source"></label>
            <button class="btn btn-sm" data-act="cut" title="Switch OBS to the replay scene (Settings → OBS)">On air</button>
            <button class="btn btn-sm btn-ghost" data-act="keep" title="Never delete this race's footage">Keep footage</button>
            ${noFootage ? '' : '<button class="btn btn-sm btn-ghost" data-act="delfoot" title="Delete this race\'s video files from the PC">Delete footage</button>'}</div>
          <div class="rp-tl" id="rp-tl"></div></div>
          <div class="rp-air" id="rp-air"></div>
          <div class="rp-show"><span class="faint">Shown on it:</span>
            <label class="row tight"><input type="checkbox" class="switch" data-show="laps" ${show.laps ? 'checked' : ''}><span>Laps</span></label>
            <label class="row tight"><input type="checkbox" class="switch" data-show="timer" ${show.timer ? 'checked' : ''}><span>Lap timer</span></label>
            <label class="row tight"><input type="checkbox" class="switch" data-show="name" ${show.name ? 'checked' : ''}><span>Pilot name</span></label></div>
          <div class="rp-laps" id="rp-laps"></div>
        </div></div>`;
    for (const p of shown) {
      const box = $(`.rp-vid[data-slot="${p.slot}"]`, main);
      if (!box) continue;
      let o = pool.get(p.slot);
      if (!o) pool.set(p.slot, o = {v: Object.assign(document.createElement('video'), {muted: true, playsInline: true, preload: 'auto'}), seg: null});
      o.box = box;
      box.prepend(o.v);
      vids.set(p.slot, o);
    }
    for (const [slot, o] of pool) if (!vids.has(slot)) o.v.pause();  // not in this view: kept loaded, out of the page
    drawAir();
    drawTimeline();
    drawLaps();
    if (fsOn) { $('#rp-player', el)?.classList.add('fs'); const b = $('[data-ctl="full"]', el); if (b) b.textContent = 'Exit full screen'; fitPlayer(); }
    seek(rt, true);
  }
  // who is on the OBS replay: a button per pilot (the ones on it lit); click = only them, + = add (side by side)
  function drawAir() {
    const host = $('#rp-air', el);
    if (!host || !R) return;
    host.innerHTML = `<span class="faint">On the OBS replay:</span>${R.pilots.map(p => { const on = air.includes(p.slot); return `<span class="rp-airp${on ? ' on' : ''}"><button data-air="${p.slot}" title="Only ${esc(p.name)} on the OBS replay">${esc(p.name)}</button><button data-airadd="${p.slot}" class="rp-airadd" title="${on ? `Take ${esc(p.name)} off the OBS replay` : `Add ${esc(p.name)} to the OBS replay, side by side (up to ${MAX_AIR})`}" ${!on && air.length >= MAX_AIR ? 'disabled' : ''}>${on ? '−' : '+'}</button></span>`; }).join('')}
      <span class="faint">${air.length > 1 ? `${air.length} side by side` : '+ or shift-click: two or more side by side'}</span>`;
    for (const [slot, o] of vids) o.box.classList.toggle('air', air.includes(slot));
    for (const h of $$('.rp-held[data-held]', el)) h.classList.toggle('air', air.includes(Number(h.dataset.held)));
  }
  function setAir(next) {
    air = next.filter((s, i) => next.indexOf(s) === i).slice(0, MAX_AIR);
    if (!air.length && R?.pilots[0]) air = [R.pilots[0].slot];
    drawAir();
    postObs(true);
  }
  // timeline: race time on x, one lane per pilot, a mark per gate pass (HS = holeshot; struck = voided)
  const span = () => [-3, Math.max(10, (R.live ? Math.max(R.length_s, rt + 5) : R.length_s) + 2)];
  // what each pass is: the holeshot (the first that counts), lap N, a voided pass, or an early gate pass (seen
  // inside the minimum lap time: not a lap unless used); `after` = seconds since the last pass that counts
  function passRoles(passes) {
    let prev = null, n = -1;
    return passes.map(q => {
      const after = prev != null ? q.t - prev : null;
      if (q.removed) return {kind: q.early ? 'early' : 'void', tag: q.early ? 'Gate' : 'Void', after};
      n++;
      prev = q.t;
      return {kind: n ? 'lap' : 'hs', tag: n ? `L${n}` : 'HS', name: n ? `Lap ${n}` : 'Holeshot', after};
    });
  }
  function drawTimeline() {
    const [a, b] = span(), x = t => ((t - a) / (b - a) * 100).toFixed(3) + '%';
    let ticks = '';
    for (let t = 0; t <= b; t += b - a > 120 ? 30 : b - a > 40 ? 10 : 5) ticks += `<span class="rp-tick" style="left:${x(t)}">${clock(t).replace(/\.\d$/, '')}</span>`;
    $('#rp-tl', el).innerHTML = `<div class="rp-ticks">${ticks}</div>${R.pilots.map(p => { const roles = passRoles(p.passes); return `<div class="rp-lane"><span class="rp-lname">${esc(p.name)}</span><div class="rp-track">
        ${p.passes.map((q, k) => { const r = roles[k]; return `<button class="rp-mark${q.removed ? ' struck' : ''}${q.manual ? ' manual' : ''}${r.kind === 'early' ? ' early' : ''}" style="left:${x(q.t)}" data-slot="${p.slot}" data-i="${q.i}"
          title="${r.kind === 'early' ? `Gate pass, ${r.after != null ? r.after.toFixed(2) + ' s after the last lap' : 'not counted'} (inside the minimum lap time)` : r.kind === 'void' ? 'Voided pass' : r.name} at ${q.t.toFixed(2)} s">${r.kind === 'lap' ? r.tag.slice(1) : r.kind === 'early' ? '•' : r.tag === 'Void' ? '×' : r.tag}</button>`; }).join('')}</div></div>`; }).join('')}
      <div class="rp-headwrap"><div class="rp-head" id="rp-head"></div></div>`;
  }
  function drawLaps() {
    $('#rp-laps', el).innerHTML = R.pilots.map(p => {
      const roles = passRoles(p.passes);
      const chips = p.passes.map((q, k) => {
        const r = roles[k];
        if (r.kind === 'early')
          return `<span class="rp-chip early"><button class="rp-go" data-slot="${p.slot}" data-t="${q.t}" title="Go to it: a gate pass inside the minimum lap time, not counted">Gate ${q.t.toFixed(2)}${r.after != null ? ` <small>+${r.after.toFixed(2)}</small>` : ''}</button>
            <button class="rp-use" data-slot="${p.slot}" data-i="${q.i}" title="Count this pass instead of the one before it: the near miss and this pass become one lap">Use</button></span>`;
        // a lap shows its lap time; when it happened (race time) is the small figure
        const main = r.kind === 'hs' ? `HS ${q.t.toFixed(2)}` : r.after != null ? `${q.removed ? '×' : r.tag + ' '}${r.after.toFixed(2)}` : `${q.removed ? '×' : r.tag + ' '}–`;
        const when = r.kind === 'hs' ? '' : ` <small>@${q.t.toFixed(1)}</small>`;
        return `<span class="rp-chip${q.removed ? ' struck' : ''}"><button class="rp-go" data-slot="${p.slot}" data-t="${q.t}" title="${r.kind === 'hs' ? 'Holeshot: start to the first gate pass' : `${r.name || 'Voided lap'}: ${r.after != null ? r.after.toFixed(2) + ' s' : ''}, ended ${q.t.toFixed(2)} s into the race`}. Click to go to it">${main}${when}</button>
          ${r.kind !== 'hs' ? `<button class="rp-void" data-slot="${p.slot}" data-i="${q.i}" title="${q.removed ? 'Count this pass again' : 'Void this lap'}">${q.removed ? 'Restore' : 'Void'}</button>` : ''}</span>`;
      }).join('');
      return `<div class="rp-lrow"><div class="rp-lwho"><b>${esc(p.name)}</b><span class="faint">${p.position ? `P${p.position} · ` : ''}${p.laps ?? 0} laps</span>
          ${p.status === 'dq' ? '<button class="btn btn-sm" data-dq="ok" data-slot="' + p.slot + '">Lift DQ</button>' : `<button class="btn btn-sm btn-ghost" data-dq="dq" data-slot="${p.slot}">DQ</button>`}</div>
        <div class="rp-chips">${chips || '<span class="faint">No passes</span>'}</div></div>`;
    }).join('');
  }

  // ---------------- playback: a race clock; every video follows it
  const nowRt = () => playing ? clockRt + (performance.now() - clockAt) / 1000 * rate : rt;
  function seek(t, force) {
    rt = t;
    clockRt = t, clockAt = performance.now();
    sync(force);
    postObs(true);
  }
  function sync(force) {
    if (!R) return;
    const t = nowRt(), epoch = R.start_ms + t * 1000;
    for (const [slot, o] of vids) {
      const s = segFor(slot, epoch);
      o.box.querySelector('.rp-nofeed').classList.toggle('hidden', !!s);
      if (!s) { o.v.pause(); continue; }
      const want = (epoch - s.start_ms) / 1000;
      // a file still being recorded is only as long as it was when it was loaded: a moment recorded since then
      // needs it asked for again
      const stale = o.seg === s.file && o.loadedAt < (s.end_ms || Infinity) && epoch > o.loadedAt - 1500 && Date.now() - o.loadedAt > 2000;
      if (o.seg !== s.file || stale) {
        o.seg = s.file;
        o.loadedAt = Date.now();
        o.reloads = (o.reloads || 0) + 1;
        o.v.src = s.url + (stale ? `?r=${o.reloads}` : '');
        o.v.addEventListener('loadedmetadata', () => { o.v.currentTime = Math.max(0, (R.start_ms + nowRt() * 1000 - s.start_ms) / 1000); if (playing) o.v.play().catch(() => {}); }, {once: true});
        continue;
      }
      o.v.playbackRate = rate;
      if (force || Math.abs(o.v.currentTime - want) > (playing ? 0.15 : 0.008)) o.v.currentTime = Math.max(0, want);  // paused: the exact frame
      if (playing && o.v.paused) o.v.play().catch(() => {});
      if (!playing && !o.v.paused) o.v.pause();
    }
  }
  function frame() {
    if (!alive) return;
    if (R) {
      const t = nowRt();
      if (playing) rt = t;
      // the end of the race (a few seconds after its last gate pass): the replay stops there, never left running
      if (playing && !R.live && t >= span()[1]) { rt = span()[1]; setPlaying(false); }
      const c = $('#rp-clock', el), h = $('#rp-head', el);
      if (c) c.textContent = (t < 0 ? '−' : '') + clock(Math.abs(t));
      if (h) { const [a, b] = span(); h.style.left = ((t - a) / (b - a) * 100) + '%'; }
    }
    requestAnimationFrame(frame);
  }
  every(400, () => { if (playing) sync(false); postObs(false); }, () => alive);
  // footage still being recorded (the race now, or one just finished): its files grow and a new one starts every
  // few minutes, so the list is asked for again (the OBS replay source gets it with the next update)
  every(3000, async () => {
    if (!R || !R.start_ms || !(segs.some(x => !x.end_ms) || (!segs.length && Date.now() - R.start_ms < 15 * 60000))) return;
    const r0 = R, from = R.start_ms - 15000, to = R.start_ms + ((R.live ? 3600 : R.length_s) + 20) * 1000;
    const next = await get(`/api/dvr/segments?from=${from}&to=${to}`).catch(() => null);
    if (!next || R !== r0 || JSON.stringify(next) === JSON.stringify(segs)) return;
    const had = segs.length;
    segs = next;
    if (!had !== !segs.length) drawRace(); else sync(false);
    postObs(true);
  }, () => alive);
  function setPlaying(on) {
    rt = nowRt();
    playing = on;
    clockRt = rt, clockAt = performance.now();
    const b = $('#rp-play', el);
    if (b) b.textContent = on ? 'Pause' : 'Play';
    sync(true);
    postObs(true);
  }
  // the OBS replay source follows: which file, where, playing or not. Sent with the OBS switch off too (on: false):
  // the source then has every pilot's footage loaded and at the right moment, hidden, so switching it on (or
  // to another pilot) shows the picture at once instead of loading it then
  function postObs(now) {
    if (!R) return;
    if (!now && performance.now() - lastPost < 1000) return;
    lastPost = performance.now();
    const pilots = air.map(s => R.pilots.find(x => x.slot === s)).filter(Boolean).map(p => ({slot: p.slot, name: p.name || '', channel: p.channel || '', status: p.status || 'ok',
      passes: (p.passes || []).filter(q => !(q.early && q.removed)).map(q => ({t: q.t, removed: !!q.removed, manual: !!q.manual}))}));
    const p = pilots[0];  // (slot, name ...: the first one, as the source read it before 0.9.3.11)
    post('/api/replay', {on: obsOut, title: R.title, event: R.event, start_ms: R.start_ms, pilots, slot: p?.slot || 0, name: p?.name || '', channel: p?.channel || '',
      status: p?.status || 'ok', passes: p?.passes || [],
      segs: segs.map(s => ({slot: s.slot, url: s.url, start_ms: s.start_ms, end_ms: s.end_ms})),  // every pilot's: loaded ahead
      show, rt: nowRt(), playing, rate, end_rt: R.live ? 0 : span()[1], at: Date.now()}).catch(() => {});
  }

  // ---------------- controls and marshalling
  el.addEventListener('click', async e => {
    const ab = e.target.closest('[data-air], [data-airadd]');
    if (ab) {
      const s = Number(ab.dataset.air || ab.dataset.airadd);
      if (ab.dataset.air && !e.shiftKey && !e.ctrlKey) return setAir([s]);
      return setAir(air.includes(s) ? air.filter(x => x !== s) : [...air, s]);
    }
    const tile = e.target.closest('.rp-vid[data-slot]');
    const anyTile = e.target.closest('.rp-vid[data-slot], .rp-vid[data-held]');
    if (anyTile && (e.ctrlKey || e.shiftKey || e.metaKey) && !e.target.closest('button, a, input, select')) {
      const s = Number(anyTile.dataset.slot || anyTile.dataset.held);
      return setAir(air.includes(s) ? air.filter(x => x !== s) : [...air, s]);
    }
    if (tile && !e.target.closest('button, a, input, select') && tile.closest('.rp-thumbs')) return setView(Number(tile.dataset.slot));  // a thumbnail: watch it big
    if (tile && !e.target.closest('button, a, input, select') && tile.closest('.rp-big')) return setPlaying(!playing);
    if (tile && !e.target.closest('button, a, input, select')) {
      const s = Number(tile.dataset.slot);
      return setAir(e.shiftKey || e.ctrlKey ? (air.includes(s) ? air.filter(x => x !== s) : [...air, s]) : [s]);
    }
    const v = e.target.closest('#rp-view [data-v]');
    if (v) return setView(v.dataset.v === 'all' ? 'all' : Number(v.dataset.v));
    const c = e.target.closest('[data-ctl]')?.dataset.ctl;
    if (c === 'full') return fullScreen();
    if (c === 'play') return setPlaying(!playing);
    if (c === 'prev' || c === 'next') { if (playing) setPlaying(false); return seek(rt + (c === 'next' ? 1 : -1) / 59.94, true); }
    if (c === 'back5' || c === 'fwd5') return seek(nowRt() + (c === 'fwd5' ? 5 : -5), true);
    const go = e.target.closest('.rp-go, .rp-mark');
    if (go && !e.target.closest('.rp-void')) {
      const t = go.dataset.t != null ? Number(go.dataset.t) : R.pilots.find(p => p.slot === Number(go.dataset.slot)).passes.find(q => q.i === Number(go.dataset.i)).t;
      if (playing) setPlaying(false);
      if (view !== 'all' && go.dataset.slot && Number(go.dataset.slot) !== view) setView(Number(go.dataset.slot));  // that pilot big
      return seek(t - 1.5, true);  // just before the gate
    }
    const vd = e.target.closest('.rp-void');
    if (vd) return voidLap(Number(vd.dataset.slot), Number(vd.dataset.i));
    const us = e.target.closest('.rp-use');
    if (us) return voidLap(Number(us.dataset.slot), Number(us.dataset.i), true);
    const dq = e.target.closest('[data-dq]');
    if (dq) return setDq(Number(dq.dataset.slot), dq.dataset.dq);
    const a = e.target.closest('[data-act]')?.dataset.act;
    if (a === 'recs') return showRecs();
    if (a === 'delfoot') return deleteFootage();
    if (a && a.startsWith('rec-')) return recAction(a, e.target.closest('[data-act]'));
    if (a === 'fold') { fold = !fold; lsSet('replay.fold', fold ? '1' : '0'); $('#rp-layout', el).classList.toggle('fold', fold); e.target.closest('[data-act]').textContent = fold ? 'Show races' : 'Hide races'; return; }
    if (!R) return;
    if (a === 'reopen') return reopen();
    if (a === 'save' || a === 'confirm') return confirmRes(a);
    if (a === 'cancel') { await post('/api/result/discard').catch(() => {}); await pollState(); toast('Changes cancelled: the confirmed result stands'); await loadList(); return pick('db' + R.db_id); }
    if (a === 'keep') {
      const mine = segs.filter(s => R.pilots.some(p => p.slot === s.slot));
      await Promise.all(mine.map(s => post('/api/dvr/keep', {file: s.file, keep: true}).catch(() => {})));
      return toast(mine.length ? `Kept: ${mine.length} file${mine.length === 1 ? '' : 's'} won't be deleted to make room` : 'No footage to keep');
    }
    if (a === 'cut') {
      if (!S.settings.scene_replay) return toast('Pick the replay scene first: Settings → OBS → Scenes → Replay');
      if (!OBS.ready && !(isAppWindow() && await obsConnect())) return toast(`OBS: ${OBS.status}`);
      obsRequest('SetCurrentProgramScene', {sceneName: S.settings.scene_replay}).then(() => toast(`OBS: ${S.settings.scene_replay}`)).catch(err => toast(`OBS: ${err.message}`));
      if (!obsOut) { obsOut = true; $('#rp-obs', el).checked = true; postObs(true); }
    }
  });
  el.addEventListener('change', e => {
    if (e.target.id === 'rp-rate') { rt = nowRt(); rate = Number(e.target.value); clockRt = rt, clockAt = performance.now(); sync(true); postObs(true); }
    if (e.target.dataset.show) {
      show[e.target.dataset.show] = e.target.checked;
      try { localStorage.setItem('replay.show', JSON.stringify(show)); } catch { /* private window */ }
      postObs(true);
    }
    if (e.target.id === 'rp-obs') {
      obsOut = e.target.checked;
      postObs(true);  // off: the source hides the replay but keeps it loaded
    }
  });
  // scrub: click or drag on the timeline
  el.addEventListener('pointerdown', e => {
    const tr = e.target.closest('.rp-tl');
    if (!tr || e.target.closest('.rp-mark')) return;
    const box = tr.querySelector('.rp-track') || tr;
    const at = ev => { const r = box.getBoundingClientRect(), [a, b] = span(); return a + Math.min(1, Math.max(0, (ev.clientX - r.left) / r.width)) * (b - a); };
    if (playing) setPlaying(false);
    seek(at(e), true);
    const move = ev => seek(at(ev), false);
    const up = () => { removeEventListener('pointermove', move); removeEventListener('pointerup', up); sync(true); };
    addEventListener('pointermove', move);
    addEventListener('pointerup', up);
  });
  const keys = e => {
    if (!R || e.target.matches('input, select, textarea')) return;
    if (e.key === ' ') { e.preventDefault(); setPlaying(!playing); }
    else if ((e.key === 'ArrowLeft' || e.key === 'ArrowRight') && e.shiftKey) { e.preventDefault(); seek(nowRt() + (e.key === 'ArrowRight' ? 5 : -5), true); }
    else if (e.key === 'ArrowLeft' || e.key === 'ArrowRight') { e.preventDefault(); if (playing) setPlaying(false); seek(rt + (e.key === 'ArrowRight' ? 1 : -1) / 59.94, true); }
    else if (/^[1-9]$/.test(e.key) && !e.ctrlKey && !e.altKey && R.pilots[Number(e.key) - 1]) setView(R.pilots[Number(e.key) - 1].slot);
    else if ((e.key === 'g' || e.key === 'G') && !e.ctrlKey) setView(view === 'all' ? (R.pilots[0]?.slot ?? 'all') : 'all');
    else if ((e.key === 'f' || e.key === 'F') && !e.ctrlKey) fullScreen();
    else if (e.key === 'Escape' && fsOn) fullScreen(false);
  };
  // the main feed (a slot) or the grid ('all'); the grid choice is kept for next time
  function setView(v) {
    if (v === view) return;
    view = v;
    lsSet('replay.grid', v === 'all' ? '1' : '0');
    drawRace();
  }
  function fullScreen(on = !fsOn) {
    if (on === fsOn) return;
    fsOn = on;
    document.body.classList.toggle('rp-fs', on);
    $('#rp-player', el)?.classList.toggle('fs', on);
    const b = $('[data-ctl="full"]', el);
    if (b) b.textContent = on ? 'Exit full screen' : 'Full screen';
    // the whole screen: the app window borderless (its own toggle), a browser its page full screen
    if (on && !document.body.classList.contains('immersive')) {
      if (window.arxFullscreen) { fsWin = true; window.arxFullscreen(); }
      else if (!document.fullscreenElement) document.documentElement.requestFullscreen?.().then(() => { fsWin = true; }).catch(() => {});
    } else if (!on && fsWin) {
      fsWin = false;
      if (window.arxFullscreen) window.arxFullscreen();
      else if (document.fullscreenElement) document.exitFullscreen?.().catch(() => {});
    }
    setTimeout(fitPlayer, 60); setTimeout(fitPlayer, 400);  // once the window has its new size
    fitPlayer();
  }
  // full screen: the picture as tall as the window allows with the controls and timeline still under it
  function fitPlayer() {
    const p = $('#rp-player', el), st = p && $('.rp-stage', p);
    if (!p || !st) return;
    if (!fsOn) { st.style.removeProperty('--rp-h'); return; }
    const cs = getComputedStyle(p), gap = parseFloat(cs.rowGap) || 0;
    const rest = [...p.children].filter(c => c !== st).reduce((h, c) => h + c.getBoundingClientRect().height + gap, 0);
    const h = p.clientHeight - parseFloat(cs.paddingTop) - parseFloat(cs.paddingBottom) - rest - 2;
    st.style.setProperty('--rp-h', Math.max(160, Math.floor(h)) + 'px');
  }
  addEventListener('resize', fitPlayer);
  // the browser's own full screen left (its Esc): the player too
  const fsLeft = () => { if (fsOn && fsWin && !window.arxFullscreen && !document.fullscreenElement) { fsWin = false; fullScreen(false); } };
  document.addEventListener('fullscreenchange', fsLeft);
  addEventListener('keydown', keys);

  // the in-page yes / no (the app window's own confirm() can be switched off): first paragraph = the question
  const sure = (text, ok) => { const [h, ...rest] = String(text).split('\n\n'); return ask({title: h, text: rest.map(esc).join('<br><br>'), ok}); };
  // what a change does, before it is made
  function consequences(what) {
    const lines = [what];
    if (R.live) lines.push('The race is running: it applies straight away.');
    else if (R.reopened) lines.push('Nothing is saved until you press Save changes; until then the confirmed result stands.');
    else if (R.review) lines.push('It changes the result in review; press Confirm result when it is right.');
    else lines.push('This race is confirmed: its result is changed and saved straight away.');
    lines.push('Lap counts and lap times change, and so can the finishing order.');
    if (R.heat_id && R.event_status !== 'done') lines.push('This event is still running: bracket progress and the next heats follow the new result once it is confirmed.');
    if (R.heat_id && R.event_status === 'done') lines.push('This event has finished: its final standings and any league points change too.');
    if (R.heat_id) lines.push('League points (if the event is in a league) are worked out again.');
    return lines.join('\n\n');
  }
  // a change to a confirmed race in one go: reopen it, make the change, save it again
  async function oneStep(change) {
    const id = R.db_id, t = rt;
    try {
      await post(`/api/races/${id}/reopen`);
      await change();
      const j = await post('/api/result/confirm');
      await pollState();
      await loadList();
      await pick('db' + (j.saved || id), true);
      seek(t, true);
      return true;
    } catch (err) {
      toast(err.body?.error || 'Not possible right now');
      if (S.race?.reopened) await post('/api/result/discard').catch(() => {});  // leave the confirmed result as it was
      await pollState();
      return false;
    }
  }
  async function voidLap(slot, i, use) {
    if (!R.editable && !changeable()) return toast(statusInfo()[2].replace(/<[^>]+>/g, ''));
    const p = R.pilots.find(x => x.slot === slot), q = p.passes.find(x => x.i === i), k = p.passes.indexOf(q);
    const roles = passRoles(p.passes), r = roles[k];
    let doing, done, verb = 'pass', body = {i, removed: !q.removed};
    if (use) {  // an early gate pass replaces the counted pass before it
      let j = k - 1;
      while (j >= 0 && p.passes[j].removed) j--;
      const was = j >= 0 ? `${roles[j].name} at ${p.passes[j].t.toFixed(2)} s` : null;
      doing = was ? `Use the gate pass at ${q.t.toFixed(2)} s for ${p.name} instead of ${was}? That pass is voided and the lap ends at ${q.t.toFixed(2)} s.`
                  : `Count the gate pass at ${q.t.toFixed(2)} s for ${p.name}?`;
      done = `${p.name}: lap now ends at ${q.t.toFixed(2)} s`;
      verb = 'use';
      body = {i};
    } else if (q.removed) {
      doing = `Count the pass at ${q.t.toFixed(2)} s for ${p.name} again?`;
      done = `Pass at ${q.t.toFixed(2)} s counts again for ${p.name}`;
    } else {
      doing = `Void ${r.name.toLowerCase()} for ${p.name} (the pass at ${q.t.toFixed(2)} s)?`;
      done = `${r.name} voided for ${p.name}`;
    }
    if (!await sure(consequences(doing), "Yes, change it")) return;
    if (!R.editable) {
      if (await oneStep(() => post(`/api/result/${verb}/${slot}`, body))) toast(done + ': saved');
      return;
    }
    try {
      S.race = await post(`/api/result/${verb}/${slot}`, body);
      toast(done);
      await pollState();
      pick('cur', true);
    } catch (err) { toast(err.body?.error || 'Not possible right now'); }
  }
  async function setDq(slot, status) {
    if (!R.editable && !changeable()) return toast(statusInfo()[2].replace(/<[^>]+>/g, ''));
    const p = R.pilots.find(x => x.slot === slot);
    if (!await sure(consequences(status === 'dq' ? `Disqualify ${p.name} from this race? They are placed last, with no laps counted.` : `Lift ${p.name}'s DQ?`), status === "dq" ? "Disqualify" : "Lift DQ")) return;
    if (!R.editable) {
      if (await oneStep(() => post(`/api/result/status/${slot}`, {status}))) toast(status === 'dq' ? `${p.name}: DQ, saved` : `${p.name}: DQ lifted, saved`);
      return;
    }
    try {
      S.race = await post(`/api/result/status/${slot}`, {status});
      toast(status === 'dq' ? `${p.name}: DQ` : `${p.name}: DQ lifted`);
      await pollState();
      pick('cur', true);
    } catch (err) { toast(err.body?.error || 'Not possible right now'); }
  }
  async function reopen() {
    if (!await sure(`Reopen the confirmed result of ${R.title} to change it?\n\nNothing changes until you press Save changes; Cancel puts the confirmed result back as it was.`, "Reopen")) return;
    try {
      await post(`/api/races/${R.db_id}/reopen`);
      await pollState();
      const t = rt;
      await pick('cur', true);
      seek(t, true);
      toast('Reopened: void laps or DQ, then Save changes');
    } catch (err) { toast(err.body?.error || 'Can\'t reopen it right now'); }
  }
  async function confirmRes(a) {
    if (a === 'save' && !await sure('Save the changed result?\n\nPositions, bracket progress and league points are worked out again from it.', "Save")) return;
    try {
      const j = await post('/api/result/confirm');
      toast(a === 'save' ? 'Saved: the new result stands' : 'Result confirmed');
      await pollState();
      await loadList();
      pick(j.saved ? 'db' + j.saved : RP.pick);
    } catch (err) { toast(err.body?.error || 'Could not save'); }
  }

  // ---------------- deleting footage (disk space on the race PC)
  const gb = b => b >= 1e9 ? `${(b / 1e9).toFixed(1)} GB` : `${Math.max(0.1, b / 1e6).toFixed(b >= 1e8 ? 0 : 1)} MB`;
  const hm = ms => { const d = new Date(ms); return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`; };
  function letGo() {  // the players let go of the files (Windows won't delete a file being read)
    for (const {v} of vids.values()) { v.pause(); v.removeAttribute('src'); v.load(); }
    vids.clear();
  }
  // races (confirmed list) that start inside [a, b] epoch ms, except the one given
  const racesIn = (a, b, not) => list.filter(x => x.key !== not && (t => t >= a - 5000 && t <= b)(raceStartMs(x.started)));
  async function delFiles(files, kept) {
    letGo();
    const j = await post('/api/dvr/delete', {files, kept: !!kept});
    const extra = [j.live ? `${j.live} still recording (kept)` : '', j.kept ? `${j.kept} marked Keep (kept)` : '', j.failed ? `${j.failed} could not be deleted (in use?)` : ''].filter(Boolean).join(', ');
    toast(`Deleted ${j.deleted} file${j.deleted === 1 ? '' : 's'}, ${gb(j.gb * 1e9)} freed${extra ? ' · ' + extra : ''}`);
    return j;
  }
  async function deleteFootage() {
    const mine = segs.filter(s => R.pilots.some(p => p.slot === s.slot));
    if (!mine.length) return toast('No footage for this race');
    const live = mine.filter(s => !s.end_ms), done = mine.filter(s => s.end_ms);
    if (!done.length) return toast('This footage is still being recorded: delete it once the file is finished (5 minutes at most)');
    const a = Math.min(...done.map(s => s.start_ms)), b = Math.max(...done.map(s => s.end_ms));
    const bytes = done.reduce((n, s) => n + s.bytes, 0), kept = done.filter(s => s.keep).length;
    const others = racesIn(a, b, R.key);
    const text = `${done.length} video file${done.length === 1 ? '' : 's'} (${gb(bytes)}) for ${esc(R.pilots.map(p => p.name).join(', '))}, recorded ${hm(a)}–${hm(b)}. `
      + `They are deleted from the PC for good, not moved to the Recycle Bin. The race result and lap times stay.`
      + (others.length ? `<br><br><b>The files are 5-minute recordings, so they also hold ${others.length} other race${others.length === 1 ? '' : 's'}</b> (${others.slice(0, 4).map(x => esc(x.title)).join(', ')}${others.length > 4 ? '…' : ''}): those lose this footage too.` : '')
      + (kept ? `<br><br>${kept} of them ${kept === 1 ? 'is' : 'are'} marked Keep and will be deleted as well.` : '')
      + (live.length ? `<br><br>${live.length} file${live.length === 1 ? ' is' : 's are'} still recording and will stay.` : '');
    if (!await ask({title: 'Delete this race\'s footage?', text, ok: 'Delete footage', danger: true})) return;
    try {
      await delFiles(done.map(s => s.file), true);
      await pick(R.key);
    } catch (err) { toast(err.body?.error || 'Could not delete it'); }
  }
  // every recording on the PC, by day: sizes, Keep, delete (a day, a selection, everything not kept)
  const sel = new Set();
  let recs = [], dstat = null;
  async function showRecs() {
    letGo();
    playing = false;
    R = null, RP.pick = 'recs';
    drawList();
    [recs, dstat] = await Promise.all([get('/api/dvr/segments').catch(() => []), get('/api/dvr').catch(() => null)]);
    for (const f of [...sel]) if (!recs.some(s => s.file === f)) sel.delete(f);
    drawRecs();
  }
  function drawRecs() {
    if (RP.pick !== 'recs') return;
    const days = new Map();
    for (const s of recs) { const d = s.file.split('/')[0]; if (!days.has(d)) days.set(d, []); days.get(d).push(s); }
    const total = recs.reduce((n, s) => n + s.bytes, 0), keptB = recs.filter(s => s.keep).reduce((n, s) => n + s.bytes, 0);
    const selB = recs.filter(s => sel.has(s.file)).reduce((n, s) => n + s.bytes, 0);
    const dayNice = d => { const t = new Date(d + 'T12:00'); return isNaN(t) ? d : t.toLocaleDateString(undefined, {weekday: 'short', day: 'numeric', month: 'short', year: 'numeric'}); };
    const open = new Set($$('details.rec-day[open] [data-day]', el).map(x => x.dataset.day));
    const rows = [...days.entries()].sort((x, y) => y[0].localeCompare(x[0])).map(([d, v]) => {
      v.sort((x, y) => x.start_ms - y.start_ms || x.slot - y.slot);
      const b = v.reduce((n, s) => n + s.bytes, 0), k = v.filter(s => s.keep).length, nrace = list.filter(x => String(x.started || '').startsWith(d)).length;
      const pilots = [...new Set(v.map(s => s.pilot).filter(Boolean))];
      const all = v.every(s => sel.has(s.file) || !s.end_ms);
      return `<details class="rec-day" ${open.has(d) ? 'open' : ''}><summary><input type="checkbox" data-day="${d}" ${all ? 'checked' : ''} title="Select the whole day">
          <b>${esc(dayNice(d))}</b><span class="faint">${v.length} file${v.length === 1 ? '' : 's'} · ${gb(b)}${nrace ? ` · ${nrace} race${nrace === 1 ? '' : 's'}` : ''}${k ? ` · ${k} kept` : ''}</span>
          <span class="faint rec-who">${esc(pilots.slice(0, 6).join(', '))}${pilots.length > 6 ? '…' : ''}</span><div class="spacer"></div>
          <button class="btn btn-sm btn-ghost" data-act="rec-day" data-d="${d}">Delete day</button></summary>
        <div class="rec-files">${v.map(s => `<div class="rec-file"><label class="row tight"><input type="checkbox" data-file="${esc(s.file)}" ${sel.has(s.file) ? 'checked' : ''} ${s.end_ms ? '' : 'disabled'}>
          <span class="mono">${hm(s.start_ms)}–${s.end_ms ? hm(s.end_ms) : 'now'}</span></label><span>Slot ${s.slot}</span><b>${esc(s.pilot || '—')}</b><span class="faint">${esc(s.channel || '')}</span>
          <span class="faint">${gb(s.bytes)}</span>${s.end_ms ? '' : '<span class="pill pill-bad plain">Recording</span>'}<div class="spacer"></div>
          <span class="row tight"><span class="faint">Keep</span><input type="checkbox" class="switch" data-keep="${esc(s.file)}" ${s.keep ? 'checked' : ''}></span>
          <a class="btn btn-sm btn-ghost" href="${s.url}" target="_blank" rel="noopener" title="Open the MP4">Open</a></div>`).join('')}</div></details>`;
    }).join('');
    $('#rp-main', el).innerHTML = `
      <div class="card"><div class="card-h"><div><h3>Recordings &amp; disk space</h3>
          <div class="faint" style="overflow-wrap:anywhere">${dstat ? `${esc(dstat.dir)} · ` : ''}${gb(total)} in ${recs.length} file${recs.length === 1 ? '' : 's'}${keptB ? ` (${gb(keptB)} kept)` : ''}${dstat ? ` · limit ${dstat.max_gb} GB${dstat.free_gb >= 0 ? ` · ${dstat.free_gb.toFixed(0)} GB free on the drive` : ''}` : ''}</div></div>
          <div class="spacer"></div>
          <button class="btn btn-sm btn-ghost" data-act="rec-open">Open folder</button>
          <button class="btn btn-sm" data-act="rec-unkept" ${recs.some(s => !s.keep && s.end_ms) ? '' : 'disabled'}>Delete all not kept</button>
          <button class="btn btn-sm btn-danger" data-act="rec-sel" ${sel.size ? '' : 'disabled'}>Delete selected${sel.size ? ` (${sel.size} · ${gb(selB)})` : ''}</button></div>
        <div class="card-b stack">
          <p class="hint" style="margin:0">Deleting here removes the MP4 files from this PC for good (not to the Recycle Bin). Race results and lap
            times stay; only the video goes. Files still being recorded can't be deleted. When the folder passes the disk limit
            (Settings → Recording) the oldest files not marked Keep are deleted on their own.</p>
          ${rows || '<div class="empty"><b>No recordings</b>Nothing is stored in the recordings folder.</div>'}
        </div></div>`;
  }
  async function recAction(a, b) {
    const ask2 = (files, title, extra) => {
      const v = recs.filter(s => files.includes(s.file)), bytes = v.reduce((n, s) => n + s.bytes, 0), k = v.filter(s => s.keep).length;
      const nr = new Set();
      for (const s of v) for (const x of racesIn(s.start_ms, s.end_ms || Date.now())) nr.add(x.key);
      return ask({title, ok: 'Delete', danger: true, text: `${v.length} file${v.length === 1 ? '' : 's'}, ${gb(bytes)}, deleted from the PC for good.`
        + (nr.size ? ` ${nr.size} race${nr.size === 1 ? '' : 's'} lose${nr.size === 1 ? 's' : ''} footage (results and laps stay).` : '')
        + (k ? `<br><br>${k} file${k === 1 ? ' is' : 's are'} marked Keep and will be deleted too.` : '') + (extra || '')});
    };
    try {
      if (a === 'rec-open') { await post('/api/dvr/open'); return; }
      let files, title;
      if (a === 'rec-day') { files = recs.filter(s => s.file.startsWith(b.dataset.d + '/') && s.end_ms).map(s => s.file); title = 'Delete this day\'s recordings?'; }
      if (a === 'rec-sel') { files = [...sel]; title = 'Delete the selected recordings?'; }
      if (a === 'rec-unkept') {
        files = recs.filter(s => !s.keep && s.end_ms).map(s => s.file);
        if (!files.length) return;
        if (!await ask2(files, 'Delete every recording not marked Keep?', '<br><br>Files marked Keep and files still recording stay.')) return;
        await delFiles(files, false);
        return showRecs();
      }
      if (!files?.length) return toast('Nothing to delete (files still recording can\'t be)');
      if (!await ask2(files, title)) return;
      await delFiles(files, true);
      for (const f of files) sel.delete(f);
      return showRecs();
    } catch (err) { toast(err.body?.error || 'Could not delete'); }
  }
  el.addEventListener('change', async e => {
    if (RP.pick !== 'recs') return;
    const t = e.target;
    if (t.dataset.file) { t.checked ? sel.add(t.dataset.file) : sel.delete(t.dataset.file); drawRecs(); }
    if (t.dataset.day) {
      for (const s of recs) if (s.file.startsWith(t.dataset.day + '/') && s.end_ms) t.checked ? sel.add(s.file) : sel.delete(s.file);
      drawRecs();
    }
    if (t.dataset.keep) {
      await post('/api/dvr/keep', {file: t.dataset.keep, keep: t.checked}).catch(() => toast('Could not change it'));
      const s = recs.find(x => x.file === t.dataset.keep);
      if (s) s.keep = t.checked;
    }
  });
  el.addEventListener('click', e => {  // the day's checkbox and buttons sit in <summary>: don't fold it open/closed
    if (e.target.closest('summary') && e.target.closest('input, button')) { if (e.target.closest('button')) e.preventDefault(); }
  }, true);

  // the race now changes (laps come in, a race starts or ends): keep the list and a live race up to date
  let lastSig = '';
  const off = onState(() => {
    drawList();
    const sig = `${S.race?.id}|${S.race?.phase}|${S.flow?.phase}|${(S.race?.pilots || []).map(p => (p.passes || []).length + ':' + (p.passes || []).filter(q => q.removed).length + p.status).join(',')}`;
    if (sig !== lastSig) {
      lastSig = sig;
      if (RP.pick === 'cur') { if (current()) pick('cur', true); else { RP.pick = null; loadList(); } }
    }
  });
  const offL = onLeague(loadList);
  loadList().then(() => { if (RP.pick === 'recs') showRecs(); else if (RP.pick) pick(RP.pick); else if (current()) pick('cur'); });
  frame();
  return {unmount() {
    alive = false; off(); offL(); removeEventListener('keydown', keys); removeEventListener('resize', fitPlayer); document.removeEventListener('fullscreenchange', fsLeft);
    if (fsOn) fullScreen(false);
    for (const {v} of pool.values()) { v.pause(); v.removeAttribute('src'); v.load(); }  // the footage let go
    // the OBS replay source: stopped and emptied (it lets its videos go), not left playing in the background
    post('/api/replay', {on: false, playing: false, segs: [], pilots: [], at: Date.now()}).catch(() => {});
    obsLeaveReplay();
  }};
};
// leaving the Replay page: if OBS is still on the replay scene, cut back to the race day's scene for where the race
// is now (a layout switching the scenes: its current scene; else the phase scene, the results one once finished,
// pre-race between heats). A scene picked by hand in OBS (anything but the replay scene) is left alone.
async function obsLeaveReplay() {
  const rs = S.settings?.scene_replay;
  if (!rs || !OBS.ready || !isAppWindow()) return;
  try {
    if ((await obsRequest('GetCurrentProgramScene')).currentProgramSceneName !== rs) return;
    if (S.settings.obs_on && S.settings.obs_layout) {
      OBSL.last = ''; OBSL.bad = '';  // the layout's tick sends its current scene again
      return;
    }
    const ph = S.flow?.phase || 'idle';
    const k = OBS_PHASE(ph) || (ph === 'idle' ? 'scene_pre' : 'scene_results');
    const scene = [k, 'scene_results', 'scene_pre', 'scene_race'].map(x => S.settings[x]).find(x => x && x !== rs);
    if (!scene) return;
    if (OBS_PHASE(ph)) OBS.phase = k;
    await obsRequest('SetCurrentProgramScene', {sceneName: scene});
    toast(`OBS: back to ${scene}`);
  } catch (e) { toast(`OBS: ${e.message}`); }
}

// @league-end
const SETTINGS_SECTIONS = [
  ['receivers', 'Receivers', 'Bands, sample rate, antennas, tuning', ''],
  ['picture', 'Picture', 'Smooth lines, OSD edges, sparkle repair, comb filter', ''],
  // @league-begin
  ['race', 'Race', 'Guided race start, voice', 'league-only'],
  ['timing', 'RotorHazard', 'Lap timing from a RotorHazard timer', 'league-only'],  // key kept: #/settings/timing links
  ['portable', 'Portable', 'Phones at the field, the Pi\'s Wi-Fi', 'league-only'],
  // @league-end
  ['obs', 'OBS', 'Connection, scene switching, FPV Trackside', ''],  // @league-line
  // @rx: ['obs', 'Video out', 'FPV Trackside, cameras', ''],
  ['dvr', 'Recording', 'The DVR: folder, quality, disk limit', ''],
  ['data', 'Data & network', 'Backups, other devices', ''],  // @league-line
  // @rx: ['data', 'Network', 'Other devices', ''],
];
views.settings = (el, arg) => {
  const sections = SETTINGS_SECTIONS.filter(x => !(isRx() && x[3]));
  let sec = sections.some(x => x[0] === arg) ? arg : (() => { try { return localStorage.getItem('settings.sec'); } catch { return null; } })();
  if (!sections.some(x => x[0] === sec)) sec = sections[0][0];
  el.innerHTML = `
    <div class="view-head"><h1>Settings</h1><span class="sub">Saved on this PC and applied straight away unless noted.</span><div class="spacer"></div>
      <a class="btn" href="#/setup" title="The first-time steps again: adapter, first picture, picture settings and what you use it for">Guided setup</a></div>
    <div class="set-layout"><nav class="set-nav" id="set-nav">${sections.map(([k, t, d, c]) => `<a href="#/settings/${k}" data-sec="${k}" class="${c}">
        <b>${t}</b><span>${d}</span></a>`).join('')}</nav>
    <div class="set-body">
    <!-- @league-begin -->
    <div class="card league-only" data-sec="portable"><div class="card-h"><h3>Portable mode</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Portable mode</div>
        <div class="setting-d">For a Raspberry Pi taken outside: lap timing only (no video, so the Pi has CPU to spare), run from phones.
        A phone opening Play League gets the field page: big buttons for the race, pilots and gate, and the race voice spoken by the phone
        itself (the Pi has no speaker outside). Turns Timing only on.</div></div>
        <input type="checkbox" class="switch" data-s="portable"></div>
      <div class="setting"><div><div class="setting-t">The field page</div>
        <div class="setting-d">Open it on a phone, or add it to the home screen. Works with Portable mode off too.
        On the Pi's own Wi-Fi: <span class="mono">http://10.42.0.1</span></div></div>
        <div class="row tight"><span class="mono" id="pf-url"></span><button class="btn btn-sm btn-ghost" id="pf-copy">Copy</button></div></div>
    </div></div>
    <div class="card league-only" data-sec="portable"><div class="card-h"><h3>Pi Wi-Fi</h3><div class="spacer"></div><span id="pw-pill"></span></div>
      <div class="card-b stack" id="pw-body"><p class="hint">Loading…</p></div></div>
    <!-- @league-end -->
    <div class="card" data-sec="receivers"><div class="card-h"><h3>Channels</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Bands available</div>
        <div class="setting-d">Which bands the channel pickers offer. Pilots already on a band you turn off keep their channel.</div></div>
        <div id="bands"></div></div>
    </div></div>
    <div class="card" data-sec="receivers"><div class="card-h"><h3>Receivers</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <!-- @league-begin -->
      <div class="setting league-only"><div><div class="setting-t">Timing only (no video)</div>
        <div class="setting-d">Lap timing without receiving the pictures: each adapter times up to 4 pilots on neighbouring channels
        (Raceband: e.g. R1 + R2, R7 + R8), and the computer does far less work (a Raspberry Pi times 4 or more pilots).
        Quads still need their video transmitters on. No live video, video check or recordings in this mode.
        With RotorHazard timing on (RotorHazard section), the adapters are not used at all: RotorHazard times every pilot.</div></div>
        <input type="checkbox" class="switch" data-s="timing_only"></div>
      <div class="setting league-only" id="one-row"><div><div class="setting-t">Everyone on one adapter (up to 4 pilots)</div>
        <div class="setting-d">Timing only: races of 2 to 4 pilots get channels one adapter can time together: F1 + F4, F1 + R4 + F4, or F1 F2 F3 F4.
        F1 to F4 are only 20 MHz apart, so pilots see more of each other in their goggles than on Raceband. Everyone must set their
        video transmitter to the channel shown. Off: the usual Raceband spacing.</div></div>
        <input type="checkbox" class="switch" data-s="one_adapter"></div>
      <div class="setting league-only" id="wide-row"><div><div class="setting-t">Wider adapter view: R1 + R3 on one adapter <span class="pill pill-warn">Experimental</span></div>
        <div class="setting-d">Timing only: one adapter covers 74 MHz of Raceband instead of about 60, so it times two pilots on the usual
        spaced channels (R1 + R3, R3 + R5, R6 + R8) or three neighbours (R1 + R2 + R3). R1, R3, R6, R8 then need just 2 adapters. The pilots at
        the edges of that view get a weaker signal: check each pilot's line still rises clearly for their own quad on Timing → All pilots.
        Off: only neighbouring channels (R1 + R2) share an adapter.</div></div>
        <input type="checkbox" class="switch" data-s="timing_wide"></div>
      <!-- @league-end -->
      <div class="setting"><div><div class="setting-t">Sample rate</div>
        <div class="setting-d"><b>20 MS/s</b> (recommended): streams without dropouts on Windows; captures ~18 MHz around the channel.
        <b>40 MS/s</b>: ~35 MHz, more margin for off-frequency VTXs, but needs a USB port that never pauses more than ~0.2 ms;
        on many Windows PCs it drops out about once a second. Applies to every receiver straight away.</div></div>
        <select class="select" data-s="msps"><option value="20">20 MS/s</option><option value="40">40 MS/s</option></select></div>
      <div class="setting"><div><div class="setting-t">Diversity / Fusion / fpvDROID</div>
        <div class="setting-d">Video from both of each adapter's antennas. <b>Diversity</b>: A and B are added into one cleaner
        picture, so a fade on one antenna is covered by the other. <b>Fusion</b>: each antenna is also cleaned up first, which
        helps a weak signal and one that reflects off walls or the ground; on a strong signal it steps back by itself.
        <b>fpvDROID</b>: analog video by the decoder of the fpvDROID app (by Auburn), with its own way of combining the antennas. Made
        for weak signals; its switches are under Picture.
        <b>One antenna</b>: antenna A only. Fit two video antennas to every adapter for all but this one. HDZero combines
        both antennas in its own way with any of them. Also on the Live page.
        <!-- @league-begin -->
        <span class="league-only">Antenna B then can't be a gate antenna: lap timing switches to <b>Best of A/B</b>, so keep the adapters near
        the start gate.</span> CPU per adapter: Diversity about 10% of a core, Fusion up to 20%; fpvDROID the least, all in. Applies to every receiver straight away.</div></div>
        <!-- @league-end -->
        <!-- @rx: CPU per adapter: Diversity about 10% of a core, Fusion up to 20%; fpvDROID the least, all in. Applies to every receiver straight away.</div></div> -->
        <select class="select" data-s="antennas" data-t="str">${ANT_OPTIONS}</select></div>
      <div class="setting"><div><div class="setting-t">Tune beside the channel</div>
        <div class="setting-d">Each adapter tunes about 4 MHz to one side of its pilot's channel. Its chip filters out whatever
        sits at the very centre of its tuning, and on the channel itself that is the picture's black level: the result is
        stripes at the left edge and faint ghost outlines. On (recommended) keeps the picture clear of it. Retunes every
        receiver straight away.</div></div>
        <input type="checkbox" class="switch" data-s="offset_tune"></div>
      <div class="setting"><div><div class="setting-t">USB 3 recovery <span class="pill pill-warn">New</span></div>
        <div class="setting-d">On some USB 3 ports, mostly on older laptops, an adapter's USB link locks up now and then and the
        picture drops out for a few seconds. On (recommended): after the first lockup on this PC, the adapter frees itself in
        place, usually without losing a picture, and a bank that would arrive too late is skipped instead of restarting the
        stream. Turn it off if an adapter seems worse with it. Takes effect at each adapter's next stream start.</div></div>
        <input type="checkbox" class="switch" data-s="usb3_recovery"></div>
      <div class="setting"><div><div class="setting-t">Spread decoding over more cores <span class="pill pill-warn">New</span></div>
        <div class="setting-d">For slower PCs (Intel N100 or Celeron, older laptops): each feed's work is shared across more of the
        processor's cores, instead of one core doing most of it. Turn it on if the picture stutters or the log shows
        <span class="mono">decode</span> near 100%. The same picture, a fraction of a millisecond later. On a fast PC it makes
        no difference. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="two_core"></div>
      <div class="setting" id="usbcheck-row"><div style="flex:1"><div class="setting-t">USB check</div>
        <div class="setting-d">Watches every open adapter for 20 s and reports how much of its stream arrives, the USB controller
        it is plugged into, and whether the PC is on battery. Nothing is interrupted: it measures the adapters
        as they run, so give each one a channel first. Copy the report to send it in if an adapter keeps dropping out.
        For the best results: laptop on its charger, Windows power mode on Best performance.</div>
        <div id="usbcheck-out" class="stack" style="margin-top:8px"></div></div>
        <div class="row" style="gap:6px"><button class="btn btn-sm" id="usbcheck-go">Run check</button>
        <button class="btn btn-sm" id="usbcheck-copy" hidden>Copy report</button></div></div>
    </div></div>
    <div class="card" data-sec="picture"><div class="card-h"><h3>Picture</h3><div class="spacer"></div><span class="faint">every receiver, straight away; no added frames of delay</span></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Weak signal recovery <span class="pill">fpvDROID</span></div>
        <div class="setting-d">Brings shapes and lines back out of the static by following the signal from line to line. Works only while the
        signal is weak. A little fine detail goes with the noise. No delay. These four switches are for analog feeds with
        <b>fpvDROID</b> chosen (Receivers section, or the Live page), and apply straight away.</div></div>
        <input type="checkbox" class="switch" data-s="fd_recover"></div>
      <div class="setting"><div><div class="setting-t">Noise filter <span class="pill">fpvDROID</span></div>
        <div class="setting-d">Takes colour speckle and grain out of skies and other plain parts of the picture. Edges and OSD text stay sharp, and
        a clean signal is left alone. Needs the comb filter (below) on.</div></div>
        <input type="checkbox" class="switch" data-s="fd_noise"></div>
      <div class="setting"><div><div class="setting-t">Hide static rows <span class="pill">fpvDROID</span></div>
        <div class="setting-d">A row of the picture wrecked by a burst of interference shows what was there a moment before.</div></div>
        <input type="checkbox" class="switch" data-s="fd_hold"></div>
      <div class="setting"><div><div class="setting-t">Auto levels <span class="pill">fpvDROID</span></div>
        <div class="setting-d">Sets black and white from what the camera sends, for more contrast from a dull camera. Off: the camera's picture as it is.</div></div>
        <input type="checkbox" class="switch" data-s="fd_levels"></div>
      <div class="setting"><div><div class="setting-t">Sharp OSD</div>
        <div class="setting-d">Crisper OSD text. Where the picture is holding still (the OSD, mostly), the lines between each half-picture's
        lines are the real lines from the other half instead of being filled in, so letters and numbers keep their full height detail;
        anything moving is filled in as before. Coloured fringes around the letters are taken out too. Uses only pictures
        already shown: no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="sharp_osd"></div>
      <div class="setting"><div><div class="setting-t">Sharper feeds <span class="pill pill-warn">New</span></div>
        <div class="setting-d">Less compression between the receiver and the app window and OBS on this computer: cleaner colour edges and
        fewer blocky artefacts. Costs about a millisecond and a little more processor time. Phones and other computers on the
        network keep the smaller pictures. Turn it off on a slow PC. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="sharp_feeds"></div>
      <div class="setting"><div><div class="setting-t">HDZero clean-up <span class="pill pill-warn">New</span></div>
        <div class="setting-d">HDZero sends no error correction, so weak signal shows as flashing squares of noise. On: a square that
        arrived damaged keeps what was there a moment before (or is filled in from around it) instead of flashing.
        Uses only pictures already shown: no delay. Off: every square exactly as it was received. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="hdz_clean"></div>
      <div class="setting"><div><div class="setting-t">Smooth lines</div>
        <div class="setting-d">Analog video sends every other line of the picture at a time. Off: each of those lines is shown
        twice (stair-stepped edges, and a slight up-and-down shimmer). On: each line goes in its own place and the ones
        between are filled in along the edges. Smoother diagonals, a steady picture, no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="smooth_lines"></div>
      <div class="setting"><div><div class="setting-t">Static instead of No Signal</div>
        <div class="setting-d">With no signal, an analog feed shows the receiver's own static, like goggles do, so a weak picture can be seen
        coming and going. Everywhere the feed is shown: Live, OBS, the low latency window. Off: a black picture with NO SIGNAL.
        HDZero is digital and has no static: it keeps NO SIGNAL. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="show_static"></div>
      <div class="setting"><div><div class="setting-t">Clean OSD edges</div>
        <div class="setting-d">An adaptive comb filter (NTSC, with the comb filter on): sharp black / white edges, like OSD text,
        no longer show rainbow fringes or a faint halo. Where the line above is clearly different the picture falls back to
        the simpler filter there, and the colour is separated line against line. Adds no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="acomb"></div>
      <div class="setting"><div><div class="setting-t">Sparkle repair</div>
        <div class="setting-d">For a weak picture on a single antenna: the white and black sparkles (where the signal slips for an instant)
        are patched over from the picture either side, and a badly broken line is redrawn from the lines above and below it.
        Little to gain with Diversity or Fusion on, or a strong signal: leave it off there. Adds no delay. Applies straight away.</div></div>
        <input type="checkbox" class="switch" data-s="repair"></div>
      <div class="setting"><div><div class="setting-t">Comb filter (NTSC)</div>
        <div class="setting-d">Separates colour from brightness using the line before: no echo rings after edges. Off: the classic
        notch filter. Applies to every receiver straight away.</div></div>
        <input type="checkbox" class="switch" data-s="comb"></div>
    </div></div>
    <!-- @league-begin -->
    <div class="card league-only" data-sec="race"><div class="card-h"><h3>Race start &amp; voice</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Guided race start</div>
        <div class="setting-d">Start race walks through a video check, a gate check (pilots fly through the start gate) and staging,
        with voice instructions. Off: Start race goes straight to the countdown.</div></div>
        <input type="checkbox" class="switch" data-s="guided"></div>
      <div class="setting"><div><div class="setting-t">Automatic gate tuning</div>
        <div class="setting-d">In the gate check, clear-cut fixes (passes only just seen, or the quad clearly there but not counted) are applied
        by themselves and the pilot flies through again, at most twice each; when every pilot is good it goes straight on to staging.
        Overloaded, auto gain and weak signals always wait for you. Off: the gate check and review are all by hand, as before.
        Also switchable on the gate check screen.</div></div>
        <input type="checkbox" class="switch" data-s="auto_gate"></div>
      <div class="setting"><div><div class="setting-t">Gate passes per pilot</div><div class="setting-d">How many times each pilot flies through the gate in the gate check.</div></div>
        <select class="select" data-s="passes">${[1, 2, 3, 4, 5].map(n => `<option value="${n}">${n}</option>`).join('')}</select></div>
      <div class="setting"><div><div class="setting-t">Voice</div><div class="setting-d">Spoken instructions and the start tone, on this PC's speakers.</div></div>
        <div class="row"><button class="btn btn-sm btn-ghost" id="vtest">Test voice</button><input type="checkbox" class="switch" data-s="voice"></div></div>
      <div class="setting"><div><div class="setting-t">Which voice</div><div class="setting-d">${S.state?.platform === 'mac' ? 'Any voice installed on this Mac. More (and better quality ones) in System Settings → Accessibility → Spoken Content → System voice → Manage Voices.' : 'Any voice installed in Windows. More can be added in Windows Settings → Time &amp; language → Speech → Add voices.'}</div></div>
        <select class="select" data-s="voice_id" data-t="str" id="voice-pick"><option value="">${S.state?.platform === 'windows' ? 'Windows default' : 'System default'}</option></select></div>
      <div class="setting"><div><div class="setting-t">Volume, speed and pitch</div></div>
        <div class="sc-grid"><label class="sl-f span2"><span>Volume</span><input type="range" min="0" max="100" step="5" data-s="volume"></label>
        <label class="sl-f"><span>Speed</span><select class="select" data-s="rate"><option value="-2">Slow</option><option value="0">Normal</option><option value="2">Fast</option><option value="4">Very fast</option></select></label>
        <label class="sl-f"><span>Pitch</span><select class="select" data-s="pitch"><option value="-6">Low</option><option value="-3">Lower</option><option value="0">Normal pitch</option><option value="3">Higher</option><option value="6">High</option></select></label></div></div>
      <div class="setting"><div><div class="setting-t">Gate check callouts</div><div class="setting-d">What the voice says while pilots fly through the gate
        before a race. Brief: each pilot once when their gate is confirmed (a short blip for passes before that). Everything: every pass.
        Minimal: only problems and "All gates confirmed".</div></div>
        <select class="select" data-s="precheck" data-t="str"><option value="brief">Brief</option><option value="full">Everything</option><option value="minimal">Minimal</option></select></div>
      <div class="setting"><div><div class="setting-t">Races without a heat</div>
        <div class="setting-d">The format when you press Start race without loading a heat from an event. Practice has no finish: stop it yourself.</div></div>
        <div class="sc-grid"><label class="sl-f span2"><span>Format</span><select class="select" data-s="quick_mode" data-t="str">${['laps', 'best3', 'timed', 'practice'].map(m => `<option value="${m}">${MODES[m]}</option>`).join('')}</select></label>
        <label class="sl-f" title="First to N laps"><span>Laps</span><input class="input num" type="number" min="1" max="20" data-s="quick_laps"></label>
        <label class="sl-f" title="Time window"><span>Time <i>s</i></span><input class="input num" type="number" min="10" max="900" step="10" data-s="quick_time"></label></div></div>
      <div class="setting"><div><div class="setting-t">Call out laps</div><div class="setting-d">"David, lap 3, 15.2" as each lap is completed.</div></div>
        <input type="checkbox" class="switch" data-s="call_laps"></div>
    </div></div>
    <div class="card league-only" data-sec="timing"><div class="card-h"><h3>RotorHazard timing</h3><div class="spacer"></div><span class="pill" id="rh-status"></span></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Time races with RotorHazard</div>
        <div class="setting-d">Play League stays the host (events, heats, brackets, OBS); lap times come from a RotorHazard timer on the
        network instead of the adapters' gate antennas. The adapters still give the video (unless No video is on below).</div></div>
        <input type="checkbox" class="switch" data-s="rh_on"></div>
      <div class="setting"><div><div class="setting-t">No video: RotorHazard only</div>
        <div class="setting-d">Same switch as Timing only (Receivers). With RotorHazard timing on, the adapters stay closed: no adapters are
        needed at all, races, heats and OBS work as usual with RotorHazard's laps, and the race start skips the video and gate checks.</div></div>
        <input type="checkbox" class="switch" data-s="timing_only"></div>
      <div class="setting"><div><div class="setting-t">RotorHazard address and admin login</div>
        <div class="setting-d">As you open RotorHazard in a browser (port 5000 by default). The login (RotorHazard's admin user) lets Play League
        set its frequencies and start its races; without it Play League can only listen. To try it without a RotorHazard, enter <span class="mono">sim</span> as the address: a simulated one with 8 nodes (node 3 has a weak quad, missed until its levels are lowered). <span id="rh-pass-d"></span></div><div class="setting-d mono" id="rh-nodes"></div></div>
        <div class="sc-grid"><label class="sl-f span2"><span>Address</span><input class="input" data-s="rh_url" data-t="str" spellcheck="false" placeholder="http://192.168.1.50:5000"></label>
          <label class="sl-f"><span>User</span><input class="input" data-s="rh_user" data-t="str" placeholder="admin" autocomplete="off"></label>
          <label class="sl-f"><span>Password</span><input class="input" type="password" id="rh-pass" placeholder="password" autocomplete="new-password"></label>
          <div class="span2 sc-end"><button class="btn btn-sm" id="rh-re">Reconnect</button></div></div></div>
      <div class="setting"><div><div class="setting-t">Timing from</div>
        <div class="setting-d"><b>RotorHazard laps</b> (recommended): RotorHazard's own lap detection; Play League starts and stops RotorHazard's race
        with its own, and needs a heat selected in RotorHazard with a pilot on each node in use. <b>Gate crossings</b>: RotorHazard only reports
        when a quad is in its gate; Play League times the passes, no RotorHazard race needed.</div></div>
        <select class="select" data-s="rh_mode" data-t="str"><option value="laps">RotorHazard laps</option><option value="crossings">Gate crossings</option></select></div>
      <div class="setting"><div><div class="setting-t">Set RotorHazard's frequencies</div>
        <div class="setting-d">When a heat or quick race is loaded, each pilot's RotorHazard node is set to their channel: the node they flew on last if it is free, else the next free node.
        Off: passes are matched to pilots by frequency.</div></div>
        <input type="checkbox" class="switch" data-s="rh_sync"></div>
      <div class="setting"><div><div class="setting-t">Leave nodes out</div>
        <div class="setting-d">RotorHazard nodes Play League never puts a pilot on (a faulty node, or one kept for something else), by number: <span class="mono">3, 5</span>.
        Each pilot otherwise keeps the node they flew on last, heat after heat, so RotorHazard's levels for that node stay theirs.</div></div>
        <input class="input" data-s="rh_skip" data-t="str" spellcheck="false" placeholder="none"></div>
      <div class="setting"><div><div class="setting-t">Start and stop RotorHazard's race with ours</div>
        <div class="setting-d">RotorHazard's race starts on Play League's start tone and stops when ours ends (RotorHazard laps only).</div></div>
        <input type="checkbox" class="switch" data-s="rh_control"></div>
    </div></div>
    <div class="card league-only" data-sec="obs"><div class="card-h"><h3>OBS</h3><a class="btn btn-sm btn-ghost" href="#/obs" style="margin-left:var(--s2)">Sources and scenes →</a><div class="spacer"></div><span class="pill" id="obs-status"></span></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Switch OBS scenes</div>
        <div class="setting-d">Play League tells OBS which scene to show as the race moves on. In OBS: Tools → WebSocket Server Settings →
        Enable WebSocket server, then Show Connect Info for the password. Runs from the Play League window on this PC.</div></div>
        <input type="checkbox" class="switch" data-s="obs_on"></div>
      <div class="setting"><div><div class="setting-t">OBS address and password</div><div class="setting-d" id="obs-pass-d"></div></div>
        <div class="sc-grid"><label class="sl-f span2"><span>Address</span><input class="input" data-s="obs_url" data-t="str" spellcheck="false"></label>
          <label class="sl-f span2"><span>Password</span><input class="input" type="password" id="obs-pass" placeholder="password" autocomplete="new-password"></label>
          <div class="span2 sc-end"><button class="btn btn-sm" id="obs-test">Connect</button></div></div></div>
      <div class="setting"><div><div class="setting-t">Scenes</div>
        <div class="setting-d"><b>Pre-race</b>: video check to countdown. <b>Race</b>: from the start tone. <b>Results</b>: when the race ends.
        <b>Replay</b>: what the Replay page's <i>On air</i> button cuts to (put the replay source in it).
        ${S.settings.obs_layout ? `<br><b>Switching with a layout from the layout editor instead</b> (its Workflow tab names an OBS scene for each of its scenes; switch it off there). Replay still uses the scene here.` : ''}</div></div>
        <div class="sc-grid" id="obs-scenes"></div></div>
    </div></div>
    <!-- @league-end -->
    <div class="card" data-sec="obs" id="ts-card"><div class="card-h"><h3>FPV Trackside</h3><div class="spacer"></div><span class="pill" id="ts-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Send the video feeds to FPV Trackside</div>
        <div class="setting-d">Every pilot's video goes to Trackside as its own stream. In Trackside: <b>Video Setup → Add → RTMP Server</b>,
        once per pilot, keeping the port it suggests: the first one (19301) shows pilot 1, the next (19302) pilot 2, and so on.
        </div></div>
        <input type="checkbox" class="switch" data-s="ts_on"></div>
      <div class="setting"><div><div class="setting-t">Trackside computer</div>
        <div class="setting-d">127.0.0.1 when Trackside runs on this computer; otherwise its address on the network (e.g. 192.168.1.20),
        for example to send a Raspberry Pi's feeds to the Trackside PC.</div></div>
        <input class="input" data-s="ts_host" data-t="str"></div>
      <div class="setting"><div><div class="setting-t">First port, frame rate and quality</div>
        <div class="setting-d">Pilot 1 uses the first port, pilot 2 the next, and so on (Trackside starts at 19301). 30 frames a second is
        plenty for a screen and halves the work; 2500 kbit/s per pilot looks clean.</div></div>
        <div class="sc-grid three"><label class="sl-f"><span>First port</span><input class="input num" data-s="ts_port" type="number" min="1" max="65000"></label>
        <label class="sl-f"><span>Frame rate</span><select class="select" data-s="ts_fps"><option value="30">30 fps</option><option value="60">60 fps</option></select></label>
        <label class="sl-f"><span>Quality <i>kbit/s</i></span><input class="input num" data-s="ts_kbps" type="number" min="300" max="20000" step="100"></label></div></div>
      <div class="setting"><div><div class="setting-t">Picture shape</div>
        <div class="setting-d">Trackside shows each stream in a 4:3 pilot view, so <b>Fill</b> (recommended) sends the picture filling the stream
        and Trackside brings it back to its true 4:3 shape. <b>Side bars</b> keeps it 4:3 inside a 16:9 stream with black bars either side:
        use it only if the picture looks too wide in a 16:9 layout.</div></div>
        <select class="select" data-s="ts_bars" data-t="bool"><option value="false">Fill</option><option value="true">Side bars</option></select></div>
      <div class="setting" style="display:block"><div class="setting-t" style="margin-bottom:6px">Streams</div><div id="ts-list" class="stack" style="gap:4px"></div></div>
    </div></div>
    <div class="card ${vcamOk() ? '' : 'hidden'}" data-sec="obs" id="cam-card"><div class="card-h"><h3>Cameras</h3><div class="spacer"></div><span class="pill" id="cam-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Slots as cameras</div>
        <div class="setting-d">A slot switched on here (or in its row on the ${isRx() ? 'Feeds' : 'Slots'} page) shows up as a webcam,
        “${esc(camName(1))}”, “${esc(camName(2))}” …, in Discord, FPV Trackside, OBS, Zoom and other programs, with no delay added.
        Pick it in that program's camera or video settings. Restart the program after switching one on: most only look for cameras when they start.
        Only the ones switched on are listed. A camera with no pilot (or no video) shows a “no video” card.</div>
        <div class="setting-d" id="cam-err"></div></div></div>
      <div class="setting" style="display:block"><div class="row" id="cam-list" style="gap:8px 18px"></div></div>
    </div></div>
    <div class="card" data-sec="dvr"><div class="card-h"><h3>Recording (DVR)</h3><div class="spacer"></div><span class="pill" id="dvr-pill"></span></div>
      <div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Record every ${isRx() ? 'feed' : 'pilot'}</div>
        <div class="setting-d">${isRx() ? 'While this is on, every feed is recorded' : "Every slot's video is recorded all the time"} as H.264 MP4 (plays in any video player), in 5-minute files, one
        folder per day. ${isRx() ? 'It is off each time Play RX starts.' : "The Replay page plays it back against each race's laps."} Live video never waits on it. The
        <b>Record</b> button on the Live page is this same switch.</div>
        <div class="setting-d" id="dvr-now"></div></div>
        <input type="checkbox" class="switch" data-s="dvr_on"></div>
      <div class="setting"><div><div class="setting-t">When a feed is lost</div>
        <div class="setting-d">How long a recording waits for a feed that loses its signal. It keeps recording meanwhile (analog static, or black)
        and carries on in the same clip if the feed is back in time. After that the clip is saved and recording pauses; a new clip starts by
        itself when the feed is back. Not used while Record no signal is on: that never pauses.</div></div>
        <select class="select" style="width:260px;height:32px" data-s="dvr_hold_s">${[0, 5, 10, 15, 30, 60].map(s => `<option value="${s}">${s ? `Wait ${s} seconds` : 'Pause straight away (0 s)'}</option>`).join('')}</select></div>
      <div class="setting"><div><div class="setting-t">Record no signal / static</div>
        <div class="setting-d">Keep recording a feed while it has no signal: analog records the receiver's static, HDZero and USB video record black.
        Off: a feed is only recorded while it has a picture. On, every feed fills the disk for as long as recording is on.</div></div>
        <input type="checkbox" class="switch" data-s="dvr_nosignal"></div>
      <div class="setting"><div><div class="setting-t">Save recordings to</div><div class="setting-d mono" id="dvr-dir" style="overflow-wrap:anywhere"></div></div>
        <div class="row tight"><button class="btn btn-sm" id="dvr-pick">Change…</button><button class="btn btn-sm btn-ghost" id="dvr-open">Open folder</button>
          <button class="btn btn-sm btn-ghost hidden" id="dvr-default">Use the default</button></div></div>
      <div class="setting"><div><div class="setting-t">Quality</div>
        <div class="setting-d">Higher keeps more detail in noisy or fast pictures, in bigger files. A change starts a new file; older recordings stay as they are.</div>
        <div class="setting-d" id="dvr-rate"></div></div>
        <div class="stack" style="gap:var(--s2)"><select class="select" style="width:100%;height:32px" data-s="dvr_quality" data-t="str"><option value="small">Small files · 2 Mbit/s</option><option value="standard">Standard · 4 Mbit/s</option>
          <option value="high">High · 8 Mbit/s</option><option value="max">Best · 15 Mbit/s</option><option value="custom">Custom…</option></select>
          <div class="sc-unit hidden" id="dvr-custom" title="For every feed, analog or HDZero: 1 to 50"><input class="input num" type="number" min="1" max="50" step="0.5" data-s="dvr_mbps"><span class="faint">Mbit/s</span></div></div></div>
      <div class="setting"><div><div class="setting-t">Disk limit</div>
        <div class="setting-d">When the recordings pass this, the oldest are deleted first.${isRx() ? ' To keep one for good, copy it to another folder.' : ' Recordings marked <b>Keep</b> on the Replay page are never deleted.'}</div><div class="setting-d" id="dvr-use"></div></div>
        <div class="sc-unit"><input class="input num" type="number" min="1" max="100000" step="10" data-s="dvr_max_gb"><span class="faint">GB</span></div></div>
    </div></div>
    <!-- @league-begin -->
    <div class="card league-only" data-sec="data"><div class="card-h"><h3>Backup and move to another computer</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div style="flex:1"><div class="setting-t">Back up</div>
        <div class="setting-d">One file with what you choose below. Restore it here or on another computer (Windows, Mac or Linux) to carry on
        where you left off. A restore only replaces what the backup has in it. The OBS and RotorHazard passwords stay on each computer: type them in again after a move.</div>
        <div id="bkf-parts" style="margin-top:8px"></div>
        <div class="setting-d" id="bkf-total" style="margin-top:6px"></div>
        <div class="setting-d" id="bkf-state"></div></div>
        <div class="row tight"><button class="btn btn-sm btn-ghost" id="bkf-open">Open folder</button><button class="btn btn-sm btn-primary" id="bkf-now">Back up now</button></div></div>
      <div class="setting"><div><div class="setting-t">Restore</div>
        <div class="setting-d">Choose a backup file (from a USB stick, a download, another computer), or put one in the backups folder. Restoring replaces
        everything here with the backup and restarts Play League; what is here now is backed up first (<i>before restore</i>), so it can be undone.</div></div>
        <div class="row tight"><input type="file" id="bkf-file" accept=".zip" class="hidden"><button class="btn btn-sm" id="bkf-up">Choose a backup file…</button></div></div>
      <div id="bkf-list" style="padding-bottom:10px"></div>
      <div class="setting"><div><div class="setting-t">Daily database copies</div>
        <div class="setting-d">A copy of the league database (league.db) is also made automatically each day the app starts (the last 30 are kept), in the same folder.</div>
        <div class="setting-d mono" id="bk-list"></div></div>
        <div class="row"><button class="btn btn-sm" id="bk-now">Copy now</button></div></div>
    </div></div>
    <!-- @league-end -->
    <div class="card" data-sec="data"><div class="card-h"><h3>Network</h3></div><div class="card-b" style="padding-top:0;padding-bottom:0">
      <div class="setting"><div><div class="setting-t">Allow other devices on the network</div>
        <div class="setting-d">Lets a tablet or another PC open race control and the OBS feeds at this PC's address.  <!-- @league-line -->
        <!-- @rx: <div class="setting-d">Lets a tablet or another PC open the app and the OBS feeds at this PC's address. -->
        Windows asks to allow it through the firewall the first time. <b>Takes effect when the app restarts.</b></div>
        <div class="setting-d" id="lan-now"></div></div>
        <input type="checkbox" class="switch" id="lan"></div>
      <div class="setting"><div><div class="setting-t">Server address</div><div class="setting-d">The app, the OBS feeds and the overlays.</div></div><!-- @league-line -->
      <!-- @rx: <div class="setting"><div><div class="setting-t">Server address</div><div class="setting-d">The app and the OBS feeds.</div></div> -->
        <span class="mono" id="addr"></span></div>
    </div></div>
    </div></div>`;
  // one section at a time; the address follows it (#/settings/picture) without rebuilding the page
  const showSec = k => {
    sec = k;
    $$('#set-nav [data-sec]', el).forEach(x => x.classList.toggle('on', x.dataset.sec === k));
    $$('.set-body > .card[data-sec]', el).forEach(x => x.classList.toggle('hidden', x.dataset.sec !== k || (x.id === 'cam-card' && !vcamOk())));
    try { localStorage.setItem('settings.sec', k); } catch { /* private window */ }
    if (location.hash !== '#/settings/' + k) history.replaceState(null, '', '#/settings/' + k);
  };
  $('#set-nav', el).addEventListener('click', e => {
    const x = e.target.closest('[data-sec]');
    if (!x) return;
    e.preventDefault();
    showSec(x.dataset.sec);
  });
  showSec(sec);
  const s = S.settings;
  multiSelect($('#bands', el), {
    options: BANDS, selected: s.bands, min: 1,
    summary: (sel, names) => (sel.length === BANDS.length ? 'All bands' : names.join(', ')),
    async onChange(bands) {
      S.settings = await post('/api/settings', {bands});
      toast(`Channel pickers now offer ${bands.length === BANDS.length ? 'all bands' : bands.length === 1 ? BANDS.find(b => b.value === bands[0]).label : bands.length + ' bands'}`);
    },
  });
  // race start & voice: every control with data-s="key" saves on change
  for (const c of $$('[data-s]', el)) {
    const k = c.dataset.s;
    if (c.type === 'checkbox') c.checked = !!s[k]; else c.value = c.dataset.t === 'bool' ? String(!!s[k]) : s[k];
    c.addEventListener('change', async () => {
      const v = c.type === 'checkbox' ? c.checked : c.dataset.t === 'str' ? c.value : c.dataset.t === 'bool' ? c.value === 'true' : Number(c.value);
      S.settings = await post('/api/settings', {[k]: v});
      if (c.tagName === 'INPUT' && c.dataset.t === 'str' && v.trim() && String(S.settings[k] ?? '') !== v) {
        c.value = S.settings[k] ?? '';
        toast(k === 'obs_url' ? 'The OBS address starts with ws:// (e.g. ws://localhost:4455): kept the previous one' : 'Not accepted: kept the previous value');
      }
      for (const o of $$('[data-s="' + k + '"]', el)) if (o !== c && o.type === 'checkbox') o.checked = !!S.settings[k];  // the same switch shown twice
      // @league-begin
      if (k === 'timing_only') dimForTiming();
      if (k === 'portable') {  // portable mode turns timing only on
        for (const o of $$('[data-s="timing_only"]', el)) o.checked = !!S.settings.timing_only;
        dimForTiming();
        toast(v ? 'Portable mode on: lap timing only; phones get the field page' : 'Portable mode off');
      }
      // @league-end
    });
  }
  // @league-begin
  // portable: the field page's address, and the Pi's field Wi-Fi (Raspberry Pi only: GET /api/wifi)
  $('#pf-url', el).textContent = location.origin + '/field';
  $('#pf-copy', el).onclick = () => copy(location.origin + '/field').then(() => toast('Copied'));
  (async () => {
    const body = $('#pw-body', el);
    let w = null;
    try { w = await get('/api/wifi'); } catch { /* older engine */ }
    if (!body.isConnected) return;
    if (!w?.supported) {
      body.innerHTML = '<p class="hint" style="margin:0">The field hotspot is a Raspberry Pi feature: installed by linux/install.sh, the Pi joins your Wi-Fi at home and makes its own network (2.4 GHz) outside, for phones to join. Not available on this computer.</p>';
      return;
    }
    const hot = w.mode === 'hotspot';
    $('#pw-pill', el).innerHTML = `<span class="pill ${hot ? 'pill-accent' : w.mode === 'home' ? 'pill-good' : ''}">${hot ? 'Own hotspot' : w.mode === 'home' ? 'Home Wi-Fi' : 'Off'}</span>`;
    body.innerHTML = `<p class="hint" style="margin:0">${hot ? `The Pi's own network is on: ${w.clients} device${w.clients === 1 ? '' : 's'} connected. Phones join it, then open <b>http://10.42.0.1</b>.`
        : `On ${esc(w.home || 'your Wi-Fi')}${w.address ? ` at ${esc(w.address)}` : ''}. When no known Wi-Fi is in range (outside), the Pi makes its own network about 30 s after it starts.`}
        It uses 2.4 GHz only: 5 GHz Wi-Fi would sit on Raceband and disturb the timing and the pilots' video.</p>
      ${w.set_up ? `<div class="row" style="gap:var(--s5);align-items:flex-start"><div class="stack" style="gap:6px"><div><span class="faint">Network</span> <b class="mono">${esc(w.ssid)}</b></div>
          <div><span class="faint">Password</span> <b class="mono" id="pw-pass">••••••••</b> <button class="btn btn-sm btn-ghost" id="pw-show">Show</button></div>
          <div class="row tight"><button class="btn" id="pw-switch">${hot ? 'Back to home Wi-Fi' : 'Start the hotspot now'}</button></div></div>
        <figure style="margin:0;text-align:center"><img src="/api/wifi/qr/join" alt="QR code to join the Pi's Wi-Fi" style="width:140px;height:140px;background:#fff;border-radius:6px;padding:4px">
          <figcaption class="faint" style="font-size:var(--fs-sm)">Scan to join</figcaption></figure></div>`
        : '<p class="hint" style="margin:0">No hotspot set up yet: run linux/install.sh on the Pi again.</p>'}`;
    if (!w.set_up) return;
    $('#pw-show', el).onclick = () => { $('#pw-pass', el).textContent = w.password; };
    $('#pw-switch', el).onclick = async () => {
      const ok = await ask({title: hot ? 'Back to home Wi-Fi?' : 'Start the hotspot now?',
        text: hot ? 'Phones on the Pi\'s own network lose the connection.' : `This computer loses the connection to the Pi. Join "${esc(w.ssid)}", then open http://10.42.0.1. If nobody joins within 3 minutes, the Pi goes back to your Wi-Fi by itself.`,
        ok: hot ? 'Switch to home Wi-Fi' : 'Start the hotspot'});
      if (!ok) return;
      await post('/api/wifi/' + (hot ? 'home' : 'hotspot')).catch(() => {});
      toast('Switching the Wi-Fi…');
    };
  })();
  // timing only: the settings that only matter for video (receiving and showing pictures, recording them) are
  // greyed out with a note; they keep their values for when video is back on
  function dimForTiming() {
    const on = !!S.settings.timing_only;
    const why = 'Not used in timing-only mode (no video).';
    const dim = (box, note) => {
      if (!box) return;
      box.classList.toggle('timing-dim', on);
      for (const i of $$('input, select, button', box)) i.disabled = on;
      let n = box.querySelector(':scope > .timing-note');
      if (on && !n && note) {
        n = document.createElement('div');
        n.className = 'timing-note';
        n.textContent = why;
        box.prepend(n);
      }
      if (!on && n) n.remove();
    };
    for (const k of ['msps', 'antennas', 'offset_tune']) dim($(`[data-s="${k}"]`, el)?.closest('.setting'), false);
    for (const sec of ['picture', 'dvr']) dim($(`.card[data-sec="${sec}"] .card-b`, el), true);
    dim($('#ts-card .card-b', el), true);  // no video to send in timing-only mode
    dim($('#cam-card .card-b', el), true);
    // the other way round: the 3-pilots option only means something in timing-only mode
    for (const row of ['#one-row', '#wide-row'].map(x => $(x, el)).filter(Boolean)) { row.classList.toggle('timing-dim', !on); $('input', row).disabled = !on; }
  }
  dimForTiming();
  $('#vtest', el).onclick = () => post('/api/voice/test');
  // the installed voices arrive after the page is drawn: fill the picker, then show the saved choice
  get('/api/voices').then(vs => {
    const pick = $('#voice-pick', el);
    if (!pick || !Array.isArray(vs)) return;
    const saved = S.settings.voice_id || '';
    pick.innerHTML = `<option value="">${S.state?.platform === 'windows' ? 'Windows default' : 'System default'}</option>` + vs.map(v => `<option value="${esc(v.id)}">${esc(v.name)}</option>`).join('') +
      (saved && !vs.some(v => v.id === saved) ? `<option value="${esc(saved)}">(not installed) ${esc(saved.split('\\').pop())}</option>` : '');
    pick.value = saved;
  }).catch(() => {});
  // a new voice is easier to judge by ear: play the test when it changes
  for (const k of ['voice_id', 'pitch', 'rate']) $(`[data-s="${k}"]`, el)?.addEventListener('change', () => setTimeout(() => post('/api/voice/test'), 300));
  // @league-end
  const lan = $('#lan', el);
  lan.checked = s.lan;
  lan.onchange = async () => { S.settings = await post('/api/settings', {lan: lan.checked}); show(); toast('Restart the app to apply'); };
  // @league-begin
  // ---- RotorHazard card
  const rhShow = () => {
    const r = S.state?.rh, pill = $('#rh-status', el);
    if (!r || !pill) return;
    pill.className = 'pill ' + (!r.on ? '' : r.connected ? (r.note ? 'pill-warn' : 'pill-good') : 'pill-bad');
    pill.textContent = !r.on ? 'Off' : r.connected ? (r.note ? 'Connected, no login' : 'Connected') : 'Not connected';
    pill.title = r.note || r.status;
    $('#rh-pass-d', el).innerHTML = (S.state?.sim ? '<b>The simulator uses the simulated RotorHazard</b> whatever the address says (just turn RotorHazard on). ' : '') + (S.settings.rh_pass_set ? 'A password is saved.' : '');
    $('#rh-nodes', el).textContent = r.on ? (r.connected ? (r.freqs.length ? `Nodes: ${r.freqs.map((f, i) => `${i + 1}: ${f || 'off'}`).join(' · ')}` : 'Connected.') + (r.note ? ' ' + r.note : '')
      : r.status) : '';
  };
  $('#rh-pass', el).onchange = async e => {
    S.settings = await post('/api/settings', {rh_pass: e.target.value});
    e.target.value = '';
    toast('RotorHazard password saved');
    rhShow();
  };
  $('#rh-re', el).onclick = () => post('/api/rh/reconnect').then(() => setTimeout(pollState, 1500));
  const offRh = onState(rhShow);
  rhShow();
  // @league-end
  // ---- FPV Trackside card: each pilot's stream and how it is doing
  const tsShow = () => {
    const t = S.state?.trackside, pill = $('#ts-pill', el), list = $('#ts-list', el);
    if (!t || !pill || !list) return;
    const slots = usedSlots(), live = t.slots.filter(x => x.state === 'live').length;
    pill.className = 'pill ' + (!t.on ? '' : !t.supported ? 'pill-bad' : live ? 'pill-good' : 'pill-warn');
    pill.textContent = !t.on ? 'Off' : !t.supported ? 'Not on this computer yet' : live ? `${live} live` : 'Waiting for Trackside';
    const lbl = {live: ['Live', 'pill-good'], waiting: ['Waiting for Trackside', 'pill-warn'], connecting: ['Connecting', 'pill-accent'],
                 error: ['Error', 'pill-bad'], unsupported: ['Not available', 'pill-bad'], idle: ['No video', ''], off: ['Off', '']};
    const h = !t.on ? '<span class="faint">Off.</span>' : slots.length ? slots.map(p => {
      const x = t.slots[p.slot - 1] || {}, [txt, cls] = lbl[x.state] || [x.state || '?', ''];
      return `<div class="row tight" style="flex-wrap:wrap"><b style="min-width:110px">${p.slot} · ${esc(p.name)}</b><span class="pill ${cls}">${txt}${x.state === 'live' && x.fps ? ' · ' + x.fps + ' fps' : ''}</span>
        <span class="mono faint" style="word-break:break-all">${esc(x.url || '')}</span>${x.error && x.state !== 'live' ? `<span class="faint">${esc(x.error)}</span>` : ''}</div>`;
    }).join('') : '<span class="faint">No pilots.</span>';
    if (list.innerHTML !== h) list.innerHTML = h;
  };
  const offTs = onState(tsShow);
  tsShow();
  // ---- Cameras card: which slots are listed as webcams
  const camShow = () => {
    const box = $('#cam-list', el);
    if (!box) return;
    $('#cam-card', el).classList.toggle('hidden', !vcamOk() || sec !== 'obs');  // its own section only
    const on = [1, 2, 3, 4, 5, 6, 7, 8].filter(camOn), err = S.state?.vcam?.error || '';
    const pill = $('#cam-pill', el);
    pill.className = 'pill ' + (err ? 'pill-bad' : on.length ? 'pill-good' : '');
    pill.textContent = err ? 'Problem' : on.length ? `${on.length} on` : 'Off';
    $('#cam-err', el).textContent = err;
    if (editing(box)) return;
    const names = Object.fromEntries(usedSlots().map(p => [p.slot, p.name]));
    const h = [1, 2, 3, 4, 5, 6, 7, 8].map(n => `<label class="row tight" style="flex-wrap:nowrap"><input type="checkbox" class="switch" data-cam="${n}" ${camOn(n) ? 'checked' : ''}>
      <span><b>${esc(camName(n))}</b>${names[n] ? ` <span class="faint">· ${esc(names[n])}</span>` : ''}</span></label>`).join('');
    if (box.dataset.h !== h) { box.dataset.h = h; box.innerHTML = h; }
  };
  $('#cam-list', el).addEventListener('change', async e => {
    const n = Number(e.target.dataset.cam);
    if (!n) return;
    await setCam(n, e.target.checked);
    e.target.blur();
    camShow();
  });
  const offCam = onState(camShow);
  camShow();
  // @league-begin
  // ---- OBS card
  const sceneSel = () => {
    $('#obs-scenes', el).innerHTML = [['scene_pre', 'Pre-race'], ['scene_race', 'Race'], ['scene_results', 'Results'], ['scene_replay', 'Replay']].map(([k, t]) => {
      const cur = S.settings[k] || '', list = [...new Set([...OBS.scenes, ...(cur ? [cur] : [])])];
      return `<label class="sl-f"><span>${t}</span><select class="select" data-obs="${k}"><option value="">Don't switch</option>
        ${list.map(n => `<option ${n === cur ? 'selected' : ''}>${esc(n)}</option>`).join('')}</select></label>`;
    }).join('');
  };
  obsShow = () => {
    const pill = $('#obs-status', el);
    if (!pill) return;
    pill.className = 'pill ' + (OBS.ready ? 'pill-good' : /Wrong|Not reach|Bad/.test(OBS.status) ? 'pill-bad' : '');
    pill.textContent = OBS.ready ? 'Connected' : OBS.status;
    $('#obs-pass-d', el).textContent = S.settings.obs_pass_set ? 'A password is saved (type a new one to change it).' : 'No password saved (fine if OBS has authentication off).';
    sceneSel();
  };
  el.addEventListener('change', async e => {
    const k = e.target.dataset.obs;
    if (k) S.settings = await post('/api/settings', {[k]: e.target.value});
  });
  $('#obs-pass', el).onchange = async e => {
    S.settings = await post('/api/settings', {obs_pass: e.target.value});
    e.target.value = '';
    obsShow();
    toast('OBS password saved');
  };
  $('#obs-test', el).onclick = async () => {
    if (!isAppWindow()) return toast('Scene switching runs in the Play League window on the race PC');
    if (await obsConnect()) toast(`OBS connected: ${OBS.scenes.length} scene${OBS.scenes.length === 1 ? '' : 's'}`);
  };
  $('[data-s=obs_on]', el).addEventListener('change', e => { if (e.target.checked && isAppWindow()) obsConnect(); });
  // @league-end
  $('[data-s=antennas]', el).addEventListener('change', e => { const v = e.target.value; setTimeout(() => S.settings.antennas === v && toast(antToast()), 400); });
  usbCheck(el);
  obsShow();  // @league-line
  // ---- Recording (DVR)
  const dvrShow = async () => {
    const d = await get('/api/dvr').catch(() => null);
    if (!d || !alive) return;
    $('#dvr-dir', el).textContent = S.settings.dvr_dir_now || d.dir;
    $('#dvr-default', el).classList.toggle('hidden', !S.settings.dvr_dir);
    const pill = $('#dvr-pill', el);
    pill.className = 'pill ' + (d.error ? 'pill-bad' : d.recording.length ? 'pill-bad pill-live' : d.on ? 'pill-good' : '');
    pill.textContent = d.error ? 'Problem' : d.recording.length ? `Recording ${d.recording.length}` : d.on ? 'On' : 'Off';
    $('#dvr-now', el).innerHTML = d.error ? `<span style="color:var(--bad)">${esc(d.error)}</span>`
      : d.recording.length ? `Recording ${isRx() ? 'feed' : 'slot'}${d.recording.length > 1 ? 's' : ''} ${d.recording.map(r => r.slot).join(', ')} now.` : d.on ? 'Nothing to record right now (no pictures).' : '';
    const st = S.settings, preset = {small: 2, standard: 4, high: 8, max: 15}[st.dvr_quality], gbh = m => (m * 0.46).toFixed(1);  // GB an hour, as measured
    $('#dvr-custom', el).classList.toggle('hidden', !!preset);
    const hours = st.dvr_max_gb / ((preset || st.dvr_mbps) * 0.46);
    $('#dvr-rate', el).textContent = (preset ? `About ${gbh(preset)} GB per ${isRx() ? 'feed' : 'pilot'} per hour (HDZero, with its bigger picture, about ${gbh(preset * 1.7)} GB)` : `About ${gbh(st.dvr_mbps)} GB per ${isRx() ? 'feed' : 'pilot'} per hour`)
      + `. The disk limit holds about ${hours >= 10 ? Math.round(hours) : hours.toFixed(1)} hours of one ${isRx() ? 'feed' : 'pilot'}, ${hours / 4 >= 10 ? Math.round(hours / 4) : (hours / 4).toFixed(1)} of four.`;
    $('#dvr-use', el).textContent = `Using ${d.used_gb.toFixed(1)} GB of ${d.max_gb} GB in ${d.segments} file${d.segments === 1 ? '' : 's'}${d.free_gb >= 0 ? ` · ${d.free_gb.toFixed(0)} GB free on the drive` : ''}.`;
  };
  let alive = true;
  every(3000, dvrShow, () => alive);
  $('#dvr-pick', el).classList.toggle('hidden', S.state?.platform === 'linux');  // no folder window there
  $('#dvr-pick', el).onclick = async () => {
    toast('Choose the folder in the window that opens');
    const r = await post('/api/dvr/pick').catch(() => null);
    if (r?.dir) { S.settings = await post('/api/settings', {dvr_dir: r.dir}); toast('Recordings now go to ' + r.dir); dvrShow(); }
  };
  for (const c of $$('[data-s^="dvr_"]', el)) c.addEventListener('change', () => setTimeout(dvrShow, 300));  // the sizes and state follow at once
  $('#dvr-open', el).onclick = () => post('/api/dvr/open');
  $('#dvr-default', el).onclick = async () => { S.settings = await post('/api/settings', {dvr_dir: ''}); dvrShow(); };
  // @league-begin
  const bk = async () => {
    try {
      const b = await get('/api/db/backups');
      $('#bk-list', el).textContent = b.files.length ? `Latest: ${b.files.slice(0, 3).map(f => f.name).join(', ')}` : 'No backups yet.';
    } catch { $('#bk-list', el).textContent = ''; }
  };
  $('#bk-now', el).onclick = () => post('/api/db/backup').then(j => { toast('Copied'); bk(); }).catch(e => toast(e.body?.error || 'Copy failed'));
  if (!isRx()) bk();
  // the full backup: one zip with the parts chosen (see backup_api in main.cpp)
  const BK_PARTS = {
    league: {name: 'League data', short: 'league data', what: 'Pilots, events, heats, leagues, every result and lap.'},
    settings: {name: 'Settings', short: 'settings', what: 'Everything on this Settings page (not the OBS and RotorHazard passwords).'},
    slots: {name: 'Slots and adapters', short: 'slots', what: 'Who is in each slot, their channels and adapters, and the adapter names.'},
    layouts: {name: 'OBS layouts', short: 'OBS layouts', what: 'Layouts from the layout editor, with their images.'},
    race: {name: 'Race in progress', short: 'race in progress', what: 'The heat, quick race session or race running now, to carry on after a move.'},
    videos: {name: 'Replay videos', short: 'replay videos', what: 'Every recording in the replay folder. These can be many GB.'},
  };
  const size = b => b >= 1e9 ? `${(b / 1e9).toFixed(1)} GB` : b >= 1e6 ? `${(b / 1e6).toFixed(b >= 1e8 ? 0 : 1)} MB` : `${Math.max(1, Math.round(b / 1e3))} KB`;
  let bkTimer = 0, upPct = -1, bkSizes = {};
  // what to back up: ticked boxes, remembered on this device (replay videos off until chosen: they can be many GB)
  const bkSaved = (() => { try { return JSON.parse(localStorage.getItem('bk-parts')); } catch { return null; } })();
  const bkChosen = () => $$('#bkf-parts input:checked', el).map(c => c.value);
  const bkTotal = () => {
    const ch = bkChosen(), t = ch.reduce((a, k) => a + (bkSizes[k]?.bytes || 0), 0);
    $('#bkf-total', el).innerHTML = ch.length ? `Backup size: about <b>${size(t)}</b>${ch.includes('videos') && bkSizes.videos?.bytes > 2e9 ? ' (the replay videos make it big: check the drive or USB stick has room)' : ''}` : '<span style="color:var(--warn)">Choose something to back up.</span>';
    $('#bkf-now', el).disabled = !ch.length || $('#bkf-now', el).dataset.busy === '1';
  };
  const bkParts = async () => {
    try { bkSizes = await get('/api/backup/sizes'); } catch { bkSizes = {}; }
    const on = new Set(bkSaved || Object.keys(BK_PARTS).filter(k => k !== 'videos'));
    $('#bkf-parts', el).innerHTML = Object.entries(BK_PARTS).map(([k, p]) => {
      const s = bkSizes[k] || {};
      const amt = k === 'videos' ? (s.files ? `${s.files} file${s.files === 1 ? '' : 's'}, ${size(s.bytes)}` : 'none yet') : s.files ? size(s.bytes) : 'nothing yet';
      return `<label style="display:flex;align-items:flex-start;gap:8px;padding:4px 0;cursor:pointer">
        <input type="checkbox" value="${k}" ${on.has(k) ? 'checked' : ''} style="flex:none;margin:3px 0 0">
        <span style="flex:1"><b>${esc(p.name)}</b> <span class="faint">· ${amt}</span><br><span class="faint" style="font-size:12px">${esc(p.what)}</span></span></label>`;
    }).join('');
    bkTotal();
  };
  $('#bkf-parts', el).onchange = () => { localStorage.setItem('bk-parts', JSON.stringify(bkChosen())); bkTotal(); };
  const bkf = async () => {
    if (!el.isConnected) return clearInterval(bkTimer);
    let b;
    try { b = await get('/api/backup'); } catch { return; }
    const st = $('#bkf-state', el);
    const pct = b.total ? Math.min(100, Math.round(100 * b.done / b.total)) : 0;
    st.innerHTML = upPct >= 0 ? `Uploading the backup… ${upPct}%`
      : b.busy ? `<b>${esc(b.what)}…</b>${b.total ? ` ${pct}% (${size(b.done)} of ${size(b.total)})` : ''}`
      : b.error ? `<span style="color:var(--bad)">${esc(b.error)}</span>`
      : b.restored ? `<span style="color:var(--good)">${esc(b.restored)}.</span>` : '';
    $('#bkf-now', el).dataset.busy = b.busy ? '1' : '';
    bkTotal();
    const files = b.files || [];
    $('#bkf-list', el).innerHTML = files.length ? files.map(f => {
      const i = f.info || {};
      const kind = /before-restore/.test(f.name) ? 'Before restore' : /uploaded/.test(f.name) ? 'Uploaded' : 'Backup';
      const what = i.error ? `<span style="color:var(--bad)">${esc(i.error)}</span>`
        : `${esc(i.created || '')} · Play League ${esc(i.version || '?')}${i.system ? ` on ${esc({windows: 'Windows', mac: 'Mac', linux: 'Linux'}[i.system] || i.system)}` : ''}${i.parts ? ` · ${esc([...i.parts].sort((a, b) => Object.keys(BK_PARTS).indexOf(a) - Object.keys(BK_PARTS).indexOf(b)).map(k => BK_PARTS[k]?.short || k).join(', '))}` : ''}${i.videos ? ` (${i.video_files} video${i.video_files === 1 ? '' : 's'})` : ''}${i.sim ? ' · simulator' : ''}`;
      return `<div class="row" style="padding:6px 0;border-top:1px solid var(--border);gap:8px">
        <div style="min-width:0;flex:1"><div><b>${kind}</b> <span class="faint">${size(f.size)}</span></div>
        <div class="faint" style="overflow-wrap:anywhere">${what}</div><div class="faint mono" style="font-size:11px;overflow-wrap:anywhere">${esc(f.name)}</div></div>
        <a class="btn btn-sm btn-ghost" href="/backups/${encodeURIComponent(f.name)}" download="${esc(f.name)}">Download</a>
        <button class="btn btn-sm" data-bk-restore="${esc(f.name)}" ${i.error || b.busy ? 'disabled' : ''}>Restore</button>
        <button class="btn btn-sm btn-ghost" data-bk-del="${esc(f.name)}" title="Delete this backup">✕</button></div>`;
    }).join('') : '<div class="faint" style="padding:6px 0">No full backups yet.</div>';
    clearInterval(bkTimer);
    if (b.busy || upPct >= 0) bkTimer = setInterval(bkf, 1000);
  };
  $('#bkf-list', el).onclick = async e => {
    const r = e.target.closest('[data-bk-restore]'), d = e.target.closest('[data-bk-del]');
    if (r) {
      const n = r.dataset.bkRestore;
      if (!await ask({title: 'Restore this backup?', ok: 'Restore and restart', danger: true,
        text: `Everything here (pilots, events, results, settings, slots, OBS layouts) is replaced with <b>${esc(n)}</b>, then Play League restarts.
          What is here now is backed up first (<i>before restore</i>), so this can be undone. Replay videos in the backup are added to this computer's.`})) return;
      try { await post('/api/backup/restore', {name: n}); toast('Restarting to restore…'); bkf(); }
      catch (x) { toast(x.body?.error || 'Restore failed'); }
    } else if (d) {
      const n = d.dataset.bkDel;
      if (!await ask({title: 'Delete this backup?', ok: 'Delete', danger: true, text: `<b>${esc(n)}</b> is deleted from this computer for good.`})) return;
      post('/api/backup/remove', {name: n}).then(bkf).catch(x => toast(x.body?.error || 'Not deleted'));
    }
  };
  $('#bkf-now', el).onclick = () => post('/api/backup', {parts: bkChosen()})
    .then(() => { toast('Backing up…'); bkf(); }).catch(e => toast(e.body?.error || 'Backup failed'));
  $('#bkf-open', el).onclick = () => post('/api/backup/open');
  $('#bkf-up', el).onclick = () => $('#bkf-file', el).click();
  $('#bkf-file', el).onchange = () => {
    const f = $('#bkf-file', el).files[0];
    $('#bkf-file', el).value = '';
    if (!f) return;
    const x = new XMLHttpRequest();  // (fetch has no upload progress)
    x.open('POST', '/api/backup/upload?name=' + encodeURIComponent(f.name.replace(/[^\w.\- ]/g, '_')));
    x.upload.onprogress = e => { if (e.lengthComputable) { upPct = Math.round(100 * e.loaded / e.total); $('#bkf-state', el).textContent = `Uploading the backup… ${upPct}%`; } };
    x.onloadend = () => {
      upPct = -1;
      let j = {};
      try { j = JSON.parse(x.responseText); } catch {}
      if (x.status === 200) toast('Backup added: choose Restore to use it');
      else toast(j.error || 'Upload failed');
      bkf();
    };
    upPct = 0;
    x.send(f);
  };
  if (!isRx()) {
    bkf();
    bkParts();
  }
  // @league-end
  const show = () => {
    $('#addr', el).textContent = `http://${S.settings.lan_active ? '<this PC>' : 'localhost'}:${S.settings.port}/`;
    $('#lan-now', el).textContent = S.settings.lan_active ? 'Right now: on.' : 'Right now: this PC only.';
  };
  show();
  return {unmount() { alive = false; offRh(); offTs(); offCam(); }};  // @league-line
  // @rx: return {unmount() { alive = false; offTs(); offCam(); }};
};

// ---- Log
// ---- Feed node: lend this PC's adapters to a race PC on the network (shared cameras). Here: switch the mode
// on, see what is being sent. On a race PC: which feed nodes it can see, and nodes added by address.
views.node = el => {
  let alive = true, vid = null, sig = '';
  el.innerHTML = `
    <div class="view-head"><h1>Feed node</h1><span class="sub">Share cameras: more adapters than one PC's USB can carry, on a second PC.</span></div>
    <div class="card"><div class="card-h"><div><h3>This PC as a feed node</h3>
        <div class="faint">Its adapters receive pilots for a race PC on the network. The race PC picks the pilots and channels, times the laps, records and streams.</div></div><!-- @league-line -->
        <!-- @rx: <div class="faint">Its adapters receive feeds for another PC running Play RX on the network (the main PC), which picks the channels and shows and sends the video.</div></div> -->
        <div class="spacer"></div><input type="checkbox" class="switch" id="nd-on"></div>
      <div class="card-b stack" id="nd-body"></div></div>
    <div class="card" id="nd-race"><div class="card-h"><div><h3>On the race PC</h3><!-- @league-line -->
    <!-- @rx: <div class="card" id="nd-race"><div class="card-h"><div><h3>On the main PC</h3> -->
        <div class="faint">Use a feed node's adapters for a pilot: Slots → the pilot's <b>Video</b> → <b>Network · node name</b>.</div></div></div><!-- @league-line -->
        <!-- @rx: <div class="faint">Use a feed node's adapters for a feed: Feeds → the feed's <b>Video</b> → <b>Network · node name</b>.</div></div></div> -->
      <div class="card-b stack">
        <div class="setting" style="padding:0"><div><div class="setting-t">Feed nodes found on the network</div>
          <div class="setting-d" id="nd-heard">Looking…</div></div></div>
        <div class="setting" style="padding:0"><div><div class="setting-t">Add a feed node by address</div>
          <div class="setting-d">If it isn't found by itself (another subnet, a firewall): its address as the node's Feed node page shows it,
          e.g. <span class="mono">192.168.1.20:8090</span>. Separate several with commas.</div></div>
          <div class="row tight"><input class="input mono" id="nd-manual" style="width:260px" placeholder="192.168.1.20:8090"><button class="btn btn-sm" id="nd-save">Save</button></div></div>
      </div></div>
    <div class="card"><div class="card-h"><h3>How it works</h3></div><div class="card-b"><ul class="hint" style="margin:0;padding-left:18px;line-height:1.6">
      <li>Each USB 3 controller carries only so many adapters. A second PC (a laptop, a mini PC, a Raspberry Pi) with its own adapters adds more.</li><!-- @league-line -->
      <!-- @rx: <li>Each USB 3 controller carries only so many adapters. A second PC (a laptop, a mini PC) with its own adapters adds more.</li> -->
      <li>Connect both PCs by <b>wired Ethernet</b> (gigabit) if you can: each pilot is about 25 Mbit/s of video. Wi-Fi works for one or two pilots but adds delay and drop-outs.</li><!-- @league-line -->
      <!-- @rx: <li>Connect both PCs by <b>wired Ethernet</b> (gigabit) if you can: each feed is about 25 Mbit/s of video. Wi-Fi works for one or two feeds but adds delay and drop-outs.</li> -->
      <li>The node sends each pilot's picture and the gate signal it measures. Lap timing, the gate check, recording, OBS and Trackside all run on the race PC, exactly as for its own adapters.</li><!-- @league-line -->
      <!-- @rx: <li>The node sends each feed's picture. OBS, FPV Trackside and the cameras all run on the main PC, exactly as for its own adapters.</li> -->
      <li>The two PCs' clocks are lined up continuously, so laps timed through a node are as precise as local ones.</li><!-- @league-line -->
      <li>The first time, Windows asks to let the app through the firewall on both PCs: allow it on private networks.</li></ul></div></div>`;
  const on = () => !!S.settings.node_mode;
  function draw() {
    if (!alive) return;
    $('#nd-on', el).checked = on();
    $('#nd-race', el).classList.toggle('hidden', on());
    const st = S.state || {}, body = $('#nd-body', el);
    if (!on()) {
      if (vid) { vid.close(); vid = null; }
      sig = '';
      body.innerHTML = `<p class="hint" style="margin:0">Off: this PC races (or watches) on its own. Switch on to lend its adapters to a race PC:<!-- @league-line -->
        the menu narrows to what a node needs, recording stops (the race PC records), and the race PC finds it on the network.</p>`;  // @league-line
        // @rx: body.innerHTML = '<p class="hint" style="margin:0">Off: this PC shows its own feeds. Switch on to lend its adapters to a main PC: the menu narrows to what a node needs, and the main PC finds it on the network.</p>';
      return;
    }
    const lent = (st.slots || []).filter(s => s.used);
    const s = `${st.lan}|${(st.ips || []).join()}|${st.host}|` + lent.map(x => [x.slot, x.name, x.channel, x.state, x.node_streams, x.node_lent].join(':')).join('|');
    if (s === sig) return;
    sig = s;
    const addr = (st.ips || []).map(ip => `<div class="nd-addr">${esc(ip)}:${st.port}</div>`).join('') || '<div class="faint">No network address (not connected?)</div>';
    body.innerHTML = `
      ${st.lan ? '' : `<div class="card empty" style="text-align:left"><b>Restart the app to finish</b>A race PC can reach this PC only after a restart (other devices on the network were not allowed yet).</div>`}<!-- @league-line -->
      <!-- @rx: ${st.lan ? '' : `<div class="card empty" style="text-align:left"><b>Restart the app to finish</b>The main PC can reach this PC only after a restart (other devices on the network were not allowed yet).</div>`} -->
      <div class="row" style="align-items:flex-start;gap:var(--s6);flex-wrap:wrap">
        <div><div class="faint">Race PCs see it as</div><input class="input" id="nd-name" style="width:220px;font-weight:600" maxlength="40" value="${esc(st.host || '')}" title="Change it, then press Enter"></div><!-- @league-line -->
        <!-- @rx: <div><div class="faint">Main PCs see it as</div><input class="input" id="nd-name" style="width:220px;font-weight:600" maxlength="40" value="${esc(st.host || '')}" title="Change it, then press Enter"></div> -->
        <div><div class="faint">Address (if a race PC doesn't find it by itself)</div>${addr}</div><!-- @league-line -->
        <!-- @rx: <div><div class="faint">Address (if the main PC doesn't find it by itself)</div>${addr}</div> -->
        <div><div class="faint">Adapters</div><b style="font-size:var(--fs-lg)">${(st.adapters || []).length}</b></div></div>
      <div class="o-group" style="margin:0 calc(-1 * var(--s4))">Pilots the race PC is flying on this node's adapters</div><!-- @league-line -->
      <!-- @rx: <div class="o-group" style="margin:0 calc(-1 * var(--s4))">Feeds the main PC takes from this node's adapters</div> -->
      ${lent.length ? `<div class="nd-slots">${lent.map(x => {
        const lab = STATE_LABEL[x.state] || [x.state, ''];
        return `<div class="nd-slot"><canvas data-slot="${x.slot}"></canvas><div class="nd-cap"><b>${esc(x.name)}</b><span class="faint">${esc(x.channel)}</span>
          <span class="pill ${lab[1]}">${esc(lab[0])}</span><div class="spacer"></div>
          ${x.node_streams ? '<span class="pill pill-good plain">Sending</span>' : '<span class="pill plain">Not sent</span>'}</div></div>`;
      }).join('')}</div>` : '<div class="empty" style="padding:var(--s4)"><b>Waiting for a race PC</b>On the race PC: Slots → a pilot\'s Video → Network · ' + esc(st.host || 'this node') + '.</div>'}`;  // @league-line
      // @rx: }).join('')}</div>` : '<div class="empty" style="padding:var(--s4)"><b>Waiting for the main PC</b>On the main PC: Feeds → a feed\'s Video → Network · ' + esc(st.host || 'this node') + '.</div>'}`;
    if (vid) vid.close();
    vid = lent.length ? video(lent.map(x => x.slot), n => $(`canvas[data-slot="${n}"]`, el)) : null;
  }
  el.addEventListener('change', async e => {  // the node's name, as race PCs list it
    if (e.target.id !== 'nd-name') return;
    S.settings = await post('/api/settings', {node_name: e.target.value.trim()});
    toast('Renamed');
    sig = '';
    await pollState();
  });
  $('#nd-on', el).onchange = async e => {
    const want = e.target.checked;
    if (want && !await ask({title: 'Make this PC a feed node?', ok: 'Make it a feed node', text:
      'Its adapters will receive pilots for a race PC on the network. The menu narrows to the node\'s pages, recording on this PC stops, '  // @league-line
      // @rx: 'Its adapters will receive feeds for a main PC on the network. The menu narrows to the node\'s pages, '
      + 'and other devices on the network are allowed to connect (Windows may ask about the firewall).'
      + (S.state?.lan ? '' : '<br><br><b>The app needs a restart</b> afterwards so the race PC can reach it.')})) { e.target.checked = false; return; }  // @league-line
      // @rx: + (S.state?.lan ? '' : '<br><br><b>The app needs a restart</b> afterwards so the main PC can reach it.')})) { e.target.checked = false; return; }
    S.settings = await post('/api/settings', {node_mode: want});
    toast(want ? 'Feed node mode on' : 'Feed node mode off: this PC races on its own again');  // @league-line
    // @rx: toast(want ? 'Feed node mode on' : 'Feed node mode off: this PC shows its own feeds again');
    route();
  };
  // race PC: nodes heard (through /api/captures, the same list the Slots page offers)
  async function heard() {
    if (!alive || on()) return;
    const l = await get('/api/captures').catch(() => []);
    const nodes = l.filter(c => c.net);
    $('#nd-heard', el).innerHTML = nodes.length ? nodes.map(n => `<div><b>${esc(n.name)}</b> <span class="mono faint">${esc(n.id.slice(4))}</span></div>`).join('')
      : 'None yet. Switch on feed node mode on the other PC (and restart it once); it shows up here within a few seconds.';
  }
  $('#nd-manual', el).value = S.settings.nodes || '';
  $('#nd-save', el).onclick = async () => {
    S.settings = await post('/api/settings', {nodes: $('#nd-manual', el).value.trim()});
    toast('Saved');
    heard();
  };
  every(3000, heard, () => alive);
  heard();
  const off = onState(draw);
  draw();
  return {unmount() { alive = false; off(); if (vid) vid.close(); }};
};

// CPU use (Log page): every named thread's processor time from the OS (GET /api/perf, % of ONE core over ~1 s),
// a row per pilot slot (its radio, decoder, recording, ...) and the shared work below.
const PERF_JOBS = [['usb', 'USB'], ['sim signal', 'Sim signal'], ['demod', 'Demod'], ['decode', 'Decode'], ['decode 2', 'Decode 2'],
  ['pictures', 'Pictures'], ['DVR', 'DVR'], ['Trackside', 'Trackside']];
function perfCard(el) {
  const host = $('#perf', el);
  let text = '';
  const pct = v => (v >= 0.05 ? `${v < 10 ? v.toFixed(1) : Math.round(v)}%` : '–');
  const draw = p => {
    if (!p.seconds) { host.innerHTML = '<div class="card-b hint">Measuring…</div>'; return; }
    const slots = new Map(), shared = [];
    for (const t of p.threads) {
      const m = /^(slot \d+|scanner) (.+)$/.exec(t.name);
      if (!m) { shared.push(t); continue; }
      if (!slots.has(m[1])) slots.set(m[1], {jobs: {}, total: 0});
      const s = slots.get(m[1]);
      s.jobs[m[2]] = (s.jobs[m[2]] || 0) + t.cpu;
      s.total += t.cpu;
    }
    // a slot with nothing running (its recorder waiting, no radio) is left out
    const rows = [...slots].filter(([, s]) => s.total >= 0.05 || Object.keys(s.jobs).some(j => j !== 'DVR' && j !== 'Trackside'))
      .sort((a, b) => (a[0] === 'scanner') - (b[0] === 'scanner') || parseInt(a[0].slice(5)) - parseInt(b[0].slice(5)));
    const cols = PERF_JOBS.filter(([k]) => rows.some(([, s]) => k in s.jobs));
    const who = k => {
      if (k === 'scanner') return 'Scanner';
      const n = Number(k.slice(5)), sl = S.state?.slots?.[n - 1];
      return `${n}${sl?.used && sl.name ? ` · ${esc(sl.name)}` : ''}`;
    };
    if (p.other >= 0.05) shared.push({name: 'other (not named: USB library, system)', n: 0, cpu: p.other});
    shared.sort((a, b) => b.cpu - a.cpu);
    const whole = p.total / p.cores;
    $('#perf-sum', el).textContent = `${(p.total / 100).toFixed(2)} cores · ${whole.toFixed(1)}% of this PC (${p.cores} threads)`;
    host.innerHTML = `<div class="card-b flush"><table class="table perf-t">
        <thead><tr><th>Slot</th>${cols.map(([, l]) => `<th class="r">${l}</th>`).join('')}<th class="r">Total</th></tr></thead>
        <tbody>${rows.map(([k, s]) => `<tr><td>${who(k)}</td>${cols.map(([j]) => `<td class="r">${pct(s.jobs[j] || 0)}</td>`).join('')}<td class="r"><b>${pct(s.total)}</b></td></tr>`).join('') ||
          `<tr><td colspan="${cols.length + 2}" class="hint">No radios running</td></tr>`}</tbody></table>
      <table class="table perf-t"><thead><tr><th>Shared</th><th class="r">Threads</th><th class="r">CPU</th></tr></thead>
        <tbody>${shared.filter(t => t.cpu >= 0.05).map(t => `<tr><td>${esc(t.name)}</td><td class="r">${t.n || ''}</td><td class="r">${pct(t.cpu)}</td></tr>`).join('') ||
          '<tr><td colspan="3" class="hint">Nothing else busy</td></tr>'}</tbody></table></div>`;
    text = `Play League ${$('#brand-ver')?.textContent || ''}: ${$('#perf-sum', el).textContent} (% = one core)\n` +
      rows.map(([k, s]) => `${k}: ${Object.entries(s.jobs).filter(([, v]) => v >= 0.05).map(([j, v]) => `${j} ${pct(v)}`).join(', ')} = ${pct(s.total)}`).join('\n') +
      '\n' + shared.filter(t => t.cpu >= 0.05).map(t => `${t.name}${t.n > 1 ? ` (${t.n})` : ''}: ${pct(t.cpu)}`).join('\n');
  };
  $('#perf-copy', el).onclick = () => text && copy(text);
  return draw;
}

// ---------------------------------------------------------------- What's new: every version (web/changelog.js)
const NEWS_KIND = {new: ['New', 'pill-good'], better: ['Better', 'pill-accent'], fixed: ['Fixed', 'pill-warn']};
const newsApp = () => (isRx() ? 'rx' : 'league');
// (a change's text; [name](https://github.com/name) in it: whoever is thanked, a link that opens in the browser)
const newsText = t => esc(t).replace(/\[([^\]]+)\]\((https:\/\/github\.com\/[\w-]+)\)/g, '<a href="$2" target="_blank" rel="noopener">$1</a>');
const newsRows = list => list.map(e => `<section class="news-v"><div class="news-h"><b>${esc(e.v)}</b><span>${
  new Date(e.d + 'T12:00').toLocaleDateString('en-GB', {day: 'numeric', month: 'short', year: 'numeric'})}</span></div>
  <ul>${e.c.map(([k, t]) => `<li><span class="pill plain ${NEWS_KIND[k][1]}">${NEWS_KIND[k][0]}</span><span>${newsText(t)}</span></li>`).join('')}</ul></section>`).join('');
views.news = el => {
  const all = logFor(newsApp()), ver = S.state?.version || '';
  el.innerHTML = `<div class="view-head"><h1>What's new</h1><span class="muted">${ver ? 'You have ' + esc(ver) : ''}</span><div class="spacer"></div>
    <input class="input news-find" id="news-find" type="search" placeholder="Find a change" aria-label="Find a change"></div>
    <div class="card"><div class="card-b news" id="news-list"></div></div>`;
  const show = () => {
    const w = $('#news-find', el).value.trim().toLowerCase();
    const list = !w ? all : all.map(e => (e.v.startsWith(w) ? e : {...e, c: e.c.filter(x => x[1].toLowerCase().includes(w))})).filter(e => e.c.length);
    $('#news-list', el).innerHTML = newsRows(list) || '<div class="faint">Nothing found.</div>';
  };
  $('#news-find', el).oninput = show;
  show();
  return {};
};
// After an update: every version up to this one in a window that scrolls, what is new since the version last seen on
// this computer first, then the earlier updates. It comes back at every start until it
// is closed; closing it is kept by the app (seen_version), so it stays away until the next update.
async function newsNote() {
  let ver = S.state?.version, seen = S.settings?.seen_version;
  for (let i = 0; i < 60 && !(ver && seen); i++) {  // (the engine may still be starting)
    await new Promise(r => setTimeout(r, 1000));
    try { S.settings = await get('/api/settings'); } catch { /* next time */ }
    ver = S.state?.version;
    seen = S.settings?.seen_version;
  }
  if (!ver || !seen) return;
  const all = logFor(newsApp()).filter(e => cmpVer(e.v, ver) <= 0), fresh = all.filter(e => cmpVer(e.v, seen) > 0), old = all.slice(fresh.length);
  if (!fresh.length) return;
  const bg = document.createElement('div');
  bg.className = 'ask-bg';
  bg.innerHTML = `<div class="ask news-note" role="dialog" aria-modal="true" aria-label="What's new"><h3>What's new in ${esc(S.state.product || '')} ${esc(ver)}</h3>
    <div class="news" tabindex="0">${newsRows(fresh)}${old.length ? '<div class="news-old">Earlier updates</div>' + newsRows(old) : ''}</div>
    <div class="row news-foot"><span class="faint">Always here under What's new in the menu</span><div class="spacer"></div><button class="btn btn-primary" data-n="ok">Got it</button></div></div>`;
  const close = async () => {
    bg.remove();
    document.removeEventListener('keydown', key, true);
    try { S.settings = await post('/api/settings', {seen_version: ver}); } catch { /* shown again next time */ }
  };
  const key = e => { if (e.key === 'Escape') { e.stopPropagation(); close(); } };
  bg.addEventListener('click', e => { if (e.target.closest('[data-n]')) close(); });
  document.addEventListener('keydown', key, true);
  document.body.append(bg);
  $('.news', bg).focus();  // (arrow keys and Page Down scroll it)
}

// ---- Guided setup: opens on a new installation's first start (setting setup_done), and again from Settings.
// Short steps, each of which can be skipped: is the adapter all right, a first picture, how it looks, what it is for,
// and in Play League what a race needs. Nothing here is special to setup: it changes the same settings and feeds as
// the pages it points to.
const SU = {made: 0, sys: '', use: new Set(['watch']), wantScan: false};  // made: the feed setup itself added (it may move it)
try { SU.made = Number(sessionStorage.getItem('setup.made')) || 0; } catch { /* private window */ }
const suMade = n => { SU.made = n; try { sessionStorage.setItem('setup.made', n); } catch { /* private window */ } };
const setupDone = async to => {
  try { S.settings = await post('/api/settings', {setup_done: true}); } catch { /* asked again next start */ }
  if (to) location.hash = to;
};
// one setting's row: bound by data-s in views.setup
const suRow = (t, d, ctl) => `<div class="setting"><div><div class="setting-t">${t}</div><div class="setting-d">${d}</div></div>${ctl}</div>`;
const suSwitch = (k, t, d) => suRow(t, d, `<input type="checkbox" class="switch" data-s="${k}" aria-label="${t}">`);
const suUrl = u => `<div class="drv-cmd"><code class="mono">${esc(u)}</code><button class="btn btn-sm" data-copy="${esc(u)}">Copy</button></div>`;

views.setup = (el, arg) => {
  const rx = isRx(), app = esc(S.state?.product || 'Play League'), win = S.state?.platform === 'windows', feed = rx ? 'feed' : 'pilot';
  // the feed the steps show: the one setup added, else the first there is
  const slot = () => usedSlots().find(s => s.slot === SU.made) || usedSlots()[0];
  const goodAdapters = () => (S.state?.adapters || []).filter(a => a.usb3 && !a.driver);
  let offVideo = null, vidKey = 0, alive = true;
  // the live picture (steps 2 and 3)
  const vidHtml = '<div class="su-vid"><canvas></canvas><div class="su-msg"></div></div><div class="su-under"></div>';
  const vidShow = () => {
    const s = slot(), n = s?.slot || 0;
    if (n !== vidKey) {
      offVideo?.close();
      vidKey = n;
      const c = $('.su-vid canvas', el);
      c.getContext('2d').clearRect(0, 0, c.width, c.height);
      offVideo = n ? video([n], () => $('.su-vid canvas', el)) : null;
    }
    const m = {no_signal: 'NO SIGNAL', opening: 'OPENING ADAPTER', reconnecting: 'RECONNECTING', no_adapter: 'NO ADAPTER', error: 'ADAPTER ERROR', paused: 'PAUSED', timing: 'TIMING ONLY', rotorhazard: 'ROTORHAZARD TIMING', usb_wait: 'NO USB PICTURE', usb_error: 'USB VIDEO ERROR'};
    $('.su-msg', el).textContent = S.state?.scan.running ? 'LOOKING FOR QUADS' : !s ? 'NO CHANNEL CHOSEN YET' : m[s.state] || '';
    const u = s ? `<b>${esc(s.channel)} ${Math.round(s.mhz)}</b> ${statePill(s)}${s.state === 'locked' ? `<span class="faint">${s.fps} fps</span>` : ''}` : '';
    const box = $('.su-under', el);
    if (box.innerHTML !== u) box.innerHTML = u;
  };

  const steps = [{
    t: 'Adapter', h: 'Is your adapter ready?',
    ok: () => goodAdapters().length > 0,
    html: () => `<p class="su-lead">${app} receives video with a USB Wi-Fi adapter that has the <b>RTL8812BU</b> chip, such as the TP-Link Archer T4U v3.
        Plug it into a <b>USB 3</b> port (usually blue). Each adapter shows one ${feed}.</p>
      <div class="su-ads" id="su-ads"></div>
      <div class="row"><button class="btn" id="su-rescan">Look again</button></div>
      <div class="drv-help su-drv hidden" id="su-drv"></div>`,
    mount() {
      $('#su-rescan', el).onclick = () => post('/api/adapters/rescan').then(pollState).catch(() => toast('Could not look for adapters'));
      $('#su-drv', el).addEventListener('click', copyClick);
    },
    update() {
      const st = S.state, probs = st.driver_problems || [];
      const item = (cls, head, text) => `<div class="su-ad ${cls}"><i>${cls === 'ok' ? '✓' : '!'}</i><div><b>${head}</b><div>${text}</div></div></div>`;
      const setUp = win ? `Close ${app}, run <b>${app} - Set up adapters</b> from the Start menu, unplug the adapter, plug it back in and start ${app} again.` : '';
      let h = st.adapters.map(a => {
        const who = `${esc(a.label || a.name || 'Adapter')} <span class="faint">port ${esc(a.id)}</span>`;
        if (a.driver) return item('bad', who, 'Windows has put its own Wi-Fi driver on this adapter. The steps below put the receiver driver back.');
        if (!a.usb3) return item('bad', who, `Connected at USB 2, which is too slow for video. Try a blue USB 3 port, plugged straight into the computer.${win ? ' Already in one? Windows may have changed its driver: <a href="#/adapters/driver">how to check</a>.' : ''}`);
        return item('ok', who, `Ready: found and connected at USB 3${win ? ', with the right driver' : ''}.`);
      }).join('');
      if (!st.adapters.length && probs.length) h = item('bad', 'Wrong driver', 'Windows has put its own Wi-Fi driver on your adapter. The steps below put the receiver driver back.');
      else if (!st.adapters.length) h = st.usb_busy ? item('wait', 'Looking for adapters…', 'This takes a few seconds.')
        : item('bad', 'No adapter found', `Plug one in, then press <b>Look again</b>.${win ? ` Already plugged in? It probably has no receiver driver yet. ${setUp}` : ''}`);
      const box = $('#su-ads', el), d = $('#su-drv', el), on = probs.length > 0 || (!st.adapters.length && !d.classList.contains('hidden'));  // (the steps ask to unplug them)
      if (box.dataset.h !== h) box.dataset.h = h, box.innerHTML = h;
      $('#su-rescan', el).disabled = st.usb_busy;
      d.classList.toggle('hidden', !on);
      if (on) showDriverSteps(d, S);
    },
  }, {
    t: 'First picture', h: 'Get your first picture', vid: true,
    ok: () => slot()?.state === 'locked',
    html: () => `<p class="su-lead">Power up a quad a few metres away, then choose its video system and channel. If you don't know the channel, let ${app} look for it.</p>
      <div class="su-form"><div class="field"><span>Video system</span><div class="seg su-seg" id="su-sys"><button data-v="analog">Analog</button><button data-v="hdzero">HDZero</button></div></div>
        <label class="field"><span>Channel</span><select class="select" id="su-ch"></select></label></div>
      <div class="su-scan"><button class="btn" id="su-scan">Find my quad</button><span class="hint" id="su-scanmsg"></span></div>
      <div class="su-found" id="su-found"></div>
      <div class="su-tip" id="su-tip"></div>`,
    mount() {
      const sel = $('#su-ch', el), sys = () => SU.sys || slot()?.system || 'analog';
      const fill = () => {
        const s = slot(), hdz = sys() === 'hdzero';
        for (const b of $$('#su-sys button', el)) b.classList.toggle('on', b.dataset.v === sys());
        // every band, not only those switched on: someone new does not know theirs is off (choosing one switches it on)
        sel.innerHTML = '<option value="">Choose…</option>' + BANDS.filter(b => !hdz || b.value === 'R').map(b => `<optgroup label="${esc(b.label)}">${S.channels.filter(c => c.band === b.value)
          .map(c => `<option value="${esc(c.name)}" data-mhz="${c.mhz}">${esc(c.name)} · ${c.mhz}</option>`).join('')}</optgroup>`).join('');
        sel.value = s && (s.system || 'analog') === sys() ? s.channel : '';
        if (sel.selectedIndex < 0) sel.value = '';
      };
      this.fill = fill;
      this.tune = async (channel, mhz) => {
        const band = S.channels.find(c => c.name === channel)?.band;
        try {
          if (band && !S.settings.bands.includes(band)) S.settings = await post('/api/settings', {bands: [...S.settings.bands, band]});
          let n = slot()?.slot;
          if (!n) { n = (await post('/api/pilots', {name: '', pilot_id: 0, channel, mhz})).slot; suMade(n); }
          await post(`/api/pilots/${n}`, {system: sys(), channel, mhz});
          await pollState();
          fill();
        } catch (err) { toast(err.status === 409 ? 'All 8 slots are in use' : 'Could not tune to it'); }
      };
      for (const b of $$('#su-sys button', el)) b.onclick = () => {
        SU.sys = b.dataset.v;
        const s = slot(), c = s && S.channels.find(x => x.name === s.channel);
        fill();
        if (c && (SU.sys === 'analog' || c.band === 'R')) this.tune(c.name, c.mhz);
      };
      sel.onchange = () => { const c = chosen(sel); sel.blur(); if (c.channel) this.tune(c.channel, c.mhz); };
      // looking needs an adapter nobody uses: with one adapter, the feed setup added steps aside for it
      $('#su-scan', el).onclick = async () => {
        try {
          if (!S.state.scan.spare && SU.made && usedSlots().some(s => s.slot === SU.made)) { await post(`/api/pilots/${SU.made}/remove`); suMade(0); }
          for (let i = 0; i < 20 && !S.state.scan.spare; i++) { await new Promise(r => setTimeout(r, 250)); await pollState(); }
          SU.sys = 'analog';
          fill();
          SU.wantScan = true;
          await post('/api/scan');
          await pollState();
        } catch { toast('Could not start looking'); }
      };
      $('#su-found', el).addEventListener('click', e => {
        const b = e.target.closest('[data-mhz]');
        if (b) { SU.sys = 'analog'; this.tune(b.dataset.ch, Number(b.dataset.mhz)); }
      });
      fill();
      this.sig = '';
    },
    update() {
      const s = slot(), sc = S.state.scan, sig = s ? `${s.slot}/${s.channel}/${s.system}` : '';
      if (sig !== this.sig && document.activeElement !== $('#su-ch', el)) { this.sig = sig; this.fill(); }
      const can = sc.spare || (SU.made && s?.slot === SU.made), b = $('#su-scan', el);
      b.disabled = sc.running || !can;
      b.textContent = sc.running ? `Looking… ${sc.steps ? Math.min(99, Math.round(100 * sc.step / sc.steps)) + '%' : ''}` : 'Find my quad';
      $('#su-scanmsg', el).textContent = sc.running ? 'Checking every channel' : !can ? (goodAdapters().length ? 'Needs an adapter that nothing is using.' : 'Needs a working adapter (step 1).') : 'Analog only: takes a few seconds.';
      const f = SU.wantScan && !sc.running ? (sc.found.length ? '<span class="faint">Found:</span>' + sc.found.map(x => `<button class="btn btn-sm${s && s.channel === x.name ? ' btn-primary' : ''}" data-mhz="${x.mhz}" data-ch="${esc(x.name)}">${esc(x.name || x.mhz.toFixed(0))} · ${x.snr.toFixed(0)} dB</button>`).join('')
        : '<span class="faint">No analog video found. Is the quad powered, with its antenna on, and not in pit mode?</span>') : '';
      const fb = $('#su-found', el);
      if (fb.dataset.h !== f) fb.dataset.h = f, fb.innerHTML = f;
      const tip = !s || sc.running ? '' : s.state === 'locked' ? '<b class="ok-t">That works.</b> You have a picture.'
        : s.state === 'no_signal' ? `<b>No picture yet?</b> Check the quad is on <b>${esc(s.channel)}</b> (${Math.round(s.mhz)} MHz), is not in pit mode, and that Analog or HDZero matches its video system. ${s.system === 'hdzero' ? 'HDZero can take a few seconds to appear.' : ''}`
        : s.state === 'opening' ? 'Starting the adapter: this takes a few seconds.'
        : s.state === 'reconnecting' ? 'Lost the adapter for a moment. Connecting to it again.'
        : s.state === 'no_adapter' ? 'No working adapter is free for this channel. Go back to step 1.'
        : s.state === 'error' ? `The adapter could not start${s.error ? ': ' + esc(s.error) : ''}. Unplug it, plug it back in, then try step 1 again.`
        : s.state === 'timing' ? 'Timing only is on, so there is no picture. Switch it off in Settings → Receivers.' : '';  // @league-line
        // @rx: : '';
      const tb = $('#su-tip', el);
      if (tb.dataset.h !== tip) tb.dataset.h = tip, tb.innerHTML = tip;
    },
  }, {
    t: 'Picture', h: 'Set up the picture', vid: true,
    html: () => {
      // the computer the page runs on is the one decoding only when it is open there
      const slow = ['localhost', '127.0.0.1'].includes(location.hostname) && navigator.hardwareConcurrency <= 4;
      return `<p class="su-lead">These are already set to what suits most people. Switch one and watch the picture${slot()?.state === 'locked' ? '' : ' (once you have one)'}.</p>
      ${suSwitch('diversity', 'Diversity', 'Combines both of the adapter\'s antennas into one stronger picture. Leave it on if two antennas are fitted.<div class="su-ab" id="su-ab"></div>')}
      ${suSwitch('sharp_osd', 'Sharp OSD', 'Crisper on-screen text on analog video. Switch it off if text looks odd while flying.')}
      ${suSwitch('two_core', 'Slower computer', `Shares the work over more processor cores, for an Intel N100, a Celeron or an older laptop. ${slow ? '<b class="ok-t">Suggested for this computer.</b>' : 'Most computers don\'t need it.'}`)}`;
    },
    update() {
      const s = slot(), h = s && s.system !== 'hdzero' && s.state === 'locked' ? 'Antenna B now: ' + abInfo(s) : '';
      const b = $('#su-ab', el);
      if (b.dataset.h !== h) b.dataset.h = h, b.innerHTML = h;
    },
  }, {
    t: 'Use', h: 'What will you use it for?',
    html: () => {
      const c = (k, t, d) => `<button class="su-use" data-use="${k}" aria-pressed="false"><b>${t}</b><span>${d}</span></button>`;
      return `<p class="su-lead">Choose as many as you like. You'll only see what each one needs.</p>
      <div class="su-uses">${c('watch', 'Watching', 'Feeds on this screen')}${c('obs', 'OBS', 'Streaming or recording with OBS')}${c('ts', 'FPV Trackside', 'Send the feeds to Trackside')}
        ${rx ? '' : c('race', 'Racing', 'Lap timing, heats and events')}<!-- @league-line -->
      </div><div id="su-panels"></div>`;
    },
    mount() {
      $('.su-uses', el).onclick = e => {
        const b = e.target.closest('[data-use]');
        if (!b) return;
        SU.use[SU.use.has(b.dataset.use) ? 'delete' : 'add'](b.dataset.use);
        this.show();
      };
      $('#su-panels', el).addEventListener('click', copyClick);
      this.show = () => {
        for (const b of $$('[data-use]', el)) { const on = SU.use.has(b.dataset.use); b.classList.toggle('on', on); b.setAttribute('aria-pressed', on); }
        const s = slot(), n = s?.slot || 1, ts = S.state.trackside;
        const box = (t, h) => `<div class="su-panel"><h3>${t}</h3>${h}</div>`;
        let h = '';
        if (SU.use.has('watch')) h += box('Watching', `<ul>
          <li>The <b>Live</b> page shows every feed. Click one to see it alone, and press F11 for full screen.</li>
          <li><b>+ Watch a channel</b> there adds another feed, one per adapter.</li>
          ${S.state.lowlat?.supported ? '<li><b>Low latency</b> opens one feed in its own window with the least delay, for flying.</li>' : ''}
          <li><b>Record</b> saves the feeds as video files. The folder and quality are in Settings → Recording.</li></ul>`);
        if (SU.use.has('obs')) h += box('OBS', `<p>In OBS: Sources → + → <b>Browser</b>. Paste this address, with width 1280 and height 960:</p>
          ${suUrl(s?.url || `http://localhost:${S.state.port}/pilot/${n}`)}
          <p>The <b>OBS</b> page has the address of every other feed and source.</p>`);
        if (SU.use.has('ts')) h += box('FPV Trackside', ts && !ts.supported ? '<p>Not available on this computer yet.</p>'
          : suSwitch('ts_on', 'Send the feeds to FPV Trackside', `Then in Trackside: <b>Video Setup → Add → RTMP Server</b>, once per ${feed}, keeping the port it suggests. Is Trackside on another computer? Put its address in Settings → OBS.`));
        if (SU.use.has('race')) h += box('Racing', `<ul><li>Laps are timed from the video signal, so no transponders are needed. A lap counts when the quad passes closest to the antennas, so place them at the start gate.</li><li>The next step sets up recordings, your first pilot and the gate check.</li><li>Using a RotorHazard timer? Connect it in Settings → RotorHazard.</li></ul>`);  // @league-line
        $('#su-panels', el).innerHTML = h;
        bind($('#su-panels', el));
      };
      this.show();
    },
    // @league-begin
  }, {
    t: 'Race day', h: 'Get ready to race',
    html: () => `<p class="su-lead">Three things worth doing before the first race. Any of them can wait.</p>
      ${suSwitch('dvr_on', 'Record every pilot', `So a race can be replayed and its laps checked afterwards. Saved in <span class="mono su-dir">${esc(S.settings.dvr_dir_now || '')}</span>`)}
      ${suRow('Recording quality', 'Higher keeps more detail, in bigger files.', `<select class="select" data-s="dvr_quality" aria-label="Recording quality"><option value="small">Small files · 2 Mbit/s</option><option value="standard">Standard · 4 Mbit/s</option><option value="high">High · 8 Mbit/s</option><option value="max">Maximum · 15 Mbit/s</option>${S.settings.dvr_quality === 'custom' ? '<option value="custom">Custom</option>' : ''}</select>`)}
      ${suRow('Your pilots', '<span id="su-plist">Pilots keep their results and best laps across events.</span>', `<form class="row su-padd" id="su-padd"><input class="input" name="name" placeholder="Pilot name" maxlength="40" aria-label="Pilot name"><button class="btn">Add</button></form>`)}
      ${suRow('First gate check', '<span id="su-gate"></span>', '<div class="row"><button class="btn" id="su-gatego">Finish and check</button></div>')}`,
    mount() {
      let list = [];
      const show = async () => {
        list = await get('/api/db/pilots').catch(() => []);
        if (alive && list.length) $('#su-plist', el).textContent = `${list.length} so far: ${list.slice(0, 6).map(p => p.name).join(', ')}${list.length > 6 ? '…' : ''}`;
      };
      $('#su-padd', el).onsubmit = async e => {
        e.preventDefault();
        const f = e.target, name = f.name.value.trim();
        if (!name) return f.name.focus();
        try {
          const {id} = await post('/api/db/pilots', {name});
          // the first one flies on the feed setup added, so the gate check has their name
          const s = slot(), put = s && s.slot === SU.made && !s.pilot_id;
          if (put) await post(`/api/pilots/${s.slot}`, {pilot_id: id});
          toast(put ? `${name} added, on ${s.channel}` : `${name} added`);
          f.name.value = '';
          f.name.focus();
          await pollState();
          show();
        } catch { toast('Could not add the pilot'); }
      };
      $('#su-gatego', el).onclick = async () => {
        await setupDone();
        try { await post('/api/flow/start'); location.hash = '#/race'; await pollState(); } catch { toast('Could not start the gate check'); }
      };
      show();
    },
    update() {
      const can = usedSlots().length && S.settings.guided && !S.race?.running && (S.flow?.phase || 'idle') === 'idle';
      $('#su-gatego', el).disabled = !can;
      const t = !usedSlots().length ? 'Needs a pilot on a channel first (step 2).' : !S.settings.guided ? 'Guided race start is off: switch it on in Settings → Race.'
        : can ? 'Opens a race start: check the picture, then fly through the start gate so the app can check its timing. Cancel at the top stops it before the race.' : 'A race is already on.';
      if ($('#su-gate', el).textContent !== t) $('#su-gate', el).textContent = t;
    },
    // @league-end
  }];
  if (rx && steps.length > 4) steps.length = 4;  // @league-line
  const n = Math.min(steps.length, Math.max(1, Number(arg) || 1)), step = steps[n - 1], last = n === steps.length;

  // the same switches as in Settings
  function bind(root) {
    for (const c of $$('[data-s]', root)) {
      const k = c.dataset.s, set = () => { if (c.type === 'checkbox') c.checked = !!S.settings[k]; else c.value = S.settings[k]; };
      set();
      c.addEventListener('change', async () => {
        try { S.settings = await post('/api/settings', {[k]: c.type === 'checkbox' ? c.checked : c.value}); } catch { toast('Could not change it'); }
        set();
      });
    }
  }

  el.innerHTML = `<div class="su"><div class="view-head"><h1>Set up ${app}</h1><div class="spacer"></div><button class="btn btn-ghost" id="su-close">Close setup</button></div>
    <nav class="steps su-steps" aria-label="Setup steps">${steps.map((x, i) => `<a class="step ${i + 1 === n ? 'now' : i + 1 < n ? 'done' : ''}" href="#/setup/${i + 1}"${i + 1 === n ? ' aria-current="step"' : ''}><i>${i + 1}</i>${x.t}</a>`).join('')}</nav>
    <div class="card"><div class="card-b"><h2>${step.h}</h2>
      ${step.vid ? `<div class="su-two"><div>${step.html()}</div><div>${vidHtml}</div></div>` : step.html()}</div>
      <div class="su-foot"><button class="btn" id="su-back"${n === 1 ? ' disabled' : ''}>Back</button><div class="spacer"></div><button class="btn btn-primary" id="su-next"></button></div></div>
    <p class="hint">You can open this again from Settings at any time.</p></div>`;
  bind(el);
  step.mount?.();
  const home = rx ? '#/live' : '#/dash';
  $('#su-close', el).onclick = () => { toast('Open it again from Settings'); setupDone(home); };
  $('#su-back', el).onclick = () => { location.hash = `#/setup/${n - 1}`; };
  $('#su-next', el).onclick = () => { if (last) setupDone(home); else location.hash = `#/setup/${n + 1}`; };
  const update = () => {
    if (!S.state) return;
    if (step.vid) vidShow();
    step.update?.();
    const good = !step.ok || step.ok(), b = $('#su-next', el), t = last ? 'Finish' : good ? 'Next' : 'Skip this step';
    if (b.textContent !== t) b.textContent = t;
    b.classList.toggle('btn-primary', good);
  };
  const off = onState(update);
  update();
  return {unmount() { alive = false; off(); offVideo?.close(); }};
};

views.log = el => {
  el.innerHTML = `<div class="view-head"><h1>Log</h1></div>
    <div class="card"><div class="card-h"><h3>CPU use</h3><span class="hint">% of one core, from the system's own count, every 2 s</span><div class="spacer"></div>
      <span class="mono muted" id="perf-sum"></span><button class="btn btn-sm" id="perf-copy">Copy</button></div><div id="perf"></div></div>
    <div class="card"><div class="log" id="log"></div></div>`;
  const box = $('#log', el);
  let seq = 0, alive = true;
  const perf = perfCard(el);
  const stopPerf = every(2000, async () => perf(await get('/api/perf')), () => alive);
  const stop = every(500, async () => {
    const j = await get('/api/log?since=' + seq);
    if (!j.lines.length) return;
    seq = j.seq;
    const atEnd = box.scrollTop + box.clientHeight >= box.scrollHeight - 20;
    box.insertAdjacentHTML('beforeend', j.lines.map(l => `<div class="${esc(l[0])}">${esc(l)}</div>`).join(''));
    while (box.childElementCount > 1000) box.firstElementChild.remove();
    if (atEnd) box.scrollTop = box.scrollHeight;
  }, () => alive);
  return {unmount() { alive = false; stop(); stopPerf(); }};
};

// ---------------------------------------------------------------- start
(async function start() {
  try { S.channels = await get('/api/channels'); } catch { S.channels = [{name: 'R1', band: 'R', mhz: 5658}]; }
  try { S.settings = await get('/api/settings'); } catch { /* defaults */ }
  // @league-begin
  // portable mode: a phone gets the field page (big buttons, its own voice); ?full=1 keeps the full app
  const phone = matchMedia('(max-width: 700px) and (pointer: coarse)').matches;
  if (S.settings.portable && phone && !isAppWindow() && !new URLSearchParams(location.search).has('full')) return location.replace('/field');
  // @league-end
  try { S.state = await get('/api/state'); } catch { /* the engine may still be starting */ }
  applyEdition();  // before the first full poll: Play RX must not ask for the race start
  await pollState().catch(() => {});
  if (S.settings.setup_done === false && !location.hash) location.replace('#/setup');  // a new installation: the guided setup, until it is finished or closed
  route();
  every(400, pollState);
  newsNote();
  if (S.settings.obs_on && isAppWindow()) obsConnect();  // @league-line
  // live events: a pass, a phase change or a league edit refreshes at once (the poll is the fallback)
  let soon = 0;
  renderObsSwitch();
  events(e => {
    if (e.type === 'obs') { S.settings.obs_sources = e.on; renderObsSwitch(); return; }  // (switched from another device)
    if (e.type === 'league' || e.type === 'heat') for (const fn of leagueListeners) fn(e);
    if (!soon) soon = setTimeout(() => { soon = 0; pollState().catch(() => {}); }, 30);
  });
})();

// Settings -> Receivers -> USB check: start a 20 s watch of every open adapter's stream, show it filling in, then a
// report line to copy (GET/POST /api/usb_check).
function usbCheck(el) {
  const out = $('#usbcheck-out', el), go = $('#usbcheck-go', el), cp = $('#usbcheck-copy', el);
  if (!out || !go) return;
  let report = '', stop = null;
  const show = r => {
    report = r.report || '';
    cp.hidden = !report || r.running;
    go.disabled = !!r.running;
    go.textContent = r.running ? `Checking… ${Math.ceil(r.left)} s` : r.ran ? 'Run again' : 'Run check';
    if (!r.ran) { out.innerHTML = ''; return; }
    const pc = [r.cpu, r.power && (r.power === 'battery' ? '<b class="warn-t">on battery</b>' : 'on mains'),
      r.plan && `plan ${esc(r.plan)}`, r.mode && (r.mode === 'best power efficiency' ? `<b class="warn-t">mode ${esc(r.mode)}</b>` : `mode ${esc(r.mode)}`)]
      .filter(Boolean).map(s => s === r.cpu ? esc(s) : s).join(' · ');
    const rows = (r.adapters || []).map(a => {
      const who = esc(a.label || a.name || 'Adapter') + ` <span class="faint">${esc(a.id)} · ${isRx() ? "feed" : "pilot"} ${a.slot} · USB ${a.usb3 ? 3 : 2}</span>`;
      let res;
      if (a.gone) res = '<span class="faint">released during the check</span>';
      else if (a.pct < 0) res = `<span class="faint">${a.gapped ? 'timing only (gapped): no sample count' : 'not streaming'}</span>`;
      else {
        const good = a.pct >= 99.5 && a.restarts === 0;
        res = `<b class="${good ? 'ok-t' : 'warn-t'}">${a.pct.toFixed(1)}%</b> of samples · ${a.restarts} restarts · ${a.drops} banks dropped · ${a.unwedged} lockups freed`;
      }
      const ctl = a.controller ? `<div class="faint">${esc(a.controller)}</div>` : '';
      const warn = !a.usb3 ? '<div class="warn-t">USB 2 link: too slow for video. Use a blue USB 3 port, a USB 3 cable or a powered USB 3 hub.</div>' : '';
      return `<div>${who}<div>${res}</div>${ctl}${warn}</div>`;
    }).join('') || '<div class="faint">No adapter was open when the check started. Give each adapter a channel first, then run it again.</div>';
    out.innerHTML = (pc ? `<div class="faint">${pc}</div>` : '') + rows;
  };
  const poll = () => get('/api/usb_check').then(r => {
    show(r);
    if (!r.running && stop) { stop(); stop = null; }
    return r;
  });
  const watch = () => { if (!stop) stop = every(1000, poll, () => el.isConnected); };
  go.onclick = () => post('/api/usb_check', {seconds: 20}).then(r => { show(r); watch(); });
  cp.onclick = async () => {
    try { await navigator.clipboard.writeText(report); toast('USB check report copied'); } catch { prompt('Copy this:', report); }
  };
  poll().then(r => { if (r.running) watch(); }).catch(() => {});
}
