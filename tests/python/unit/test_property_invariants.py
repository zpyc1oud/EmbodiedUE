"""Seeded property-based and fuzz invariants for artifacts, DirectEnv isolation, and NaN guards."""

from __future__ import annotations

import math
import random
from collections.abc import Callable, Mapping
from pathlib import Path
from typing import Any, cast

import numpy as np
import onnx
import pytest
import torch
from onnx import TensorProto, helper

from uerl import DirectTask, ResolvedRunConfig, SessionConfig, UERLDirectEnv
from uerl.core.config import (
    DirectTaskConfig,
    LaunchMode,
    LoggingConfig,
    RobotSpec,
    RslRlRunnerConfig,
    WorkerConfig,
)
from uerl.core.direct import (
    InitialState,
    ObservationShapeTable,
    PhysicalCommandBatch,
    PostResetState,
    SessionSchema,
    StepContext,
    TerminationResult,
    TransitionState,
)
from uerl.core.mdp.plan import PLAN_VERSION, ActionPlan, ObservationPlan, PlanOp
from uerl.errors import ConfigError
from uerl.policy.artifact import (
    ARTIFACT_FORMAT_VERSION,
    ArtifactMetadata,
    ArtifactTiming,
    ControlInterface,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)

pytestmark = pytest.mark.l1_fast


def _make_tiny_onnx(input_width: int, output_width: int) -> bytes:
    """Build a valid minimal MatMul+Add ONNX graph for arbitrary widths."""

    hidden = max(input_width, output_width)
    w1 = np.eye(input_width, hidden, dtype=np.float32)
    b1 = np.zeros((hidden,), dtype=np.float32)
    w2 = np.eye(hidden, output_width, dtype=np.float32)
    b2 = np.zeros((output_width,), dtype=np.float32)
    graph = helper.make_graph(
        [
            helper.make_node("MatMul", ["X", "W1"], ["H"]),
            helper.make_node("Add", ["H", "B1"], ["H1"]),
            helper.make_node("MatMul", ["H1", "W2"], ["Z"]),
            helper.make_node("Add", ["Z", "B2"], ["Y"]),
        ],
        "prop_mlp",
        [helper.make_tensor_value_info("X", TensorProto.FLOAT, ["N", input_width])],
        [helper.make_tensor_value_info("Y", TensorProto.FLOAT, ["N", output_width])],
        [
            helper.make_tensor("W1", TensorProto.FLOAT, list(w1.shape), w1.flatten().tolist()),
            helper.make_tensor("B1", TensorProto.FLOAT, list(b1.shape), b1.tolist()),
            helper.make_tensor("W2", TensorProto.FLOAT, list(w2.shape), w2.flatten().tolist()),
            helper.make_tensor("B2", TensorProto.FLOAT, list(b2.shape), b2.tolist()),
        ],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    onnx.checker.check_model(model)
    return bytes(model.SerializeToString())


@pytest.mark.parametrize("seed", list(range(15)))
def test_property_artifact_round_trip_preserves_timing_and_bytes(tmp_path: Path, seed: int) -> None:
    """Randomized valid artifacts across [1, 7] decimation round-trip bitwise cleanly."""

    rng = random.Random(10_000 + seed)
    obs_width = rng.randint(1, 16)
    act_width = rng.randint(1, 12)
    dec_min = rng.randint(1, 7)
    dec_max = rng.randint(dec_min, 7)
    physics_dt = rng.choice((1.0 / 240.0, 1.0 / 120.0, 1.0 / 100.0, 1.0 / 60.0))

    artifact = PolicyArtifact(
        format_version=ARTIFACT_FORMAT_VERSION,
        task_id=f"prop.task_{seed}",
        robot_id=f"robot_{seed}",
        observation_plan=ObservationPlan(
            state_requirements=("robot.joint.j0.joint_position",),
            ops=(
                PlanOp(
                    op="select",
                    inputs=(),
                    output="joint",
                    width=obs_width,
                    params={"field": "robot.joint.j0.joint_position"},
                ),
            ),
            groups={"policy": ("joint",)},
            group_widths={"policy": obs_width},
            plan_version=PLAN_VERSION,
        ),
        action_plan=ActionPlan(
            ops=(
                PlanOp(op="policy_action", inputs=(), output="raw", width=act_width),
                PlanOp(
                    op="clip",
                    inputs=("raw",),
                    output="cmd",
                    width=act_width,
                    params={"low": -1.0, "high": 1.0},
                ),
            ),
            command_fields=("cmd",),
            policy_width=act_width,
            plan_version=PLAN_VERSION,
        ),
        robot_runtime=RobotRuntime(
            actuators=tuple(
                RobotRuntimeActuator(
                    joint=f"joint_{idx}",
                    stiffness=float(rng.randint(10, 120)),
                    damping=round(rng.uniform(0.1, 5.0), 3),
                    effort_limit=float(rng.randint(5, 80)),
                    default_position=round(rng.uniform(-0.5, 0.5), 3),
                )
                for idx in range(act_width)
            )
        ),
        control_interface=ControlInterface(kind="custom", channels=()),
        onnx=_make_tiny_onnx(obs_width, act_width),
        metadata=ArtifactMetadata(
            run_hash=f"{seed:064x}",
            git_identity={"commit": f"{seed:08x}", "ref": "main", "dirty": False},
        ),
        timing=ArtifactTiming(physics_dt, dec_min, dec_max),
    )

    path = tmp_path / f"prop_{seed}.uerlpol"
    artifact.write(path)
    restored = PolicyArtifact.read(path)

    assert restored.timing == artifact.timing
    assert restored.observation_plan == artifact.observation_plan
    assert restored.action_plan == artifact.action_plan
    assert restored.robot_runtime == artifact.robot_runtime
    assert restored.onnx == artifact.onnx


@pytest.mark.parametrize("seed", list(range(25)))
def test_fuzz_corrupted_or_truncated_artifact_bytes_fail_loudly(tmp_path: Path, seed: int) -> None:
    """Arbitrary truncated or bit-flipped .uerlpol payloads raise ConfigError cleanly."""

    rng = random.Random(20_000 + seed)
    baseline = PolicyArtifact(
        format_version=ARTIFACT_FORMAT_VERSION,
        task_id="fuzz.task",
        robot_id="fuzz_robot",
        observation_plan=ObservationPlan(
            state_requirements=("robot.joint.j0.joint_position",),
            ops=(
                PlanOp(
                    op="select",
                    inputs=(),
                    output="joint",
                    width=3,
                    params={"field": "robot.joint.j0.joint_position"},
                ),
            ),
            groups={"policy": ("joint",)},
            group_widths={"policy": 3},
            plan_version=PLAN_VERSION,
        ),
        action_plan=ActionPlan(
            ops=(
                PlanOp(op="policy_action", inputs=(), output="raw", width=2),
                PlanOp(op="clip", inputs=("raw",), output="cmd", width=2, params={"low": -1.0, "high": 1.0}),
            ),
            command_fields=("cmd",),
            policy_width=2,
            plan_version=PLAN_VERSION,
        ),
        robot_runtime=RobotRuntime(
            actuators=(
                RobotRuntimeActuator(joint="j0", stiffness=20.0, damping=0.5, effort_limit=10.0, default_position=0.0),
                RobotRuntimeActuator(joint="j1", stiffness=20.0, damping=0.5, effort_limit=10.0, default_position=0.0),
            )
        ),
        control_interface=ControlInterface(kind="custom", channels=()),
        onnx=_make_tiny_onnx(3, 2),
        metadata=ArtifactMetadata(
            run_hash="f" * 64,
            git_identity={"commit": "deadbeef", "ref": "main", "dirty": False},
        ),
        timing=ArtifactTiming(1.0 / 60.0, 1, 2),
    )
    good_path = tmp_path / "good.uerlpol"
    baseline.write(good_path)
    raw = bytearray(good_path.read_bytes())

    bad_path = tmp_path / f"bad_{seed}.uerlpol"
    mode = seed % 3
    if mode == 0:
        cut = rng.randint(0, max(1, len(raw) - 2))
        bad_path.write_bytes(bytes(raw[:cut]))
    elif mode == 1:
        bad_path.write_bytes(rng.randbytes(rng.randint(1, 256)))
    else:
        for _ in range(rng.randint(1, 6)):
            idx = rng.randint(0, min(len(raw) - 1, 64))
            raw[idx] ^= rng.randint(1, 255)
        bad_path.write_bytes(bytes(raw))

    with pytest.raises(ConfigError):
        PolicyArtifact.read(bad_path)


class _IsolationTask(DirectTask):
    """Minimal multi-slot task that tracks slot-wise state and previous actions."""

    def __init__(self, *, terminate_slots: set[int], max_episode_steps: int = 10) -> None:
        super().__init__(DirectTaskConfig(max_episode_steps=max_episode_steps))
        self._terminate_slots = terminate_slots

    @property
    def schema(self) -> SessionSchema:
        return SessionSchema(
            (
                {
                    "name": "state.pos",
                    "dtype": "float32",
                    "shape": [],
                    "unit": "m",
                    "frame": "slot/world",
                    "semantic": "position",
                    "source": "test.robot",
                },
            ),
            (
                {
                    "name": "cmd.act",
                    "dtype": "float32",
                    "shape": [],
                    "unit": "N",
                    "frame": "slot/world",
                    "semantic": "force",
                    "source": "test.robot",
                },
            ),
        )

    @property
    def observation_groups(self) -> Mapping[str, tuple[str, ...]]:
        return {"policy": ("state.pos", "prev_act")}

    @property
    def num_actions(self) -> int:
        return 1

    def preprocess_actions(
        self,
        policy_actions: torch.Tensor,
        raw_state: Mapping[str, torch.Tensor],
    ) -> PhysicalCommandBatch:
        del raw_state
        return PhysicalCommandBatch({"cmd.act": policy_actions.reshape(-1, 1).to(dtype=torch.float32)})

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        n = context.policy_actions.shape[0]
        slot_ids = context.slot_ids
        assert slot_ids is not None
        terminated = torch.zeros(n, dtype=torch.bool, device=context.policy_actions.device)
        for idx in range(n):
            slot_id = int(slot_ids[idx].item())
            if slot_id in self._terminate_slots and int(context.episode_steps[idx].item()) >= 2:
                terminated[idx] = True
        truncated = torch.zeros(n, dtype=torch.bool, device=context.policy_actions.device)
        return TerminationResult(terminated=terminated, truncated=truncated)

    def compute_rewards(self, context: StepContext, terminations: TerminationResult) -> torch.Tensor:
        del terminations
        return context.transition_state["state.pos"].reshape(-1).to(dtype=torch.float32)

    def build_observations(
        self,
        raw_state: Mapping[str, torch.Tensor],
        state_valid: torch.Tensor,
        previous_policy_actions: torch.Tensor,
        action_interval_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> Mapping[str, torch.Tensor]:
        del state_valid, action_interval_dt, episode_elapsed_s
        pos = raw_state["state.pos"].reshape(-1, 1).to(dtype=torch.float32)
        prev = previous_policy_actions.reshape(-1, 1).to(dtype=torch.float32)
        return {"policy": torch.cat([pos, prev], dim=-1)}


class _IsolationSession:
    """In-memory deterministic session whose slots evolve strictly independently."""

    def __init__(self, num_envs: int, reset_marker: float = -42.0) -> None:
        self.num_slots = num_envs
        self.descriptor: Mapping[str, Any] = {}
        self._reset_marker = reset_marker
        self._state = (torch.arange(num_envs, dtype=torch.float32) + 1.0).reshape(num_envs, 1)
        self._episode = torch.zeros(num_envs, dtype=torch.int64)
        self.closed = False

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        return {}

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        return {}

    def initialize_with_robot_spec(
        self,
        schema: SessionSchema,
        bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
    ) -> InitialState:
        del schema, bind_robot_spec
        return InitialState(
            {"state.pos": self._state.clone()},
            torch.ones(self.num_slots, dtype=torch.bool),
            torch.zeros(self.num_slots, dtype=torch.uint16),
            self._episode.to(dtype=torch.uint64),
        )

    def acknowledge_ready(self) -> None:
        return None

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:
        del step_decimation
        self._state = self._state + command["cmd.act"]
        return TransitionState(
            {"state.pos": self._state.clone()},
            torch.ones(self.num_slots, dtype=torch.bool),
            torch.zeros(self.num_slots, dtype=torch.uint16),
            self._episode.to(dtype=torch.uint64),
        )

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:
        del terrain_levels, reset_values
        mask = reset_mask.to(dtype=torch.bool)
        self._state[mask] = self._reset_marker
        self._episode[mask] = self._episode[mask] + 1
        return PostResetState(
            {"state.pos": self._state.clone()},
            torch.ones(self.num_slots, dtype=torch.bool),
            torch.zeros(self.num_slots, dtype=torch.uint16),
            self._episode.to(dtype=torch.uint64),
        )

    def close(self, reason: str = "closed") -> None:
        del reason
        self.closed = True


def _make_isolation_env(num_envs: int, terminate_slots: set[int]) -> UERLDirectEnv:
    task = _IsolationTask(terminate_slots=terminate_slots)
    session = _IsolationSession(num_envs=num_envs)
    config = ResolvedRunConfig(
        task_id="test.isolation",
        task_version="1.0.0",
        session=SessionConfig(mode=LaunchMode.ATTACH),
        worker=WorkerConfig(
            slot_count=num_envs,
            physics_dt=1.0 / 60.0,
            decimation=(1, 1),
            run_seed=7,
        ),
        task=DirectTaskConfig(),
        runner=RslRlRunnerConfig(),
        logging=LoggingConfig(),
        normalized_hash="prop-test-hash",
    )
    return UERLDirectEnv(cast(Any, session), task, resolved_config=config)


@pytest.mark.parametrize("seed", list(range(15)))
def test_property_multislot_partial_reset_has_zero_cross_slot_leakage(seed: int) -> None:
    """Partial resets across arbitrary slot subsets must never perturb surviving slots."""

    rng = random.Random(30_000 + seed)
    num_envs = 8
    reset_count = rng.randint(1, num_envs - 1)
    terminate_slots = set(rng.sample(range(num_envs), reset_count))
    surviving_slots = [i for i in range(num_envs) if i not in terminate_slots]

    env = _make_isolation_env(num_envs=num_envs, terminate_slots=terminate_slots)
    try:
        a1 = torch.tensor([[round(rng.uniform(-2.0, 2.0), 3)] for _ in range(num_envs)], dtype=torch.float32)
        a2 = torch.tensor([[round(rng.uniform(-2.0, 2.0), 3)] for _ in range(num_envs)], dtype=torch.float32)

        env.step(a1)
        obs2, _rewards, terminated, _truncated, info = env.step(a2)

        for slot in terminate_slots:
            assert bool(terminated[slot].item()) is True
            assert int(env.episode_length_buf[slot].item()) == 0
            assert math.isclose(float(obs2["policy"][slot, 0].item()), -42.0, abs_tol=1e-5)
            assert math.isclose(float(obs2["policy"][slot, 1].item()), 0.0, abs_tol=1e-6)
            assert int(info["episode_index"][slot].item()) == 2

        for slot in surviving_slots:
            expected_pos = -42.0 + float(a1[slot, 0].item()) + float(a2[slot, 0].item())
            assert bool(terminated[slot].item()) is False
            assert int(env.episode_length_buf[slot].item()) == 2
            assert math.isclose(float(obs2["policy"][slot, 0].item()), expected_pos, abs_tol=1e-5)
            assert math.isclose(float(obs2["policy"][slot, 1].item()), float(a2[slot, 0].item()), abs_tol=1e-6)
            assert int(info["episode_index"][slot].item()) == 1
    finally:
        env.close()


@pytest.mark.parametrize("bad_value", [float("nan"), float("inf"), float("-inf")])
def test_direct_env_step_rejects_non_finite_actions_loudly(bad_value: float) -> None:
    """Non-finite policy actions must raise ValueError before mutating episode state."""

    env = _make_isolation_env(num_envs=4, terminate_slots=set())
    try:
        actions = torch.zeros(4, 1, dtype=torch.float32)
        actions[2, 0] = bad_value
        with pytest.raises(ValueError, match="finite"):
            env.step(actions)
        assert torch.equal(env.episode_length_buf, torch.zeros(4, dtype=torch.long))
    finally:
        env.close()


def test_direct_env_step_rejects_mismatched_action_batch_size() -> None:
    """Mismatched first dimension must raise ValueError before stepping the session."""

    env = _make_isolation_env(num_envs=4, terminate_slots=set())
    try:
        with pytest.raises(ValueError, match="num_envs"):
            env.step(torch.zeros(3, 1, dtype=torch.float32))
        assert torch.equal(env.episode_length_buf, torch.zeros(4, dtype=torch.long))
    finally:
        env.close()
