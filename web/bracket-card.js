// The event's mains bracket as a tournament tree, for OBS: the Bracket overlay and the Race day sources
// (between bracket heats). bracketHtml(E) takes /api/events/N; fitBracket(host) scales the tree into its box.
import {esc, bracketTree, bracketLines, bracketCaption} from '/ui/arx.js';
const ord = n => n + (['th', 'st', 'nd', 'rd'][n % 100 > 10 && n % 100 < 14 ? 0 : Math.min(n % 10, 4) % 4] || 'th');

export const bracketHeats = E => (E?.heats || []).filter(h => h.heat.places);

// the tree's HTML ('' when the event has no bracket); `live` outlines that heat (default: the loaded one)
export function bracketHtml(E, live = E?.loaded_heat) {
  const bh = bracketHeats(E);
  if (!bh.length) return '';
  const byNumber = Object.fromEntries(bh.map(h => [h.heat.number, h]));
  // places that go on in the same bracket (or to the final): those pilots are marked as winners
  const side = h => (h.heat.final ? 'final' : /^lower/i.test(h.heat.bracket_label) ? 'lower' : 'upper');
  const byId = Object.fromEntries(bh.map(h => [h.heat.id, h])), adv = new Set();
  for (const h of bh) for (const s of h.sources) {
    const f = byId[s.from_heat];
    if (f && (side(f) === side(h) || side(h) === 'final')) adv.add(`${s.from_heat}:${s.from_pos}`);
  }
  return bracketTree(bh, h => {
    const done = h.heat.status === 'done', places = h.heat.places.split(',').map(Number);
    const bye = done && h.heat.walkover && !h.races;
    const pos = Object.fromEntries(h.result.map(x => [x.pilot_id, x.position]));
    const wins = Object.fromEntries(h.wins.map(w => [w.pilot_id, w.wins]));
    let rows = h.pilots.length ? h.pilots.map(p => {
        const P = pos[p.pilot_id], out = done && P && places[P - 1], win = done && P && (adv.has(`${h.heat.id}:${P}`) || places[P - 1] === 1);
        return `<div class="bk-row${out ? ' out' : ''}${win ? ' win' : ''}" data-pilot="${p.pilot_id}">
          <span>${esc(p.name)}${h.heat.ace && wins[p.pilot_id] ? ` <span class="bk-ace">${'★'.repeat(wins[p.pilot_id])}</span>` : ''}</span>
          <span class="bk-pos">${out ? ord(places[P - 1]) : ''}</span></div>`;
      }).join('')
      : h.sources.map(x => `<div class="bk-row tbd" data-pilot=""><span>${x.hand > 0 ? esc(x.hand_name) : x.seed ? `Seed ${x.seed}` : `${esc(byNumber[x.from_number]?.heat.bracket_label || '')} · ${ord(x.from_pos)}`}</span><span></span></div>`).join('');
    for (let i = h.pilots.length; h.pilots.length && i < h.sources.length; i++) rows += `<div class="bk-row tbd" data-pilot="0"><span>${bye ? 'bye' : ''}</span><span></span></div>`;
    return `<div class="bk-heat${h.heat.id === live ? ' live' : ''}${bye ? ' bye' : ''}" data-heat="${h.heat.id}"><div class="bk-title"><b>${esc(bracketCaption(h))}</b>${h.heat.ace ? '<span>chase the ace</span>' : ''}</div><div class="bt-box">${rows}</div></div>`;
  });
}

// lines measured unscaled, then the whole tree (lines too) scaled to fit `host`
export function fitBracket(host, E, max = 1.6) {
  const bt = host.querySelector('.bt');
  if (!bt) return;
  bt.style.transform = 'none';
  bracketLines(host, bracketHeats(E));
  const s = 0.94 * Math.min(max, host.clientWidth / bt.offsetWidth, host.clientHeight / bt.offsetHeight);
  bt.style.transform = `scale(${s})`;
}
