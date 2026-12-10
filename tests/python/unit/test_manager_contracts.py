"""Parameterized behavioral contracts shared across all MDP ManagerBase subclasses.

Locks down recurring semantic regressions (naming drift, cold-start reset crashes,
and in-place buffer aliasing corrupting previously returned tensors).
"""

from __future__ import annotations

from collections.abc import Callable, Mapping

import pytest
import torch

from tests.python.builders import build_step_context, build_tiny_robot_spec
from tests.python.unit.robot_shape_fixtures import generic_robot_observation_shapes
from uerl.core.config.entity import RobotEntityCfg
from uerl.core.direct.types import StepContext, TerminationResult
from uerl.core.mdp.lib import terminations as term_lib
from uerl.core.mdp.managers import (
    ActionManager,
    CommandManager,
    CurriculumManager,
    CurriculumStep,
    CurriculumTerm,
    EventManager,
    ManagerBase,
    ManagerTermBase,
    ObservationManager,
    RecorderManager,
    RecorderTerm,
    RewardManager,
    TerminationManager,
)
from uerl.core.mdp.terms import (
    ActionCfg,
    ActionTermCfg,
    DoneTermCfg,
    EventCfg,
    EventTermCfg,
    ObservationCfg,
    ObsGroupCfg,
    ObsTermCfg,
    RewardCfg,
    RewTermCfg,
    TerminationCfg,
)
from uerl.errors import ConfigError


class _StatefulDoneTerm:
    """Minimal stateful termination term verifying cold-start and masked resets."""

    def __init__(self) -> None:
        self.reset_calls: list[torch.Tensor | None] = []

    def __call__(self, ctx: StepContext) -> torch.Tensor:
        return ctx.episode_steps.ge(1)

    def reset(self, mask: torch.Tensor | None = None) -> None:
        self.reset_calls.append(mask)


class _StatefulRewardTerm:
    """Minimal stateful reward term verifying cold-start and masked resets."""

    def __init__(self) -> None:
        self.reset_calls: list[torch.Tensor | None] = []

    def __call__(self, ctx: StepContext) -> torch.Tensor:
        return torch.ones(ctx.episode_steps.shape[0], dtype=torch.float32)

    def reset(self, mask: torch.Tensor | None = None) -> None:
        self.reset_calls.append(mask)


class _DummyCommandSource:
    """Minimal CommandSource implementing channels/current/reset."""

    def __init__(self) -> None:
        self._channels = {"velocity": 2}
        self._cmd = torch.ones((3, 2), dtype=torch.float32)

    def channels(self) -> Mapping[str, int]:
        return self._channels

    def current(self) -> Mapping[str, torch.Tensor]:
        return {"velocity": self._cmd}

    def reset(
        self,
        mask: torch.Tensor,
        post_reset_state: Mapping[str, torch.Tensor],
    ) -> None:
        del post_reset_state
        self._cmd[mask] = 0.0


class _DummyCurriculumTerm(CurriculumTerm):
    def __init__(self) -> None:
        self.reset_calls = 0

    def update(self, step: CurriculumStep) -> dict[str, float]:
        del step
        return {}

    def reset(
        self,
        reset_mask: torch.Tensor,
        post_reset_state: Mapping[str, torch.Tensor],
    ) -> None:
        del reset_mask, post_reset_state
        self.reset_calls += 1

    def state_dict(self) -> dict[str, object]:
        return {}

    def load_state_dict(self, state: Mapping[str, object]) -> None:
        del state


class _DummyRecorderTerm(RecorderTerm[object, object, object]):
    def __init__(self) -> None:
        self.reset_calls = 0

    def reset(self, mask: torch.Tensor | None = None) -> None:
        del mask
        self.reset_calls += 1


def _make_action_manager() -> ManagerBase:
    spec = build_tiny_robot_spec()
    return ActionManager(
        ActionCfg(
            terms={
                "joint_pos": ActionTermCfg(
                    entity=RobotEntityCfg(joint_names="hip"),
                    scale=1.0,
                )
            }
        ),
        spec,
    )


def _make_observation_manager() -> ManagerBase:
    spec = build_tiny_robot_spec()
    return ObservationManager(
        ObservationCfg(
            groups={
                "policy": ObsGroupCfg(
                    terms={
                        "hip": ObsTermCfg(
                            op="select",
                            params={"field": "robot.joint.hip.joint_position"},
                        )
                    }
                )
            }
        ),
        spec,
        policy_width=1,
        observation_shapes=generic_robot_observation_shapes(),
    )


def _make_reward_manager() -> RewardManager:
    spec = build_tiny_robot_spec()
    return RewardManager(
        RewardCfg(terms={"alive": RewTermCfg(func=_StatefulRewardTerm(), weight=1.0)}),
        spec,
        batch_size=3,
        device="cpu",
    )


def _make_termination_manager() -> ManagerBase:
    spec = build_tiny_robot_spec()
    return TerminationManager(
        TerminationCfg(
            terms={
                "timeout": DoneTermCfg(func=term_lib.time_out, time_out=True, params={"max_steps": 2}),
                "stateful": DoneTermCfg(func=_StatefulDoneTerm(), time_out=False),
            }
        ),
        spec,
    )


def _make_event_manager() -> ManagerBase:
    spec = build_tiny_robot_spec()
    generator = torch.Generator(device="cpu")
    generator.manual_seed(0)
    return EventManager(
        EventCfg(terms={"noop": EventTermCfg(func=lambda *_a, **_kw: None, mode="reset")}),
        spec,
        batch_size=3,
        device="cpu",
        generator=generator,
    )


def _make_command_manager() -> ManagerBase:
    return CommandManager({"vel": _DummyCommandSource()})


def _make_curriculum_manager() -> ManagerBase:
    return CurriculumManager({"stage": _DummyCurriculumTerm()})


def _make_recorder_manager() -> ManagerBase:
    return RecorderManager({"trace": _DummyRecorderTerm()})


_ALL_MANAGER_FACTORIES: list[tuple[str, Callable[[], ManagerBase]]] = [
    ("ActionManager", _make_action_manager),
    ("ObservationManager", _make_observation_manager),
    ("RewardManager", _make_reward_manager),
    ("TerminationManager", _make_termination_manager),
    ("EventManager", _make_event_manager),
    ("CommandManager", _make_command_manager),
    ("CurriculumManager", _make_curriculum_manager),
    ("RecorderManager", _make_recorder_manager),
]


@pytest.mark.parametrize(("label", "factory"), _ALL_MANAGER_FACTORIES, ids=[name for name, _ in _ALL_MANAGER_FACTORIES])
def test_manager_base_surface_and_cold_start_reset_contract(
    label: str,
    factory: Callable[[], ManagerBase],
) -> None:
    """Every ManagerBase subclass supports active_terms, find_terms, and cold-start reset()."""

    del label
    manager = factory()
    assert isinstance(manager, ManagerBase)
    active = manager.active_terms
    assert active, "Contract fixtures should register at least one active term"
    if isinstance(active, list):
        assert manager.find_terms(".*") == active
    else:
        expected_flat = [name for names in active.values() for name in names]
        assert manager.find_terms(".*") == expected_flat

    # Cold-start resets (before any compute/step call) must never raise and always return a dict.
    assert isinstance(manager.reset(None), dict)
    assert isinstance(manager.reset(torch.tensor([False, False, False], dtype=torch.bool)), dict)
    assert isinstance(manager.reset(torch.tensor([True, False, True], dtype=torch.bool)), dict)


def test_config_backed_managers_expose_isaac_lab_get_term_cfg() -> None:
    """Config-backed managers standardize on get_term_cfg(name) rather than drifting to get_term."""

    for manager in (
        _make_action_manager(),
        _make_reward_manager(),
        _make_termination_manager(),
        _make_event_manager(),
    ):
        get_term_cfg = getattr(manager, "get_term_cfg", None)
        assert callable(get_term_cfg)
        active = manager.active_terms
        if isinstance(active, list):
            first_term = active[0]
        else:
            first_term = next(name for names in active.values() for name in names)
        assert get_term_cfg(first_term) is not None


def test_termination_manager_reset_isolates_returned_result_and_handles_cold_start() -> None:
    """TerminationManager.reset(mask) must not mutate tensors already returned by compute()."""

    stateful = _StatefulDoneTerm()
    manager = TerminationManager(
        TerminationCfg(
            terms={
                "timeout": DoneTermCfg(func=term_lib.time_out, time_out=True, params={"max_steps": 2}),
                "stateful": DoneTermCfg(func=stateful, time_out=False),
            }
        ),
        build_tiny_robot_spec(),
    )

    # Cold-start reset must still invoke stateful term reset before compute().
    manager.reset(None)
    assert len(stateful.reset_calls) == 1

    ctx = build_step_context(episode_steps=torch.tensor([0, 1, 2]))
    result = manager.compute(ctx)
    terminated_snap = result.terminated.clone()
    truncated_snap = result.truncated.clone()
    reason_snaps = {name: val.clone() for name, val in result.reason.items()}

    # Reset all rows in-place on the manager; returned TerminationResult must stay untouched.
    reset_mask = torch.tensor([True, True, True], dtype=torch.bool)
    manager.reset(reset_mask)

    assert torch.equal(result.terminated, terminated_snap)
    assert torch.equal(result.truncated, truncated_snap)
    for name, snap in reason_snaps.items():
        assert torch.equal(result.reason[name], snap)

    with pytest.raises(ConfigError, match="boolean"):
        manager.reset(torch.tensor([1, 0, 1], dtype=torch.int64))


def test_reward_manager_reset_isolates_returned_reward_tensor() -> None:
    """RewardManager.reset(mask) must not mutate the reward tensor returned by compute()."""

    stateful = _StatefulRewardTerm()
    manager = RewardManager(
        RewardCfg(terms={"alive": RewTermCfg(func=stateful, weight=2.0)}),
        build_tiny_robot_spec(),
        batch_size=3,
        device="cpu",
    )
    ctx = build_step_context(episode_steps=torch.tensor([0, 1, 2]))
    terminations = TerminationResult(
        terminated=torch.zeros(3, dtype=torch.bool),
        truncated=torch.zeros(3, dtype=torch.bool),
        reason={},
    )
    rewards = manager.compute(ctx, terminations)
    snap = rewards.clone()

    manager.reset(torch.tensor([True, True, True], dtype=torch.bool))
    assert torch.equal(rewards, snap)
    assert len(stateful.reset_calls) == 1


def test_reward_manager_reset_returns_episode_log_and_clears_sums() -> None:
    """Isaac Lab contract: RewardManager.reset(mask) returns Episode_Reward/* logs before zeroing."""

    manager = _make_reward_manager()
    ctx = build_step_context()
    terminations = TerminationResult(
        terminated=torch.zeros(3, dtype=torch.bool),
        truncated=torch.zeros(3, dtype=torch.bool),
        reason={},
    )
    manager.compute(ctx, terminations)
    logs = manager.reset(torch.tensor([True, False, True], dtype=torch.bool))
    assert "Episode_Reward/alive" in logs
    assert logs["Episode_Reward/alive"] > 0.0
    # After reset, those same rows have zeroed episode sums.
    second = manager.reset(torch.tensor([True, False, True], dtype=torch.bool))
    assert second["Episode_Reward/alive"] == 0.0


def test_manager_term_base_serialize_and_reset_contract() -> None:
    """ManagerTermBase exposes Isaac Lab serialize() and reset() -> None defaults."""

    class _SampleTerm(ManagerTermBase):
        def __call__(self, *args: object, **kwargs: object) -> int:
            del args, kwargs
            return 1

    term = _SampleTerm()
    assert term.serialize() == {"cfg": None}
    assert term.reset(None) is None
