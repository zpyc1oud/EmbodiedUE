"""Parity and contract tests for Stage 1A DirectEnv, MDP cache, and Codec optimizations."""

from __future__ import annotations

from collections.abc import Callable, Mapping
from types import SimpleNamespace
from typing import Any, cast
from uuid import UUID

import numpy as np
import pytest
import torch

from tests.python.unit.robot_shape_fixtures import generic_robot_observation_shapes
from uerl import DirectTask, ResolvedRunConfig, SessionConfig, UERLDirectEnv, UERLSessionAdapter
from uerl.core.codec import (
    BatchCodec,
    BridgeProtocolError,
    FrameHeader,
    InitializeDescription,
    InitializeResult,
    Layout,
    sha256_json,
)
from uerl.core.config import (
    DirectTaskConfig,
    LaunchMode,
    LoggingConfig,
    RobotSpec,
    RslRlRunnerConfig,
    WorkerConfig,
)
from uerl.core.config.robot import RobotTopology, merge_robot_spec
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
from uerl.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD
from uerl.core.direct.robot_observation import robot_observation_schema
from uerl.core.mdp.lib import metrics as mdp_metrics
from uerl.core.mdp.lib import terminations as mdp_terminations
from uerl.core.mdp.lib._cache import quat_rotate_inverse
from uerl.tasks.phantomx.config import PHANTOMX_COMMAND_FIELDS, PHANTOMX_JOINTS, load_phantomx_training_config
from uerl.tasks.phantomx.task import PhantomXTask


class _FreshOwnershipTask(DirectTask):
    """Minimal task for checking include_terminal_info and fresh batch ownership."""

    def __init__(self) -> None:
        super().__init__(DirectTaskConfig(max_episode_steps=3, slot_fault_reward=-5.0))

    @property
    def schema(self) -> SessionSchema:
        return SessionSchema(
            (
                {
                    "name": "state.x",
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
                    "name": "cmd.u",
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
        return {"policy": ("state.x",)}

    @property
    def num_actions(self) -> int:
        return 1

    def preprocess_actions(
        self, policy_actions: torch.Tensor, raw_state: Mapping[str, torch.Tensor]
    ) -> PhysicalCommandBatch:
        return PhysicalCommandBatch({"cmd.u": policy_actions + 0.1 * raw_state["state.x"]})

    def build_observations(
        self,
        raw_state: Mapping[str, torch.Tensor],
        state_valid: torch.Tensor,
        previous_policy_actions: torch.Tensor,
        control_frame_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> Mapping[str, torch.Tensor]:
        del state_valid, control_frame_dt, episode_elapsed_s
        return {"policy": torch.cat((raw_state["state.x"], previous_policy_actions), dim=1)}

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        val = context.transition_state["state.x"].flatten()
        terminated = val >= 1.0
        truncated = (context.episode_steps >= self.max_episode_steps) & ~terminated
        return TerminationResult(terminated, truncated, {"val": val})

    def compute_rewards(self, context: StepContext, terminations: TerminationResult) -> torch.Tensor:
        del terminations
        return context.raw_state["state.x"].flatten() * 0.5 + context.transition_state["state.x"].flatten()

    def collect_metrics(
        self, context: StepContext, terminations: TerminationResult
    ) -> Mapping[str, torch.Tensor | float]:
        del terminations
        return {"x_mean": context.transition_state["state.x"].flatten()}


class _FreshSessionFake:
    """Fake session mirroring UERLSessionAdapter's fresh-buffer contract."""

    owns_fresh_batches = True
    num_slots = 4
    descriptor: Mapping[str, Any] = {}

    def __init__(self, steps: list[TransitionState], post_resets: list[PostResetState]) -> None:
        self._steps = list(steps)
        self._resets = list(post_resets)
        self._step_i = 0
        self._reset_i = 0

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
            {"state.x": torch.zeros(4, 1)},
            torch.ones(4, dtype=torch.bool),
            torch.zeros(4, dtype=torch.uint16),
            torch.zeros(4, dtype=torch.uint64),
        )

    def acknowledge_ready(self) -> None:
        return None

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:
        del command, step_decimation
        item = self._steps[self._step_i]
        self._step_i += 1
        return TransitionState(
            {k: v.clone() for k, v in item.values.items()},
            item.state_valid.clone(),
            item.slot_fault_code.clone(),
            item.episode_index.clone(),
        )

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:
        del reset_mask, terrain_levels, reset_values
        item = self._resets[self._reset_i]
        self._reset_i += 1
        return PostResetState(
            {k: v.clone() for k, v in item.values.items()},
            item.state_valid.clone(),
            item.slot_fault_code.clone(),
            item.episode_index.clone(),
        )

    def apply_event(self, effect: Any) -> Mapping[str, Any]:
        return {"applied": True, "kind": effect.kind}

    def close(self, reason: str = "session_close") -> None:
        del reason


def _env_config() -> ResolvedRunConfig:
    return ResolvedRunConfig(
        task_id="test.task",
        task_version="1.0.0",
        session=SessionConfig(mode=LaunchMode.ATTACH),
        worker=WorkerConfig(slot_count=4, physics_dt=0.005, decimation=(4, 4), run_seed=11),
        task=DirectTaskConfig(max_episode_steps=3, slot_fault_reward=-5.0),
        runner=RslRlRunnerConfig(),
        logging=LoggingConfig(),
        normalized_hash="h",
    )


def test_direct_env_without_terminal_info_matches_outputs_across_resets() -> None:
    """Disabling terminal info skips terminal obs/raw state while matching step outputs exactly."""

    steps = [
        TransitionState(
            {"state.x": torch.tensor([[1.2], [0.3], [99.0], [0.4]])},
            torch.tensor([True, True, False, True]),
            torch.tensor([0, 0, 2, 0], dtype=torch.uint16),
            torch.tensor([0, 0, 0, 0], dtype=torch.uint64),
        ),
        TransitionState(
            {"state.x": torch.tensor([[0.2], [0.6], [0.5], [0.7]])},
            torch.tensor([True, True, True, True]),
            torch.tensor([0, 0, 0, 0], dtype=torch.uint16),
            torch.tensor([0, 0, 0, 0], dtype=torch.uint64),
        ),
    ]
    resets = [
        PostResetState(
            {"state.x": torch.tensor([[0.05], [0.05], [0.05], [0.05]])},
            torch.ones(4, dtype=torch.bool),
            torch.zeros(4, dtype=torch.uint16),
            torch.tensor([0, 0, 0, 0], dtype=torch.uint64),
        ),
        PostResetState(
            {"state.x": torch.tensor([[-0.1], [0.0], [-0.2], [0.0]])},
            torch.tensor([True, False, True, False]),
            torch.zeros(4, dtype=torch.uint16),
            torch.tensor([1, 0, 1, 0], dtype=torch.uint64),
        ),
    ]

    env_full = UERLDirectEnv(
        _FreshSessionFake(steps, resets),
        _FreshOwnershipTask(),
        resolved_config=_env_config(),
        include_terminal_info=True,
    )
    env_fast = UERLDirectEnv(
        _FreshSessionFake(steps, resets),
        _FreshOwnershipTask(),
        resolved_config=_env_config(),
        include_terminal_info=False,
    )

    torch.testing.assert_close(env_fast.get_observations()["policy"], env_full.get_observations()["policy"])
    for step_idx in range(2):
        act = torch.full((4, 1), 0.25 * (step_idx + 1))
        obs_full, rew_full, term_full, trunc_full, info_full = env_full.step(act)
        obs_fast, rew_fast, term_fast, trunc_fast, info_fast = env_fast.step(act)
        torch.testing.assert_close(obs_fast["policy"], obs_full["policy"])
        torch.testing.assert_close(rew_fast, rew_full)
        assert torch.equal(term_fast, term_full)
        assert torch.equal(trunc_fast, trunc_full)
        torch.testing.assert_close(
            cast(torch.Tensor, info_fast["episode_metrics"]["x_mean"]),
            cast(torch.Tensor, info_full["episode_metrics"]["x_mean"]),
        )
        assert torch.equal(info_fast["terminal_episode_length"], info_full["terminal_episode_length"])
        assert info_fast["terminal_observation"] == {}
        assert info_fast["terminal_raw_state"] == {}
        assert "policy" in info_full["terminal_observation"]


def _phantomx_spec() -> RobotSpec:
    training = load_phantomx_training_config()
    body_names = ["base_link", *PHANTOMX_JOINTS]
    joints: list[dict[str, object]] = []
    for index, joint in enumerate(PHANTOMX_JOINTS):
        parent_body_index = 0 if index % 3 == 0 else index
        child_body_index = index + 1
        joints.append(
            {
                "name": joint,
                "parent_body_index": parent_body_index,
                "child_body_index": child_body_index,
                "degrees_of_freedom": 1,
                "coordinate": "twist",
                "coordinate_type": "revolute",
                "unit": "rad",
                "default_position": 0.0,
                "lower_limit": -3.141592653589793,
                "upper_limit": 3.141592653589793,
                "child_frame": {"position_metres": [0.0, 0.0, 0.0], "rotation_xyzw": [0.0, 0.0, 0.0, 1.0]},
                "parent_frame": {"position_metres": [0.1, 0.0, 0.0], "rotation_xyzw": [0.0, 0.0, 0.0, 1.0]},
            }
        )
    topology = RobotTopology.from_response(
        {
            "asset_path": training.robot_asset_path,
            "body_names": body_names,
            "body_motion_types": ["simulated"] * len(body_names),
            "root_body_index": 0,
            "fixed_base": False,
            "joints": joints,
        }
    )
    return merge_robot_spec(training.robot_config, topology)


def test_shared_step_context_cache_preserves_phantomx_rewards_terminations_and_metrics() -> None:
    """Caching shared kinematics across rewards, terminations, and metrics matches uncached values."""

    torch.manual_seed(42)
    num_envs = 8
    shapes = generic_robot_observation_shapes()
    spec = _phantomx_spec()
    task = PhantomXTask(robot_spec=spec, observation_shapes=shapes, batch_size=num_envs)

    def rand_state(scale: float = 1.0) -> dict[str, torch.Tensor]:
        raw: dict[str, torch.Tensor] = {}
        quat = torch.randn(num_envs, 4)
        quat = quat / torch.linalg.vector_norm(quat, dim=1, keepdim=True)
        pose = torch.cat((torch.randn(num_envs, 3) * scale, quat), dim=1)
        lin_vel = torch.randn(num_envs, 3)
        ang_vel = torch.randn(num_envs, 3)
        for item in robot_observation_schema(spec, shapes):
            name = cast(str, item["name"])
            sem = item["semantic"]
            if sem == "body_pose":
                raw[name] = pose
            elif sem == "body_linear_velocity":
                raw[name] = lin_vel
            elif sem == "body_angular_velocity":
                raw[name] = ang_vel
            elif sem == "ground_clearance":
                raw[name] = torch.rand(num_envs) * 0.3
            elif sem == "terrain_height":
                raw[name] = torch.randn(num_envs, *shapes.shape_for(item["semantic"])) * 0.05
            elif sem == "contact":
                raw[name] = (torch.rand(num_envs) > 0.4).float()
            elif sem == "contact_force":
                raw[name] = torch.rand(num_envs) * 12.0
            elif sem == "joint_position":
                raw[name] = torch.randn(num_envs) * 0.3
            elif sem == "joint_velocity":
                raw[name] = torch.randn(num_envs) * 1.5
            elif sem == "applied_torque":
                raw[name] = torch.randn(num_envs) * 4.0
        raw[PHANTOMX_COMMAND_FIELDS[0]] = torch.randn(num_envs, 2)
        raw[PHANTOMX_COMMAND_FIELDS[1]] = torch.randn(num_envs, 1)
        raw[PHANTOMX_COMMAND_FIELDS[2]] = torch.randn(num_envs, 2)
        raw["velocity"] = torch.randn(num_envs, 3)
        return raw

    prev_state = rand_state(scale=0.5)
    curr_state = rand_state(scale=1.0)
    prev_act = torch.randn(num_envs, 18)
    act = torch.randn(num_envs, 18)
    cmd = PhysicalCommandBatch({ROBOT_ACTUATOR_TARGET_FIELD: torch.randn(num_envs, 18)})
    elapsed = torch.linspace(0.02, 1.2, num_envs, dtype=torch.float64)
    ep_steps = torch.arange(1, num_envs + 1, dtype=torch.int64)

    ctx_shared = StepContext(
        raw_state=prev_state,
        previous_policy_actions=prev_act,
        policy_actions=act,
        physical_command=cmd,
        transition_state=curr_state,
        state_valid=torch.ones(num_envs, dtype=torch.bool),
        slot_fault_code=torch.zeros(num_envs, dtype=torch.uint16),
        episode_steps=ep_steps,
        transition_dt=0.02,
        slot_ids=torch.arange(num_envs, dtype=torch.int64),
        episode_elapsed_s=elapsed,
        _all_slots_contiguous=True,
    )
    term_shared = task.compute_terminations(ctx_shared)
    rew_shared = task.compute_rewards(ctx_shared, term_shared)
    met_shared = task.collect_metrics(ctx_shared, term_shared)

    # Uncached fresh contexts per evaluation
    ctx_t = StepContext(
        raw_state=prev_state,
        previous_policy_actions=prev_act,
        policy_actions=act,
        physical_command=cmd,
        transition_state=curr_state,
        state_valid=ctx_shared.state_valid,
        slot_fault_code=ctx_shared.slot_fault_code,
        episode_steps=ep_steps,
        transition_dt=0.02,
        slot_ids=torch.arange(num_envs, dtype=torch.int64),
        episode_elapsed_s=elapsed,
        _all_slots_contiguous=True,
    )
    term_ref = task.compute_terminations(ctx_t)
    ctx_r = StepContext(
        raw_state=prev_state,
        previous_policy_actions=prev_act,
        policy_actions=act,
        physical_command=cmd,
        transition_state=curr_state,
        state_valid=ctx_shared.state_valid,
        slot_fault_code=ctx_shared.slot_fault_code,
        episode_steps=ep_steps,
        transition_dt=0.02,
        slot_ids=torch.arange(num_envs, dtype=torch.int64),
        episode_elapsed_s=elapsed,
        _all_slots_contiguous=True,
    )
    rew_ref = task.compute_rewards(ctx_r, term_ref)
    ctx_m = StepContext(
        raw_state=prev_state,
        previous_policy_actions=prev_act,
        policy_actions=act,
        physical_command=cmd,
        transition_state=curr_state,
        state_valid=ctx_shared.state_valid,
        slot_fault_code=ctx_shared.slot_fault_code,
        episode_steps=ep_steps,
        transition_dt=0.02,
        slot_ids=torch.arange(num_envs, dtype=torch.int64),
        episode_elapsed_s=elapsed,
        _all_slots_contiguous=True,
    )
    met_ref = task.collect_metrics(ctx_m, term_ref)

    # Also cross-check direct mathematical definitions for body_lin_vel_b, body_ang_vel_b, projected_gravity
    pose = mdp_metrics.body_pose(ctx_shared.transition_state, task._rewards._terms[0].params["entity"])  # type: ignore[union-attr]
    base_ent = task._rewards._terms[0].params["entity"]  # type: ignore[union-attr]
    expected_lin_b = quat_rotate_inverse(
        pose[:, 3:7], curr_state["robot.body.base_link.body_linear_velocity"]
    )
    expected_ang_b = quat_rotate_inverse(
        pose[:, 3:7], curr_state["robot.body.base_link.body_angular_velocity"]
    )
    torch.testing.assert_close(mdp_metrics.body_lin_vel_b(ctx_shared, entity=base_ent), expected_lin_b)
    torch.testing.assert_close(mdp_metrics.body_ang_vel_b(ctx_shared, entity=base_ent), expected_ang_b)
    assert torch.equal(term_shared.terminated, term_ref.terminated)
    assert torch.equal(term_shared.truncated, term_ref.truncated)
    torch.testing.assert_close(rew_shared, rew_ref, rtol=1e-6, atol=1e-6)
    assert met_shared.keys() == met_ref.keys()
    for key in met_ref:
        v_s, v_r = met_shared[key], met_ref[key]
        if isinstance(v_s, torch.Tensor):
            torch.testing.assert_close(v_s, cast(torch.Tensor, v_r), rtol=1e-6, atol=1e-6)
        else:
            assert v_s == pytest.approx(v_r)
    assert mdp_terminations.root_height_below(ctx_shared, entity=base_ent, minimum_m=0.1).shape == (num_envs,)


def _make_layout(kind: str, payload_length: int, segments: list[dict[str, object]]) -> tuple[Layout, dict[str, object]]:
    descriptor: dict[str, object] = {
        "layout_kind": kind,
        "byte_order": "little",
        "alignment": 8,
        "payload_length": payload_length,
        "layout_id": "",
        "layout_hash": "",
        "segments": segments,
    }
    hash_input = {
        "protocol_version": {"major": 2, "minor": 0},
        "layout_kind": kind,
        "batch_size": 2,
        "byte_order": "little",
        "alignment": 8,
        "ordered_segments": segments,
    }
    layout_hash = sha256_json(hash_input)
    descriptor["layout_hash"] = layout_hash
    descriptor["layout_id"] = layout_hash[:16]
    return Layout.parse(descriptor, batch_size=2), descriptor


def test_batch_codec_fast_validation_and_session_adapter_isolation() -> None:
    """BatchCodec still enforces length, gap/tail zero padding, and finiteness across segments."""

    step_layout, step_desc = _make_layout(
        "step_result",
        36,
        [
            {"name": "a.f", "dtype": "float32", "shape": [2], "offset": 0, "byte_length": 8},
            {"name": "b.f", "dtype": "float32", "shape": [2, 2], "offset": 8, "byte_length": 16},
            {"name": "system.state_valid", "dtype": "uint8", "shape": [2], "offset": 24, "byte_length": 2},
            {"name": "system.slot_fault_code", "dtype": "uint16", "shape": [2], "offset": 32, "byte_length": 4},
        ],
    )
    payload = bytearray(36)
    payload[0:8] = np.asarray([1.5, -2.5], dtype="<f4").tobytes()
    payload[8:24] = np.asarray([[3.0, 4.0], [5.0, 6.0]], dtype="<f4").tobytes()
    payload[24:26] = np.asarray([1, 1], dtype="u1").tobytes()
    payload[32:36] = np.asarray([0, 0], dtype="<u2").tobytes()

    mapped = BatchCodec.validate_and_map(step_layout, bytes(payload))
    assert np.frombuffer(mapped["b.f"], dtype="<f4").reshape(2, 2).tolist() == [[3.0, 4.0], [5.0, 6.0]]

    # Non-zero gap padding must fail
    bad_pad = bytearray(payload)
    bad_pad[29] = 1
    with pytest.raises(BridgeProtocolError, match="padding") as exc_pad:
        BatchCodec.validate_and_map(step_layout, bytes(bad_pad))
    assert exc_pad.value.code == "PAYLOAD_PADDING"

    # Non-finite value in second contiguous float32 segment must fail
    bad_nan = bytearray(payload)
    bad_nan[16:20] = np.asarray([float("nan")], dtype="<f4").tobytes()
    with pytest.raises(BridgeProtocolError, match="non-finite") as exc_nan:
        BatchCodec.validate_and_map(step_layout, bytes(bad_nan))
    assert exc_nan.value.code == "PAYLOAD_NON_FINITE"

    # Adapter encode/decode produces fresh un-aliased tensors matching bytes
    init_layout, init_desc = _make_layout(
        "initial_state",
        40,
        [
            {"name": "a.f", "dtype": "float32", "shape": [2], "offset": 0, "byte_length": 8},
            {"name": "b.f", "dtype": "float32", "shape": [2, 2], "offset": 8, "byte_length": 16},
            {"name": "system.episode_index", "dtype": "uint64", "shape": [2], "offset": 24, "byte_length": 16},
        ],
    )
    act_layout, act_desc = _make_layout(
        "step_action",
        12,
        [
            {"name": "cmd.u", "dtype": "float32", "shape": [2], "offset": 0, "byte_length": 8},
            {"name": "step_decimation", "dtype": "int32", "shape": [1], "offset": 8, "byte_length": 4},
        ],
    )
    rreq_layout, rreq_desc = _make_layout(
        "reset_request",
        1,
        [{"name": "system.reset_mask", "dtype": "uint8", "shape": [1], "offset": 0, "byte_length": 1}],
    )
    rres_layout, rres_desc = _make_layout(
        "reset_result",
        48,
        [
            {"name": "a.f", "dtype": "float32", "shape": [2], "offset": 0, "byte_length": 8},
            {"name": "b.f", "dtype": "float32", "shape": [2, 2], "offset": 8, "byte_length": 16},
            {"name": "system.reset_mask", "dtype": "uint8", "shape": [1], "offset": 24, "byte_length": 1},
            {"name": "system.episode_index", "dtype": "uint64", "shape": [2], "offset": 32, "byte_length": 16},
        ],
    )
    init_bytes = bytearray(init_layout.payload_length)
    init_bytes[0:24] = payload[0:24]
    schema = SessionSchema(
        (
            {
                "name": "a.f",
                "dtype": "float32",
                "shape": [],
                "unit": "m",
                "frame": "w",
                "semantic": "s",
                "source": "t",
            },
            {
                "name": "b.f",
                "dtype": "float32",
                "shape": [2],
                "unit": "m",
                "frame": "w",
                "semantic": "s",
                "source": "t",
            },
        ),
        (
            {
                "name": "cmd.u",
                "dtype": "float32",
                "shape": [],
                "unit": "N",
                "frame": "w",
                "semantic": "f",
                "source": "t",
            },
        ),
    )

    class _Raw:
        def __init__(self) -> None:
            self.config: Any = SimpleNamespace(
                worker=SimpleNamespace(slot_count=2, terrain_config={}, decimation=(1, 1))
            )
            self.described_robot_spec = RobotSpec(
                (), (), (), ("root",), RobotTopology(("root",), ("simulated",), 0, False, ())
            )
            self.descriptor: dict[str, Any] = {
                "phase": "describe",
                "topology": {},
                "available_state_schema": [],
                "available_action_schema": [],
            }
            self.last_step_timing: dict[str, float] = {}
            self.last_reset_timing: dict[str, float] = {}
            self.sent_payloads: list[bytes] = []
            self.step_count = 0

        def describe(self, _req: Mapping[str, Any]) -> InitializeDescription:
            return InitializeDescription(self.descriptor)

        def initialize(self, _req: Mapping[str, Any]) -> InitializeResult:
            return InitializeResult(
                {"phase": "commit", "layouts": [init_desc, act_desc, step_desc, rreq_desc, rres_desc]},
                FrameHeader(2, 0, 3, 2, init_layout.payload_length, 1, UUID(int=1), init_layout.layout_id),
                bytes(init_bytes),
            )

        def acknowledge_ready(self) -> Mapping[str, Any]:
            return {}

        def step(self, _lid: int, wire: bytes) -> tuple[object, bytes]:
            self.sent_payloads.append(wire)
            self.step_count += 1
            out = bytearray(payload)
            out[0:8] = np.asarray([float(self.step_count), float(self.step_count + 1)], dtype="<f4").tobytes()
            return object(), bytes(out)

        def reset(self, _lid: int, _wire: bytes) -> tuple[object, bytes]:
            out = bytearray(rres_layout.payload_length)
            out[24] = 3
            return object(), bytes(out)

        def event(self, _req: Mapping[str, Any]) -> dict[str, Any]:
            return {}

        def close(self, _reason: str = "session_close") -> None:
            return None

    adapter = UERLSessionAdapter(_Raw())
    adapter.initialize_with_robot_spec(schema, lambda _s, _t: schema)
    adapter.acknowledge_ready()
    s1 = adapter.step(PhysicalCommandBatch({"cmd.u": torch.tensor([0.5, -0.5])}))
    s2 = adapter.step(PhysicalCommandBatch({"cmd.u": torch.tensor([1.5, -1.5])}))
    assert torch.equal(s1["a.f"], torch.tensor([1.0, 2.0]))
    assert torch.equal(s2["a.f"], torch.tensor([2.0, 3.0]))
    s1["a.f"].zero_()
    assert torch.equal(s2["a.f"], torch.tensor([2.0, 3.0]))
