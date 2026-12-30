# PoBasketballUnreal — Agent Guide

Unreal Engine 5.9 + MuJoCo 4.2.0 streetball humanoid gym and static three.js replay viewer (`web/`, deployed to Azure Static Web App `pobasketballunreal` with `/diag`).

## Core Rules
- **UNITE training ownership:** Every RL run starts and ends in `PoPunkouterSoftware` (`/global/home`). Never train or export ONNX locally; only load verified 4-file UNITE v4 packages in `unite/brains/` (`contracts.lock.json`, `unite.app.json`, `agents/registry.json`).
- **Strict ONNX policy:** Every `.onnx` lives under `unite/brains/<brain>/policy.onnx` with valid UNITE sidecar/card (no legacy/non-UNITE binaries or local trainers). Ball skills (`dribble`, R53) verify with `--require-app PoBasketballUnreal`.
- **Engine & physics:** MuJoCo 4.2.0 steps real-Earth physics (`-9.81 m/s²`, 100% RL control, no canned animations); UE5 renders only (Chaos disabled). Run headless Unreal via `unreal/PoBasketballUnreal/Scripts/run_headless.ps1`.
- **Git & hygiene:** Work on `master`. No cross-repo code imports or sibling reads. Never hand-edit `*.gen.py` / `*.gen.h`.
- **Fast loop & agent rules:** Skip tests and formatters completely after code changes; restart the app or rebuild `web/build.py` to review. Always ask 3 follow-up questions. Any answer >100 words must include a TL;DR ≤20 words.

## Quick Commands
- `uv run --project sim python web/build.py`
- Full rules: [`docs/AGENTS_REFERENCE.md`](docs/AGENTS_REFERENCE.md).
