"""Tests for the unified MDP ManagerBase/ManagerTermBase hierarchy, CommandManager, and CurriculumManager."""

from __future__ import annotations

from collections.abc import Mapping

import pytest
import torch

from uerl.core.direct import curriculum as direct_curriculum
from uerl.core.direct import task as direct_task
from uerl.core.mdp.managers import (
    ActionManager,
    CommandManager,
    CommandSource,
    CommandTerm,
    CurriculumBindableCommandSource,
    CurriculumManager,
    CurriculumStep,
    CurriculumTerm,
    EmptyCommandSource,
    EventManager,
    ManagerBase,
    ManagerTermBase,
    ObservationManager,
    RecorderManager,
    RecorderTerm,
    RewardManager,
    TerminationManager,
    TerrainCurriculum,
)
from uerl.errors import ConfigError


class _FakeBindableCommandSource:
    """Minimal bindable command source with reset tracking for CommandManager tests."""

    def __init__(self, channel_name: str = "velocity", width: int = 3) -> None:
        self.bound_curriculum: CommandSource | None = None
        self.reset_calls: list[tuple[torch.Tensor, Mapping[str, torch.Tensor] | None]] = []
        self._channels = {channel_name: width}
        self._current = {channel_name: torch.zeros((2, width), dtype=torch.float32)}

    def channels(self) -> Mapping[str, int]:
        return self._channels

    def current(self) -> Mapping[str, torch.Tensor]:
        return self._current

    def bind_curriculum(self, source: CommandSource) -> None:
        self.bound_curriculum = source

    def reset(
        self,
        mask: torch.Tensor,
        post_reset_state: Mapping[str, torch.Tensor] | None = None,
    ) -> None:
        self.reset_calls.append((mask, post_reset_state))


class _SimpleCommandTerm(CommandTerm):
    """Minimal CommandTerm verifying ManagerTermBase contract."""

    def __init__(self) -> None:
        self._cmd = torch.zeros((2, 3), dtype=torch.float32)
        self.elapsed = 0.0

    @property
    def command(self) -> torch.Tensor:
        return self._cmd

    def compute(self, dt: float) -> None:
        self.elapsed += dt
        self._cmd.fill_(self.elapsed)

    def reset(
        self,
        mask: torch.Tensor | None = None,
        post_reset_state: Mapping[str, torch.Tensor] | None = None,
    ) -> None:
        del post_reset_state
        if mask is None:
            self._cmd.zero_()
        else:
            self._cmd[mask] = 0.0


class _NoopCurriculumTerm(CurriculumTerm):
    """Minimal CurriculumTerm for ManagerBase introspection tests."""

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


def test_all_mdp_managers_inherit_from_manager_base_and_define_reset() -> None:
    """Every MDP manager shares the common ManagerBase contract including active_terms, find_terms, and reset."""

    for manager_cls in (
        ActionManager,
        CommandManager,
        CurriculumManager,
        EventManager,
        ObservationManager,
        RecorderManager,
        RewardManager,
        TerminationManager,
    ):
        assert issubclass(manager_cls, ManagerBase)
        assert callable(getattr(manager_cls, "reset", None))
        assert callable(getattr(manager_cls, "find_terms", None))
    assert issubclass(CommandTerm, ManagerTermBase)
    assert issubclass(CurriculumTerm, ManagerTermBase)
    assert issubclass(RecorderTerm, ManagerTermBase)


def test_command_term_callable_and_reset() -> None:
    """CommandTerm satisfies ManagerTermBase __call__ and mask reset semantics."""

    term = _SimpleCommandTerm()
    out = term(0.5)
    assert torch.allclose(out, torch.full((2, 3), 0.5))
    term.reset(torch.tensor([True, False]))
    assert torch.allclose(term.command[0], torch.zeros(3))
    assert torch.allclose(term.command[1], torch.full((3,), 0.5))


def test_curriculum_and_command_backward_compatible_reexports() -> None:
    """Legacy import paths under uerl.core.direct stay identity-equivalent."""

    assert direct_curriculum.CurriculumManager is CurriculumManager
    assert direct_curriculum.CurriculumStep is CurriculumStep
    assert direct_curriculum.CurriculumTerm is CurriculumTerm
    assert direct_curriculum.TerrainCurriculum is TerrainCurriculum
    assert direct_task.CommandSource is CommandSource
    assert direct_task.CurriculumBindableCommandSource is CurriculumBindableCommandSource
    assert direct_task.EmptyCommandSource is EmptyCommandSource


def test_command_manager_single_term_and_empty_behavior() -> None:
    """CommandManager handles empty and single-term sources with reset/curriculum delegation."""

    empty = CommandManager()
    assert isinstance(empty.source, EmptyCommandSource)
    assert empty.active_terms == []
    assert empty.find_terms(".*") == []
    assert dict(empty.channels()) == {}
    assert dict(empty.current()) == {}
    assert empty.bind_curriculum(EmptyCommandSource()) is False
    empty.reset()
    assert repr(empty) == "CommandManager(terms=[])"

    source = _FakeBindableCommandSource()
    manager = CommandManager(source)
    assert manager.source is source
    assert manager.active_terms == ["command"]
    assert manager.get_term("command") is source
    with pytest.raises(ConfigError, match="unknown command term"):
        manager.get_term("missing")
    assert dict(manager.channels()) == {"velocity": 3}
    assert torch.equal(manager.get_command("velocity"), torch.zeros((2, 3), dtype=torch.float32))

    latch = EmptyCommandSource()
    assert manager.bind_curriculum(latch) is True
    assert source.bound_curriculum is latch

    mask = torch.tensor([True, False])
    manager.reset(mask, {"state.x": torch.ones(2, 1)})
    assert len(source.reset_calls) == 1
    assert torch.equal(source.reset_calls[0][0], mask)


def test_command_manager_multi_term_aggregation_and_conflict_rejection() -> None:
    """CommandManager supports multiple named terms, find_terms, get_term, and rejects duplicate channels."""

    vel = _FakeBindableCommandSource("velocity", 3)
    goal = _FakeBindableCommandSource("goal_pos", 2)
    multi = CommandManager({"base_vel": vel, "goal": goal})
    assert multi.active_terms == ["base_vel", "goal"]
    assert multi.find_terms("base_.*") == ["base_vel"]
    assert multi.get_term("goal") is goal
    assert dict(multi.channels()) == {"velocity": 3, "goal_pos": 2}
    assert torch.equal(multi.get_command("goal_pos"), torch.zeros((2, 2), dtype=torch.float32))
    with pytest.raises(ConfigError, match="multiple terms"):
        _ = multi.source

    with pytest.raises(ConfigError, match="duplicate command channel"):
        CommandManager({"a": _FakeBindableCommandSource("velocity", 3), "b": _FakeBindableCommandSource("velocity", 3)})


def test_curriculum_manager_active_terms_find_get_reset_and_repr() -> None:
    """CurriculumManager exposes active_terms, find_terms, get_term, and optional-arg reset via ManagerBase."""

    alpha = _NoopCurriculumTerm()
    beta = _NoopCurriculumTerm()
    manager = CurriculumManager({"alpha_stage": alpha, "beta_stage": beta})
    assert manager.active_terms == ["alpha_stage", "beta_stage"]
    assert manager.find_terms("alpha_.*") == ["alpha_stage"]
    assert manager.get_term("beta_stage") is beta
    with pytest.raises(ConfigError, match="unknown curriculum term"):
        manager.get_term("missing")
    assert repr(manager) == "CurriculumManager(terms=['alpha_stage', 'beta_stage'])"
    manager.reset()
    assert alpha.reset_calls == 0
    manager.reset(torch.tensor([True, False]))
    assert alpha.reset_calls == 1
    assert beta.reset_calls == 1


class _CountingRecorderTerm(RecorderTerm[object, object, object]):
    """Minimal RecorderTerm tracking lifecycle hook order."""

    def __init__(self) -> None:
        self.events: list[str] = []

    def record_pre_step(self, data: object = None) -> None:
        del data
        self.events.append("pre_step")

    def record_post_step(self, data: object = None) -> None:
        del data
        self.events.append("post_step")

    def record_pre_reset(self, mask: torch.Tensor, data: object = None) -> None:
        del mask, data
        self.events.append("pre_reset")

    def record_post_reset(self, mask: torch.Tensor, data: object = None) -> None:
        del mask, data
        self.events.append("post_reset")

    def record_step_end(self, data: object = None) -> None:
        del data
        self.events.append("step_end")

    def reset(self, mask: torch.Tensor | None = None) -> None:
        del mask
        self.events.append("reset")

    def close(self) -> None:
        self.events.append("close")


def test_recorder_manager_lifecycle_find_and_get_term() -> None:
    """RecorderManager dispatches step/reset/close hooks and exposes active_terms, find_terms, and get_term."""

    empty: RecorderManager[object, object, object] = RecorderManager()
    assert empty.active_terms == []
    assert empty.has_terms is False
    empty.record_pre_step()
    empty.close()

    term = _CountingRecorderTerm()
    manager = RecorderManager({"step_logger": term})
    assert manager.active_terms == ["step_logger"]
    assert manager.has_terms is True
    assert manager.find_terms("step_.*") == ["step_logger"]
    assert manager.get_term("step_logger") is term
    with pytest.raises(ConfigError, match="unknown recorder term"):
        manager.get_term("missing")

    mask = torch.tensor([True, False])
    manager.record_pre_step()
    manager.record_post_step()
    manager.record_pre_reset(mask)
    manager.record_post_reset(mask)
    manager.record_step_end()
    manager.reset(mask)
    manager.close()
    assert term.events == [
        "pre_step",
        "post_step",
        "pre_reset",
        "post_reset",
        "step_end",
        "reset",
        "close",
    ]
