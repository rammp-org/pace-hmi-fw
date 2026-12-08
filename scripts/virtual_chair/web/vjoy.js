// The virtual joystick, the page's half: the stick pad that springs back to centre, the twist
// slider that does the same, the stick's top button, the keys, and the screen's canvas. The
// joystick itself -- its screens (hmi_screen.wasm, built from components/ui and
// main/protobob.cpp by ../hmi_web/build.sh), their time and the chair (chair_local.worker + the
// base firmware's pose code, base_sim.wasm) -- runs in its own thread (vjoy.worker), so it never
// waits on the 3D view. virtual_joystick.html only: both .wasm files are in the page (base64).
//
// Keys: W A S D or the arrows = the stick, Q / E = twist, Space = the top button.
import workerSource from './vjoy.worker';
import chairSource from './chair_local.worker';

const $ = (id) => document.getElementById(id);
const W = 720, H = 1280;

let worker = null;
let ready = null;         // a promise: the joystick loaded
let active = false;
let onChange = () => {};
let onFrame = () => {};
const b64 = (id) => Uint8Array.from(atob($(id).textContent.trim()), (ch) => ch.charCodeAt(0)).buffer;
let lastFrame = 0;

const stick = {x: 0, y: 0, tw: 0, btn: 0};
let padHeld = false, twistHeld = false;
const keys = new Set();
let sent = '';

const NOTES = [
  'LOCKED: push the stick forward and hold to release the brakes',
  'ACTIVE: brakes off. The stick does nothing until ENABLE',
  'DRIVING: the stick drives. The top button is the brake',
];
function setNote(text, bad) { $('vNote').textContent = text; $('vNote').className = 'note' + (bad ? ' bad' : ''); }

function startWorker() {
  if (ready) return ready;
  ready = new Promise((resolve, reject) => {
    const url = URL.createObjectURL(new Blob([chairSource, '\n', workerSource], {type: 'text/javascript'}));
    worker = new Worker(url);
    const off = $('hmi').transferControlToOffscreen();
    let flashTimer = 0;
    worker.onmessage = (e) => {
      const m = e.data;
      if (m.ready) { worker.postMessage({seatDrive: $('seatDrive').checked}); resolve(); }
      else if (m.failed) reject(new Error(m.why));
      else if (m.frame) onFrame(m.frame);
      else if (m.status) setNote(m.live ? NOTES[m.phase] || '' : 'Starting the chair…', !m.live);
      else if (m.feedback) { // a refusal flashes the screen's frame red, a completed hold green
        const el = $('hmiFrame');
        el.dataset.flash = m.kind === 2 ? 'no' : 'ok';
        clearTimeout(flashTimer);
        flashTimer = setTimeout(() => { el.dataset.flash = ''; }, m.kind === 2 ? 380 : 180);
      }
    };
    worker.onerror = (e) => reject(new Error(e.message || 'the joystick thread failed'));
    const hmiWasm = b64('hmiWasm'), baseWasm = b64('baseWasm');
    worker.postMessage({init: true, canvas: off, hmiWasm, baseWasm}, [off, hmiWasm, baseWasm]);
  });
  return ready;
}

// ---- the stick pad, the twist, the top button, the keys ----
function padPoint(e) {
  const r = $('pad').getBoundingClientRect();
  const R = r.width / 2 - 22; // the knob stays inside the ring
  let x = (e.clientX - (r.left + r.width / 2)) / R, y = -(e.clientY - (r.top + r.height / 2)) / R;
  const m = Math.hypot(x, y);
  if (m > 1) { x /= m; y /= m; }
  stick.x = x; stick.y = y;
  push();
}
function setupControls() {
  const pad = $('pad');
  pad.addEventListener('pointerdown', (e) => { padHeld = true; pad.setPointerCapture(e.pointerId); padPoint(e); e.preventDefault(); });
  pad.addEventListener('pointermove', (e) => { if (padHeld) padPoint(e); });
  const padUp = () => { padHeld = false; };
  pad.addEventListener('pointerup', padUp);
  pad.addEventListener('pointercancel', padUp);
  pad.addEventListener('lostpointercapture', padUp);

  const tw = $('twist');
  tw.addEventListener('pointerdown', () => { twistHeld = true; });
  tw.addEventListener('input', () => { stick.tw = Number(tw.value); push(); });
  const twUp = () => { twistHeld = false; };
  tw.addEventListener('pointerup', twUp);
  tw.addEventListener('pointercancel', twUp);
  tw.addEventListener('lostpointercapture', twUp);
  tw.addEventListener('blur', twUp);

  const top = $('topBtn');
  const press = (on) => (e) => { stick.btn = on ? 1 : 0; if (on) top.setPointerCapture(e.pointerId); e.preventDefault(); push(); };
  top.addEventListener('pointerdown', press(true));
  top.addEventListener('pointerup', press(false));
  top.addEventListener('pointercancel', press(false));

  window.addEventListener('keydown', (e) => {
    if (!active || (e.target.tagName === 'INPUT' && e.target.type !== 'range')) return;
    const k = e.key.toLowerCase();
    if (['w', 'a', 's', 'd', 'q', 'e', ' ', 'arrowup', 'arrowdown', 'arrowleft', 'arrowright'].includes(k)) {
      keys.add(k); e.preventDefault();
    }
  });
  window.addEventListener('keyup', (e) => keys.delete(e.key.toLowerCase()));
  window.addEventListener('blur', () => keys.clear());

  // the screen: touches go to the joystick in panel pixels
  const c = $('hmi');
  const at = (e) => {
    const r = c.getBoundingClientRect();
    return {x: Math.round((e.clientX - r.left) / r.width * W), y: Math.round((e.clientY - r.top) / r.height * H)};
  };
  let down = false;
  c.addEventListener('pointerdown', (e) => { down = true; c.setPointerCapture(e.pointerId); worker && worker.postMessage({touch: true, ...at(e), down: true}); e.preventDefault(); });
  c.addEventListener('pointermove', (e) => { if (down && worker) worker.postMessage({touch: true, ...at(e), down: true}); });
  const up = (e) => { if (!down) return; down = false; worker && worker.postMessage({touch: true, ...at(e), down: false}); };
  c.addEventListener('pointerup', up);
  c.addEventListener('pointercancel', up);
}

// what the joystick reads now (sent only when it changes)
function push() {
  if (!worker || !active) return;
  const btn = stick.btn || (keys.has(' ') ? 1 : 0);
  const m = {stick: true, x: +stick.x.toFixed(3), y: +stick.y.toFixed(3), tw: +stick.tw.toFixed(3), btn};
  const key = `${m.x},${m.y},${m.tw},${m.btn}`;
  if (key !== sent) { sent = key; worker.postMessage(m); }
}

// Each frame: the keys' direction, or back to centre when nothing holds the stick (a quick
// spring, as the real stick's), and the knob where the stick is.
function frame(t) {
  if (!active) return;
  const dt = Math.min(0.1, lastFrame ? (t - lastFrame) / 1000 : 0.016);
  lastFrame = t;
  const k = (a, b) => keys.has(a) || keys.has(b);
  let kx = (k('d', 'arrowright') ? 1 : 0) - (k('a', 'arrowleft') ? 1 : 0);
  let ky = (k('w', 'arrowup') ? 1 : 0) - (k('s', 'arrowdown') ? 1 : 0);
  const km = Math.hypot(kx, ky);
  if (km > 1) { kx /= km; ky /= km; }
  const ktw = (keys.has('e') ? 1 : 0) - (keys.has('q') ? 1 : 0);
  const decay = Math.exp(-dt / 0.06); // back to centre in ~0.2 s
  const ramp = Math.exp(-dt / 0.08);
  if (!padHeld) {
    if (kx || ky) { stick.x = kx + (stick.x - kx) * ramp; stick.y = ky + (stick.y - ky) * ramp; }
    else { stick.x *= decay; stick.y *= decay; if (Math.hypot(stick.x, stick.y) < 0.004) stick.x = stick.y = 0; }
  }
  if (!twistHeld) {
    if (ktw) stick.tw = ktw + (stick.tw - ktw) * ramp;
    else { stick.tw *= decay; if (Math.abs(stick.tw) < 0.004) stick.tw = 0; }
    $('twist').value = String(stick.tw);
  }
  push();
  const pad = $('pad'), R = pad.clientWidth / 2 - 22;
  $('knob').style.transform = `translate(${(stick.x * R).toFixed(1)}px, ${(-stick.y * R).toFixed(1)}px)`;
  $('topBtn').setAttribute('aria-pressed', String(!!(stick.btn || keys.has(' '))));
  $('twistVal').textContent = Math.abs(stick.tw) < 0.01 ? '0' : (stick.tw > 0 ? 'R ' : 'L ') + Math.abs(stick.tw).toFixed(2);
  requestAnimationFrame(frame);
}

async function setActive(on) {
  if (on === active) return;
  if (on) {
    setNote('Loading the joystick…');
    document.body.classList.add('vjoy-on');
    try { await startWorker(); } catch (e) {
      setNote('Could not load the joystick: ' + (e.message || e), true);
      console.error(e);
      return;
    }
  }
  active = on;
  document.body.classList.toggle('vjoy-on', on);
  if (!on) { keys.clear(); padHeld = twistHeld = false; stick.x = stick.y = stick.tw = 0; stick.btn = 0; sent = ''; }
  worker.postMessage({active: on});
  if (on) { lastFrame = 0; sent = ''; push(); requestAnimationFrame(frame); }
  onChange(on);
}

// virtual_joystick.html: the joystick is the page's only input, on from the start.
export function setupVirtualJoystick({onActiveChange, onState}) {
  onChange = onActiveChange || onChange;
  onFrame = onState || onFrame;
  $('seatDrive').addEventListener('change', () => worker && worker.postMessage({seatDrive: $('seatDrive').checked}));
  setupControls();
  setActive(true);
}
export const virtualJoystickOn = () => active;
