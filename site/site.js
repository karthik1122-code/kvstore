import { Disk, Process, Killed, records, crashRound } from './disk.js';
import { reveal, animate, inView, still } from './reveal.js';
const $ = id => document.getElementById(id), el = (t, c = '', x = '') => { const n = document.createElement(t); if (c) n.className = c; if (x !== '') n.textContent = x; return n; };
const nap = ms => new Promise(r => setTimeout(r, still ? Math.min(ms, 60) : ms)), num = n => n.toLocaleString('en-US'), SEG = { segmentBytes: 262 };
reveal();
const engine = WebAssembly.compileStreaming ? WebAssembly.compileStreaming(fetch('kvstore.wasm')).catch(async () => WebAssembly.compile(await (await fetch('kvstore.wasm')).arrayBuffer())) : fetch('kvstore.wasm').then(r => r.arrayBuffer()).then(b => WebAssembly.compile(b));

/* ---------- the live store ---------- */
(async () => {
  const say = (bold, text = '') => { $('log').replaceChildren(el('b', '', bold), ` ${text}`); };
  let module; try { module = await engine; } catch { say('The engine did not load.', 'Reload the page to try again.'); $('kill').disabled = true; return; }
  const disk = new Disk(), known = new Map(), rowOf = new Map(), partOf = new Map(), EASE = [.22, 1, .36, 1]; let proc = await Process.start(module, disk, SEG), busy = false, mine = false;

  /** The files as records. The newest record for a key is live, the rest are dead weight. */
  function read() {
    const files = disk.segments().filter(f => disk.files.get(f).length), newest = new Map(), list = files.map(f => records(disk.files.get(f))); list.flat().forEach(r => { if (!(newest.get(r.key)?.seq >= r.seq)) newest.set(r.key, r); }); const used = new Set();
    return files.map((f, i) => { const bytes = disk.files.get(f).length, items = list[i].map(r => { const id = used.has(r.seq) ? `${r.seq}/${f}` : `${r.seq}`; used.add(r.seq); return { ...r, id, old: newest.get(r.key).seq !== r.seq }; }), end = items.length ? items.at(-1).at + items.at(-1).size : 0; if (bytes > end) { const rest = disk.files.get(f).slice(end), len = rest.length >= 16 ? new DataView(rest.buffer).getUint32(12, true) : 0, text = (a, b) => new TextDecoder().decode(rest.subarray(a, b)); items.push({ id: 'torn', torn: true, size: bytes - end, key: text(20, 20 + len), value: text(20 + len) }); } return { name: f, bytes, items }; });
  }
  function part(r) {
    let n = rowOf.get(r.id); if (n) { n.className = `r${r.old ? ' old' : ''}${r.torn ? ' torn' : ''}`; n.lastChild.textContent = r.old ? 'Old' : r.value === null ? 'Deleted' : 'Live'; return n; }
    n = el('li', `r${r.old ? ' old' : ''}${r.torn ? ' torn' : ''}`); n.append(el('span', 'n', r.torn ? '–' : String(r.seq)), el('span', 'k', r.key), el('span', 'v', r.value ?? ''), el('span', 'b', String(r.size)), el('span', 'st', r.old ? 'Old' : r.value === null ? 'Deleted' : 'Live')); rowOf.set(r.id, n); return n;
  }
  /** Redraws the window from the files. Rows and bytes that move, slide; ones that are gone, fold away. */
  async function draw({ fresh = false } = {}) {
    const files = read(), all = files.flatMap(f => f.items).reverse(), box = $('rows'), keep = new Set(all.map(r => r.id)), was = new Map([...rowOf].map(([id, n]) => [id, n.offsetTop])), leaving = [...rowOf].filter(([id]) => !keep.has(id));
    if (leaving.length && !still) await Promise.all(leaving.slice(0, 14).map(([, n], i) => animate(n, { opacity: 0, x: -26 }, { duration: .28, delay: i * .025, ease: EASE })));
    leaving.forEach(([id, n]) => { n.remove(); rowOf.delete(id); }); box.replaceChildren(...all.map(part));
    if (!still) all.forEach((r, i) => { const n = rowOf.get(r.id); if (i > 13) return; if (!was.has(r.id)) { animate(n, { opacity: [0, 1], y: [fresh ? 14 : -20, 0] }, { duration: .45, delay: fresh ? i * .03 : 0, ease: EASE }); if (!fresh) { n.classList.add('new'); setTimeout(() => n.classList.remove('new'), 1300); } } else { const d = was.get(r.id) - n.offsetTop; if (d) animate(n, { y: [d, 0] }, { duration: .5, ease: EASE }); } });
    const top = Math.max(SEG.segmentBytes, ...files.map(f => f.bytes)); $('map').style.setProperty('--u', `${100 / top}%`); const spots = new Map([...partOf].map(([id, n]) => [id, n.getBoundingClientRect()]));
    partOf.clear(); $('map').replaceChildren(...files.map(f => { const row = el('div', 'f'); row.append(...f.items.map(r => { const n = el('span', `s${r.old ? ' old' : ''}${r.torn ? ' torn' : ''}`); n.style.setProperty('--n', r.size); n.title = r.torn ? `${r.size} unfinished bytes` : `${r.key}, ${r.size} bytes`; partOf.set(r.id, n); return n; })); return row; }));
    if (!still) partOf.forEach((n, id) => { const a = spots.get(id), b = n.getBoundingClientRect(); if (!a) animate(n, { opacity: [0, 1], scaleX: [0, 1] }, { duration: .45, ease: EASE }); else if (Math.abs(a.x - b.x) + Math.abs(a.y - b.y) > 1) animate(n, { x: [(a.x - b.x) / (n.currentCSSZoom || 1), 0], y: [(a.y - b.y) / (n.currentCSSZoom || 1), 0] }, { duration: .7, ease: EASE }); });
    $('files').replaceChildren(...files.slice().reverse().slice(0, 5).map(f => { const li = el('li'); li.append(el('span', '', `${+f.name.slice(0, 10)}.data`), el('span', '', `${f.bytes} B`)); return li; }));
    $('s-r').textContent = all.length; $('s-b').textContent = `${num(files.reduce((t, f) => t + f.bytes, 0))} B`; $('s-d').textContent = `${num(all.filter(r => r.old || r.torn).reduce((t, r) => t + r.size, 0))} B`;
  }
  function memory() { $('gone').hidden = true; $('mem-n').textContent = known.size; $('keys').replaceChildren(...[...known].slice(-10).reverse().map(([k, v]) => { const li = el('li'); li.append(el('b', '', k), el('span', '', v)); return li; })); }
  const power = on => { $('demo').classList.toggle('off', !on); $('proc').lastChild.textContent = on ? 'Running' : 'Killed'; $('kill').classList.toggle('back', !on); $('kill').firstChild.textContent = on ? 'Kill it mid-write' : 'Start it again'; };
  let had = null; const controls = [$('kill'), $('compact'), $('write').querySelector('button')]; // a disabled button drops keyboard focus, so put it back
  const lock = on => { if (on && controls.includes(document.activeElement)) had = document.activeElement; busy = on; controls.forEach(b => { b.disabled = on; }); if (!on) { if (had && document.activeElement === document.body) had.focus({ preventScroll: true }); had = null; } };
  const learn = (k, v) => { known.delete(k); if (v !== null) known.set(k, v); };

  async function kill(k, v) {
    lock(true); const size = 20 + new TextEncoder().encode(k + v).length; proc.killAfter(Math.min(size - 2, 21 + Math.floor(Math.random() * (size - 23)))); try { proc.put(k, v); } catch (e) { if (!(e instanceof Killed)) throw e; }
    $('rows').scrollTop = 0; await draw(); known.clear(); $('keys').replaceChildren(); $('mem-n').textContent = ''; $('gone').hidden = false; power(false); say('Killed.', 'Half a record reached the disk, and the writer never got a yes.'); if (!still) animate($('win'), { x: [0, -9, 8, -5, 3, 0] }, { duration: .42 }); await nap(500); lock(false); controls.slice(1).forEach(b => { b.disabled = true; });
  }
  async function start() {
    lock(true); const list = read().flatMap(f => f.items), t0 = performance.now(); proc = await Process.start(module, disk, SEG); const ms = performance.now() - t0, s = proc.stats(); power(true); say('Starting.', 'Reading every record from the first byte and checking each one.');
    for (const r of list) { if (r.torn) { await nap(420); continue; } const a = rowOf.get(r.id), b = partOf.get(r.id); a?.classList.add('read'); b?.classList.add('read'); setTimeout(() => b?.classList.remove('read'), 420); if (a && !still) $('rows').scrollTop = Math.max(0, a.offsetTop - 150); learn(r.key, r.value); memory(); await nap(46); }
    for (const k of [...known.keys()]) known.set(k, proc.get(k)); memory(); $('rows').scrollTop = 0; await draw(); say(`Back in ${ms < 1 ? 'under a millisecond' : `${ms.toFixed(0)} ms`}.`, `It read ${s.read} records, cut off ${s.truncated} unfinished bytes, and lost nothing it had confirmed.`); lock(false);
  }
  const typed = () => [$('k').value.trim() || 'city', $('v').value || 'Hyderabad'];
  $('write').onsubmit = async e => { e.preventDefault(); mine = true; if (busy || proc.dead) return; const [k, v] = typed(); lock(true); try { const over = known.has(k); proc.put(k, v); learn(k, v); memory(); $('rows').scrollTop = 0; say('Written.', over ? `The old ${k} stays on disk until you compact.` : 'It was on the disk before this line appeared.'); await draw(); } catch (x) { say('It refused.', x.message); } lock(false); };
  $('kill').onclick = () => { mine = true; if (busy) return; if (proc.dead) start(); else { const w = $('demo').getBoundingClientRect(); if (w.top > innerHeight * .62) scrollTo({ top: scrollY + w.top - innerHeight * .3, behavior: still ? 'auto' : 'smooth' }); kill(...typed()); } };
  $('compact').onclick = async () => { mine = true; if (busy || proc.dead) return; lock(true); const a = proc.stats().bytes; proc.compact(); const b = proc.stats().bytes; say(`${num(a)} bytes became ${num(b)}.`, a === b ? 'There was nothing to clear.' : 'Only the newest record for each key was copied.'); await draw(); lock(false); };

  [['city', 'Vizag'], ['name', 'Karthik'], ['theme', 'light'], ['cart', '3 items'], ['score', '41'], ['theme', 'dark'], ['city', 'Hyderabad'], ['user:42', '{"plan":"pro"}'], ['score', '97'], ['draft', 'Dear team, the store is back up.'], ['lang', 'te'], ['cart', '4 items'], ['token', 'a81f3c'], ['score', '112'], ['visits', '2048'], ['mode', 'fast'], ['city', 'Pune'], ['name', 'Karthik U'], ['score', '130'], ['colour', 'teal'], ['cart', 'empty'], ['city', 'Hyderabad'], ['visits', '2049'], ['score', '131']].forEach(([k, v]) => { proc.put(k, v); learn(k, v); });
  memory(); await draw({ fresh: true }); say('Running.', 'Write something, or kill it halfway through a write.');
  await nap(6500); if (!mine && !still && !document.hidden) { await kill('city', 'Chennai'); await nap(2600); if (proc.dead && !busy) await start(); }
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
    const bytes = good.slice(); if (hit >= 0) bytes[rec.at + hit] ^= 1; $('hex').replaceChildren(...Array.from(bytes.subarray(rec.at, rec.at + rec.size), (b, i) => { const f = field(i), n = el('button', `f${f}${i === hit ? ' hit' : ''}`, b.toString(16).padStart(2, '0')); n.type = 'button'; n.setAttribute('aria-label', `Byte ${i}, ${FIELDS[f][0]}, ${b}. Flip a bit.`); n.title = f > 3 ? `${FIELDS[f][0]}: ${String.fromCharCode(b)}` : FIELDS[f][0]; void (0); n.onclick = () => { hit = hit === i ? -1 : i; draw(); $('hex').children[i].focus(); }; return n; }));
    const d = new Disk(); d.dirs.add('data'); d.files.set(file, bytes); const q = await Process.start(module, d), city = q.get('city'), s = q.stats();
    B[0].textContent = city === null ? 'Rejected.' : `city = ${city}`; B[1].textContent = city === null ? `One bit of the ${FIELDS[field(hit)][0]} changed, so the store cut this record off and kept the one before it. Click the byte again to put it back.` : 'The checksum matches, so the store believes it.';
  }
  draw();
})();

/* ---------- the race ---------- */
[['Flushed on every write', 9895, 13985], ['Left to the system', 652113, 175408], ['Random reads', 809783, 311216]].forEach(([title, us, them]) => {
  const box = el('div'), top = Math.max(us, them); box.append(el('h4', '', title)); [['kvstore', us, 'lane us'], ['SQLite', them, 'lane']].forEach(([name, v, c]) => { const l = el('div', c), i = el('i'), t = el('span', '', name), b = el('b', '', `${num(v)} a second`); i.style.setProperty('--w', v / top * 100); t.append(b); l.append(t, i); box.append(l); if (!still) inView(l, () => { animate(i, { scaleX: [0, 1] }, { duration: 1.1, ease: [.22, 1, .36, 1] }); }); }); $('race').append(box);
});

$('copy').onclick = async () => { try { await navigator.clipboard.writeText($('code').textContent); $('copy').textContent = 'Copied'; } catch { $('copy').textContent = 'Copy blocked'; } setTimeout(() => { $('copy').textContent = 'Copy'; }, 1800); };
