"""Reusable interactive 3D MuJoCo viewer for exported UNITE models on PoBasketballUnreal's basketball court.

    uv run python -m streetball.unite_court_viewer --creature go2 --brain go2_walk_v1
    uv run python -m streetball.unite_court_viewer --creature go2 --brain go2_walk_v1 --headless 35
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import math
import pathlib
import re
import sys
import tempfile
import time

import mujoco
import numpy as np
import onnxruntime as ort

REPO = pathlib.Path(__file__).resolve().parents[2]
COURT_SRC = REPO / "sim" / "assets" / "court.xml"
BRAINS_DIR = REPO / "unite" / "brains"

CONES = {0: "pyramidal", 1: "elliptic"}


def _resolve_creature_dir(creature: str) -> pathlib.Path:
    local_dir = REPO / "unite" / "models" / creature
    if (local_dir / "contract.json").is_file():
        return local_dir
    sibling_dir = REPO.parent / "PoPunkouterSoftware" / "unite" / "creatures" / creature
    if (sibling_dir / "contract.json").is_file():
        return sibling_dir
    raise SystemExit(f"Could not find contract.json for '{creature}' in {local_dir} or {sibling_dir}")


def _resolve_brain_dir(creature: str, brain: str | None) -> pathlib.Path:
    if brain:
        bdir = BRAINS_DIR / brain
        if not (bdir / "policy.onnx").is_file():
            raise SystemExit(f"Missing policy.onnx in {bdir}")
        return bdir
    for candidate in sorted(BRAINS_DIR.iterdir()):
        sc = candidate / "policy.json"
        onnx = candidate / "policy.onnx"
        if sc.is_file() and onnx.is_file():
            meta = json.loads(sc.read_text(encoding="utf-8"))
            if meta.get("creature") == creature:
                return candidate
    raise SystemExit(f"No exported brain found for creature '{creature}' in {BRAINS_DIR}")


def _load_runtime(creature: str):
    for rel in (REPO / "sim" / "unite" / f"{creature}.gen.py", REPO / "unite" / f"{creature}.gen.py"):
        if rel.is_file():
            spec = importlib.util.spec_from_file_location(f"unite_gen_{creature}", rel)
            assert spec and spec.loader
            mod = importlib.util.module_from_spec(spec)
            sys.modules[spec.name] = mod
            spec.loader.exec_module(mod)
            return mod, rel
    raise SystemExit(f"No generated Python runtime found for '{creature}' in sim/unite/ or unite/")


def _load_command_ranges(brain_dir: pathlib.Path) -> tuple[tuple[float, float], tuple[float, float], tuple[float, float]]:
    card_path = brain_dir / "policy.training.json"
    default = ((-0.4, 0.8), (-0.3, 0.3), (-0.5, 0.5))
    if not card_path.is_file():
        return default
    try:
        card = json.loads(card_path.read_text(encoding="utf-8"))
        ranges = (card.get("skill") or {}).get("command_ranges") or {}
        vx = tuple(float(x) for x in ranges.get("vx", default[0]))
        vy = tuple(float(x) for x in ranges.get("vy", default[1]))
        wz = tuple(float(x) for x in ranges.get("wz", default[2]))
        return ((vx[0], vx[1]), (vy[0], vy[1]), (wz[0], wz[1]))
    except Exception:
        return default


def _build_host_xml(creature_dir: pathlib.Path, contract: dict, tmp: pathlib.Path) -> pathlib.Path:
    court_text = COURT_SRC.read_text(encoding="utf-8")
    court_text = re.sub(r'\s*<pair\s+name="ball_palm_[lr]"[^>]*/>', "", court_text)
    court_text = re.sub(r"\s*<option\s+[^>]*/>", "", court_text, count=1)
    court_text = court_text.replace('<geom name="floor"', '<geom name="floor" priority="2" condim="3"', 1)
    guest_court = tmp / f"court_guest_{contract['creature']}.xml"
    guest_court.write_text(court_text, encoding="utf-8")

    o = contract["physics"]["option"]
    host = tmp / f"court_with_{contract['creature']}.xml"
    host.write_text(
        f"""<mujoco model="court_with_{contract['creature']}">
  <compiler angle="radian" autolimits="true"/>
  <visual>
    <headlight ambient="0.45 0.45 0.48" diffuse="0.7 0.7 0.7" specular="0.2 0.2 0.2"/>
  </visual>
  <include file="{guest_court.as_posix()}"/>
  <include file="{(creature_dir / 'creature.xml').as_posix()}"/>
  <option timestep="0.002" integrator="implicitfast" cone="{CONES[int(o['cone'])]}"
    solver="Newton" jacobian="auto" iterations="10" ls_iterations="20"
    impratio="1" tolerance="1e-8" gravity="{' '.join(f'{g:g}' for g in o['gravity'])}"/>
</mujoco>
""",
        encoding="utf-8",
    )
    return host


def build_perimeter_waypoints(
    half_x: float = 11.2,
    half_y: float = 7.4,
    radius: float = 3.2,
    n_samples: int = 160,
) -> np.ndarray:
    """Build evenly spaced counter-clockwise (x, y) waypoints around a rounded-rectangle court perimeter."""
    r = min(radius, half_x - 0.5, half_y - 0.5)
    ix = half_x - r
    iy = half_y - r
    segments: list[tuple[float, float]] = []

    def add_line(p0, p1, count: int):
        for k in range(count):
            t = k / count
            segments.append((p0[0] + (p1[0] - p0[0]) * t, p0[1] + (p1[1] - p0[1]) * t))

    def add_arc(cx, cy, a0, a1, count: int):
        for k in range(count):
            a = a0 + (a1 - a0) * (k / count)
            segments.append((cx + r * math.cos(a), cy + r * math.sin(a)))

    add_line((-ix, -half_y), (ix, -half_y), 80)
    add_arc(ix, -iy, -math.pi / 2, 0.0, 32)
    add_line((half_x, -iy), (half_x, iy), 40)
    add_arc(ix, iy, 0.0, math.pi / 2, 32)
    add_line((ix, half_y), (-ix, half_y), 80)
    add_arc(-ix, iy, math.pi / 2, math.pi, 32)
    add_line((-half_x, iy), (-half_x, -iy), 40)
    add_arc(-ix, -iy, math.pi, 1.5 * math.pi, 32)

    pts = np.asarray(segments, dtype=np.float64)
    closed = np.vstack([pts, pts[0]])
    diffs = np.linalg.norm(np.diff(closed, axis=0), axis=1)
    s = np.concatenate([[0.0], np.cumsum(diffs)])
    total = float(s[-1])
    targets = np.linspace(0.0, total, n_samples, endpoint=False)
    xs = np.interp(targets, s, closed[:, 0])
    ys = np.interp(targets, s, closed[:, 1])
    return np.column_stack([xs, ys])


def _quat_yaw(q) -> float:
    w, x, y, z = float(q[0]), float(q[1]), float(q[2]), float(q[3])
    return math.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z))


def _wrap_angle(a: float) -> float:
    return math.atan2(math.sin(a), math.cos(a))


def _clamp(v: float, bounds: tuple[float, float]) -> float:
    return max(bounds[0], min(bounds[1], v))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="View an exported UNITE model on PoBasketballUnreal's basketball court.")
    ap.add_argument("--creature", default="go2")
    ap.add_argument("--brain", default=None)
    ap.add_argument("--mode", choices=("perimeter", "wander", "manual"), default="perimeter")
    ap.add_argument("--half-x", type=float, default=11.2)
    ap.add_argument("--half-y", type=float, default=7.4)
    ap.add_argument("--radius", type=float, default=3.2)
    ap.add_argument("--speed", type=float, default=0.78)
    ap.add_argument("--headless", type=float, default=0.0, help="Run headless for N seconds and exit 0 iff falls == 0.")
    args = ap.parse_args(argv)

    creature_dir = _resolve_creature_dir(args.creature)
    brain_dir = _resolve_brain_dir(args.creature, args.brain)
    rt, rt_path = _load_runtime(args.creature)
    contract = json.loads((creature_dir / "contract.json").read_text(encoding="utf-8"))
    sidecar = json.loads((brain_dir / "policy.json").read_text(encoding="utf-8"))
    problems = rt.verify_sidecar(sidecar, require_portable=True)
    if problems:
        print(f"REFUSED: {problems}", file=sys.stderr)
        return 1
    vx_bounds, vy_bounds, wz_bounds = _load_command_ranges(brain_dir)
    cruise_vx = _clamp(args.speed, vx_bounds)
    print(
        f"[OK] {brain_dir.name} ({args.creature}) via {rt_path.relative_to(REPO)} "
        f"(interface={rt.INTERFACE_SHA256_16}, vx={vx_bounds}, wz={wz_bounds})",
        flush=True,
    )

    sess = ort.InferenceSession(str(brain_dir / "policy.onnx"), providers=["CPUExecutionProvider"])
    in_name = sess.get_inputs()[0].name

    with tempfile.TemporaryDirectory() as td:
        host_xml = _build_host_xml(creature_dir, contract, pathlib.Path(td))
        m = mujoco.MjModel.from_xml_path(str(host_xml))
    d = mujoco.MjData(m)

    ball_j = mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_JOINT, "ball")
    ball_q = int(m.jnt_qposadr[ball_j]) if ball_j >= 0 else -1

    root_body = mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_BODY, contract["morphology"]["root_body"])
    root_j = next(
        j
        for j in range(m.njnt)
        if int(m.jnt_bodyid[j]) == root_body and int(m.jnt_type[j]) == int(mujoco.mjtJoint.mjJNT_FREE)
    )
    rq = int(m.jnt_qposadr[root_j])
    rv = int(m.jnt_dofadr[root_j])

    joint_q, joint_v, act_by_joint = {}, {}, {}
    for j in contract["morphology"]["joints"]:
        jn = j["name"]
        jid = mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_JOINT, jn)
        joint_q[jn] = int(m.jnt_qposadr[jid])
        joint_v[jn] = int(m.jnt_dofadr[jid])
        act_by_joint[jn] = mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_ACTUATOR, j["actuator"])

    home_z = float((contract.get("locomotion") or {}).get("body_scale_m") or 0.27)
    if (creature_dir / "scene.xml").is_file():
        sm = mujoco.MjModel.from_xml_path(str(creature_dir / "scene.xml"))
        if sm.nkey > 0 and sm.nq >= 3:
            home_z = float(sm.key_qpos[0][2])
    fall_z = 0.50 * home_z

    waypoints = build_perimeter_waypoints(args.half_x, args.half_y, args.radius, n_samples=160)
    n_wp = len(waypoints)
    lookahead_idx = 8
    substeps = max(1, int(round(rt.CONTROL_DT / float(m.opt.timestep))))

    prev_action = np.zeros(rt.N_ACTION, dtype=np.float32)
    gait_phase = 0.0
    state = {
        "mode": args.mode,
        "vx": cruise_vx,
        "vy": 0.0,
        "wz": 0.0,
        "reset_requested": False,
        "passed_half": False,
        "laps": 0,
        "prev_near": 0,
        "falls": 0,
    }

    def reset_scene() -> None:
        nonlocal prev_action, gait_phase
        mujoco.mj_resetData(m, d)
        if ball_q >= 0:
            d.qpos[ball_q : ball_q + 7] = [1.0, -0.6, 0.1205, 1.0, 0.0, 0.0, 0.0]
        spawn_y = -args.half_y if args.mode == "perimeter" else -0.1
        spawn_x = -2.0 if args.mode == "perimeter" else -1.2
        d.qpos[rq : rq + 7] = [spawn_x, spawn_y, home_z, 1.0, 0.0, 0.0, 0.0]
        for i, jn in enumerate(rt.ROLE_JOINT_NAMES):
            if rt.ROLE_MASK[i]:
                d.qpos[joint_q[jn]] = rt.ROLE_DEFAULTS[i]
                d.ctrl[act_by_joint[jn]] = rt.ROLE_DEFAULTS[i]
        mujoco.mj_forward(m, d)
        prev_action = np.zeros(rt.N_ACTION, dtype=np.float32)
        gait_phase = 0.0
        state["passed_half"] = False
        state["prev_near"] = int(np.argmin(np.sum((waypoints - d.qpos[rq : rq + 2]) ** 2, axis=1)))

    def compute_cmd(x: float, y: float, quat: list[float]) -> tuple[float, float, float]:
        if state["mode"] == "perimeter":
            dists = np.sum((waypoints - np.array([x, y])) ** 2, axis=1)
            i_near = int(np.argmin(dists))
            if i_near > n_wp // 2:
                state["passed_half"] = True
            if state["passed_half"] and i_near < state["prev_near"] and i_near < 10:
                state["laps"] += 1
                state["passed_half"] = False
                print(f"[LAP] Completed lap {state['laps']}", flush=True)
            state["prev_near"] = i_near

            tx, ty = waypoints[(i_near + lookahead_idx) % n_wp]
            err = _wrap_angle(math.atan2(ty - y, tx - x) - _quat_yaw(quat))
            wz = _clamp(1.15 * err, wz_bounds)
            vx = _clamp(cruise_vx - 0.40 * abs(err), (min(0.35, cruise_vx), cruise_vx))
            return (vx, 0.0, wz)
        if state["mode"] == "wander":
            vx = min(0.45, cruise_vx)
            wz = 0.0
            if abs(x) > args.half_x - 0.7 or abs(y) > args.half_y - 0.9:
                err = _wrap_angle(math.atan2(-y, -x) - _quat_yaw(quat))
                wz = _clamp(1.2 * err, wz_bounds)
            return (vx, 0.0, wz)
        return (state["vx"], state["vy"], state["wz"])

    def step_once() -> tuple[float, float, float, bool]:
        nonlocal prev_action, gait_phase
        x, y, z = float(d.qpos[rq]), float(d.qpos[rq + 1]), float(d.qpos[rq + 2])
        quat = [float(v) for v in d.qpos[rq + 3 : rq + 7]]
        _, _, gz = rt.projected_gravity(quat)
        fell = z < fall_z or gz > -0.3
        if fell:
            state["falls"] += 1
            return x, y, z, True

        cmd = compute_cmd(x, y, quat)
        joint_pos = {jn: float(d.qpos[joint_q[jn]]) for jn in rt.ROLE_JOINT_NAMES if jn in joint_q}
        joint_vel = {jn: float(d.qvel[joint_v[jn]]) for jn in rt.ROLE_JOINT_NAMES if jn in joint_v}
        angvel = [float(v) for v in d.qvel[rv + 3 : rv + 6]]

        obs = rt.build_obs(
            joint_pos=joint_pos,
            joint_vel=joint_vel,
            pelvis_quat=quat,
            pelvis_angvel=angvel,
            prev_action=prev_action,
            command=cmd,
            gait_phase=gait_phase,
        )
        raw = sess.run(None, {in_name: np.asarray(obs, dtype=np.float32).reshape(1, -1)})[0].reshape(-1)
        for jn, val in rt.map_action(raw).items():
            d.ctrl[act_by_joint[jn]] = val
        for _ in range(substeps):
            mujoco.mj_step(m, d)
        prev_action = np.clip(raw.astype(np.float32), rt.ACTION_CLIP_LO, rt.ACTION_CLIP_HI)
        gait_phase = (gait_phase + rt.CONTROL_DT / 0.8) % 1.0
        return float(d.qpos[rq]), float(d.qpos[rq + 1]), float(d.qpos[rq + 2]), False

    reset_scene()

    if args.headless > 0:
        n_steps = int(round(args.headless / rt.CONTROL_DT))
        prev_xy = d.qpos[rq : rq + 2].copy()
        path_m = 0.0
        max_x, max_y, min_x, min_y = float(prev_xy[0]), float(prev_xy[1]), float(prev_xy[0]), float(prev_xy[1])
        min_z, max_z = float(d.qpos[rq + 2]), float(d.qpos[rq + 2])
        max_err = 0.0
        for _ in range(n_steps):
            x, y, z, fell = step_once()
            if fell:
                print(f"[HEADLESS] FELL at x={x:.2f} y={y:.2f} z={z:.3f}", flush=True)
                reset_scene()
                prev_xy = d.qpos[rq : rq + 2].copy()
                continue
            xy = np.array([x, y])
            path_m += float(np.linalg.norm(xy - prev_xy))
            prev_xy = xy
            min_x, max_x = min(min_x, x), max(max_x, x)
            min_y, max_y = min(min_y, y), max(max_y, y)
            min_z, max_z = min(min_z, z), max(max_z, z)
            if args.mode == "perimeter":
                dists = np.linalg.norm(waypoints - xy, axis=1)
                max_err = max(max_err, float(np.min(dists)))
        avg_spd = path_m / args.headless
        print(
            f"[HEADLESS] {args.headless:.1f}s done: path={path_m:.2f}m avg_speed={avg_spd:.2f}m/s "
            f"x=[{min_x:.2f},{max_x:.2f}] y=[{min_y:.2f},{max_y:.2f}] z=[{min_z:.3f},{max_z:.3f}] "
            f"max_track_err={max_err:.2f}m laps={state['laps']} falls={state['falls']}",
            flush=True,
        )
        return 0 if state["falls"] == 0 else 1

    import mujoco.viewer as mj_viewer

    def on_key(keycode: int) -> None:
        if keycode in (ord("W"), ord("w")):
            state["mode"] = "manual"
            state["vx"] = _clamp(state["vx"] + 0.15, vx_bounds)
            print(f"[MANUAL] vx={state['vx']:.2f} vy={state['vy']:.2f} wz={state['wz']:.2f}", flush=True)
        elif keycode in (ord("S"), ord("s")):
            state["mode"] = "manual"
            state["vx"] = _clamp(state["vx"] - 0.15, vx_bounds)
            print(f"[MANUAL] vx={state['vx']:.2f} vy={state['vy']:.2f} wz={state['wz']:.2f}", flush=True)
        elif keycode in (ord("A"), ord("a")):
            state["mode"] = "manual"
            state["wz"] = _clamp(state["wz"] + 0.15, wz_bounds)
            print(f"[MANUAL] vx={state['vx']:.2f} vy={state['vy']:.2f} wz={state['wz']:.2f}", flush=True)
        elif keycode in (ord("D"), ord("d")):
            state["mode"] = "manual"
            state["wz"] = _clamp(state["wz"] - 0.15, wz_bounds)
            print(f"[MANUAL] vx={state['vx']:.2f} vy={state['vy']:.2f} wz={state['wz']:.2f}", flush=True)
        elif keycode in (ord("Q"), ord("q")):
            state["mode"] = "manual"
            state["vy"] = _clamp(state["vy"] + 0.10, vy_bounds)
            print(f"[MANUAL] vx={state['vx']:.2f} vy={state['vy']:.2f} wz={state['wz']:.2f}", flush=True)
        elif keycode in (ord("E"), ord("e")):
            state["mode"] = "manual"
            state["vy"] = _clamp(state["vy"] - 0.10, vy_bounds)
            print(f"[MANUAL] vx={state['vx']:.2f} vy={state['vy']:.2f} wz={state['wz']:.2f}", flush=True)
        elif keycode in (ord("G"), ord("g")):
            state["mode"] = "perimeter"
            state["vy"] = 0.0
            print("[PERIMETER] Non-stop court perimeter loop resumed", flush=True)
        elif keycode in (ord("R"), ord("r")):
            state["reset_requested"] = True
            print("[RESET] Resetting scene", flush=True)

    with mj_viewer.launch_passive(m, d, key_callback=on_key) as viewer:
        viewer.cam.type = mujoco.mjtCamera.mjCAMERA_FREE
        viewer.cam.azimuth = 18.0
        viewer.cam.elevation = -20.0
        viewer.cam.distance = 4.2
        viewer.cam.lookat[:] = [float(d.qpos[rq]) + 0.8, float(d.qpos[rq + 1]), 0.35]
        print(
            f"[VIEWER] Live window open ({args.creature} / {brain_dir.name}, mode={args.mode}). "
            "Controls: W/S fwd/back, A/D turn, Q/E strafe, G resume loop, R reset.",
            flush=True,
        )
        while viewer.is_running():
            t0 = time.perf_counter()
            if state["reset_requested"]:
                state["reset_requested"] = False
                reset_scene()
            _, _, _, fell = step_once()
            if fell:
                print("[AUTO-RESET] Creature fell; resetting.", flush=True)
                reset_scene()
            viewer.cam.lookat[0] += (float(d.qpos[rq]) - viewer.cam.lookat[0]) * 0.12
            viewer.cam.lookat[1] += (float(d.qpos[rq + 1]) - viewer.cam.lookat[1]) * 0.12
            viewer.sync()
            wait = rt.CONTROL_DT - (time.perf_counter() - t0)
            if wait > 0:
                time.sleep(wait)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
