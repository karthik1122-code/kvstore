import { Disk, Process, Killed, records, crashRound } from '/disk.js';
import { reveal, animate, inView, still } from '/reveal.js';
const $ = id => document.getElementById(id), el = (t, c = '', x = '') => { const n = document.createElement(t); if (c) n.className = c; if (x !== '') n.textContent = x; return n; };
const nap = ms => new Promise(r => setTimeout(r, still ? Math.min(ms, 60) : ms)), num = n => n.toLocaleString('en-US'), SEG = { segmentBytes: 262 };
reveal();
const engine = WebAssembly.compileStreaming ? WebAssembly.compileStreaming(fetch('/kvstore.wasm')).catch(async () => WebAssembly.compile(await (await fetch('/kvstore.wasm')).arrayBuffer())) : fetch('/kvstore.wasm').then(r => r.arrayBuffer()).then(b => WebAssembly.compile(b));

/* ---------- the live store ---------- */
(async () => {
  const say = (bold, text = '') => { $('log').replaceChildren(el('b', '', bold), ` ${text}`); };
  let module, stage = null, paint = () => '#ffffff'; const [m, s] = await Promise.allSettled([engine, import('/scene.js').then(async x => { paint = x.paint; await document.fonts?.load('600 40px "Inter Tight"').catch(() => {}); return x.floor($('floor'), { still }); })]);
  if (m.status === 'rejected') { say('The engine did not load.', 'Reload the page to try again.'); return; } module = m.value; stage = s.value || { show: async () => {}, dieNow: async () => {}, scan: async (rows, each) => rows.forEach(r => r.items.forEach(each)) };
  const disk = new Disk(); let proc = await Process.start(module, disk, SEG), busy = false, mine = false; const known = new Map();

  /** The files as rows of records. The newest record for a key is live, the rest are dead weight. */
  function rows() {
    const files = disk.segments().filter(f => disk.files.get(f).length), newest = new Map(), list = files.map(f => records(disk.files.get(f))); list.flat().forEach(r => { if (!(newest.get(r.key)?.seq >= r.seq)) newest.set(r.key, r); }); const used = new Set();
    return files.map((f, i) => { const bytes = disk.files.get(f).length, row = i - files.length + 1, items = list[i].map(r => { const id = used.has(r.seq) ? `${r.seq}/${f}` : `${r.seq}`; used.add(r.seq); return { id, at: r.at, size: r.size, key: r.key, value: r.value, gone: r.value === null, dead: newest.get(r.key).seq !== r.seq, row }; }), end = items.length ? items.at(-1).at + items.at(-1).size : 0; if (bytes > end) items.push({ id: 'torn', at: end, size: bytes - end, torn: true, key: '', row }); return { row, bytes, items }; });
  }
  const draw = o => stage.show(rows().flatMap(r => r.items), o);
  function memory() { $('gone').hidden = true; $('mem-n').textContent = `${known.size} ${known.size === 1 ? 'key' : 'keys'}`; $('keys').replaceChildren(...[...known].slice(-5).reverse().map(([k, v]) => { const li = el('li'), i = el('i'); i.style.background = paint(k); li.append(i, el('b', '', k), el('span', '', v)); return li; })); }
  const dead = () => { known.clear(); $('keys').replaceChildren(); $('mem-n').textContent = 'gone'; $('gone').hidden = false; };
  let had = null; // disabling a button drops keyboard focus, so put it back
  const lock = on => { if (on && document.activeElement?.closest?.('.dock')) had = document.activeElement; busy = on; document.querySelectorAll('.dock button').forEach(b => { b.disabled = on; }); if (!on && had) { if (document.activeElement === document.body) had.focus({ preventScroll: true }); had = null; } };

  async function write(k, v, quiet) { const had = known.has(k); proc.put(k, v); known.delete(k); known.set(k, v); memory(); const last = rows().at(-1).items.at(-1); if (!quiet) say(`Wrote ${last.size} bytes.`, had ? `The old ${k} is still on disk, sunk into the floor. Compact clears it.` : 'They reached the disk before this line appeared.'); await draw(); }
  async function kill(k, v) {
    lock(true); const size = 20 + new TextEncoder().encode(k + v).length, cut = Math.max(6, Math.floor(size * (.35 + Math.random() * .4))); proc.killAfter(cut);
    try { proc.put(k, v); } catch (e) { if (!(e instanceof Killed)) throw e; } draw(); await nap(430); dead(); say('Killed.', `Half a record is on the disk, and the writer never got a yes.`); $('hero').classList.add('night'); await stage.dieNow(); $('kill').textContent = 'Start it again'; $('kill').classList.add('back'); lock(false); $('compact').disabled = true; $('write').querySelector('button').disabled = true;
  }
  async function start() {
    lock(true); say('Starting.', 'It reads every record from the first byte and checks each one.'); const before = rows(), t0 = performance.now(); proc = await Process.start(module, disk, SEG); const ms = performance.now() - t0, r = proc.stats(); $('gone').hidden = true; $('hero').classList.remove('night');
    await stage.scan(before, x => { if (x.torn) return; if (x.gone) known.delete(x.key); else { known.delete(x.key); known.set(x.key, x.value); } memory(); });
    for (const k of [...known.keys()]) { const v = proc.get(k); if (v === null) known.delete(k); else known.set(k, v); } memory(); await draw();
    say(`Back in ${ms < 1 ? 'under a millisecond' : `${ms.toFixed(0)} ms`}.`, `Read ${r.read} records, cut off ${r.truncated} unfinished bytes, and every write it had confirmed is here.`); $('kill').textContent = 'Kill it mid-write'; $('kill').classList.remove('back'); lock(false);
  }
  const alive = () => !proc.dead;
  $('write').onsubmit = async e => { e.preventDefault(); mine = true; if (busy || !alive()) return; const k = $('k').value.trim(), v = $('v').value; if (!k) return; lock(true); try { await write(k, v); } catch (x) { say('It refused.', x.message); } lock(false); };
  $('kill').onclick = () => { mine = true; if (!busy) (alive() ? kill($('k').value.trim() || 'city', $('v').value || 'Hyderabad') : start()); };
  $('compact').onclick = async () => { mine = true; if (busy || !alive()) return; lock(true); const a = proc.stats().bytes; proc.compact(); const b = proc.stats().bytes; say(`${num(a)} bytes became ${num(b)}.`, a === b ? 'There was nothing to clear.' : 'Only the newest record for each key was copied.'); await draw(); lock(false); };

  lock(true); const first = [['city', 'Vizag'], ['name', 'Karthik'], ['theme', 'light'], ['cart', '3 items'], ['score', '41'], ['theme', 'dark'], ['city', 'Hyderabad'], ['user:42', '{"plan":"pro"}'], ['score', '97'], ['draft', 'Dear team, the store is back up.'], ['lang', 'te'], ['cart', '4 items'], ['token', 'a81f3c'], ['score', '112'], ['visits', '2048'], ['mode', 'fast'], ['city', 'Pune'], ['name', 'Karthik U'], ['score', '130'], ['colour', 'orange'], ['cart', 'empty'], ['city', 'Hyderabad'], ['visits', '2049'], ['score', '131']];
  for (const [k, v] of first) { proc.put(k, v); known.delete(k); known.set(k, v); } memory(); await draw({ gap: 60 }); say(`${first.length} records on disk.`, 'Write one yourself, or kill it halfway through one.'); lock(false);
  await nap(5200); if (!mine && !still && !document.hidden) { await kill('city', 'Chennai'); await nap(2600); if (!alive()) await start(); }
})();

/* ---------- fifty kills ---------- */
(() => {
  const cells = Array.from({ length: 50 }, () => { const i = el('i'); $('grid').append(i); return i; }); let going = false;
  async function fifty() {
    if (going) return; going = true; $('fifty').disabled = true; cells.forEach(c => { c.className = ''; }); let module; try { module = await engine; } catch { $('fifty').textContent = 'The engine did not load'; return; }
    const disk = new Disk(), acked = new Map(); let w = 0, t = 0, lost = 0;
    for (const cell of cells) { cell.className = 'on'; const r = await crashRound(module, disk, acked); w += r.writes; lost += r.lost; if (r.torn) t++; cell.className = r.torn ? 'torn' : 'ok'; $('n-w').textContent = num(w); $('n-t').textContent = `${t} torn ${t === 1 ? 'record' : 'records'} cleaned up`; $('lost').textContent = num(lost); await nap(36); }
    going = false; $('fifty').disabled = false; $('fifty').textContent = '50 more';
  }
  $('fifty').onclick = fifty; inView($('grid'), () => { fifty(); }, { amount: .5 });
})();

/* ---------- one record, byte by byte ---------- */
(async () => {
  const FIELDS = [['checksum', 4], ['sequence', 8], ['key length', 4], ['value length', 4], ['key', 0], ['value', 0]]; let module; try { module = await engine; } catch { return; }
  const disk = new Disk(), p = await Process.start(module, disk); p.put('first', 'safe'); p.put('city', 'Hyderabad'); const file = disk.segments()[0], good = disk.files.get(file).slice(), rec = records(good)[1], sizes = [4, 8, 4, 4, 4, 9]; let hit = -1;
  const field = i => { let f = 0; for (let n = sizes[0]; i >= n; n += sizes[++f]); return f; }, B = $('verdict').children;
  async function draw() {
    const bytes = good.slice(); if (hit >= 0) bytes[rec.at + hit] ^= 1; $('hex').replaceChildren(...Array.from(bytes.subarray(rec.at, rec.at + rec.size), (b, i) => { const f = field(i), n = el('button', `f${f}${i === hit ? ' hit' : ''}`, b.toString(16).padStart(2, '0')); n.type = 'button'; n.append(el('small', '', f > 3 ? String.fromCharCode(b) : '\u00a0')); n.setAttribute('aria-label', `Byte ${i}, ${FIELDS[f][0]}, ${b}. Flip a bit.`); n.onclick = () => { hit = hit === i ? -1 : i; draw(); $('hex').children[i].focus(); }; return n; }));
    const d = new Disk(); d.dirs.add('data'); d.files.set(file, bytes); const q = await Process.start(module, d), city = q.get('city'), s = q.stats();
    B[0].textContent = city === null ? 'Rejected.' : `city = ${city}`; B[1].textContent = city === null ? `One bit of the ${FIELDS[field(hit)][0]} changed, so the store cut this record off and kept the one before it. Click the byte again to put it back.` : 'The checksum matches, so the store believes it.';
  }
  draw();
})();

/* ---------- the race ---------- */
[['Flushed on every write', 9895, 13985], ['Left to the system', 652113, 175408], ['Random reads', 809783, 311216]].forEach(([title, us, them]) => {
  const box = el('div'), top = Math.max(us, them); box.append(el('h4', '', title)); [['kvstore', us, 'lane us'], ['SQLite', them, 'lane']].forEach(([name, v, c]) => { const l = el('div', c), i = el('i'), b = el('b', '', num(v)); i.style.setProperty('--w', v / top * 100); const t = el('span', '', `${name} `); t.append(b, '/s'); l.append(i, t); box.append(l); if (!still) inView(l, () => { animate(i, { scaleX: [0, 1] }, { duration: 1.1, ease: [.22, 1, .36, 1] }); }); }); $('race').append(box);
});

/* ---------- cards come into focus as they arrive ---------- */
if (!still) document.querySelectorAll('.c').forEach((c, i) => { if (c.getBoundingClientRect().top < innerHeight) return; c.style.opacity = 0; inView(c, () => { animate(c, { opacity: [0, 1], y: [70, 0], scale: [.96, 1], filter: ['blur(14px)', 'blur(0px)'] }, { duration: .95, delay: i * .08, ease: [.22, 1, .36, 1] }); }, { margin: '0px 0px -10% 0px' }); });

$('copy').onclick = async () => { try { await navigator.clipboard.writeText($('code').textContent); $('copy').textContent = 'Copied'; } catch { $('copy').textContent = 'Copy blocked'; } setTimeout(() => { $('copy').textContent = 'Copy'; }, 1800); };
