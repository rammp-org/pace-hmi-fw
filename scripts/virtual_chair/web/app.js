// Virtual chair: the whole chair -- the Lift Drive base and the STEM seat -- in 3D, moving the
// way virtual_chair.py says the chair moves while it plays the base for the real joystick.
//
// The page draws; it decides nothing. virtual_chair.py runs the chair (brakes, drive, base
// poses, seat, swivel) from the joystick's messages, exactly as the base firmware would answer
// them, and streams the result here (Server-Sent Events, /events, 25 per second).
//
// The CAD and the kinematics are the consoles' own: base_kin.js and stem_kin.js are copied
// verbatim from base_linkage/web/src/app.js and STEM_V3/web/src (shell.html, app3d.js). The
// seat stands on the base platform, centred, facing forward: the real mounting offset is not in
// either CAD, so ?seatdx=&seatdy=&seatdz= (mm, base frame: +x rear, +y up, +z left) moves it.
//
// ?demo=1 plays a canned sequence with no script, to check the page on its own.
import * as THREE from 'three';
import {OrbitControls} from 'three/examples/jsm/controls/OrbitControls.js';
import {makeBaseKin} from './base_kin.js';
import {makeStemKin} from './stem_kin.js';
import {setupVirtualJoystick, virtualJoystickOn} from './vjoy.js';
// Two pages from this code (build.mjs): chair3d.html ('script': virtual_chair.py serves it, the REAL
// joystick drives) and virtual_joystick.html ('virtual': opened as a file, the joystick and the
// chair both run in the page, no script).
const MODE = document.body.dataset.mode;

const $ = (id) => document.getElementById(id);
const qs = new URLSearchParams(location.search);
const BS = JSON.parse($('baseScene').textContent);
const SS = JSON.parse($('stemScene').textContent);
const BK = makeBaseKin(BS.geo, THREE);
const SK = makeStemKin(SS, THREE);
const setLoad = (p) => { $('loadPct').textContent = Math.round(p * 100) + '%'; };

// ============================ meshes ============================
async function gunzip(id) {
  const bin = Uint8Array.from(atob($(id).textContent.trim()), (c) => c.charCodeAt(0));
  const ds = new Blob([bin]).stream().pipeThrough(new DecompressionStream('gzip'));
  return await new Response(ds).arrayBuffer();
}
function baseGeoms(buf) { // quantised positions (base console's mesh.b64)
  return BS.protos.map((p) => {
    const q = new Uint16Array(buf, p.vOff, p.nV * 3);
    const pos = new Float32Array(p.nV * 3);
    for (let i = 0; i < p.nV; i++) for (let k = 0; k < 3; k++) pos[i * 3 + k] = p.lo[k] + q[i * 3 + k] * p.sc[k];
    const idx = p.i32 ? new Uint32Array(buf, p.iOff, p.nI) : new Uint16Array(buf, p.iOff, p.nI);
    const g = new THREE.BufferGeometry();
    g.setAttribute('position', new THREE.BufferAttribute(pos, 3));
    g.setIndex(new THREE.BufferAttribute(idx.slice(), 1));
    g.computeVertexNormals();
    return g;
  });
}
function stemGeoms(buf) { // float positions (STEM console's mesh.gz.b64)
  return SS.protos.map((p) => {
    const g = new THREE.BufferGeometry();
    g.setAttribute('position', new THREE.BufferAttribute(new Float32Array(buf, p.vOff, p.nV * 3), 3));
    g.setIndex(new THREE.BufferAttribute(new Uint32Array(buf, p.iOff, p.nI), 1));
    g.computeVertexNormals();
    return g;
  });
}

// ============================ scene ============================
const stage = $('stage');
const renderer = new THREE.WebGLRenderer({antialias: true});
renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
renderer.outputColorSpace = THREE.SRGBColorSpace;
renderer.shadowMap.enabled = true;
stage.appendChild(renderer.domElement);
const scene = new THREE.Scene();
scene.add(new THREE.HemisphereLight(0xffffff, 0x3a4048, 1.2));
const sun = new THREE.DirectionalLight(0xffffff, 2.0);
sun.castShadow = true; sun.shadow.mapSize.set(2048, 2048);
Object.assign(sun.shadow.camera, {left: -1400, right: 1400, top: 1400, bottom: -1400, near: 100, far: 6000});
scene.add(sun, sun.target);
const fillLight = new THREE.DirectionalLight(0xffffff, 0.5); fillLight.position.set(1200, 700, 1200); scene.add(fillLight);
const grid = new THREE.GridHelper(20000, 40, 0x8a919c, 0xb9bfc8); scene.add(grid); // 0.5 m squares
const floor = new THREE.Mesh(new THREE.PlaneGeometry(40000, 40000), new THREE.ShadowMaterial({opacity: 0.22}));
floor.rotation.x = -Math.PI / 2; floor.position.y = -0.5; floor.receiveShadow = true; scene.add(floor);
const camera = new THREE.PerspectiveCamera(32, 1, 10, 60000);
const controls = new OrbitControls(camera, renderer.domElement);
controls.enableDamping = true; controls.dampingFactor = 0.12; controls.maxPolarAngle = Math.PI / 2 - 0.02;
controls.minDistance = 400; controls.maxDistance = 20000;

const cssVar = (n) => getComputedStyle(document.documentElement).getPropertyValue(n).trim();
function applyTheme() {
  const dark = matchMedia('(prefers-color-scheme: dark)').matches;
  scene.background = new THREE.Color(cssVar('--bg') || (dark ? '#1a1d23' : '#e6e9ee'));
  grid.material.color = new THREE.Color(dark ? 0x3a404a : 0xb3b9c3);
  floor.material.opacity = dark ? 0.35 : 0.2;
}
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', applyTheme);
applyTheme();

// chair: world position and heading; base: the chassis, lifted so the lowest wheel is on the
// floor; seat: the STEM rig standing on the base platform
const chair = new THREE.Group(); scene.add(chair);
const baseGroup = new THREE.Group(); chair.add(baseGroup);
const seatGroup = new THREE.Group(); baseGroup.add(seatGroup);

const COLORS = {fixed: 0x9aa0aa, PHU: 0x2a2d33, corner: 0xd8792a, mid: 0x2f6fb5, tire: 0x2b2d31};
const mats = {};
const mat = (hex, r = 0.6, m = 0.15) => mats[`${hex}/${r}/${m}`] || (mats[`${hex}/${r}/${m}`] = new THREE.MeshStandardMaterial({color: hex, metalness: m, roughness: r, side: THREE.DoubleSide}));
const baseMeshes = [], seatMeshes = [];
let platform = null;

function buildBase(geoms) {
  for (const it of BS.inst) {
    const nm = BS.protos[it.proto].name;
    let color = COLORS.fixed;
    if (/PHU-25H/.test(nm)) color = COLORS.PHU;
    else if (/Omni-wheel servo|10X2.5|10寸/.test(nm)) color = COLORS.tire;
    else if (it.tag.startsWith('corner')) color = COLORS.corner;
    else if (it.tag.startsWith('mid')) color = COLORS.mid;
    const m = it.M;
    const base = new THREE.Matrix4().set(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], 0, 0, 0, 1);
    const mesh = new THREE.Mesh(geoms[it.proto], mat(color));
    mesh.castShadow = mesh.receiveShadow = true;
    mesh.matrixAutoUpdate = false; mesh.userData = {base, tag: it.tag}; mesh.matrix.copy(base);
    baseGroup.add(mesh); baseMeshes.push(mesh);
    if (/Linkage Platform/.test(nm)) platform = mesh;
  }
}
function buildSeat(geoms) {
  for (const p of SS.parts) {
    const [c, r, m] = SK.partStyle(p.name);
    const mesh = new THREE.Mesh(geoms[p.proto], mat(c, r, m));
    mesh.castShadow = mesh.receiveShadow = true; mesh.matrixAutoUpdate = false;
    mesh.userData = {part: p, M0: new THREE.Matrix4().fromArray(p.M).transpose()};
    seatGroup.add(mesh); seatMeshes.push(mesh);
  }
}

// The seat on the platform: its ground plate's underside on the platform's top, its swivel
// ring over the platform's middle (fore / aft and side to side). Measured from the meshes.
function mountSeat() {
  const box = (mesh, M) => new THREE.Box3().setFromBufferAttribute(mesh.geometry.attributes.position).applyMatrix4(M);
  const plat = platform ? box(platform, platform.userData.base) : new THREE.Box3(new THREE.Vector3(-300, 70, -250), new THREE.Vector3(300, 82, 250));
  const ground = new THREE.Box3();
  for (const mesh of seatMeshes) if (mesh.userData.part.group === 'G') ground.union(box(mesh, mesh.userData.M0));
  const ring = SS.frame.seatRing;
  const cx = (plat.min.x + plat.max.x) / 2, cz = (plat.min.z + plat.max.z) / 2;
  const n = (k) => Number(qs.get(k) || 0);
  seatGroup.position.set(cx - ring[0] + n('seatdx'), plat.max.y - ground.min.y + n('seatdy'), cz - ring[2] + n('seatdz'));
}

// ============================ posing ============================
const poseOf = (name) => {
  if (name === 'holo' || name === 'fwd') return BK.presetPose(name);
  const m = /^h(\d)$/.exec(name || '');
  return m ? BK.levelPose(Number(m[1]) * 25.4) : null;
};
const poseCache = {};
const cachedPose = (name) => (name in poseCache ? poseCache[name] : (poseCache[name] = poseOf(name)));
function lerpPose(a, b, t) {
  const c = {corner: {}, mid: {}};
  for (const k of ['FL', 'FR', 'RL', 'RR']) c.corner[k] = a.corner[k] + (b.corner[k] - a.corner[k]) * t;
  for (const k of ['L', 'R']) c.mid[k] = [0, 1].map((i) => a.mid[k][i] + (b.mid[k][i] - a.mid[k][i]) * t);
  return c;
}
function placeBase(pose) {
  const cornerRes = {}, midRes = {};
  for (const c of BK.CORNERS) cornerRes[c.key] = BK.cornerSolve(pose.corner[c.key]);
  for (const m of BK.MIDS) midRes[m.key] = BK.midSolve(...pose.mid[m.key]);
  let ground = Infinity;
  for (const k in cornerRes) if (cornerRes[k]) ground = Math.min(ground, cornerRes[k].W[1] - BK.CORNER_WHEEL_R);
  for (const k in midRes) if (midRes[k].ok) ground = Math.min(ground, midRes[k].H[1] - BK.M.wheelR);
  for (const mesh of baseMeshes) {
    const tag = mesh.userData.tag; let mm = null;
    if (tag.startsWith('corner:')) {
      const [, key, body] = tag.split(':'); const r = cornerRes[key]; const c = BK.CORNERS.find((x) => x.key === key);
      if (r) { let mo = r.bodies[body]; if (c.mirror) mo = BK.mirrorMotion(mo); mm = mo; }
    } else if (tag.startsWith('mid:')) {
      const [, key, body] = tag.split(':'); const r = midRes[key];
      if (r.ok) mm = r.bodies[body];
    }
    mesh.matrix.copy(mm ? BK.motionMatrix(mm).multiply(mesh.userData.base) : mesh.userData.base);
  }
  baseGroup.position.y = Number.isFinite(ground) ? -ground : 0;
}
const tmpM = new THREE.Matrix4();
function placeSeat(xRel, yRel, swivel) {
  const pose = SK.poseAt(xRel, yRel, swivel) || SK.poseAt(0, 0, swivel);
  const M = pose && SK.solve(pose);
  if (!M) return;
  for (const mesh of seatMeshes) {
    const g = mesh.userData.part.group;
    if (g !== 'SPRING') mesh.matrix.multiplyMatrices(M[g], mesh.userData.M0);
  }
  const list = seatMeshes;
  for (const s of SK.springs) { // each half of a gas spring rides its pin and points at the other pin
    const pa = s.pA.clone().applyMatrix4(M[s.groupA]), pb = s.pB.clone().applyMatrix4(M[s.groupB]);
    const d = (Math.atan2(pb.y - pa.y, pb.x - pa.x) - Math.atan2(s.pB.y - s.pA.y, s.pB.x - s.pA.x)) * 180 / Math.PI;
    const put = (i, p0, p1) => { tmpM.makeTranslation(p1.x - p0.x, p1.y - p0.y, p1.z - p0.z).multiply(SK.rotAbout(SK.Z, d, p0)); list[i].matrix.copy(tmpM).multiply(list[i].userData.M0); };
    s.endA.forEach((i) => put(i, s.pA, pa)); s.endB.forEach((i) => put(i, s.pB, pb));
  }
}

// ============================ trail ============================
const TRAIL_MAX = 6000;
const trailPos = new Float32Array(TRAIL_MAX * 3);
const trailGeom = new THREE.BufferGeometry();
trailGeom.setAttribute('position', new THREE.BufferAttribute(trailPos, 3));
trailGeom.setDrawRange(0, 0);
const trail = new THREE.Line(trailGeom, new THREE.LineBasicMaterial({color: 0xd8792a}));
scene.add(trail);
let trailN = 0;
function trailAdd(x, z) {
  if (trailN > 0) {
    const i = (trailN - 1) * 3;
    if (Math.hypot(trailPos[i] - x, trailPos[i + 2] - z) < 20) return;
  }
  if (trailN >= TRAIL_MAX) { trailPos.copyWithin(0, 3); trailN--; }
  trailPos.set([x, 2, z], trailN * 3); trailN++;
  trailGeom.setDrawRange(0, trailN); trailGeom.attributes.position.needsUpdate = true;
  trailGeom.computeBoundingSphere();
}
$('trailBtn').addEventListener('click', () => { trailN = 0; trailGeom.setDrawRange(0, 0); });

// ============================ camera ============================
// The views look at the middle of the chair's CAD box (measureChair), from far enough that the whole
// chair fits in the part of the window the left panel leaves free (viewFree, set by resize).
const focus = new THREE.Vector3(0, 600, 0);
let chairRadius = 950; // mm: half the box's diagonal, from the CAD once it is built
const viewFree = {w: 1, h: 1};
const VIEWS = {follow: [1.0, 0.55, 1.05], iso: [1.0, 0.55, 1.05], side: [0, 0.12, 1], top: [0.001, 1, 0]};
let follow = true, view = 'follow', built = false;
function measureChair() {
  chair.updateMatrixWorld(true);
  const box = new THREE.Box3().setFromObject(chair);
  if (box.isEmpty()) return;
  focus.copy(box.getCenter(new THREE.Vector3()).sub(chair.position));
  chairRadius = box.getSize(new THREE.Vector3()).length() / 2;
}
function viewDistance(name) {
  const vHalf = THREE.MathUtils.degToRad(camera.fov / 2);
  const hHalf = Math.atan(Math.tan(vHalf) * viewFree.w / Math.max(1, viewFree.h));
  const fit = chairRadius / Math.sin(Math.min(vHalf, hHalf)) * 1.15;
  return Math.max(name === 'top' ? 5200 : 4600, fit);
}
function setView(name) {
  follow = name === 'follow';
  view = name;
  controls.enablePan = !follow; // Follow: the chair stays in the middle (drag turns, scroll / pinch zooms)
  const d = new THREE.Vector3(...VIEWS[name]).normalize().multiplyScalar(viewDistance(name));
  const at = chair.position.clone().add(focus);
  camera.position.copy(at).add(d); controls.target.copy(at); controls.update();
  document.querySelectorAll('[data-view]').forEach((b) => b.setAttribute('aria-pressed', String(b.dataset.view === name)));
}
document.querySelectorAll('[data-view]').forEach((b) => b.addEventListener('click', () => setView(b.dataset.view)));
renderer.domElement.addEventListener('dblclick', () => setView('follow')); // lost the chair: double-click the 3D
function resize() {
  const w = stage.clientWidth, h = stage.clientHeight;
  renderer.setSize(w, h, false); camera.aspect = w / Math.max(h, 1);
  // the virtual joystick: as wide as the window's height lets its screen be (720 x 1280 under it)
  const vjw = Math.round(Math.max(260, Math.min(430, (h - 62 - 10 - 20 - 270) * 720 / 1280 + 30)));
  document.body.style.setProperty('--vjw', vjw + 'px');
  // the left panel covers the left of the window: centre the chair in what is left, at any size
  const left = Math.min((virtualJoystickOn() ? vjw : 310) + 20, Math.max(0, w - 200));
  if (left > 0) camera.setViewOffset(w, h, -left / 2, 0, w, h); else camera.clearViewOffset();
  camera.updateProjectionMatrix();
  const changed = Math.abs(viewFree.w - (w - left)) > 2 || Math.abs(viewFree.h - h) > 2;
  viewFree.w = w - left; viewFree.h = h;
  if (built && changed) setView(view); // re-frame the chair for the new space
}
new ResizeObserver(resize).observe(stage);

// ============================ the chair's state ============================
// world: [x_m, y_m, yaw_rad] in the script's frame (x = forward at the start, y = left, yaw CCW);
// three.js: forward = -X, left = +Z (the CAD's), so X = -x, Z = +y and rotation.y = yaw.
let cur = null, prev = null, curAt = 0, prevAt = 0;
function onState(s) {
  window.virtualChairState = s; // the latest frame, for the browser console and the tests
  prev = cur; prevAt = curAt; cur = s; curAt = performance.now();
  renderPanels(s);
}
const lerp = (a, b, t) => a + (b - a) * t;
const lerpAngle = (a, b, t) => a + Math.atan2(Math.sin(b - a), Math.cos(b - a)) * t;
function frame() {
  if (!cur) return;
  // smooth between the 25 Hz updates
  const t = prev ? Math.min(1, (performance.now() - curAt) / Math.max(1, curAt - prevAt)) : 1;
  const p = prev || cur;
  const wx = lerp(p.world[0], cur.world[0], t), wy = lerp(p.world[1], cur.world[1], t);
  const yaw = lerpAngle(p.world[2], cur.world[2], t);
  const before = chair.position.clone();
  chair.position.set(-wx * 1000, 0, wy * 1000);
  chair.rotation.y = yaw;
  trailAdd(chair.position.x, chair.position.z);
  if (follow) { // the camera keeps its offset from the chair
    const d = chair.position.clone().sub(before);
    camera.position.add(d); controls.target.add(d);
  }
  const b = cur.base;
  if (b.pose) { // the base firmware's own pose code (base_sim): the live linkages, as the chair moves them
    const pp = prev && prev.base && prev.base.pose ? prev.base.pose : b.pose;
    placeBase(lerpPose(pp, b.pose, t));
  } else { // no base_sim: a straight blend between the two poses
    const bp = prev && prev.base && prev.base.from === b.from && prev.base.to === b.to ? prev.base : b;
    const A = cachedPose(b.from), B = cachedPose(b.to);
    if (A && B) placeBase(lerpPose(A, B, lerp(bp.frac, b.frac, t)));
  }
  const st = cur.seat, sp = prev ? prev.seat : st;
  placeSeat(lerp(sp.x, st.x, t), lerp(sp.y, st.y, t), lerp(sp.sw, st.sw, t));
  sun.position.copy(chair.position).add(new THREE.Vector3(-900, 1800, 1100));
  sun.target.position.copy(chair.position);
}

// ============================ panels ============================
const NAMES = {holo: 'HOLO', fwd: 'FWD', h3: 'HOME (3 in)'};
const poseName = (n) => NAMES[n] || (/^h\d$/.test(n || '') ? `${n.slice(1)} in` : '–');
function setState(id, text, cls) {
  const el = $(id); el.className = 'state' + (cls ? ' ' + cls : ''); el.querySelector('.v').textContent = text;
}
const f2 = (v) => (v >= 0 ? '+' : '−') + Math.abs(v).toFixed(2);
let lastLogKey = '';
function renderPanels(s) {
  const heard = s.hmi && s.hmi.heard;
  const pill = $('pillHmi');
  if (s.source === 'virtual') {
    pill.textContent = `joystick: virtual (this page) · ${s.hmi.rate.toFixed(0)}/s`;
    pill.className = 'pill ok';
  } else {
    pill.textContent = heard ? `joystick: ${s.hmi.ip || 'heard'} · ${s.hmi.rate.toFixed(0)}/s` : 'joystick: not heard';
    pill.className = 'pill ' + (heard ? 'ok' : 'busy');
  }
  setState('stBrakes', s.brakes === 'RELEASED' ? 'OFF' : s.brakes === 'RELEASING' ? 'RELEASING' : 'ON',
           s.brakes === 'RELEASED' ? 'ok' : s.brakes === 'RELEASING' ? 'warn' : 'bad');
  setState('stDrive', s.enabled ? 'DRIVING' : s.brakes === 'RELEASED' ? 'ACTIVE' : 'LOCKED', s.enabled ? 'ok' : s.brakes === 'RELEASED' ? 'warn' : '');
  setState('stMode', s.mode === 'HOLONOMIC' ? 'HOLO' : s.mode === 'FORWARD' ? 'FWD' : '–', s.mode !== 'NONE' ? 'ok' : '');
  setState('stSpeed', `${s.speed.toFixed(2)} m/s`, s.speed > 0.005 ? 'ok' : '');
  $('reason').textContent = s.reason || '';
  $('reason').className = 'note' + (s.reason ? ' bad' : '');
  const [x, y, tw] = s.stick || [0, 0, 0];
  $('stickDot').setAttribute('cx', (x * 40).toFixed(1)); $('stickDot').setAttribute('cy', (-y * 40).toFixed(1));
  const a = Math.max(-1, Math.min(1, tw)) * Math.PI * 0.8;
  const arc = (from, to) => { const r = 46, p0 = [r * Math.sin(from), -r * Math.cos(from)], p1 = [r * Math.sin(to), -r * Math.cos(to)];
    return `M${p0[0].toFixed(1)} ${p0[1].toFixed(1)} A${r} ${r} 0 ${Math.abs(to - from) > Math.PI ? 1 : 0} ${to > from ? 1 : 0} ${p1[0].toFixed(1)} ${p1[1].toFixed(1)}`; };
  $('twistArc').setAttribute('d', Math.abs(a) > 0.02 ? arc(0, a) : '');
  $('sx').textContent = f2(x); $('sy').textContent = f2(y); $('st').textContent = f2(tw);
  $('sb').textContent = s.button ? 'PRESSED' : 'up';
  $('srate').textContent = s.hmi ? `${s.hmi.rate.toFixed(0)}/s` : '–';
  $('stickNote').textContent = s.enabled ? (s.stick_waits ? 'let the stick go to centre: then it drives' : 'the stick drives') :
                               'the stick does nothing until ENABLE';
  const b = s.base;
  const where = b.sim ? (b.at ? poseName(b.at) : 'between poses')
              : b.frac >= 1 || b.from === b.to ? poseName(b.to) : `between ${poseName(b.from)} and ${poseName(b.to)}`;
  $('bPose').textContent = where;
  $('bMove').textContent = b.move === 'MOVING' ? `to ${poseName(b.target)} ${b.pct}%` :
                           b.move === 'REFUSED' || b.move === 'STOPPED' ? `${poseName(b.target)} ${b.move.toLowerCase()}: ${b.reason}` :
                           b.move === 'REACHED' ? `reached ${poseName(b.target)}` : '–';
  $('bMove').className = 'v' + (b.move === 'REFUSED' || b.move === 'STOPPED' ? ' bad' : '');
  $('bBar').style.width = (b.move === 'MOVING' ? b.pct : b.move === 'REACHED' ? 100 : 0) + '%';
  const st = s.seat;
  $('sPos').textContent = `${f0(st.x)} fwd ${f0(st.y)} up mm`;
  $('sSw').textContent = (Math.abs(st.sw) < 0.5 ? '0°' : `${Math.abs(st.sw).toFixed(0)}° ${st.sw > 0 ? 'L' : 'R'}`) +
                         (st.zeroed === false ? ' (not zeroed: Set 0°)' : '');
  $('sMove').textContent = st.move === 'MOVING' ? `${st.kind === 'SWIVEL' || st.kind === 'SWIVEL_JOG' ? 'swivel' : 'seat'} ${st.pct}%` :
                           st.move === 'REFUSED' || st.move === 'STOPPED' ? `${st.move.toLowerCase()}: ${st.reason}` :
                           st.move === 'REACHED' ? 'reached' : '–';
  $('sMove').className = 'v' + (st.move === 'REFUSED' || st.move === 'STOPPED' ? ' bad' : '');
  $('sBar').style.width = (st.move === 'MOVING' ? st.pct : st.move === 'REACHED' ? 100 : 0) + '%';
  const key = s.log.length ? s.log[s.log.length - 1].join() : '';
  if (key !== lastLogKey) {
    lastLogKey = key;
    $('log').innerHTML = s.log.slice().reverse().map(([t, line]) => `<span class="t">${t}</span> ${escapeHtml(line)}`).join('\n');
  }
}
const f0 = (v) => (v >= 0 ? '+' : '−') + Math.abs(v).toFixed(0);
const escapeHtml = (t) => t.replace(/[&<>]/g, (c) => ({'&': '&amp;', '<': '&lt;', '>': '&gt;'}[c]));

// ============================ the feed ============================
function connect() {
  const pill = $('pillServer');
  if (location.protocol === 'file:') {
    pill.textContent = 'script: none (opened as a file)'; pill.className = 'pill err';
    showMsg('This page is for the <b>real joystick</b>: open it from <b>virtual_chair.py</b> (it prints the address, normally <span class="mono">http://localhost:8080</span>).<br>For the virtual joystick, open <b>virtual_joystick.html</b> instead (no script needed).');
    return;
  }
  const es = new EventSource('events');
  es.onopen = () => { pill.textContent = 'script: live'; pill.className = 'pill ok'; showMsg(''); };
  es.onerror = () => { pill.textContent = 'script: lost, retrying'; pill.className = 'pill err'; };
  es.onmessage = (e) => onState(JSON.parse(e.data));
}
function showMsg(html) { const m = $('msg'); m.innerHTML = html; m.style.display = html ? 'block' : 'none'; }

// A canned run, for the page on its own (?demo=1): brakes off, HOLO, drive a circle, seat up and
// forward, swivel left, FWD, drive, then 6 in.
function demo() {
  $('pillServer').textContent = 'demo (no script)'; $('pillServer').className = 'pill busy';
  const t0 = performance.now();
  let world = [0, 0, 0], last = 0;
  const S = {hmi: {heard: true, ip: 'demo', rate: 30}, stick: [0, 0, 0], button: 0, brakes: 'ENGAGED', enabled: false,
             mode: 'NONE', speed: 0, world, base: {from: 'h3', to: 'h3', frac: 1, move: 'IDLE', target: 'h3', pct: 0, reason: ''},
             seat: {x: 0, y: 0, sw: 0, move: 'IDLE', kind: 'POINT', pct: 0, reason: ''}, reason: '', log: [], stick_waits: false};
  const ease = (u) => Math.max(0, Math.min(1, u));
  setInterval(() => {
    const t = (performance.now() - t0) / 1000 % 60, dt = Math.max(0, t - last); last = t;
    if (t < 0.1) { world[0] = world[1] = world[2] = 0; }
    S.brakes = t < 2 ? 'ENGAGED' : 'RELEASED';
    S.base = t < 4 ? {from: 'h3', to: 'h3', frac: 1, move: 'IDLE', target: 'h3', pct: 0, reason: ''} :
             t < 8 ? {from: 'h3', to: 'holo', frac: ease((t - 4) / 4), move: 'MOVING', target: 'holo', pct: Math.round(ease((t - 4) / 4) * 100), reason: ''} :
             t < 30 ? {from: 'holo', to: 'holo', frac: 1, move: 'REACHED', target: 'holo', pct: 100, reason: ''} :
             t < 34 ? {from: 'holo', to: 'h3', frac: ease((t - 30) / 4), move: 'MOVING', target: 'h3', pct: 0, reason: ''} :
             t < 39 ? {from: 'h3', to: 'fwd', frac: ease((t - 34) / 5), move: 'MOVING', target: 'fwd', pct: 0, reason: ''} :
             t < 50 ? {from: 'fwd', to: 'fwd', frac: 1, move: 'REACHED', target: 'fwd', pct: 100, reason: ''} :
             {from: 'fwd', to: 'h3', frac: ease((t - 50) / 5), move: 'MOVING', target: 'h3', pct: 0, reason: ''};
    S.enabled = (t > 9 && t < 18) || (t > 40 && t < 49);
    S.mode = t >= 8 && t < 30 ? 'HOLONOMIC' : t >= 39 && t < 50 ? 'FORWARD' : 'NONE';
    S.stick = S.enabled ? (t < 30 ? [Math.sin(t), 0.6, 0.3] : [0.4, 0.8, 0]) : [0, 0, 0];
    let vx = 0, vy = 0, wz = 0;
    if (S.enabled && S.mode === 'HOLONOMIC') { vx = S.stick[1] * 0.11; vy = -S.stick[0] * 0.11; wz = -S.stick[2] * 11 * Math.PI / 180; }
    if (S.enabled && S.mode === 'FORWARD') { vx = S.stick[1] * 0.19; wz = -(S.stick[0] + S.stick[2]) * 15 * Math.PI / 180; }
    world[0] += (vx * Math.cos(world[2]) - vy * Math.sin(world[2])) * dt;
    world[1] += (vx * Math.sin(world[2]) + vy * Math.cos(world[2])) * dt;
    world[2] += wz * dt;
    S.speed = Math.hypot(vx, vy);
    const u = ease((t - 19) / 5), w = ease((t - 25) / 4);
    S.seat = {x: 120 * u - 120 * ease((t - 50) / 5), y: 200 * u - 200 * ease((t - 50) / 5), sw: 60 * w - 60 * ease((t - 50) / 5),
              move: t > 19 && t < 29 ? 'MOVING' : 'IDLE', kind: t < 25 ? 'POINT' : 'SWIVEL', pct: 50, reason: ''};
    S.world = [...world];
    onState(JSON.parse(JSON.stringify(S)));
  }, 40);
}

(async () => {
  try {
    const [bbuf, sbuf] = await Promise.all([gunzip('baseMesh'), gunzip('stemMesh')]);
    setLoad(0.6);
    buildBase(baseGeoms(bbuf));
    buildSeat(stemGeoms(sbuf));
    mountSeat();
    placeBase(cachedPose('h3'));
    placeSeat(0, 0, 0);
    setLoad(1);
    $('loading').remove();
    measureChair();
    built = true;
    resize(); setView('follow');
    if (qs.get('demo')) demo();
    else if (MODE === 'virtual') {
      $('pillServer').textContent = 'no script needed'; $('pillServer').className = 'pill ok';
      setupVirtualJoystick({onActiveChange: () => resize(), onState});
    } else connect();
    const draw3d = !qs.get('no3d'); // ?no3d=1: no drawing (a machine with no GPU), the rest runs
    renderer.setAnimationLoop(() => { frame(); controls.update(); if (draw3d) renderer.render(scene, camera); });
  } catch (e) {
    $('loading').textContent = '3D view failed: ' + (e.message || e);
    console.error(e);
  }
})();
