// STEM seat kinematics for the virtual chair, copied verbatim from prototype-fw
// STEM_V3/web/src: the console's IK (shell.html: geometry, reference, solveIk) and the 3D
// view's pose solver (app3d.js: solve, toPose, partStyle).
// makeStemKin(S, THREE): S = the STEM scene.json.
export function makeStemKin(S, THREE) {
  const DEG = Math.PI / 180;
  let geometry = { m1_x: 0, m1_y: 0, m2_x: 170, m2_y: 0, j4_x: -38, j4_y: 8, bar_m3_j2: 270, bar_m3_j3: 100,
                   bar_m3_j5: 200, bar_j1_j3: 270, j5_perp: 12, crank1: 310, crank2: 270 };
  let reference = { x: 170, y: 230, m1: -11.27, m2: 169.18, m3: 146.24 };
  
    const deg = (r) => r * 180 / Math.PI, rad = (d) => d * Math.PI / 180;
    function normDeg(a) { let r = a % 360; if (r >= 180) r -= 360; if (r < -180) r += 360; return r; }
    const cross = (a, b, c) => (b[0]-a[0])*(c[1]-a[1]) - (b[1]-a[1])*(c[0]-a[0]);
    const isCrossed = (m1, m2, j1, j2) => cross(m1, j2, j1) > 0 && cross(m2, j1, j2) < 0; // pins keep links 1/2 crossed
    const barSideOk = (j1, j2, j3) => cross(j1, j2, j3) > 0;                              // seat bar on the CCW side of J1->J2

    function complete(m1, m2, m3, j1, j2, j3, g) {
      const bx = j2[0]-m3[0], by = j2[1]-m3[1], mag = Math.hypot(bx, by);
      if (mag < 1e-9) return null;
      const ux = bx/mag, uy = by/mag, nx = -uy, ny = ux;
      return { m3, j1, j2, j3,
        j5: [m3[0] + g.bar_m3_j5*ux + g.j5_perp*nx, m3[1] + g.bar_m3_j5*uy + g.j5_perp*ny],
        theta1: deg(Math.atan2(j2[1]-m1[1], j2[0]-m1[0])), theta2: deg(Math.atan2(j1[1]-m2[1], j1[0]-m2[0])),
        m3Angle: deg(Math.atan2(m3[1]-j2[1], m3[0]-j2[0])) };
    }
    function solveIk(x, y, g = geometry, ref = reference) {
      const m1 = [g.m1_x, g.m1_y], m2 = [g.m2_x, g.m2_y], m3 = [x, y];
      const r = Math.hypot(x, y); if (r < 1e-9) return null;
      const l1 = g.crank1, l2 = g.crank2, l3 = g.bar_j1_j3, l4 = g.bar_m3_j2, l4j3 = g.bar_m3_j3;
      const dot = (l1*l1 - l4*l4 - r*r) / (2*l4);
      if (Math.abs(dot / r) > 1 + 1e-5) return null;
      const alpha = Math.atan2(y, x), beta = Math.acos(Math.max(-1, Math.min(1, dot / r)));
      let best = null, bestScore = Infinity;
      for (const a of [alpha + beta, alpha - beta]) {
        const d0 = [Math.cos(a), Math.sin(a)];
        const j2 = [x + l4*d0[0], y + l4*d0[1]], j3 = [x + l4j3*d0[0], y + l4j3*d0[1]];
        const dx = j3[0]-m2[0], dy = j3[1]-m2[1], d = Math.hypot(dx, dy); if (d < 1e-9) continue;
        const aa = (d*d + l2*l2 - l3*l3) / (2*d), hsq = l2*l2 - aa*aa; if (hsq < -1e-2) continue;
        const h = Math.sqrt(Math.max(hsq, 0)), vx = dx/d, vy = dy/d;
        for (const s of [1, -1]) {
          const j1 = [m2[0] + aa*vx - s*h*vy, m2[1] + aa*vy + s*h*vx];
          if (!isCrossed(m1, m2, j1, j2) || !barSideOk(j1, j2, j3)) continue;
          const c = complete(m1, m2, m3, j1, j2, j3, g); if (!c) continue;
          const score = Math.abs(normDeg(c.theta1 - ref.m1)) + Math.abs(normDeg(c.theta2 - ref.m2));
          if (score < bestScore) { best = c; bestScore = score; }
        }
      }
      return best;
    }

  function partStyle(name) { // [color, roughness, metalness], as the motion-study viewer
    const t = name.toLowerCase();
    if (t.endsWith('.step')) {
      if (t.includes('insert')) return [0x2f5d9e, 0.7, 0];
      if (t.includes('foam') || t.includes('headrest.') || t.includes('armrest_pad') || t.includes('cushion_lower')) return [0x33363b, 0.85, 0];
      if (/grip|knob|handle|button|cover|belt|switch/.test(t)) return [0x4a4e55, 0.6, 0.2];
      return [0x8c9299, 0.5, 0.6];
    }
    if (t.includes('phu-25h-110')) return [0x2f5d9e, 0.45, 0.3];
    if (t.includes('phu-25h stator')) return [0x27497a, 0.5, 0.3];
    if (t.includes('phu-25h rotor')) return [0x8fb3ea, 0.45, 0.4];
    if (t.includes('rmd')) return [0x33363b, 0.6, 0.3];
    if (t.includes('linkage')) return [0xd8792a, 0.55, 0.4];
    if (t.includes('lazy suzan inner race') || t.includes('lazy suzan plastic')) return [0xa8adb6, 0.5, 0.5];
    if (/lazy suzan|ring gear|middle bracket|motor mount|gas spring mount/.test(t)) return [0x8c9299, 0.5, 0.6];
    if (/gas spring|piston|rod |clevis/.test(t)) return [0x4a4e55, 0.5, 0.5];
    if (t.includes('spur gear')) return [0x9a9fa6, 0.45, 0.6];
    if (/spacer|bearing|shoulder/.test(t)) return [0xa8adb6, 0.4, 0.7];
    if (/screw|nut/.test(t)) return [0x5f6368, 0.5, 0.6];
    return [0x6f7580, 0.5, 0.6];
  }
  
  const V = (a, z = 0) => new THREE.Vector3(a[0], a[1], a.length > 2 ? a[2] : z);
  const Z = new THREE.Vector3(0, 0, 1), Y = new THREE.Vector3(0, 1, 0);
  function rotAbout(axis, deg, p) {
    const m = new THREE.Matrix4().makeRotationAxis(axis, deg * DEG);
    const q = p.clone().applyMatrix4(m);
    return m.setPosition(p.clone().sub(q));
  }
  const J = S.joints, A = V(J.A), B = V(J.B), J1 = V(J.J1), J2 = V(J.J2), J3 = V(J.J3), E = V(J.E);
  const seatAxis = new THREE.Vector3(S.axes.seat[0], 0, S.axes.seat[1]);
  const springs = S.springs.map((s) => ({...s, pA: V(s.pA), pB: V(s.pB)}));
  const angDeg = (from, to) => Math.atan2(to.y - from.y, to.x - from.x) / DEG;
  // crank angles at the CAD pose (thA = thB = 0), as firmware angles: theta = 180 - viewer angle
  const THETA1_CAD = 180 - angDeg(A, J1), THETA2_CAD = 180 - angDeg(B, J3);
  
  function linkFit(p0, q0, p1, q1) { // the rigid motion taking segment p0-q0 to p1-q1 (in-plane)
    const d = angDeg(p0, q0) - angDeg(p1, q1);
    return new THREE.Matrix4().makeTranslation(p1.x - p0.x, p1.y - p0.y, 0).multiply(rotAbout(Z, -d, p0));
  }
  function solve(pose) { // pose: {thA, thB, tilt, swS} -> group matrices, or null (does not close)
    const M = {G: new THREE.Matrix4(), L1: rotAbout(Z, pose.thA, A), L2: rotAbout(Z, pose.thB, B)};
    const p1 = J1.clone().applyMatrix4(M.L1), p3 = J3.clone().applyMatrix4(M.L2);
    const d = p3.distanceTo(p1), l14 = S.lens.l14, l3 = S.lens.l3;
    const a = (l14 * l14 - l3 * l3 + d * d) / (2 * d), h2 = l14 * l14 - a * a;
    if (h2 < 0 || d < 1e-6) return null;
    const u = p3.clone().sub(p1).divideScalar(d), n = new THREE.Vector3(-u.y, u.x, 0).multiplyScalar(S.branch);
    const pin = p1.clone().add(u.multiplyScalar(a)).add(n.multiplyScalar(Math.sqrt(h2)));
    M.L4 = linkFit(J1, J2, p1, pin);
    M.L3 = linkFit(J3, J2, p3, pin);
    const e = E.clone().applyMatrix4(M.L4);
    M.T = rotAbout(Z, -(pose.tilt || 0), e).multiply(new THREE.Matrix4().makeTranslation(e.x - E.x, e.y - E.y, 0));
    const axis = seatAxis.clone().applyMatrix4(M.T); axis.y = 0;
    M.SEAT = rotAbout(Y, pose.swS || 0, axis).multiply(M.T);
    const pc = V(S.pinions.seat.centre).applyMatrix4(M.T); pc.y = 0;
    M.PIN_seatB = rotAbout(Y, (pose.swS || 0) * S.pinions.seat.ratio, pc).multiply(M.T);
    M.__ring = V(S.frame.seatRing).applyMatrix4(M.T); // swivel ring centre (for the handle)
    return M;
  }
  // firmware angles -> viewer pose
  function toPose(m) {
    return m ? {thA: (180 - m.theta1) - (180 - THETA1_CAD), thB: (180 - m.theta2) - (180 - THETA2_CAD),
                tilt: m.tilt || 0, swS: Number.isFinite(m.swivel) ? m.swivel : 0} : null;
  }
  
  
  // the console's x_rel / y_rel (mm from the CAD home, plate (66, 360)) -> the 3D pose
  const CAD_HOME = [66, 360 - 151.5];
  function poseAt(xRel, yRel, swivelDeg) {
    const s = solveIk(xRel + CAD_HOME[0], yRel + CAD_HOME[1], geometry, reference);
    return s ? toPose({theta1: s.theta1, theta2: s.theta2, tilt: 0, swivel: swivelDeg}) : null;
  }
  return {solve, toPose, poseAt, partStyle, THETA1_CAD, THETA2_CAD, MOVING: new Set(['L1', 'L2', 'L3', 'L4', 'T', 'SEAT', 'PIN_seatB', 'SPRING']), springs, rotAbout, Z};
}
