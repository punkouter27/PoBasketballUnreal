# PoBasketballUnreal — Agent Guide

Unreal Engine 5.8 + MuJoCo 4.1.0 streetball humanoid gym and static three.js replay viewer (`web/`, deployed to Azure Static Web App `pobasketballunreal` with `/diag`).

## Core Rules
- **UNITE training ownership:** Every RL training run starts and ends in `PoPunkouterSoftware` (`../PoPunkouterSoftware/docs/unite/RULES.md`, `/global/training`). Never author, train, or export ONNX brains locally in this repo; only load verified portable 4-file UNITE v3 packages fetched into `unite/brains/` (`contracts.lock.json`, `unite.app.json`, `agents/registry.json`).
- **Strict ONNX policy:** Every `.onnx` file in this repository must live under `unite/brains/<brain>/policy.onnx` and pass `verify_policy.py --verify-sidecar --require-card --require-portable`. No legacy or non-UNITE `.onnx` binaries or local RL trainers are permitted.
- **Engine & physics:** MuJoCo 4.1.0 steps physics; UE5 renders only (Chaos disabled). Never pass `-nullrhi` or string CVars via `-ExecCmds`; run headless Unreal through `unreal/PoBasketballUnreal/Scripts/run_headless.ps1`.
- **Git & hygiene:** Work on `master`. No cross-repo code imports (only optional UNITE data reads pinned in `contracts.lock.json`). Do not edit auto-generated `*.gen.py` / `*.gen.h` files by hand.

## Quick Verification
```powershell
uvx ruff@0.17.6 check .
uvx ruff@0.17.6 format --check .
uv run --project sim python -m pytest -q -rs
uv run --project sim python web/build.py
```

## Full Reference
Read [`docs/AGENTS_REFERENCE.md`](docs/AGENTS_REFERENCE.md) for the complete UU_AGENT rules, Po Game Standard, project notes, deliberate deviations, concurrent-work guidelines, and Unreal build/test commands. Read `../PoPunkouterSoftware/docs/unite/docs/AGENTS-SECTION.md` for UNITE workflow details.
