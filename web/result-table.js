// The race result, lap by lap, for the OBS sources (Race day overlay, all pilots): holeshot (start to the gate),
// every lap's time, best lap, best 3 consecutive, the result time and the gap to the winner. Green: who led the
// race at the end of that lap (the holeshot: first through the gate). Purple: the race's fastest lap. Best 3
// races: the laps that made each pilot's best 3 outlined. Styles: result-table.css (class .rt on the card).
import {esc, secs} from './arx.js';

const MAXL = 12;  // a long race: its last 12 laps, so the table still fits 1920 wide

// r: /api/race (or a saved race shaped like it: savedRace). Returns the card's inner HTML (put it in an element
// with class "rt"). o.app: inside the app (class "rt rt-app"): sizes in pixels, no title block.
export function resultTable(r, o = {}) {
  const rows = r.pilots.filter(p => p.in).sort((a, b) => a.position - b.position);
  const passes = p => (p.passes || []).filter(q => q.counted && !q.removed).map(q => q.t);
  const laps = p => p.lap_times || [];
  const n = Math.max(1, ...rows.map(p => laps(p).length));
  // the leader at the end of each lap: the first to complete it (index 0: the holeshot)
  const leadAt = [];
  for (let k = 0; k <= n; k++) {
    let best = null;
    for (const p of rows) { const t = passes(p)[k]; if (p.status === 'ok' && t != null && (!best || t < best.t)) best = {slot: p.slot, t}; }
    leadAt.push(best?.slot);
  }
  const fastest = Math.min(...rows.flatMap(p => (p.status === 'ok' ? laps(p) : [])).filter(x => x > 0));
  const best3At = p => {  // the first lap of the pilot's best 3 consecutive
    const l = laps(p);
    let at = -1, sum = Infinity;
    for (let i = 0; i + 3 <= l.length; i++) { const s = l[i] + l[i + 1] + l[i + 2]; if (s < sum - 1e-9) { sum = s; at = i; } }
    return at;
  };
  const resTime = p => (r.mode === 'best3' ? p.best3_s : (r.mode === 'practice' || r.mode === 'unlimited') ? p.best_s : p.finished ? p.finish_s + (p.penalty_s || 0) : p.total_s);
  const resLabel = r.mode === 'best3' ? 'Best 3' : (r.mode === 'practice' || r.mode === 'unlimited') ? 'Best' : 'Time';
  const win = rows.find(p => p.status === 'ok');
  const gap = p => {
    if (!win || p === win || p.status !== 'ok') return '';
    if (r.mode === 'best3' || (r.mode === 'practice' || r.mode === 'unlimited')) return resTime(p) > 0 && resTime(win) > 0 ? `+${(resTime(p) - resTime(win)).toFixed(2)}` : '';
    if (p.laps < win.laps) { const d = win.laps - p.laps; return `+${d} lap${d > 1 ? 's' : ''}`; }
    return resTime(p) > 0 ? `+${(resTime(p) - resTime(win)).toFixed(2)}` : '';
  };
  const showB3 = r.mode !== 'best3' && rows.some(p => p.best3_s > 0);  // best 3 races: it is the result column already
  const from = Math.max(0, n - MAXL), shown = n - from;
  const fs = shown > 10 ? .72 : shown > 6 ? .86 : 1;  // many laps: smaller
  const w = v => (o.app ? `minmax(${Math.round(v * 8)}px, auto)` : `minmax(${(v * fs).toFixed(2)}vw, auto)`);
  const cols = `${o.app ? '30px' : '5.2vh'} ${w(14)} repeat(${shown + 1}, ${w(6.2)}) repeat(${showB3 ? 4 : 3}, ${w(7)})`;
  const tm = s => (s >= 60 ? `${Math.floor(s / 60)}:${(s % 60).toFixed(2).padStart(5, '0')}` : secs(s));  // 263.2 -> 4:23.20
  const cell = (v, cls = '') => `<span class="c ${cls}">${v}</span>`;
  const head = [cell('', 'cp'), cell('Pilot', 'nm'), cell('Gate', 'hs'), ...Array.from({length: shown}, (_, i) => cell(`L${from + i + 1}`)), cell('Best'),
    ...(showB3 ? [cell('Best 3')] : []), cell(resLabel, 'res'), cell('Gap')];
  const body = rows.map(p => {
    const ok = p.status === 'ok', l = laps(p), b3 = r.mode === 'best3' ? best3At(p) : -1;
    const lapCells = Array.from({length: shown}, (_, j) => {
      const i = from + j, t = l[i];
      if (t == null) return cell('–', 'dim');
      const cls = [ok && leadAt[i + 1] === p.slot ? 'lead' : '', ok && Math.abs(t - fastest) < 0.005 ? 'fast' : '', b3 >= 0 && i >= b3 && i < b3 + 3 ? 'b3' : ''].join(' ');
      return cell(t.toFixed(2), cls);
    });
    return `<div class="tr p${ok ? p.position : 0}${ok ? '' : ' out'}">${cell(`<span class="badge">${ok ? p.position : esc(p.status.toUpperCase())}</span>`, 'cp')}
      ${cell(`${esc(p.name)}${p.penalty_s ? `<small class="pen">+${p.penalty_s}s penalty</small>` : ''}`, 'nm')}
      ${cell(p.holeshot_s > 0 ? p.holeshot_s.toFixed(2) : '–', 'hs' + (ok && leadAt[0] === p.slot ? ' lead' : ''))}
      ${lapCells.join('')}${cell(secs(p.best_s), ok && p.best_s > 0 && Math.abs(p.best_s - fastest) < 0.005 ? 'fast' : '')}
      ${showB3 ? cell(tm(p.best3_s)) : ''}${cell(tm(resTime(p)), 'res')}${cell(gap(p), 'gap')}</div>`;
  }).join('');
  return `${o.app ? '' : `<div class="rt-h"><div class="rt-k">Result${r.phase === 'review' ? '<span class="prov">provisional</span>' : ''}</div>
      <div class="rt-t">${esc(r.heat || 'Race')}</div>${r.event ? `<div class="rt-s">${esc(r.event)}</div>` : ''}</div>`}
    <div class="tbl" style="--cols:${cols};--fs:${fs}"><div class="tr th">${head.join('')}</div>${body}</div>
    <div class="key"><span><i class="k-lead"></i>Leading after that lap</span><span><i class="k-fast"></i>Fastest lap</span>
      ${r.mode === 'best3' ? '<span><i class="k-b3"></i>Best 3 consecutive</span>' : ''}<span class="faint">Gate: start to the first gate pass${from ? ` · laps ${from + 1}–${n} of ${n}` : ''}</span></div>`;
}

// A saved race (/api/races/N) shaped like /api/race for resultTable: the counted passes give the gate time, every
// lap and who led each one (the laps the result counted; a lap after the horn in a timed race is not one).
export function savedRace(d) {
  const ps = d.passes || [];
  const pilots = (d.results || []).map(x => {
    const t = ps.filter(q => q.slot === x.slot && !q.removed).map(q => q.t).sort((a, b) => a - b);
    const lap_times = t.slice(1).map((v, i) => +(v - t[i]).toFixed(3)).slice(0, Math.max(0, x.laps));
    return {slot: x.slot, in: true, name: x.name, channel: x.channel, position: x.position, status: x.status, laps: x.laps,
      holeshot_s: x.holeshot_s, best_s: x.best_s, best3_s: x.best3_s, total_s: x.total_s, finished: !!x.finished, finish_s: x.total_s,
      penalty_s: x.penalty_s || 0, lap_times, passes: t.slice(0, lap_times.length + 1).map(v => ({t: v, counted: true, removed: false}))};
  });
  return {mode: d.race.mode, laps_target: d.race.laps, time_s: d.race.time_s, phase: 'confirmed', heat: d.race.bracket_label, event: d.race.event, pilots};
}
