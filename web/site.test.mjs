// Runs the browser build of the store in Node and kills it a few hundred times.
//   node --test web/site.test.mjs
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { Disk, Process, Killed, crashRound, records } from '../site/disk.js';

const module = new WebAssembly.Module(readFileSync(new URL('../site/kvstore.wasm', import.meta.url)));

test('put, get, delete, and reading it all back after a restart', async () => {
  const disk = new Disk(), a = await Process.start(module, disk);
  a.put('city', 'Hyderabad'); a.put('city', 'Hyderabad, India'); a.put('gone', 'x'); a.delete('gone');
  assert.equal(a.get('city'), 'Hyderabad, India'); assert.equal(a.get('gone'), null);
  const b = await Process.start(module, disk);
  assert.equal(b.get('city'), 'Hyderabad, India'); assert.equal(b.get('gone'), null);
  assert.deepEqual([b.stats().read, b.stats().recovered, b.stats().truncated], [4, 1, 0]);
});

test('a write cut short is dropped on restart and nothing before it is lost', async () => {
  const disk = new Disk(), a = await Process.start(module, disk); a.put('a', '1'); a.put('b', '2'); const before = disk.files.get(disk.segments()[0]).length;
  a.killAfter(13); assert.throws(() => a.put('c', '3'), Killed); assert.throws(() => a.get('a'), Killed);
  assert.equal(disk.files.get(disk.segments()[0]).length, before + 13);
  const b = await Process.start(module, disk); assert.equal(b.stats().truncated, 13); assert.equal(b.get('a'), '1'); assert.equal(b.get('c'), null);
});

test('one flipped bit is caught by the checksum', async () => {
  const disk = new Disk(), a = await Process.start(module, disk); a.put('a', '1'); a.put('b', '2');
  const f = disk.files.get(disk.segments()[0]), last = records(f).at(-1); f[last.at + last.size - 1] ^= 1;
  const b = await Process.start(module, disk); assert.equal(b.get('a'), '1'); assert.equal(b.get('b'), null); assert.equal(b.stats().truncated, last.size);
});

test('compaction reclaims dead records and keeps live ones', async () => {
  const disk = new Disk(), a = await Process.start(module, disk, { segmentBytes: 256 });
  for (let i = 0; i < 40; i++) a.put(`k${i % 4}`, `value ${i}`); const was = a.stats().bytes; a.compact(); assert.ok(a.stats().bytes < was / 4);
  const b = await Process.start(module, disk, { segmentBytes: 256 }); for (let i = 0; i < 4; i++) assert.equal(b.get(`k${i}`), `value ${36 + i}`);
});

test('a deleted key stays deleted when compaction dies while removing old files', async () => {
  for (let allowed = 0; allowed < 4; allowed++) {
    const disk = new Disk(), a = await Process.start(module, disk); a.put('ghost', 'x'); a.compact(); a.delete('ghost'); a.killAfterUnlinks(allowed); try { a.compact(); } catch (e) { assert.ok(e instanceof Killed); }
    assert.equal((await Process.start(module, disk)).get('ghost'), null, `after ${allowed}`);
  }
});

test('300 kills at random bytes, compaction included: no acknowledged write is lost', async () => {
  let s = 7; const random = () => ((s = (s * 1103515245 + 12345) % 2147483648) / 2147483648);
  const disk = new Disk(), acked = new Map(); let writes = 0, torn = 0, lost = 0;
  for (let i = 0; i < 300; i++) { const r = await crashRound(module, disk, acked, random); writes += r.writes; lost += r.lost; if (r.torn) torn++; }
  console.log(`# ${writes} writes, ${torn} of 300 kills left a torn record`); assert.equal(lost, 0); assert.ok(torn > 50);
});
