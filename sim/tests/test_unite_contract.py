"""UNITE v3.2 contract lock, world envelope, and strict ONNX / training-ownership guards (R1, R10, R14, R22, R23, R26, R37, R39, R46, R52)."""

from __future__ import annotations

import hashlib
import json
import pathlib
import shutil
import subprocess
import sys

import pytest

REPO = pathlib.Path(__file__).resolve().parents[2]
UNITE = REPO.parent / "PoPunkouterSoftware" / "docs" / "unite"
LOCK_PATH = REPO / "contracts.lock.json"
APP_PATH = REPO / "unite.app.json"
WORLD_PATH = REPO / "world.json"
REGISTRY_PATH = REPO / "agents" / "registry.json"
GITATTR_PATH = REPO / ".gitattributes"
BRAINS_DIR = REPO / "unite" / "brains"


def _sha256(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def test_contracts_lock_is_v3_unitree_r1_a5():
    assert LOCK_PATH.is_file(), "contracts.lock.json is missing (RULES.md Part 1)"
    lock = json.loads(LOCK_PATH.read_text(encoding="utf-8"))
    assert lock["lock_version"] == 2
    by_id = {c["id"]: c for c in lock["creatures"]}
    assert "unitree_r1_a5" in by_id
    r1 = by_id["unitree_r1_a5"]
    assert r1["contract_version"] == 3
    assert r1["n_obs"] == 131 and r1["n_action"] == 28
    assert r1["mujoco"] == "4.1.0"
    assert r1["hashes"]["interface_sha256_16"] == "baa53c0e2ab34bc8"


def test_unite_app_json_and_gitattributes():
    assert APP_PATH.is_file(), "unite.app.json is missing"
    app = json.loads(APP_PATH.read_text(encoding="utf-8"))
    assert app["brains_dir"] == "unite/brains"
    assert app["out_dir"] == "sim/unite"
    assert (REPO / "sim" / "unite" / "unitree_r1_a5.gen.py").is_file()
    assert "unite/brains/** -text" in GITATTR_PATH.read_text(encoding="utf-8")


@pytest.mark.skipif(not UNITE.is_dir(), reason="PoPunkouterSoftware/docs/unite is not present in this checkout")
def test_adopt_creature_drift_check():
    adopt = UNITE / "tools" / "adopt_creature.py"
    for out_dir in ("unreal/PoBasketballUnreal/Source/PoBasketballUnreal/Unite", "sim/unite"):
        proc = subprocess.run(
            [sys.executable, str(adopt), "--check", "--repo", str(REPO), "--out-dir", out_dir],
            capture_output=True,
            text=True,
            check=False,
        )
        assert proc.returncode == 0, f"adopt_creature --check failed for {out_dir}:\n{proc.stdout}\n{proc.stderr}"


@pytest.mark.skipif(not UNITE.is_dir(), reason="PoPunkouterSoftware/docs/unite is not present in this checkout")
def test_world_json_inside_real_earth_envelope():
    assert WORLD_PATH.is_file(), "world.json is missing (RULES.md R37)"
    checker = UNITE / "tools" / "check_training.py"
    proc = subprocess.run(
        [sys.executable, str(checker), "world", str(WORLD_PATH)],
        capture_output=True,
        text=True,
        check=False,
    )
    assert proc.returncode == 0, f"check_training.py world failed:\n{proc.stdout}\n{proc.stderr}"
    assert "WORLD INSIDE ENVELOPE" in proc.stdout


def test_every_repo_onnx_is_unite_v3_portable_under_unite_brains():
    """Every .onnx in the repo must live under unite/brains/<brain>/policy.onnx and pass UNITE v3 portable checks."""
    assert REGISTRY_PATH.is_file(), "agents/registry.json is missing"
    reg = json.loads(REGISTRY_PATH.read_text(encoding="utf-8"))
    reg_by_path = {p["path"].replace("\\", "/"): p for p in reg.get("policies", [])}
    lock = json.loads(LOCK_PATH.read_text(encoding="utf-8"))
    locked_ifaces = {c["hashes"]["interface_sha256"] for c in lock["creatures"]}

    venv_roots = {".venv", "sim/.venv", "node_modules"}
    found: list[pathlib.Path] = []
    for onnx in sorted(REPO.rglob("*.onnx")):
        rel = onnx.relative_to(REPO).as_posix()
        if any(rel.startswith(v + "/") or rel == v for v in venv_roots):
            continue
        found.append(onnx)

    rels = {p.relative_to(REPO).as_posix() for p in found}
    assert {
        "unite/brains/r1_stand_v5_portable/policy.onnx",
        "unite/brains/r1_walk_v12_portable/policy.onnx",
    } <= rels, f"expected UNITE v3 release brains missing; found: {sorted(rels)}"

    bad: list[str] = []
    verify_tool = UNITE / "tools" / "verify_policy.py"
    uv = shutil.which("uv")
    for onnx in found:
        rel = onnx.relative_to(REPO).as_posix()
        parts = pathlib.PurePosixPath(rel).parts
        if len(parts) != 4 or parts[0] != "unite" or parts[1] != "brains" or parts[3] != "policy.onnx":
            bad.append(f"{rel}: .onnx must live at unite/brains/<brain>/policy.onnx (R52)")
            continue
        pkg_dir = onnx.parent
        for req in ("policy.json", "policy.training.json", "train_log.csv"):
            if not (pkg_dir / req).is_file():
                bad.append(f"{rel}: missing required package file {req} (R39/R52)")
        sc_path = pkg_dir / "policy.json"
        card_path = pkg_dir / "policy.training.json"
        if not sc_path.is_file() or not card_path.is_file():
            continue
        sc = json.loads(sc_path.read_text(encoding="utf-8"))
        if int(sc.get("contract_version") or 0) != 3:
            bad.append(f"{rel}: contract_version={sc.get('contract_version')} != 3")
        if not sc.get("portable"):
            bad.append(f"{rel}: portable is not true (R41)")
        if sc.get("interface_sha256") not in locked_ifaces:
            bad.append(f"{rel}: interface_sha256 matches no locked creature")
        if sc.get("policy_sha256") != _sha256(onnx):
            bad.append(f"{rel}: policy_sha256 mismatch")
        if sc.get("training_card_sha256") != _sha256(card_path):
            bad.append(f"{rel}: training_card_sha256 mismatch")
        if rel not in reg_by_path or reg_by_path[rel].get("status") != "conforming":
            bad.append(f"{rel}: not registered as conforming in agents/registry.json")
        if verify_tool.is_file():
            cmd = (
                [uv, "run", "--project", str(UNITE / "tools"), "python", str(verify_tool)]
                if uv
                else [sys.executable, str(verify_tool)]
            )
            proc = subprocess.run(
                [
                    *cmd,
                    str(onnx),
                    "--creature",
                    sc["creature"],
                    "--verify-sidecar",
                    "--require-card",
                    "--require-portable",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            if proc.returncode != 0:
                bad.append(f"{rel}: verify_policy.py failed ({proc.returncode}): {proc.stdout}{proc.stderr}")

    assert not bad, "UNITE v3 ONNX guard violations:\n" + "\n".join(bad)


def test_no_local_rl_training_or_export_scripts():
    """R1/R11: RL training and ONNX export belong exclusively in PoPunkouterSoftware/docs/unite/tools/."""
    forbidden = (
        "sim/streetball/train.py",
        "sim/streetball/train_amp.py",
        "sim/streetball/export_onnx.py",
        "sim/streetball/ppo.py",
        "sim/streetball/amp.py",
        "sim/streetball/curriculum.py",
        "sim/streetball/queue.py",
        "sim/tools/bc_train.py",
        "sim/tools/skill_run.py",
        "sim/tools/overnight_dribble_pickup.py",
        "sim/tools/posture_overnight.py",
        "sim/tools/make_dummy_policy.py",
        "sim/tools/widen_v1_to_v2.py",
        "benchmark/workload.py",
        "unreal/PoBasketballUnreal/Source/PoBasketballUnreal/LearningAgentsComparison.cpp",
    )
    present = [p for p in forbidden if (REPO / p).exists()]
    assert not present, f"Forbidden local RL training/export scripts present: {present}"
