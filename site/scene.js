// The log as a floor of blocks: one block per record, as long as its bytes,
// one row per segment file, newest in front. This file only draws what it is
// given; what is live, dead or torn is decided by the store.
import { WebGLRenderer, Scene, PerspectiveCamera, Color, Mesh, Group, PlaneGeometry, MeshPhysicalMaterial, MeshBasicMaterial, ShadowMaterial, DirectionalLight, HemisphereLight, CanvasTexture, SRGBColorSpace, PCFSoftShadowMap, PMREMGenerator, RoundedBoxGeometry, RoomEnvironment, BoxGeometry } from '/three.js';

const DEAD = '#9fd9dc', PAINT = ['#ffffff', '#ffd94f', '#0a8f9b', '#ff9db5', '#0b3f49', '#c5f1ef'];
const UNIT = .036, DEPTH = 1.12, HIGH = .86, ROW = 1.36, LEFT = -4.2, FRONT = 2.9;
const out = t => 1 - (1 - t) ** 3, bounce = t => { const n = 7.5625, d = 2.75; return t < 1 / d ? n * t * t : t < 2 / d ? n * (t -= 1.5 / d) * t + .75 : t < 2.5 / d ? n * (t -= 2.25 / d) * t + .9375 : n * (t -= 2.625 / d) * t + .984375; };
const hash = s => [...s].reduce((h, c) => (h * 31 + c.charCodeAt(0)) >>> 0, 7);
export const paint = key => PAINT[hash(key) % PAINT.length];
const dark = c => { const k = new Color(c); return k.r * .3 + k.g * .59 + k.b * .11 < .3; };

export function floor(canvas, { still = false } = {}) {
  let gl; try { gl = new WebGLRenderer({ canvas, antialias: true, alpha: true }); } catch { return null; }
  gl.shadowMap.enabled = true; gl.shadowMap.type = PCFSoftShadowMap;
  const scene = new Scene(), cam = new PerspectiveCamera(30, 1, .1, 90), world = new Group(); scene.add(world);
  const pm = new PMREMGenerator(gl); scene.environment = pm.fromScene(new RoomEnvironment(), .04).texture; scene.environmentIntensity = .42;
  const sun = new DirectionalLight('#fff3e2', 2.1), sky = new HemisphereLight('#ffffff', '#8fdfe6', 1.1); sun.position.set(-6, 11, 5); sun.castShadow = true; sun.shadow.mapSize.set(2048, 2048); Object.assign(sun.shadow.camera, { left: -13, right: 13, top: 11, bottom: -11, near: 1, far: 34 }); sun.shadow.radius = 5; sun.shadow.bias = -.0004; scene.add(sun, sky);
  const ground = new Mesh(new PlaneGeometry(120, 120), new ShadowMaterial({ color: '#04424d', opacity: .26 })); ground.rotation.x = -Math.PI / 2; ground.receiveShadow = true; scene.add(ground);
  const beam = new Mesh(new BoxGeometry(.05, 1.7, DEPTH + .5), new MeshBasicMaterial({ color: '#ffffff', transparent: true, opacity: .9 })); beam.visible = false; world.add(beam);

  const label = (text, ink, w) => { const c = document.createElement('canvas'), g = c.getContext('2d'), s = 128; c.width = Math.max(32, Math.round(w * s)); c.height = Math.round(.62 * s); g.fillStyle = ink; g.font = `600 ${s * .3}px "Inter Tight", system-ui, sans-serif`; g.textBaseline = 'middle'; const wide = g.measureText(text).width; if (wide > c.width - 4) g.font = `600 ${s * .3 * (c.width - 4) / wide}px "Inter Tight", system-ui, sans-serif`; g.fillText(text, 2, c.height / 2); const x = new CanvasTexture(c); x.colorSpace = SRGBColorSpace; x.anisotropy = 8; const m = new Mesh(new PlaneGeometry(c.width / s, .62), new MeshBasicMaterial({ map: x, transparent: true })); m.rotation.x = -Math.PI / 2; return m; };
  const items = new Map(), tweens = new Set(); let going = false, shake = 0, power = 1, W = 0, H = 0;
  const tween = (ms, fn, ease = out, wait = 0) => new Promise(done => { if (still) { fn(1); done(); wake(); return; } tweens.add({ t0: performance.now() + wait, ms, fn, ease, done }); wake(); });
  const light = v => { power = v; sun.intensity = 2.1 * v; sky.intensity = 1.1 * (.35 + .65 * v); scene.environmentIntensity = .42 * (.3 + .7 * v); };
  function frame(t) { for (const w of tweens) { const k = Math.min(1, (t - w.t0) / w.ms); if (k < 0) continue; w.fn(w.ease(k)); if (k === 1) { tweens.delete(w); w.done(); } } shake *= .9; world.position.set(shake > .002 ? (Math.random() - .5) * shake : 0, 0, shake > .002 ? (Math.random() - .5) * shake : 0); tilt.x += (tilt.gx - tilt.x) * .05; tilt.y += (tilt.gy - tilt.y) * .05; aim();
    drift.forEach(d => { const a = still ? d.i : t / 1000 + d.i * 1.7; d.g.position.set(d.x, d.y + Math.sin(a * .9) * .16, d.g.position.z); d.g.rotation.set(.62 + Math.sin(a * .7) * .1, (d.x < 0 ? .5 : -.5) + Math.sin(a * .5) * .16, Math.sin(a * .8) * .09); });
    gl.render(scene, cam); if (tweens.size || shake > .002 || (!still && seen && !document.hidden)) requestAnimationFrame(frame); else going = false; }
  const wake = () => { if (!going) { going = true; requestAnimationFrame(frame); } };

  const eye = { x: 0, y: 9, z: 15, tx: 0, ty: 0, tz: 0 }, tilt = { x: 0, y: 0, gx: 0, gy: 0 };
  const aim = () => { cam.position.set(eye.x + tilt.x * 1.1, eye.y - tilt.y * .7, eye.z); cam.lookAt(eye.tx, eye.ty, eye.tz); };
  if (!still) addEventListener('pointermove', e => { tilt.gx = e.clientX / innerWidth - .5; tilt.gy = e.clientY / innerHeight - .5; wake(); }, { passive: true });
  // A few loose blocks, drifting near the headline.
  const DRIFT = [[-4.9, 6.15, 0, '#ffd94f', 'put'], [6.15, 5.75, 0, '#ff9db5', 'get'], [-5.5, 3.75, 0, '#ffffff', 'sync'], [6.7, 4, 0, '#0a8f9b', 'crc']];
  const drift = DRIFT.map(([x, y, z, c, word], i) => { const g = new Group(), b = new Mesh(new RoundedBoxGeometry(1.05, .72, .92, 5, .14), new MeshPhysicalMaterial({ color: c, roughness: .28, clearcoat: .9 })), t = label(word, dark(c) ? '#ffffff' : '#06323a', .8); t.position.set(.02, .364, 0); g.add(b, t); g.scale.setScalar(.86); g.position.set(x, y, z); scene.add(g); return { g, x, y, i }; });
  let seen = true; new IntersectionObserver(([e]) => { seen = e.isIntersecting; wake(); }).observe(canvas); document.addEventListener('visibilitychange', () => wake());

  function size() {
    const w = canvas.clientWidth, h = canvas.clientHeight; if (!w || (w === W && h === H)) return; W = w; H = h; gl.setPixelRatio(Math.min(devicePixelRatio || 1, 2)); gl.setSize(w, h, false); cam.aspect = w / h;
    const wide = w > 900, far = wide ? Math.max(1.1, 1.65 / cam.aspect) : 2.12; cam.fov = 28; Object.assign(eye, wide ? { x: -1.6 * far, y: 9.8 * far, z: 16.6 * far, tx: 1.05, ty: 1.5, tz: .2 } : { x: -1, y: 11.8 * far, z: 14 * far, tx: .15, ty: 1, tz: 1 }); drift.forEach((d, i) => { d.g.visible = wide; const p = DRIFT[i], u = wide ? 1 : .3; d.x = p[0] * u * Math.min(1.25, cam.aspect / 1.6); }); aim(); cam.updateProjectionMatrix(); wake();
  }
  new ResizeObserver(size).observe(canvas);

  const spot = r => ({ x: LEFT + (r.at + r.size / 2) * UNIT, z: FRONT + r.row * ROW });
  function build(r) {
    const w = Math.max(.12, r.size * UNIT - .07), c = r.torn ? '#0b3f49' : paint(r.key), g = new Group(), mat = new MeshPhysicalMaterial({ color: c, roughness: .3, clearcoat: .8, clearcoatRoughness: .2, transparent: true, envMapIntensity: dark(c) ? .45 : 1 });
    const box = new Mesh(new RoundedBoxGeometry(w, HIGH, DEPTH, 5, Math.min(.13, w / 2.2)), mat); box.position.y = HIGH / 2; box.castShadow = box.receiveShadow = true; g.add(box);
    let text = null; if (!r.torn && w > .5) { text = label(r.gone ? `delete ${r.key}` : r.key, dark(c) ? '#ffffff' : '#06323a', w - .22); text.position.y = HIGH + .004; g.add(text); }
    world.add(g); return { g, box, mat, text, colour: new Color(c), dead: false, r };
  }
  const die = (it, on) => { if (it.dead === on) return; it.dead = on; const a = it.mat.color.clone(), b = on ? new Color(DEAD) : it.colour, h0 = it.g.scale.y, h1 = on ? .16 : 1; tween(520, k => { it.mat.color.lerpColors(a, b, k); it.mat.opacity = on ? 1 - .45 * k : .55 + .45 * k; it.g.scale.y = h0 + (h1 - h0) * k; if (it.text) it.text.material.opacity = on ? 1 - k * .72 : .28 + k * .72; }); };

  /** Moves the floor to match `list`. New records fall in, changed ones slide, missing ones shrink away. */
  function show(list, { gap = 70 } = {}) {
    const seen = new Set(), all = []; let n = 0;
    for (const r of list) {
      seen.add(r.id); const p = spot(r); let it = items.get(r.id);
      if (!it) { it = build(r); items.set(r.id, it); it.g.position.set(p.x, still ? 0 : 7, p.z); it.g.visible = still; const me = it, wait = n++ * gap; all.push(tween(620, k => { me.g.visible = true; me.g.position.y = 7 * (1 - k); }, bounce, wait)); if (r.dead) all[all.length - 1].then(() => die(me, true)); else die(it, false); }
      else { const a = it.g.position.clone(), y = a.y; if (Math.abs(a.x - p.x) + Math.abs(a.z - p.z) > .01) { const hop = a.z === p.z ? 0 : 1.1, me = it; all.push(tween(760, k => { me.g.position.set(a.x + (p.x - a.x) * k, y * (1 - k) + Math.sin(k * Math.PI) * hop, a.z + (p.z - a.z) * k); })); } die(it, !!r.dead); }
      it.r = r;
    }
    for (const [id, it] of items) if (!seen.has(id)) { items.delete(id); const s = it.g.scale.clone(); all.push(tween(380, k => { it.g.scale.set(s.x * (1 - k) + .001, s.y * (1 - k) + .001, s.z * (1 - k) + .001); }).then(() => { world.remove(it.g); it.box.geometry.dispose(); it.mat.dispose(); it.text?.material.map.dispose(); })); }
    return Promise.all(all);
  }
  /** The process is gone: lights out, everything jumps. */
  function dieNow() { shake = still ? 0 : .5; const a = power; return tween(260, k => light(a + (.16 - a) * k)); }
  /** Reads the rows in order. `each` is told as every record goes by. */
  async function scan(rows, each) {
    beam.visible = !still; const a = power;
    for (let i = 0; i < rows.length; i++) { const row = rows[i], z = FRONT + row.row * ROW, end = row.bytes * UNIT; let done = 0; await tween(Math.max(260, 620 - rows.length * 40), k => { beam.position.set(LEFT + end * k, .8, z); light(a + (1 - a) * (i + k) / rows.length); while (done < row.items.length && row.items[done].at * UNIT <= end * k + .001) { const r = row.items[done++], it = items.get(r.id); each(r); if (it && !r.dead && !still) { const g = it.g; tween(340, q => { g.position.y = Math.sin(q * Math.PI) * .42; }, x => x); } } }, x => x); }
    beam.visible = false; light(1); wake();
  }
  size(); return { show, dieNow, scan, wake };
}
