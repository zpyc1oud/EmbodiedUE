"""Support and motion rewards for the six-legged Rough task."""

from __future__ import annotations

import torch

from kinegen.tasks.phantomx.config import PHANTOMX_FEET


class RoughGait:
    def __init__(self, size: int, device: torch.device) -> None:
        self.duty = torch.full((size, len(PHANTOMX_FEET)), 0.5, device=device)
        self.air_time = torch.zeros_like(self.duty)
        self.stance = self.duty.clone()
        self.contacts = self.duty.clone()
        self.speed = torch.zeros(size, device=device)
        self.positions = torch.zeros((*self.duty.shape, 2), device=device)
        # Fixed point in the tibia frame, in metres, fitted on flat ground.
        self.tip = torch.tensor([0.0, 0.023, 0.1567], device=device)

    def reset(self, mask: torch.Tensor) -> None:
        self.duty[mask] = 0.5
        self.air_time[mask] = 0.0
        self.stance[mask] = 0.5
        self.contacts[mask] = 0.5
        self.speed[mask] = 0.0
        self.positions[mask] = 0.0

    def foot_xy(self, poses: torch.Tensor) -> torch.Tensor:
        vector = poses[..., 3:6]
        cross: torch.Tensor = torch.linalg.cross(vector, self.tip.expand_as(vector)) * 2
        rotated: torch.Tensor = self.tip + poses[..., 6:7] * cross + torch.linalg.cross(vector, cross)
        return poses[..., :2] + rotated[..., :2]

    def reward(
        self,
        contacts: torch.Tensor,
        poses: torch.Tensor,
        forward: torch.Tensor,
        target: torch.Tensor,
        angular_velocity: torch.Tensor,
        dt: float,
        slot_ids: torch.Tensor | None = None,
    ) -> torch.Tensor:
        slots = slot_ids if slot_ids is not None else slice(None)
        # Two time scales at 50 Hz. A single stance must not count as permanent support.
        duty = torch.lerp(self.duty[slots], contacts, 0.055)
        stance = torch.lerp(self.stance[slots], contacts, 0.24)
        speed = torch.lerp(self.speed[slots], forward, 0.12)
        self.duty[slots] = duty
        self.stance[slots] = stance
        self.speed[slots] = speed

        # Feet are ordered RF, RM, RR, LF, LM, LR. Alternate indices form the two tripods.
        tripod = (stance[:, ::2].mean(1) - stance[:, 1::2].mean(1)).abs()
        paired = (duty[:, :3] - duty[:, 3:]).abs().mean(1)
        coverage = (0.29 - duty).clamp_min(0) + (duty - 0.76).clamp_min(0)
        imbalance = coverage.amax(1) + 0.5 * coverage.sum(1)
        extreme = ((duty - 0.5).abs().amax(1) - 0.23).clamp_min(0)
        quality = torch.exp(-4 * imbalance - 1.8 * paired)

        xy = self.foot_xy(poses)
        foot_speed = torch.linalg.vector_norm(xy - self.positions[slots], dim=-1) / dt
        previous = self.contacts[slots]
        planted = contacts * (previous > 0.5)
        slip = (foot_speed.clamp(max=0.8) * planted).sum(1) / planted.sum(1).clamp_min(1)
        switches = (contacts - previous).abs().mean(1)
        self.positions[slots] = xy
        self.contacts[slots] = contacts

        tilt = angular_velocity[:, :2].square().sum(1)
        smooth = torch.exp(-0.35 * tilt)
        tracking = torch.exp(-((speed - target) / 0.18).square())
        moving = (target.abs() / 0.25).clamp(max=1)
        gait = tracking * (1.15 + quality * (0.48 + 0.38 * tripod + 0.20 * smooth))
        support = (2 - contacts.sum(1)).clamp_min(0)
        reward: torch.Tensor = (
            moving * (gait - 2.2 * extreme - 0.82 * imbalance - 0.35 * paired)
            - 0.38 * support
            - 0.34 * switches
            - 1.20 * slip
            - 0.06 * tilt.clamp(max=6)
        )
        return reward
