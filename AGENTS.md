# PoBasketballUnreal — Agent Guide

Unreal Engine 5.8 + MuJoCo 4.1.0 streetball humanoid gym and static three.js replay viewer (`web/`, deployed to Azure Static Web App `pobasketballunreal` with `/diag`).

## Core Rules
- **UNITE training ownership:** Every RL run starts and ends in `PoPunkouterSoftware` (`../PoPunkouterSoftware/docs/unite/RULES.md`, `/global/training`). Never train or export ONNX locally; only load verified portable 4-file UNITE v3 packages in `unite/brains/` (`contracts.lock.json`, `unite.app.json`, `agents/registry.json`).
- **Strict ONNX policy:** Every `.onnx` lives under `unite/brains/<brain>/policy.onnx` and must pass `verify_policy.py --verify-sidecar --require-card --require-portable` (no legacy/non-UNITE binaries or local trainers).
- **Ball skills (R53, UNITE v3.3):** Skills needing the basketball (`dribble`) train in UNITE scene `PoPunkouterSoftware/docs/unite/apps/pobasketballunreal_dribble.json` (131+17 inputs) and verify with `--require-app PoBasketballUnreal` instead of `--require-portable`.
- **Engine & physics:** MuJoCo 4.1.0 steps physics; UE5 renders only (Chaos disabled). Run headless Unreal via `unreal/PoBasketballUnreal/Scripts/run_headless.ps1`.
- **Git & hygiene:** Work on `master`. No cross-repo code imports. Never hand-edit `*.gen.py` / `*.gen.h`.
- **Agent rules:** Only run tests related to recently changed functionality — never run ALL tests. Always ask 3 follow-up questions on the work just done. Any answer over 100 words must include a simple TL;DR of 20 words or less.

## Quick Verification & Reference
- `uvx ruff@0.17.6 check .`, `uv run --project sim python -m pytest <changed>`, `uv run --project sim python web/build.py`.
- Full rules: [`docs/AGENTS_REFERENCE.md`](docs/AGENTS_REFERENCE.md) and `../PoPunkouterSoftware/docs/unite/docs/AGENTS-SECTION.md`.
