from __future__ import annotations

import math
from collections.abc import Mapping
from typing import Any

import numpy as np
import torch

from kinegen.policy.artifact import PolicyArtifact
from kinegen.policy.e2e_graph import (
    E2E_ACTUATOR_TARGETS_OUTPUT,
    E2E_INPUT_NAME,
    E2E_POLICY_ACTION_OUTPUT,
)

try:
    import onnxruntime as ort
except ImportError as exc:  # pragma: no cover - exercised when ort missing
    raise ImportError(
        "kinegen.policy.reference requires onnxruntime (dev dependency). Install with: uv sync --group dev"
    ) from exc


def _as_batch1(values: Mapping[str, Any]) -> dict[str, torch.Tensor]:
    out: dict[str, torch.Tensor] = {}
    for name, value in values.items():
        if isinstance(value, torch.Tensor):
            tensor = value.detach().to(dtype=torch.float32)
        else:
            tensor = torch.as_tensor(value, dtype=torch.float32)
        if tensor.ndim == 1:
            tensor = tensor.unsqueeze(0)
        if tensor.ndim != 2 or tensor.shape[0] != 1:
            raise ValueError(f"{name!r} must be shape (1, W) or (W,), got {tuple(tensor.shape)}")
        out[name] = tensor
    return out


def _as_scalar(value: torch.Tensor | float | None, *, dtype: torch.dtype, name: str) -> torch.Tensor | None:
    if value is None:
        return None
    tensor = torch.as_tensor(value, dtype=dtype)
    if tensor.ndim == 0:
        tensor = tensor.reshape(1, 1)
    elif tensor.ndim == 1:
        tensor = tensor.reshape(1, -1)
    if tensor.shape != (1, 1):
        raise ValueError(f"{name} must be scalar or shape (1, 1), got {tuple(tensor.shape)}")
    return tensor


class ReferencePolicyRunner:
    def __init__(self, artifact: PolicyArtifact) -> None:
        artifact.validate()
        self._artifact = artifact
        self._session = ort.InferenceSession(
            artifact.onnx,
            providers=["CPUExecutionProvider"],
        )
        inputs = self._session.get_inputs()
        outputs = self._session.get_outputs()
        if len(inputs) != 1 or inputs[0].name != E2E_INPUT_NAME:
            raise ValueError(f"ONNX must have single input {E2E_INPUT_NAME!r}, got {[i.name for i in inputs]!r}")
        out_names = {entry.name for entry in outputs}
        required = {E2E_POLICY_ACTION_OUTPUT, E2E_ACTUATOR_TARGETS_OUTPUT}
        if not required.issubset(out_names):
            raise ValueError(f"ONNX outputs {sorted(out_names)!r} missing {sorted(required - out_names)!r}")
        self._action_width = artifact.action_plan.policy_width
        self._previous_action = torch.zeros(1, self._action_width, dtype=torch.float32)
        self._frame_width = sum(slot.width for slot in artifact.frame_layout)
        producers = {op.output: op.width for op in artifact.action_plan.ops}
        self._field_slices: list[tuple[str, int, int]] = []
        offset = 0
        for field in artifact.action_plan.command_fields:
            width = producers[field]
            self._field_slices.append((field, offset, offset + width))
            offset += width

    @property
    def artifact(self) -> PolicyArtifact:
        return self._artifact

    def reset(self, previous_action: torch.Tensor | None = None) -> None:
        if previous_action is None:
            self._previous_action = torch.zeros(1, self._action_width, dtype=torch.float32)
            return
        action = torch.as_tensor(previous_action, dtype=torch.float32)
        if action.ndim == 1:
            action = action.unsqueeze(0)
        if action.shape != (1, self._action_width):
            raise ValueError(f"previous_action must be shape (1, {self._action_width}), got {tuple(action.shape)}")
        self._previous_action = action.detach().clone()

    def _pack_frame(
        self,
        state: Mapping[str, torch.Tensor],
        cmds: Mapping[str, torch.Tensor],
        dt: torch.Tensor | None,
        elapsed: torch.Tensor | None,
    ) -> np.ndarray:
        frame = np.zeros((1, self._frame_width), dtype=np.float32)
        for slot in self._artifact.frame_layout:
            end = slot.offset + slot.width
            if slot.kind == "state":
                if slot.source not in state:
                    raise KeyError(f"missing raw_state field {slot.source!r}")
                vec = state[slot.source].cpu().numpy().astype(np.float32, copy=False)
                if vec.shape != (1, slot.width):
                    raise ValueError(f"raw_state[{slot.source!r}] shape {tuple(vec.shape)} != (1, {slot.width})")
                frame[0, slot.offset : end] = vec[0]
            elif slot.kind == "command":
                if slot.source not in cmds:
                    raise KeyError(f"missing command channel {slot.source!r}")
                vec = cmds[slot.source].cpu().numpy().astype(np.float32, copy=False)
                if vec.shape != (1, slot.width):
                    raise ValueError(f"commands[{slot.source!r}] shape {tuple(vec.shape)} != (1, {slot.width})")
                frame[0, slot.offset : end] = vec[0]
            elif slot.kind == "previous_action":
                frame[0, slot.offset : end] = self._previous_action.cpu().numpy()[0]
            elif slot.kind == "control_frame_dt":
                if dt is None:
                    raise ValueError("policy requires control_frame_dt")
                frame[0, slot.offset] = float(dt.item())
            elif slot.kind == "phase_clock":
                if elapsed is None:
                    raise ValueError("policy requires episode_elapsed_s")
                assert slot.frequency_hz is not None
                cycles = math.fmod(float(elapsed.item()) * slot.frequency_hz, 1.0)
                angle = cycles * (2.0 * math.pi)
                frame[0, slot.offset] = np.float32(math.sin(angle))
                frame[0, slot.offset + 1] = np.float32(math.cos(angle))
        return frame

    def step(
        self,
        raw_state: Mapping[str, torch.Tensor],
        commands: Mapping[str, torch.Tensor],
        control_frame_dt: torch.Tensor | float | None = None,
        *,
        episode_elapsed_s: torch.Tensor | float | None = None,
        reset_history: bool = False,
        previous_action: torch.Tensor | None = None,
    ) -> Mapping[str, torch.Tensor]:
        if reset_history:
            self.reset()
        if previous_action is not None:
            self.reset(previous_action)
        state = _as_batch1(raw_state)
        cmds = _as_batch1(commands)
        dt = _as_scalar(control_frame_dt, dtype=torch.float32, name="control_frame_dt")
        elapsed = _as_scalar(episode_elapsed_s, dtype=torch.float64, name="episode_elapsed_s")

        frame = self._pack_frame(state, cmds, dt, elapsed)
        ort_outs = self._session.run(
            [E2E_POLICY_ACTION_OUTPUT, E2E_ACTUATOR_TARGETS_OUTPUT],
            {E2E_INPUT_NAME: frame},
        )
        action_np = np.asarray(ort_outs[0], dtype=np.float32).reshape(1, -1)
        targets_np = np.asarray(ort_outs[1], dtype=np.float32).reshape(1, -1)
        action = torch.from_numpy(np.array(action_np, dtype=np.float32, copy=True))
        targets_t = torch.from_numpy(np.array(targets_np, dtype=np.float32, copy=True))
        if action.shape != (1, self._action_width):
            raise ValueError(f"ONNX policy_action shape {tuple(action.shape)} != (1, {self._action_width})")
        self._previous_action = action.detach().clone()
        result: dict[str, torch.Tensor] = {
            "action": action,
            "actuator_targets": targets_t,
        }
        for field, start, end in self._field_slices:
            result[field] = targets_t[:, start:end].clone()
        return result
