// Checks that the prebuilt on-chip programs (mac/prebuilt-fw: used by Mac, Linux and every public Play RX build) are
// what wifi-sdr's patched src/fw/*.S assemble to. Up to 0.9.3.64 stream8822b.bin was older than its source: it never
// said when each part of a bank was taken, and the receiver stopped after 7 minutes (PlayRX issue 12).
// Run by stage-win.sh and export-rx.js. `--write` puts the freshly assembled ones in place.
const fs = require('fs'), os = require('os'), path = require('path'), {execFileSync} = require('child_process');
const ROOT = path.join(__dirname, '..'), PRE = path.join(ROOT, 'mac/prebuilt-fw');
const WSDR = path.join(ROOT, 'third_party/kepyur/third_party/wifi-sdr'), SRC = path.join(WSDR, 'src/fw');
const TOOLS = process.env.MIPSEL_PREFIX || (process.platform === 'win32' ? 'C:/msys64/opt/mipsel/bin/' : '') + 'mipsel-linux-gnu-';
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'fw-')), bad = [];
const run = (tool, ...args) => execFileSync(TOOLS + tool, args, {stdio: ['ignore', 'ignore', 'inherit']});
try {
  // name -> load address, as wifi-sdr's CMakeLists.txt has them
  const list = [...fs.readFileSync(path.join(WSDR, 'CMakeLists.txt'), 'utf8').matchAll(/foreach\(fw ([^)]+)\)\s*wsdr_add_fw\(\$\{fw\} (0x\w+)\)/g)]
    .flatMap(m => m[1].trim().split(/\s+/).map(n => [n, m[2]]));
  if (!list.length) throw new Error('no programs found in wifi-sdr\'s CMakeLists.txt');
  for (const [n, addr] of list) {
    const f = e => path.join(tmp, n + e), pre = path.join(PRE, n + '.bin');
    run('as', '-EL', '-march=mips32r2', '-mips16', '-mmips16e2', path.join(SRC, n + '.S'), '-o', f('.o'));
    run('ld', '-EL', '-Ttext=' + addr, '-e', '_start', '-o', f('.elf'), f('.o'));
    run('objcopy', '-O', 'binary', '-j', '.text', f('.elf'), f('.bin'));
    const now = fs.readFileSync(f('.bin'));
    if (fs.existsSync(pre) && now.equals(fs.readFileSync(pre))) continue;
    if (process.argv.includes('--write')) { fs.writeFileSync(pre, now); console.log(`${n}.bin updated (${now.length} bytes)`); }
    else bad.push(`${n}.bin is not what its source assembles to`);
  }
} catch (e) {
  bad.push(`could not check: ${e.message.split('\n')[0]}`);
} finally {
  fs.rmSync(tmp, {recursive: true, force: true});
}
if (bad.length) {
  console.error('mac/prebuilt-fw:\n  ' + bad.join('\n  ') + '\n  (node scripts/check-fw.js --write puts the current ones in place)');
  process.exit(1);
}
