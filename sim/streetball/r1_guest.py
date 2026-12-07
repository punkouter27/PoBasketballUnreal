"""A guest creature on this app's court: the Unitree R1 driven by an UNCHANGED portable UNITE brain.

    uv run python -m streetball.r1_guest --policy ../unite/brains/r1_stand_v5_portable/policy.onnx
    ... --replay trace.npz   recompute obs + actions from another app's recorded sensor stream, compare to 1e-5

What is this app's, and what is the brain's:

* **This app's:** the court (``assets/court.xml``: floor, hoops, fence, ball), the role-interface builder
  (``streetball/role_obs.py`` RoleObs / RoleActionMap / for_policy -- the same code that drives the
  basketball humanoid), and the MuJoCo loop.
* **The brain's:** the ``.onnx`` + sidecar, read in place (never copied, never re-exported), and the R1
  creature + contract read from ``PoPunkouterSoftware/docs/unite`` (R26: read, never vendored).

The court is mounted without its two ball-palm contact pairs (they name the basketball humanoid's palms,
which this body does not have) and without its ``<option>``: the creature's contract physics is applied
instead and asserted after compile (R15). Nothing else about the court changes.

Scenario: stand ``--seconds`` with a base push every 5 s. Fall = pelvis below 0.55 x home or |g_z| < 0.3.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import subprocess
import sys
import tempfile

import mujoco
import numpy as np

from streetball import role_obs

ROOT = pathlib.Path(__file__).resolve().parents[1]
COURT = ROOT / "assets" / "court.xml"
CREATURE = "unitree_r1_a5"
CREATURE_DIR = role_obs.UNITE / "creatures" / CREATURE
VERIFY = role_obs.UNITE / "tools" / "verify_policy.py"
PUSHES = ((0.0, 0.5), (0.5, 0.0), (0.0, -0.5), (-0.5, 0.0))
SPAWN_XY = (-4.0, 0.0)  # on the court, clear of the ball and the hoops
INTEGRATORS = {0: "Euler", 1: "RK4", 2: "implicit", 3: "implicitfast"}
CONES = {0: "pyramidal", 1: "elliptic"}
SOLVERS = {0: "PGS", 1: "CG", 2: "Newton"}
JACOBIANS = {0: "dense", 1: "sparse", 2: "auto"}


def load_r1_contract() -> dict:
    p = CREATURE_DIR / "contract.json"
    if not p.is_file():
        raise SystemExit(f"no UNITE contract for {CREATURE} at {p}; stop and report (R28)")
    return json.loads(p.read_text(encoding="utf-8"))


def guest_court(tmp: pathlib.Path) -> pathlib.Path:
    """This app's court minus the humanoid-specific palm pairs and its own <option>."""
    text = COURT.read_text(encoding="utf-8")
    text = re.sub(r'\s*<pair name="ball_palm_[lr]"[^>]*/>', "", text)
    text = re.sub(r"\s*<option [^>]*/>", "", text, count=1)
    out = tmp / "court_guest.xml"
    out.write_text(text, encoding="utf-8")
    return out


def host_xml(contract: dict, court: pathlib.Path) -> str:
    o = contract["physics"]["option"]
    joints = {j["name"]: j for j in contract["morphology"]["joints"]}
    key = []
    root_z = float(contract["morphology"]["bodies"][contract["morphology"]["root_body"]]["pos"][2])
    for n in contract["morphology"]["qpos_names"]:
        if n.endswith("[0]"):
            key.append(SPAWN_XY[0])
        elif n.endswith("[1]"):
            key.append(SPAWN_XY[1])
        elif n.endswith("[2]"):
            key.append(root_z)
        elif n.endswith("[3]"):
            key.append(1.0)
        elif n[-3:] in ("[4]", "[5]", "[6]"):
            key.append(0.0)
        else:
            key.append(float(joints[n].get("default") or 0.0))
    ball = [1.0, -0.6, 0.1205, 1, 0, 0, 0]  # court.xml ball body pos, at rest
    return f"""<mujoco model="court_with_{CREATURE}">
  <compiler angle="radian" autolimits="true"/>
  <include file="{court.as_posix()}"/>
  <include file="{(CREATURE_DIR / "creature.xml").as_posix()}"/>
  <option timestep="{o["timestep"]:g}" integrator="{INTEGRATORS[int(o["integrator"])]}" cone="{CONES[int(o["cone"])]}"
    solver="{SOLVERS[int(o["solver"])]}" jacobian="{JACOBIANS[int(o["jacobian"])]}" iterations="{int(o["iterations"])}"
    ls_iterations="{int(o["ls_iterations"])}" impratio="{o["impratio"]:g}" tolerance="{o["tolerance"]:g}"
    gravity="{" ".join(f"{g:g}" for g in o["gravity"])}"/>
  <keyframe><key name="home" qpos="{" ".join(f"{v:.6g}" for v in ball + key)}"/></keyframe>
</mujoco>
"""


def assert_physics(m, contract):
    """R15: the contract's solver settings survived the include."""
    o = contract["physics"]["option"]
    got = {
        "timestep": m.opt.timestep,
        "integrator": int(m.opt.integrator),
        "cone": int(m.opt.cone),
        "solver": int(m.opt.solver),
        "iterations": int(m.opt.iterations),
        "ls_iterations": int(m.opt.ls_iterations),
        "gravity": list(m.opt.gravity),
    }
    for k, v in got.items():
        want = o[k]
        if (list(v) != list(want)) if isinstance(v, list) else abs(float(v) - float(want)) > 1e-12:
            raise SystemExit(f"R15: model {k} = {v}, contract says {want}")


class Onnx:
    def __init__(self, path: pathlib.Path):
        import onnxruntime as ort

        self.path = path
        self.session = ort.InferenceSession(str(path), providers=["CPUExecutionProvider"])
        self.input_name = self.session.get_inputs()[0].name
        self.num_obs = int(self.session.get_inputs()[0].shape[-1])
        self.num_actions = int(self.session.get_outputs()[0].shape[-1])

    def act(self, obs):
        out = self.session.run(None, {self.input_name: np.asarray(obs, np.float32).reshape(1, -1)})[0]
        return np.asarray(out, np.float32).reshape(-1)


def joint_tables(m, names):
    qadr = np.array([m.jnt_qposadr[mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_JOINT, n)] for n in names])
    vadr = np.array([m.jnt_dofadr[mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_JOINT, n)] for n in names])
    return qadr, vadr


def run(policy: pathlib.Path, seconds: float) -> dict:
    c = load_r1_contract()
    with tempfile.TemporaryDirectory() as td:
        xml = pathlib.Path(td) / "host.xml"
        xml.write_text(host_xml(c, guest_court(pathlib.Path(td))), encoding="utf-8")
        m = mujoco.MjModel.from_xml_path(str(xml))
    assert_physics(m, c)
    d = mujoco.MjData(m)
    mujoco.mj_resetDataKeyframe(m, d, 0)
    mujoco.mj_forward(m, d)
    names = [j["name"] for j in c["morphology"]["joints"]]
    nn = Onnx(policy)
    iface = role_obs.for_policy(nn, names, c)  # R14: refuses on any sidecar mismatch
    qadr, vadr = joint_tables(m, names)
    fj = mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_JOINT, "floating_base_joint")
    rq, rv = int(m.jnt_qposadr[fj]), int(m.jnt_dofadr[fj])
    act_ids = np.array(
        [mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_ACTUATOR, j["actuator"]) for j in c["morphology"]["joints"]]
    )
    dec, dt = int(c["physics"]["decimation"]), float(c["physics"]["control_dt"])
    home_z = float(d.qpos[rq + 2])
    xy0 = d.qpos[rq : rq + 2].copy()
    prev = np.zeros(iface.n_action, np.float32)
    cmd = (0.0, 0.0, 0.0)
    falls, fallen, worst_tilt = 0, False, 0.0
    steps = int(round(seconds / dt))
    every = int(round(5.0 / dt))
    for k in range(steps):
        if k > 0 and k % every == 0:
            dv = PUSHES[(k // every - 1) % len(PUSHES)]
            d.qvel[rv] += dv[0]
            d.qvel[rv + 1] += dv[1]
        state = role_obs.RoleState.from_mjdata(d, qadr, vadr, rq, rv)
        a = nn.act(iface.build(state, prev, cmd, k * dt))
        d.ctrl[act_ids] = iface.targets(a)
        for _ in range(dec):
            mujoco.mj_step(m, d)
        prev = a
        g = role_obs.projected_gravity(d.qpos[rq + 3 : rq + 7])
        worst_tilt = max(worst_tilt, float(np.degrees(np.arccos(np.clip(-g[2], -1, 1)))))
        down = d.qpos[rq + 2] < 0.55 * home_z or abs(g[2]) < 0.3
        if down and not fallen:
            falls += 1
        fallen = bool(down)
    return {
        "app": "PoBasketballUnreal",
        "runtime": "streetball/role_obs.py (RoleObs, RoleActionMap, for_policy) + mujoco",
        "scene": "assets/court.xml (minus the two humanoid palm pairs) + UNITE unitree_r1_a5 creature",
        "floor": {
            "friction": [float(x) for x in m.geom_friction[mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_GEOM, "floor")]],
            "condim": int(m.geom_condim[mujoco.mj_name2id(m, mujoco.mjtObj.mjOBJ_GEOM, "floor")]),
        },
        "policy": str(policy),
        "policy_sha256": hashlib.sha256(policy.read_bytes()).hexdigest(),
        "trained_for": iface.trained_for,
        "foreign": iface.foreign,
        "seconds": seconds,
        "pushes_mps": [list(p) for p in PUSHES],
        "falls": falls,
        "standing_at_end": not fallen,
        "height_start_end": [round(home_z, 3), round(float(d.qpos[rq + 2]), 3)],
        "worst_tilt_deg": round(worst_tilt, 2),
        "drift_m": round(float(np.linalg.norm(d.qpos[rq : rq + 2] - xy0)), 3),
    }


def replay(policy: pathlib.Path, trace: pathlib.Path) -> dict:
    """Same sensor stream -> same 131 floats -> same 28 actions, in this app's code."""
    c = load_r1_contract()
    z = np.load(trace)
    names = [str(n) for n in z["joint_names"]]
    nn = Onnx(policy)
    iface = role_obs.for_policy(nn, names, c)
    obs_err = act_err = 0.0
    for i in range(z["obs"].shape[0]):
        s = role_obs.RoleState(q=z["q"][i], dq=z["dq"][i], imu_quat=z["quat"][i], gyro=z["gyro"][i])
        obs = iface.build(s, z["prev"][i], (0.0, 0.0, 0.0), float(z["t"][i])).copy()
        obs_err = max(obs_err, float(np.abs(obs - z["obs"][i]).max()))
        act_err = max(act_err, float(np.abs(nn.act(obs) - z["act"][i]).max()))
    return {
        "replayed_steps": int(z["obs"].shape[0]),
        "max_obs_diff": obs_err,
        "max_action_diff": act_err,
        "identical_to_1e-5": bool(obs_err < 1e-5 and act_err < 1e-5),
    }


def verify_portable(policy: pathlib.Path) -> dict:
    r = subprocess.run(
        [sys.executable, str(VERIFY), str(policy), "--creature", CREATURE, "--verify-sidecar", "--require-portable"],
        capture_output=True,
        text=True,
    )
    return {"exit": r.returncode, "output": (r.stdout + r.stderr).strip().splitlines()[-6:]}


def main() -> int:
    ap = argparse.ArgumentParser(description="Drive the UNITE R1 on this app's court with an unchanged brain")
    ap.add_argument("--policy", required=True, type=pathlib.Path)
    ap.add_argument("--seconds", type=float, default=30.0)
    ap.add_argument("--replay", type=pathlib.Path, help="trace.npz recorded by another app")
    ap.add_argument("--json", type=pathlib.Path)
    a = ap.parse_args()
    try:
        res = run(a.policy, a.seconds)
        if a.replay:
            res["replay"] = replay(a.policy, a.replay)
    except role_obs.ContractMismatch as exc:
        print(f"REFUSED: {exc}")
        return 1
    res["verify_portable"] = verify_portable(a.policy)
    print(json.dumps(res, indent=2))
    if a.json:
        a.json.parent.mkdir(parents=True, exist_ok=True)
        a.json.write_text(json.dumps(res, indent=2) + "\n", encoding="utf-8")
    ok = res["falls"] == 0 and res.get("replay", {}).get("identical_to_1e-5", True)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
