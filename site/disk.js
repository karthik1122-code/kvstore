// A disk that lives in memory, and a process that can be killed.
//
// The engine is the C++ store compiled to WebAssembly. It makes ordinary file
// calls, and this file answers them (the WASI calls it imports, no more). The
// files belong to the Disk, not to the Process, so when a Process dies in the
// middle of a write the half-written bytes stay behind, as they would on a real
// machine. The next Process has to sort that out by itself.

const OK = 0, BADF = 8, EXIST = 20, NOENT = 44, NOTDIR = 54;
const FILE = 4, DIR = 3;

export class Killed extends Error { constructor() { super('killed'); this.name = 'Killed'; } }

export class Disk {
  files = new Map();      // name -> Uint8Array
  dirs = new Set();
  listeners = new Set();
  on(fn) { this.listeners.add(fn); return () => this.listeners.delete(fn); }
  emit(type, detail) { for (const fn of this.listeners) fn({ type, ...detail }); }
  segments() { return [...this.files.keys()].filter(f => f.endsWith('.data')).sort(); }
}

/** Splits a segment into records without trusting anything it reads. */
export function records(bytes) {
  const v = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength), text = new TextDecoder(), out = [];
  for (let at = 0; at + 20 <= bytes.length;) {
    const k = v.getUint32(at + 12, true), raw = v.getUint32(at + 16, true), gone = raw === 0xffffffff, n = gone ? 0 : raw, size = 20 + k + n;
    if (!k || k > 65536 || at + size > bytes.length) break;
    out.push({ at, size, crc: v.getUint32(at, true), seq: Number(v.getBigUint64(at + 4, true)), key: text.decode(bytes.subarray(at + 20, at + 20 + k)), value: gone ? null : text.decode(bytes.subarray(at + 20 + k, at + size)) });
    at += size;
  }
  return out;
}

export class Process {
  static async start(module, disk, options) { const p = new Process(disk); p.wasm = (await WebAssembly.instantiate(module, { wasi_snapshot_preview1: p.calls() })).exports; p.wasm._initialize(); p.open(options); return p; }

  constructor(disk) { this.disk = disk; this.fds = new Map([[3, { name: '', dir: true, pos: 0 }]]); this.next = 4; this.fuse = Infinity; this.unlinks = Infinity; this.dead = false; }

  /** Let this many more bytes reach the disk, then die. */
  killAfter(bytes) { this.fuse = bytes; }

  /** Let this many old segments be deleted, then die before the next one. */
  killAfterUnlinks(n) { this.unlinks = n; }

  open({ segmentBytes = 64 * 1024 * 1024 } = {}) { const e = this.run(() => this.text(this.wasm.kv_open(segmentBytes))); if (e) throw new Error(e); }
  put(k, v) { const e = this.with([k, v], (a, b) => this.text(this.wasm.kv_put(a, b))); if (e) throw new Error(e); }
  get(k) { const r = this.with([k], a => this.text(this.wasm.kv_get(a))); return r ? r.slice(1) : null; }
  delete(k) { const e = this.with([k], a => this.text(this.wasm.kv_delete(a))); if (e) throw new Error(e); }
  compact() { const e = this.run(() => this.text(this.wasm.kv_compact())); if (e) throw new Error(e); }
  stats() { return JSON.parse(this.run(() => this.text(this.wasm.kv_stats()))); }

  run(fn) { if (this.dead) throw new Killed(); try { return fn(); } catch (e) { if (e instanceof Killed) this.dead = true; throw e; } }
  with(strings, fn) {
    return this.run(() => { const ptrs = strings.map(s => { const b = new TextEncoder().encode(`${s}\0`), p = this.wasm.alloc(b.length); this.bytes().set(b, p); return p; }); const r = fn(...ptrs); ptrs.forEach(p => this.wasm.release(p)); return r; });
  }
  bytes() { return new Uint8Array(this.wasm.memory.buffer); }
  view() { return new DataView(this.wasm.memory.buffer); }
  text(p) { const b = this.bytes(); let e = p; while (b[e]) e++; return new TextDecoder().decode(b.subarray(p, e)); }

  calls() {
    const { disk, fds } = this, view = () => this.view(), name = (p, n) => new TextDecoder().decode(this.bytes().subarray(p, p + n)).replace(/^\/+|\/+$/g, '').replace(/^data\/?/, ''), isDir = n => n === '';
    const stat = (out, kind, size) => { const v = view(); for (let i = 0; i < 64; i += 8) v.setBigUint64(out + i, 0n, true); v.setUint8(out + 16, kind); v.setBigUint64(out + 24, 1n, true); v.setBigUint64(out + 32, BigInt(size), true); return OK; };
    const vecs = (p, n) => Array.from({ length: n }, (_, i) => [view().getUint32(p + i * 8, true), view().getUint32(p + i * 8 + 4, true)]);
    return {
      fd_prestat_get: (fd, out) => { if (fd !== 3) return BADF; view().setUint32(out, 0, true); view().setUint32(out + 4, 1, true); return OK; },
      fd_prestat_dir_name: (fd, p) => { this.bytes()[p] = 47; return OK; },
      fd_fdstat_get: (fd, out) => { const f = fds.get(fd); const v = view(); for (let i = 0; i < 24; i += 8) v.setBigUint64(out + i, 0n, true); v.setUint8(out, f ? (f.dir ? DIR : FILE) : 2); v.setUint16(out + 2, f?.append ? 1 : 0, true); v.setBigUint64(out + 8, ~0n & 0xffffffffffffffffn, true); v.setBigUint64(out + 16, 0xffffffffffffffffn, true); return OK; },
      fd_filestat_get: (fd, out) => { const f = fds.get(fd); return !f ? BADF : f.dir ? stat(out, DIR, 0) : stat(out, FILE, disk.files.get(f.name)?.length ?? f.last?.length ?? 0); },
      path_filestat_get: (fd, flags, p, n, out) => { const f = name(p, n); return isDir(f) ? (disk.dirs.has('data') ? stat(out, DIR, 0) : NOENT) : disk.files.has(f) ? stat(out, FILE, disk.files.get(f).length) : NOENT; },
      path_create_directory: () => { if (disk.dirs.has('data')) return EXIST; disk.dirs.add('data'); return OK; },
      path_open: (dirfd, look, p, n, oflags, r1, r2, fdflags, out) => {
        const f = name(p, n), fd = this.next;
        if (isDir(f)) { if (!disk.dirs.has('data')) return NOENT; fds.set(fd, { name: '', dir: true, pos: 0 }); }
        else { if (oflags & 2) return NOTDIR; if (!disk.files.has(f)) { if (!(oflags & 1)) return NOENT; disk.files.set(f, new Uint8Array(0)); disk.emit('create', { file: f }); } else if (oflags & 8) disk.files.set(f, new Uint8Array(0)); fds.set(fd, { name: f, pos: 0, append: !!(fdflags & 1) }); }
        this.next++; view().setUint32(out, fd, true); return OK;
      },
      path_unlink_file: (dirfd, p, n) => { const f = name(p, n); if (!disk.files.has(f)) return NOENT; if (this.unlinks-- <= 0) throw new Killed(); for (const x of fds.values()) if (x.name === f) x.last = disk.files.get(f); disk.files.delete(f); disk.emit('unlink', { file: f }); return OK; },
      path_rename: (d1, p, n, d2, q, m) => { const a = name(p, n), b = name(q, m); if (!disk.files.has(a)) return NOENT; disk.files.set(b, disk.files.get(a)); disk.files.delete(a); return OK; },
      fd_close: fd => (fds.delete(fd) ? OK : BADF),
      fd_seek: (fd, off, whence, out) => { const f = fds.get(fd); if (!f) return BADF; const size = disk.files.get(f.name)?.length ?? 0; f.pos = Number(off) + (whence === 1 ? f.pos : whence === 2 ? size : 0); view().setBigUint64(out, BigInt(f.pos), true); return OK; },
      fd_write: (fd, p, n, out) => {
        const f = fds.get(fd), parts = vecs(p, n); if (!f) { if (fd > 2) return BADF; view().setUint32(out, parts.reduce((t, x) => t + x[1], 0), true); return OK; }
        const data = new Uint8Array(parts.reduce((t, x) => t + x[1], 0)); let i = 0; for (const [q, m] of parts) { data.set(this.bytes().subarray(q, q + m), i); i += m; }
        const keep = data.subarray(0, Math.min(data.length, this.fuse)), old = disk.files.get(f.name) ?? new Uint8Array(0), at = f.append ? old.length : f.pos, next = new Uint8Array(Math.max(old.length, at + keep.length));
        next.set(old); next.set(keep, at); disk.files.set(f.name, next); f.pos = at + keep.length; this.fuse -= keep.length;
        disk.emit('write', { file: f.name, at, size: keep.length, meant: data.length }); if (keep.length < data.length) throw new Killed(); view().setUint32(out, keep.length, true); return OK;
      },
      fd_pread: (fd, p, n, off, out) => { const f = fds.get(fd); if (!f) return BADF; const src = disk.files.get(f.name) ?? f.last; let at = Number(off), got = 0; for (const [q, m] of vecs(p, n)) { const s = src.subarray(at, at + m); this.bytes().set(s, q); at += s.length; got += s.length; if (s.length < m) break; } view().setUint32(out, got, true); return OK; },
      fd_filestat_set_size: (fd, size) => { const f = fds.get(fd); if (!f) return BADF; const old = disk.files.get(f.name), cut = old.length - Number(size); const next = new Uint8Array(Number(size)); next.set(old.subarray(0, Number(size))); disk.files.set(f.name, next); disk.emit('truncate', { file: f.name, at: Number(size), size: cut }); return OK; },
      fd_readdir: (fd, buf, len, cookie, used) => {
        const list = [...disk.files.keys()].sort(); let at = 0; const enc = new TextEncoder();
        for (let i = Number(cookie); i < list.length && at < len; i++) { const nm = enc.encode(list[i]), e = new Uint8Array(24 + nm.length), v = new DataView(e.buffer); v.setBigUint64(0, BigInt(i + 1), true); v.setBigUint64(8, BigInt(i + 1), true); v.setUint32(16, nm.length, true); v.setUint8(20, FILE); e.set(nm, 24); const part = e.subarray(0, len - at); this.bytes().set(part, buf + at); at += part.length; }
        view().setUint32(used, at, true); return OK;
      },
      fd_sync: fd => { const f = fds.get(fd); if (!f) return BADF; if (!f.dir) disk.emit('sync', { file: f.name }); return OK; },
      clock_time_get: (id, precision, out) => { view().setBigUint64(out, BigInt(Math.round(performance.timeOrigin + performance.now())) * 1000000n, true); return OK; },
      proc_exit: () => { throw new Killed(); },
    };
  }
}

/** Write until killed at a random byte, or between two file deletions, then restart and check every write that was acknowledged. */
export async function crashRound(module, disk, acked, random = Math.random, segmentBytes = 2048) {
  const p = await Process.start(module, disk, { segmentBytes }); if (random() < .2) p.killAfterUnlinks(Math.floor(random() * 6)); else p.killAfter(Math.floor(random() * 6000)); let n = 0, dying = null;
  try { for (;;) { const k = `k${Math.floor(random() * 40)}`, r = random(), v = `v${n}-${'x'.repeat(Math.floor(random() * 90))}`; if (r < .04) { dying = ['*']; p.compact(); } else if (r < .14) { dying = [k, null]; p.delete(k); acked.delete(k); } else { dying = [k, v]; p.put(k, v); acked.set(k, v); } n++; } } catch (e) { if (!(e instanceof Killed)) throw e; }
  const q = await Process.start(module, disk, { segmentBytes }), s = q.stats(); let lost = 0;
  for (const [k, v] of acked) { const got = q.get(k); if (got !== v && !(dying[0] === k && got === dying[1])) lost++; }
  // The write that was in flight may have landed whole. If so it counts from now on.
  if (dying[0] !== '*') { const got = q.get(dying[0]); if (got === null) acked.delete(dying[0]); else acked.set(dying[0], got); }
  return { writes: n, checked: acked.size, lost, torn: s.truncated };
}
