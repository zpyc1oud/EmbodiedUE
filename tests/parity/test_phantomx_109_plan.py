"""Current flat-walk actor vs five independently recorded 109-wide vectors.

The live 111-wide policy appends two gait-phase features to the recorded fields.
"""

from __future__ import annotations

import json
from pathlib import Path

import pytest
import torch

from tests.python.builders import build_phantomx_robot_spec
from tests.python.unit.robot_shape_fixtures import generic_robot_observation_shapes
from uerl.core.mdp.executor import PlanExecutor, PlanInputs
from uerl.core.mdp.plan import ObservationPlan
from uerl.tasks.phantomx import PhantomXTask

_CASES = Path(__file__).resolve().parent / "cases" / "phantomx_115"
_HANDWRITTEN_TOL = 1.0e-6


def _walk_plan() -> ObservationPlan:
    return PhantomXTask(
        robot_spec=build_phantomx_robot_spec(), observation_shapes=generic_robot_observation_shapes()
    ).observation_plan


def _case_files() -> list[Path]:
    return sorted(_CASES.glob("recorded_*.json"))


def test_phantomx_115_corpus_present() -> None:
    assert _CASES.is_dir()
    assert len(_case_files()) == 5


def test_walk_plan_has_root_relative_contract_and_width_111() -> None:
    plan = _walk_plan()
    assert plan.group_widths == {"policy": 111}
    assert "contact_forces" not in plan.groups["policy"]
    assert not any("contact_force" in name for name in plan.state_requirements)
    assert plan.groups["policy"][-2:] == ("control_frame_dt", "gait_phase")
    dt = next(op for op in plan.ops if op.op == "control_frame_dt")
    assert dt.width == 1
    assert dict(dt.params) == {"scale": 100.0}
    assert "offset_default" not in {op.op for op in plan.ops}
    # Field selection is by name; slice start is a structural param, not a bare
    # offset into a flattened Worker blob.
    assert all((op.op != "select") or isinstance(op.params.get("field"), str) for op in plan.ops)


@pytest.mark.parametrize(
    ("case_path", "ac"),
    [
        (_CASES / "recorded_flat_01.json", "AC_PARITY_PLAN_001"),
        (_CASES / "recorded_contact_02.json", "AC_PARITY_PLAN_002"),
        (_CASES / "recorded_airborne_03.json", "AC_PARITY_PLAN_003"),
        (_CASES / "recorded_tilted_04.json", "AC_PARITY_PLAN_004"),
        (_CASES / "recorded_moving_05.json", "AC_PARITY_PLAN_004"),
    ],
    ids=lambda value: value if isinstance(value, str) else value.stem,
)
def test_ac_parity_plan_python_matches_handwritten(case_path: Path, ac: str) -> None:
    """AC_PARITY_PLAN_001–004: policy output equals the handwritten vector without contact force."""

    del ac
    payload = json.loads(case_path.read_text(encoding="utf-8"))
    contacts = payload["contacts"]
    on = sum(1 for value in contacts if value > 0.5)
    if case_path.name == "recorded_flat_01.json":
        assert on == len(contacts), "AC_001 requires flat standing (all feet down)"
    if case_path.name == "recorded_contact_02.json":
        assert on == len(contacts), "AC_002 requires multi-foot contact"
    if case_path.name == "recorded_airborne_03.json":
        assert 0 < on < len(contacts), "AC_003 requires partial foot contact"

    recorded = ObservationPlan.from_json(payload["plan"])
    plan = _walk_plan()
    assert plan.state_requirements == recorded.state_requirements
    assert plan.groups["policy"][:-1] == recorded.groups["policy"]
    # Independent selects can be scheduled in a different order by the compiler.
    assert {op.output: op for op in plan.ops if op.output != "gait_phase"} == {op.output: op for op in recorded.ops}

    raw_state: dict[str, torch.Tensor] = {}
    offset = 0
    for entry in payload["state_layout"]:
        width = int(entry["width"])
        chunk = payload["raw_state"][offset : offset + width]
        raw_state[str(entry["name"])] = torch.tensor([chunk], dtype=torch.float32)
        offset += width

    commands = {name: torch.tensor([values], dtype=torch.float32) for name, values in payload["commands"].items()}
    previous = torch.tensor([payload["previous_action"]], dtype=torch.float32)
    actual = (
        PlanExecutor(plan, command_channels={"velocity": 3})
        .execute(
            PlanInputs(
                raw_state=raw_state,
                commands=commands,
                control_frame_dt=torch.tensor([[payload["control_frame_dt"]]], dtype=torch.float32),
                previous_action=previous,
                episode_elapsed_s=torch.tensor([[0.125]], dtype=torch.float64),
            )
        )["policy"]
        .reshape(-1)
    )
    # The default 2 Hz gait is a quarter cycle into the episode at 0.125 s.
    expected = torch.tensor([*payload["expected"], 1.0, 0.0], dtype=torch.float32)
    assert actual.shape == expected.shape == (111,)
    differences = (actual - expected).abs()
    index = int(differences.argmax())
    group_field = "policy"
    local_index = index
    for member in plan.groups["policy"]:
        width = next(op.width for op in plan.ops if op.output == member)
        if local_index < width:
            group_field = member
            break
        local_index -= width
    assert float(differences[index]) <= _HANDWRITTEN_TOL, (
        f"{case_path.name} policy[{index}] {group_field}[{local_index}]: "
        f"actual={float(actual[index])} expected={float(expected[index])} "
        f"absolute tolerance={_HANDWRITTEN_TOL}"
    )
