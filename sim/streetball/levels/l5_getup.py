"""L5 get-up (2026-11-24, hardened Item #6): stand up from randomized fallen poses.

Mixes recorded fall states from `data/fall_states.npz` with procedural Metatron/SuperVisualMimic
recovery spawns covering 5 fallen buckets (supine, prone, left side, right side, seated slump)
plus random yaw and bounded joint perturbations. Falling is not a termination here (`terminate_on_fall = False`).

Reward: staged pelvis height, torso upright, foot-support contact, standing hold, standard
penalties, plus action-jerk and mechanical-power smoothness penalties to avoid motor spikes.
Pass: pelvis >= 90 % of nominal height, torso upright, both feet on the floor for 1 s.
"""

from __future__ import annotations

import math
import pathlib

import numpy as np
import torch

from streetball.levels.base import Level

BANK = pathlib.Path(__file__).resolve().parents[2] / "data" / "fall_states.npz"
FALLEN_BUCKETS = ("supine", "prone", "left_side", "right_side", "seated_slump")


def _euler_to_quat_wxyz(roll: torch.Tensor, pitch: torch.Tensor, yaw: torch.Tensor) -> torch.Tensor:
    cr, sr = torch.cos(0.5 * roll), torch.sin(0.5 * roll)
    cp, sp = torch.cos(0.5 * pitch), torch.sin(0.5 * pitch)
    cy, sy = torch.cos(0.5 * yaw), torch.sin(0.5 * yaw)
    q = torch.stack(
        [
            cy * cp * cr + sy * sp * sr,
            cy * cp * sr - sy * sp * cr,
            cy * sp * cr + sy * cp * sr,
            sy * cp * cr - cy * sp * sr,
        ],
        dim=-1,
    )
    return q / q.norm(dim=-1, keepdim=True).clamp_min(1e-8)


class L5GetUp(Level):
    name = "l5_getup"
    episode_s = 6.0
    prd_tier = 1
    terminate_on_fall = False
    stand_hold_s = 1.0
    procedural_frac = 0.5  # blend recorded falls with 5-bucket procedural fallen poses

    def setup(self) -> None:
        env = self.env
        self.bank_qpos: torch.Tensor | None = None
        self.bank_qvel: torch.Tensor | None = None
        if BANK.exists():
            bank = np.load(BANK)
            if bank["qpos"].shape[1] != env.mjm.nq or bank["qvel"].shape[1] != env.mjm.nv:
                raise ValueError(f"{BANK} was recorded for another body (nq/nv differ): re-record it")
            self.bank_qpos = torch.as_tensor(bank["qpos"], device=self.dev, dtype=torch.float32)
            self.bank_qvel = torch.as_tensor(bank["qvel"], device=self.dev, dtype=torch.float32)
        self.stood_t = torch.zeros(self.N, device=self.dev)
        self.best_stood_t = torch.zeros(self.N, device=self.dev)
        self._last_action = torch.zeros(self.N, env.N_ACT, device=self.dev)

    def _procedural_fallen_qpos(self, n: int) -> torch.Tensor:
        env = self.env
        qp = env.init_qpos.unsqueeze(0).expand(n, -1).clone()
        bucket = torch.randint(0, len(FALLEN_BUCKETS), (n,), device=self.dev, generator=env.gen)
        yaw = (2.0 * torch.rand(n, device=self.dev, generator=env.gen) - 1.0) * math.pi
        jitter = (2.0 * torch.rand(n, device=self.dev, generator=env.gen) - 1.0) * 0.15
        # Buckets: 0=supine, 1=prone, 2=left_side, 3=right_side, 4=seated_slump
        roll = torch.zeros(n, device=self.dev)
        pitch = torch.zeros(n, device=self.dev)
        z = torch.full((n,), max(0.14, 0.18 * env.nominal_root_z), device=self.dev)
        pitch = torch.where(bucket == 0, torch.full_like(pitch, -0.5 * math.pi) + jitter, pitch)
        pitch = torch.where(bucket == 1, torch.full_like(pitch, 0.5 * math.pi) + jitter, pitch)
        roll = torch.where(bucket == 2, torch.full_like(roll, 0.5 * math.pi) + jitter, roll)
        roll = torch.where(bucket == 3, torch.full_like(roll, -0.5 * math.pi) + jitter, roll)
        pitch = torch.where(bucket == 4, torch.full_like(pitch, -0.60) + jitter, pitch)
        z = torch.where(bucket == 4, torch.full_like(z, max(0.22, 0.38 * env.nominal_root_z)), z)
        rq = env.root_q
        qp[:, rq : rq + 2] = 0.0
        qp[:, rq + 2] = z
        qp[:, rq + 3 : rq + 7] = _euler_to_quat_wxyz(roll, pitch, yaw)
        return qp

    def on_reset(self, ids: torch.Tensor) -> None:
        env = self.env
        n = ids.numel()
        proc_qp = self._procedural_fallen_qpos(n)
        if self.bank_qpos is not None and self.bank_qvel is not None:
            k = torch.randint(0, self.bank_qpos.shape[0], (n,), device=self.dev, generator=env.gen)
            bank_qp = self.bank_qpos[k].clone()
            bank_qv = self.bank_qvel[k].clone()
            use_proc = torch.rand(n, device=self.dev, generator=env.gen) < self.procedural_frac
            qp = torch.where(use_proc[:, None], proc_qp, bank_qp)
            qv = torch.where(use_proc[:, None], torch.zeros_like(bank_qv), bank_qv)
            env.qpos[ids] = qp
            env.qvel[ids] = qv
        else:
            env.qpos[ids] = proc_qp
            env.qvel[ids] = 0.0
        # recentre on the origin: the bank's x/y are wherever the fall ended
        env.qpos[ids, env.root_q : env.root_q + 2] = 0.0
        env.set_ball(ids, torch.tensor([3.0, 3.0, 0.12], device=self.dev).expand(n, 3))
        self.stood_t[ids] = 0.0
        self.best_stood_t[ids] = 0.0
        self._last_action[ids] = 0.0

    def standing(self) -> torch.Tensor:
        env = self.env
        tall = env.p_pelvis[:, 2] >= 0.9 * env.nominal_root_z
        upright = self.r_torso_upright() > 0.9
        feet = env.foot_contact.sum(1) >= 2
        return tall & upright & feet

    def reward(self) -> torch.Tensor:
        env = self.env
        up = self.standing()
        self.stood_t = torch.where(up, self.stood_t + env.control_dt, torch.zeros_like(self.stood_t))
        self.best_stood_t = torch.maximum(self.best_stood_t, self.stood_t)
        z = (env.p_pelvis[:, 2] / env.nominal_root_z).clamp(0.0, 1.0)
        feet_support = (env.foot_contact.sum(1) / 2.0).clamp(0.0, 1.0)
        r = self.compose_rewards(
            {
                "pelvis_z": (0.45, z),
                "torso_upright": (0.30, self.r_torso_upright()),
                "foot_support": (0.05, feet_support),
                "standing_hold": (0.20, up.float()),
                "penalties": (1.0, self.penalties()),
                "action_jerk": (-0.02, self.p_action_jerk()),
                "power_smooth": (-0.002, self.p_power()),
            }
        )
        self.track_action()
        return r

    def metrics(self) -> dict[str, torch.Tensor]:
        return {"m/standing": self.standing().float(), "m/pelvis_z": self.env.p_pelvis[:, 2].clone()}

    def episode_success(self) -> torch.Tensor:
        return self.best_stood_t >= self.stand_hold_s
