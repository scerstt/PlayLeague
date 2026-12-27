#!/usr/bin/env node
// Checks web/changelog.js (the app's What's new) against VERSION and GitHub: the version being built has its entry, on
// top; every other entry is a version that is on GitHub (the versions in between are folded into the top one); and the
// list is well formed. Run by stage-win.sh and export-rx.js, so a version cannot go out without saying what changed.
'use strict';
const fs = require('fs');
const path = require('path');
const ROOT = path.resolve(__dirname, '..');
const text = fs.readFileSync(path.join(ROOT, 'web/changelog.js'), 'utf8');
const version = fs.readFileSync(path.join(ROOT, 'VERSION'), 'utf8').trim();
const {LOG, SHIPPED, cmpVer} = new Function(text.replace(/^export const /gm, 'const ') + '\nreturn {LOG, SHIPPED, cmpVer};')();
const bad = [];
if (!LOG[0] || LOG[0].v !== version) bad.push(`version ${version} has no entry at the top (the newest is ${LOG[0] && LOG[0].v})`);
const shipped = new Set([...SHIPPED.league, ...SHIPPED.rx]);
for (const [app, l] of Object.entries(SHIPPED)) l.forEach((v, i) => { if (i && cmpVer(l[i - 1], v) >= 0) bad.push(`SHIPPED.${app}: ${v} is out of order`); });
// the newest version on GitHub, as of the last push or fetch
let pushed = '';
try { pushed = require('child_process').execSync('git show origin/main:VERSION', {cwd: ROOT, stdio: ['ignore', 'pipe', 'ignore']}).toString().trim(); } catch { /* no git here */ }
if (pushed && pushed !== version && !shipped.has(pushed)) bad.push(`${pushed} is on GitHub: add it to SHIPPED, and start a new top entry for ${version}`);
LOG.forEach((e, i) => {
  if (i && !shipped.has(e.v)) bad.push(`${e.v} is not on GitHub (not in SHIPPED): move its changes into the top entry, ${version}`);
  if (i && cmpVer(LOG[i - 1].v, e.v) <= 0) bad.push(`${e.v} is out of order`);
  if (!/^\d{4}-\d\d-\d\d$/.test(e.d)) bad.push(`${e.v}: date ${e.d}`);
  if (!e.c.length) bad.push(`${e.v} says nothing`);
  for (const [k, t, app] of e.c) {
    if (/https?:|\]\(/.test(String(t).replace(/\[[^\]]+\]\(https:\/\/github\.com\/[\w-]+\)/g, ''))) bad.push(`${e.v}: a link that is not [name](https://github.com/name): ${t}`);
    if (!['new', 'better', 'fixed'].includes(k) || !t || ![undefined, 'league', 'rx'].includes(app)) bad.push(`${e.v}: ${JSON.stringify([k, t, app])}`);
  }
});
text.split('\n').forEach((l, i) => {
  if (!/^\s*\['/.test(l)) return;
  const marked = l.includes('@league-line');  // an 'rx' line may be marked too: a change only our own Play RX builds saw
  if (/'league'\],/.test(l) ? !marked : marked && !/'rx'\],/.test(l)) bad.push(`line ${i + 1}: 'league' and its marker go together`);
});
if (bad.length) {
  console.error('web/changelog.js:\n  ' + bad.join('\n  '));
  process.exit(1);
}
