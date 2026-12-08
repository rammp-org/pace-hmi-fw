// Lift Drive base kinematics for the virtual chair, copied verbatim from
// prototype-fw base_linkage/web/src/app.js (cornerSolve, midSolve, midIK, levelPose, presetPose
// and their helpers) so the chair poses exactly as the base console draws it.
// makeBaseKin(G, THREE): G = scene.json's "geo".
export function makeBaseKin(G, THREE) {
  const ang = (v) => Math.atan2(v[1], v[0]) * 180 / Math.PI;
  const sub = (a, b) => [a[0] - b[0], a[1] - b[1]];
  const add = (a, b) => [a[0] + b[0], a[1] + b[1]];
  const hyp = (v) => Math.hypot(v[0], v[1]);
  const rotP = (p, deg, o) => { const r = deg * Math.PI / 180, c = Math.cos(r), s = Math.sin(r), d = sub(p, o); return [o[0] + c * d[0] - s * d[1], o[1] + s * d[0] + c * d[1]]; };
  const wrap180 = (d) => d - 360 * Math.floor((d + 180) / 360);
  function circ(c1, r1, c2, r2) {
    const d = hyp(sub(c2, c1)); if (d > r1 + r2 || d < Math.abs(r1 - r2) || d === 0) return null;
    const a = (d * d + r1 * r1 - r2 * r2) / (2 * d), h = Math.sqrt(Math.max(r1 * r1 - a * a, 0));
    const v = [(c2[0] - c1[0]) / d, (c2[1] - c1[1]) / d], m = [c1[0] + a * v[0], c1[1] + a * v[1]];
    return [[m[0] - h * v[1], m[1] + h * v[0]], [m[0] + h * v[1], m[1] - h * v[0]]];
  }
  function pointSeg(p, a, b) {
    const d = sub(b, a), L = d[0] * d[0] + d[1] * d[1];
    const t = L > 0 ? Math.max(0, Math.min(1, ((p[0] - a[0]) * d[0] + (p[1] - a[1]) * d[1]) / L)) : 0;
    return Math.hypot(a[0] + t * d[0] - p[0], a[1] + t * d[1] - p[1]);
  }
  const segSeg = (a, b, c, d) => Math.min(pointSeg(a, c, d), pointSeg(b, c, d), pointSeg(c, a, b), pointSeg(d, a, b));
  const motion = (deg, o, t) => ({deg, o, t});
  const mirrorMotion = (m) => ({deg: -m.deg, o: [-m.o[0], m.o[1]], t: [-m.t[0], m.t[1]]});
  function motionMatrix(m) {
    const r = m.deg * Math.PI / 180;
    const T1 = new THREE.Matrix4().makeTranslation(-m.o[0], -m.o[1], 0);
    const R = new THREE.Matrix4().makeRotationZ(r);
    const T2 = new THREE.Matrix4().makeTranslation(m.o[0] + m.t[0], m.o[1] + m.t[1], 0);
    return T2.multiply(R).multiply(T1);
  }

  // corner 4-bar (canonical = front left); s = crank change from CAD, + = wheel up
  const C = G.corner;
  // firmware corner::kMinS / kMaxS: bottom = drive link meets the swing arm front plate at s -154.70
  // (Jon's CAD, tangent), plus a 3° guard
  const CORNER_ABS_MIN_S = -154.70, CORNER_MIN_S = CORNER_ABS_MIN_S + 3, CORNER_MAX_S = 44; // top (Rev M): the corner hits itself near +49.6; Ken: 5 mm less lift clears
  const cR = {c: hyp(sub(C.C0, C.O)), l: hyp(sub(C.D0, C.C0)), r: hyp(sub(C.D0, C.A))};
  const th0 = ang(sub(C.C0, C.O)), ph0 = ang(sub(C.D0, C.A));
  const cBranch = Math.sign((C.D0[0] - C.A[0]) * (C.C0[1] - C.A[1]) - (C.D0[1] - C.A[1]) * (C.C0[0] - C.A[0]));
  function cornerSolve(s) {
    const th = th0 - s, Cc = add(C.O, [cR.c * Math.cos(th * Math.PI / 180), cR.c * Math.sin(th * Math.PI / 180)]);
    const sol = circ(C.A, cR.r, Cc, cR.l); if (!sol) return null;
    const D = sol.find((d) => Math.sign((d[0] - C.A[0]) * (Cc[1] - C.A[1]) - (d[1] - C.A[1]) * (Cc[0] - C.A[0])) === cBranch) || sol[0];
    const dph = ang(sub(D, C.A)) - ph0;
    const F1 = rotP(C.F10, dph, C.A), dF = sub(F1, C.F10);
    const dl = ang(sub(D, Cc)) - ang(sub(C.D0, C.C0));
    return {s, C: Cc, D, dph, dF, W: add(C.W0, dF), dl,
      bodies: {crank: motion(-s, C.O, [0, 0]), link: motion(dl, C.C0, sub(Cc, C.C0)), plate: motion(dph, C.A, [0, 0]), lever: motion(dph, C.B, [0, 0]), fork: motion(0, [0, 0], dF)}};
  }

  // middle 5-bar; the viewer state is the change from the CAD crank angles (d1, d2)
  const M = G.mid; M.a10 = ((M.a10 % 360) + 360) % 360; // 198.55
  function midSolve(d1, d2) {
    const a1 = M.a10 + d1, a2 = M.a20 + d2;
    const J1 = add(M.M1, [M.Rk * Math.cos(a1 * Math.PI / 180), M.Rk * Math.sin(a1 * Math.PI / 180)]);
    const J2 = add(M.M2, [M.Rk * Math.cos(a2 * Math.PI / 180), M.Rk * Math.sin(a2 * Math.PI / 180)]);
    const sol = circ(J1, M.Rb, J2, M.Rb); if (!sol) return {ok: false, a1, a2, why: '5-bar links cannot close'};
    const H = sol[0][1] < sol[1][1] ? sol[0] : sol[1];
    return {ok: true, a1, a2, J1, J2, H,
      bodies: {c1: motion(d1, M.M1, [0, 0]), c2: motion(d2, M.M2, [0, 0]),
        l1: motion(ang(sub(H, J1)) - ang(sub(M.H0, M.J10)), M.J10, sub(J1, M.J10)),
        l2: motion(ang(sub(H, J2)) - ang(sub(M.H0, M.J20)), M.J20, sub(J2, M.J20)),
        hub: motion(0, [0, 0], sub(H, M.H0)), j1: motion(0, [0, 0], sub(J1, M.J10)), j2: motion(0, [0, 0], sub(J2, M.J20))}};
  }

  const CORNERS = [
    {key: 'FL', name: 'Front left', id: 108, idx: 0, mirror: false, side: 'L'},
    {key: 'FR', name: 'Front right', id: 107, idx: 1, mirror: false, side: 'R'},
    {key: 'RL', name: 'Rear left', id: 114, idx: 2, mirror: true, side: 'L'},
    {key: 'RR', name: 'Rear right', id: 113, idx: 3, mirror: true, side: 'R'},
  ];
  const MIDS = [
    {key: 'L', name: 'Middle left', ids: [110, 112], sideIdx: 0},
    {key: 'R', name: 'Middle right', ids: [109, 111], sideIdx: 1},
  ];

  const d1Range = [90 - M.a10, 270 - M.a10], d2Range = [-90 - M.a20, 90 - M.a20];

  const HOME_DROP_MM = 127.0;                         // 5 in
  const HOME_GROUND_Y = M.baseBottom - HOME_DROP_MM;  // y -51
  const CAD_GROUND_Y = M.H0[1] - M.wheelR;
  const CORNER_WHEEL_R = C.W0[1] - CAD_GROUND_Y;
  // corner s that puts the wheel bottom on y = groundY (wheel y falls as s falls over the travel)
  function cornerSForGround(groundY) {
    const bottom = (s) => { const r = cornerSolve(s); return r ? r.W[1] - CORNER_WHEEL_R : NaN; };
    let lo = CORNER_MIN_S, hi = CORNER_MAX_S;
    if (!(bottom(lo) <= groundY && bottom(hi) >= groundY)) return null;
    for (let i = 0; i < 60; i++) { const m = (lo + hi) / 2; if (bottom(m) < groundY) lo = m; else hi = m; }
    return (lo + hi) / 2;
  }
  // all six wheel bottoms on one plane `dropMm` below the chassis plate (middle axles straight below
  // their CAD x); null if any wheel cannot reach it
  function levelPose(dropMm) {
    const gy = M.baseBottom - dropMm, sH = cornerSForGround(gy), d = midIK(0, gy + M.wheelR - M.H0[1]);
    if (sH === null || typeof d === 'string') return null;
    return {corner: {FL: sH, FR: sH, RL: sH, RR: sH}, mid: {L: [...d], R: [...d]}};
  }
  const HOME = levelPose(HOME_DROP_MM);
  // crank deltas [d1, d2] that put the axle at H0 + (dx, dy); a string says why not
  function midIK(dx, dy) {
    const H = [M.H0[0] + dx, M.H0[1] + dy];
    const s1 = circ(M.M1, M.Rk, H, M.Rb), s2 = circ(M.M2, M.Rk, H, M.Rb);
    if (!s1 || !s2) return 'axle target out of reach';
    const J1 = s1[0][0] < s1[1][0] ? s1[0] : s1[1], J2 = s2[0][0] > s2[1][0] ? s2[0] : s2[1];
    const d1 = wrap180(ang(sub(J1, M.M1)) - M.a10), d2 = wrap180(ang(sub(J2, M.M2)) - M.a20);
    if (d1 < d1Range[0] || d1 > d1Range[1] || d2 < d2Range[0] || d2 > d2Range[1]) return 'needs a crank past 90° — refused';
    return [d1, d2];
  }

  function presetPose(name) {
    if (name === 'holo') { const d = midIK(0, 144.0 - M.H0[1]); if (typeof d === 'string') return null; return {corner: {FL: 0, FR: 0, RL: 0, RR: 0}, mid: {L: [...d], R: [...d]}}; }
    if (name === 'fwd') { const d = midIK(-100, 118.85 - M.H0[1]); if (typeof d === 'string') return null; return {corner: {FL: 44, FR: 44, RL: 0, RR: 0}, mid: {L: [...d], R: [...d]}}; }
    return null;
  }

  return {cornerSolve, midSolve, midIK, levelPose, presetPose, mirrorMotion, motionMatrix, CORNERS, MIDS, M, C,
          CORNER_WHEEL_R, HOME};
}
