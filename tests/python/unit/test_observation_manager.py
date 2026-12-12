"""Verify ObservationManager scale-before-clip, group ordering, and compile errors."""

from __future__ import annotations

from collections.abc import Callable
from typing import cast

import pytest
import torch

from tests.python.builders import build_chain_topology, build_phantomx_robot_spec
from tests.python.unit.robot_shape_fixtures import (
    generic_robot_observation_shapes,
    scalar_robot_observation_shapes,
)
from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.robot import RobotSpec, merge_robot_spec, parse_robot_config
from uerl.core.mdp.compile_observation import compile_observation_plan
from uerl.core.mdp.executor import PlanInputs
from uerl.core.mdp.managers import ObservationManager
from uerl.core.mdp.terms import (
    GaussianNoiseCfg,
    ObservationCfg,
    ObsGroupCfg,
    ObsTermCfg,
    UniformNoiseCfg,
)
from uerl.errors import ConfigError
from uerl.tasks.phantomx.config import PHANTOMX_FEET, PHANTOMX_JOINTS
from uerl.tasks.phantomx.observation_plan import (
    PHANTOMX_JOINT_DEFAULTS,
    build_phantomx_observation_plan,
)

SCALAR_SHAPES = scalar_robot_observation_shapes()
PHANTOMX_SHAPES = generic_robot_observation_shapes()


def _two_joint_spec() -> RobotSpec:
    config = parse_robot_config(
        """
actuators:
  - joint: hip
    stiffness: 1.0
    damping: 0.1
    effort_limit: 1.0
    default_pos: 0.15
    action_scale: 0.2
  - joint: knee
    stiffness: 1.0
    damping: 0.1
    effort_limit: 1.0
    default_pos: -0.3
    action_scale: 0.5
observations:
  - type: joint_position
    joint: hip
  - type: joint_position
    joint: knee
  - type: joint_velocity
    joint: hip
  - type: joint_velocity
    joint: knee
reset:
  distributions:
    - type: joint_position
      joint: hip
      distribution:
        type: constant
        lower: 0.0
        upper: 0.0
        stream_id: reset.hip
"""
    )
    return merge_robot_spec(config, build_chain_topology(("base", "thigh", "shin"), ("hip", "knee")))


def _phantomx_spec() -> RobotSpec:
    return build_phantomx_robot_spec(joint_limit=3.14, offset_legs=False)


def test_ac_py_unit_obsmgr_001_scale_then_clip_order() -> None:
    """AC_PY_UNIT_OBSMGR_001: scale→clip; 0.6 with scale=2 clip[0,1] → 1.0 ≠ reverse 1.2."""

    spec = _two_joint_spec()
    manager = ObservationManager(
        ObservationCfg(
            groups={
                "policy": ObsGroupCfg(
                    terms={
                        "hip": ObsTermCfg(
                            op="select",
                            params={"field": "robot.joint.hip.joint_position"},
                            scale=2.0,
                            clip=(0.0, 1.0),
                        )
                    }
                )
            }
        ),
        spec,
        policy_width=1,
        observation_shapes=SCALAR_SHAPES,
    )
    ops = [op.op for op in manager.plan.ops]
    assert ops == ["select", "scale", "clip"]
    result = manager.compute(
        PlanInputs(
            raw_state={"robot.joint.hip.joint_position": torch.tensor([[0.6]])},
        )
    )["policy"]
    assert torch.allclose(result, torch.tensor([[1.0]]))
    # Reverse order would be clip then scale → 1.2
    assert not torch.allclose(result, torch.tensor([[1.2]]))


def test_ac_py_unit_obsmgr_002_entity_expands_in_resolve_order() -> None:
    """AC_PY_UNIT_OBSMGR_002: entity → selects + concat in entity resolve order."""

    spec = _two_joint_spec()
    entity = RobotEntityCfg(joint_names=("knee", "hip"), preserve_order=True)
    plan = compile_observation_plan(
        ObservationCfg(
            groups={
                "policy": ObsGroupCfg(
                    terms={
                        "joints": ObsTermCfg(
                            op="select",
                            params={"entity": entity, "field": "joint_position"},
                        )
                    }
                )
            }
        ),
        spec,
        policy_width=2,
        observation_shapes=SCALAR_SHAPES,
    )
    selects = [op for op in plan.ops if op.op == "select"]
    assert [op.params["field"] for op in selects] == [
        "robot.joint.knee.joint_position",
        "robot.joint.hip.joint_position",
    ]
    assert any(op.op == "concat" for op in plan.ops)
    manager = ObservationManager(
        ObservationCfg(
            groups={
                "policy": ObsGroupCfg(
                    terms={
                        "joints": ObsTermCfg(
                            op="select",
                            params={
                                "entity": RobotEntityCfg(
                                    joint_names=("knee", "hip"),
                                    preserve_order=True,
                                ),
                                "field": "joint_position",
                            },
                        )
                    }
                )
            }
        ),
        spec,
        policy_width=2,
        observation_shapes=SCALAR_SHAPES,
    )
    out = manager.compute(
        PlanInputs(
            raw_state={
                "robot.joint.hip.joint_position": torch.tensor([[0.1]]),
                "robot.joint.knee.joint_position": torch.tensor([[0.2]]),
            }
        )
    )["policy"]
    assert torch.allclose(out, torch.tensor([[0.2, 0.1]]))


def test_ac_py_unit_obsmgr_004_policy_and_critic_groups() -> None:
    """AC_PY_UNIT_OBSMGR_004: policy and critic coexist with independent widths."""

    spec = _two_joint_spec()
    manager = ObservationManager(
        ObservationCfg(
            groups={
                "policy": ObsGroupCfg(
                    terms={
                        "hip": ObsTermCfg(
                            op="select",
                            params={"field": "robot.joint.hip.joint_position"},
                        )
                    }
                ),
                "critic": ObsGroupCfg(
                    terms={
                        "hip_v": ObsTermCfg(
                            op="select",
                            params={"field": "robot.joint.hip.joint_velocity"},
                        ),
                        "knee_v": ObsTermCfg(
                            op="select",
                            params={"field": "robot.joint.knee.joint_velocity"},
                        ),
                    }
                ),
            }
        ),
        spec,
        policy_width=1,
        observation_shapes=SCALAR_SHAPES,
    )
    assert manager.group_widths == {"policy": 1, "critic": 2}
    groups = manager.compute(
        PlanInputs(
            raw_state={
                "robot.joint.hip.joint_position": torch.tensor([[1.0]]),
                "robot.joint.hip.joint_velocity": torch.tensor([[2.0]]),
                "robot.joint.knee.joint_velocity": torch.tensor([[3.0]]),
            }
        )
    )
    assert groups["policy"].shape == (1, 1)
    assert groups["critic"].shape == (1, 2)
    assert torch.allclose(groups["critic"], torch.tensor([[2.0, 3.0]]))


def test_ac_py_unit_obsmgr_005_reset_is_noop_without_history() -> None:
    """AC_PY_UNIT_OBSMGR_005 (superseded by ticket 10): reset is a documented no-op."""

    spec = _two_joint_spec()
    manager = ObservationManager(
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
        observation_shapes=SCALAR_SHAPES,
    )
    manager.reset(torch.tensor([True, False]))
    manager.reset(None)


@pytest.mark.parametrize(
    ("build_cfg", "match"),
    [
        (
            lambda: ObservationCfg(
                groups={"policy": ObsGroupCfg(terms={"x": ObsTermCfg(op="not_an_operator", params={})})}
            ),
            "unknown observation operator",
        ),
        (
            lambda: ObservationCfg(
                groups={
                    "policy": ObsGroupCfg(
                        terms={
                            "x": ObsTermCfg(
                                op="select",
                                params={
                                    "entity": RobotEntityCfg(joint_names="missing_joint"),
                                    "field": "joint_position",
                                },
                            )
                        }
                    )
                }
            ),
            "matched no names",
        ),
        (
            lambda: ObservationCfg(
                groups={
                    "policy": ObsGroupCfg(
                        terms={
                            "hip": ObsTermCfg(
                                op="select",
                                params={"field": "robot.joint.hip.joint_position"},
                            )
                        },
                        members=("missing_term",),
                    )
                }
            ),
            "unknown term",
        ),
        (
            lambda: ObservationCfg(groups={"policy": ObsGroupCfg(terms={"empty": ObsTermCfg(op="concat", inputs=())})}),
            "width derivation failed",
        ),
    ],
)
def test_ac_py_unit_obsmgr_006_compile_errors(
    build_cfg: object,
    match: str,
) -> None:
    """AC_PY_UNIT_OBSMGR_006: missing op / entity miss / bad member / width fail."""

    spec = _two_joint_spec()
    cfg_factory = cast(Callable[[], ObservationCfg], build_cfg)
    with pytest.raises(ConfigError, match=match):
        compile_observation_plan(cfg_factory(), spec, policy_width=1, observation_shapes=SCALAR_SHAPES)


def _phantomx_observation_cfg() -> ObservationCfg:
    """Term declaration reverse-engineered from ticket 11's plan structure."""

    terms: dict[str, ObsTermCfg] = {
        "pose": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.body_pose"},
        ),
        "lin_vel_w": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.body_linear_velocity"},
        ),
        "ang_vel_w": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.body_angular_velocity"},
        ),
        "quat": ObsTermCfg(op="slice", inputs=("pose",), params={"start": 3, "width": 4}),
        "lin_vel_b": ObsTermCfg(op="rotate_inverse", inputs=("quat", "lin_vel_w")),
        "ang_vel_b": ObsTermCfg(op="rotate_inverse", inputs=("quat", "ang_vel_w")),
        "gravity_b": ObsTermCfg(
            op="projected_gravity",
            inputs=("quat",),
            params={"gravity": (0.0, 0.0, -1.0)},
        ),
        "velocity_cmd": ObsTermCfg(
            op="command",
            params={"channel": "velocity", "width": 3},
        ),
        "terrain": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.terrain_height"},
        ),
        "clearance": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.ground_clearance"},
        ),
    }
    contact_slots: list[str] = []
    for foot in PHANTOMX_FEET:
        slot = f"contact_{foot}"
        terms[slot] = ObsTermCfg(
            op="select",
            params={"field": f"robot.body.{foot}.contact"},
        )
        contact_slots.append(slot)
    terms["contacts"] = ObsTermCfg(op="concat", inputs=tuple(contact_slots))

    joint_pos_slots: list[str] = []
    joint_vel_slots: list[str] = []
    for joint in PHANTOMX_JOINTS:
        pos = f"jp_{joint}"
        vel = f"jv_{joint}"
        terms[pos] = ObsTermCfg(
            op="select",
            params={"field": f"robot.joint.{joint}.joint_position"},
        )
        terms[vel] = ObsTermCfg(
            op="select",
            params={"field": f"robot.joint.{joint}.joint_velocity"},
        )
        joint_pos_slots.append(pos)
        joint_vel_slots.append(vel)
    terms["joint_pos"] = ObsTermCfg(op="concat", inputs=tuple(joint_pos_slots))
    terms["joint_pos_rel"] = ObsTermCfg(
        op="joint_pos_rel",
        inputs=("joint_pos",),
        params={"default": PHANTOMX_JOINT_DEFAULTS},
    )
    terms["joint_vel"] = ObsTermCfg(op="concat", inputs=tuple(joint_vel_slots))
    terms["prev_action"] = ObsTermCfg(op="previous_action", params={"width": 18})
    terms["control_frame_dt"] = ObsTermCfg(op="control_frame_dt", params={"scale": 100.0})

    members = (
        "lin_vel_b",
        "ang_vel_b",
        "gravity_b",
        "velocity_cmd",
        "terrain",
        "clearance",
        "contacts",
        "joint_pos_rel",
        "joint_vel",
        "prev_action",
        "control_frame_dt",
    )
    return ObservationCfg(
        groups={"policy": ObsGroupCfg(terms=terms, members=members)},
    )


def test_ticket11_plan_structure_equivalence() -> None:
    """Declaration layer compiles to the same op/width/member structure as ticket 11."""

    expected = build_phantomx_observation_plan(PHANTOMX_SHAPES)
    actual = compile_observation_plan(
        _phantomx_observation_cfg(),
        _phantomx_spec(),
        policy_width=18,
        observation_shapes=PHANTOMX_SHAPES,
    )
    assert [op.op for op in actual.ops] == [op.op for op in expected.ops]
    assert [op.width for op in actual.ops] == [op.width for op in expected.ops]
    assert actual.groups["policy"] == expected.groups["policy"]
    assert actual.group_widths == expected.group_widths
    # Slot names and params must also align for true structural equivalence.
    for got, want in zip(actual.ops, expected.ops, strict=True):
        assert got.op == want.op
        assert got.inputs == want.inputs
        assert got.output == want.output
        assert got.width == want.width
        assert dict(got.params) == dict(want.params)


def test_observation_manager_isaac_lab_group_introspection_and_compute_group() -> None:
    """ObservationManager exposes grouped active_terms, group_obs_dim, group_obs_term_dim, and compute_group."""

    spec = _phantomx_spec()
    manager = ObservationManager(
        _phantomx_observation_cfg(),
        spec,
        policy_width=18,
        observation_shapes=PHANTOMX_SHAPES,
        command_channels={"velocity": 3},
    )
    assert list(manager.active_terms) == ["policy"]
    assert "prev_action" in manager.active_terms["policy"]
    assert manager.find_terms("joint_.*") == ["joint_pos_rel", "joint_vel"]
    assert manager.group_obs_dim == {"policy": (manager.group_widths["policy"],)}
    assert len(manager.group_obs_term_dim["policy"]) == len(manager.active_terms["policy"])
    assert sum(dim[0] for dim in manager.group_obs_term_dim["policy"]) == manager.group_widths["policy"]
    assert manager.group_obs_concatenate == {"policy": True}

    with pytest.raises(ConfigError, match="unknown observation group"):
        manager.compute_group("missing", PlanInputs(raw_state={}))


def test_compute_group_does_not_advance_rng_for_other_groups() -> None:
    """compute_group only samples RNG for the requested group, preserving RNG isolation."""

    spec = _two_joint_spec()
    cfg = ObservationCfg(
        groups={
            "policy": ObsGroupCfg(
                enable_corruption=True,
                terms={
                    "hip": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.hip.joint_position"},
                        noise=GaussianNoiseCfg(mean=0.0, std=0.25, operation="add"),
                    )
                },
            ),
            "aux": ObsGroupCfg(
                enable_corruption=True,
                terms={
                    "knee": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.knee.joint_position"},
                        noise=UniformNoiseCfg(n_min=-0.5, n_max=0.5, operation="add"),
                    )
                },
            ),
            "critic": ObsGroupCfg(
                enable_corruption=False,
                terms={
                    "hip_v": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.hip.joint_velocity"},
                    )
                },
                members=("hip", "hip_v"),
            ),
        }
    )
    inputs = PlanInputs(
        raw_state={
            "robot.joint.hip.joint_position": torch.tensor([[0.5], [0.25]]),
            "robot.joint.knee.joint_position": torch.tensor([[-0.2], [0.4]]),
            "robot.joint.hip.joint_velocity": torch.tensor([[1.0], [2.0]]),
        }
    )

    mgr_a = ObservationManager(cfg, spec, policy_width=1, observation_shapes=SCALAR_SHAPES)
    mgr_b = ObservationManager(cfg, spec, policy_width=1, observation_shapes=SCALAR_SHAPES)
    mgr_a.enable_corruption(torch.Generator().manual_seed(123))
    mgr_b.enable_corruption(torch.Generator().manual_seed(123))

    # Calling compute_group on clean "critic" must not advance the generator.
    critic_out = mgr_a.compute_group("critic", inputs)
    assert torch.equal(critic_out, torch.tensor([[0.5, 1.0], [0.25, 2.0]]))

    # Subsequent policy draw must match a fresh identically seeded manager.
    policy_a = mgr_a.compute_group("policy", inputs)
    policy_b = mgr_b.compute_group("policy", inputs)
    assert torch.equal(policy_a, policy_b)

    # Calling compute_group("policy") must not have consumed draws for "aux".
    aux_a = mgr_a.compute_group("aux", inputs)
    aux_b = mgr_b.compute_group("aux", inputs)
    assert torch.equal(aux_a, aux_b)


def test_observation_noise_is_deterministic_and_does_not_leak_global_rng() -> None:
    """Noise uses only the supplied torch.Generator and supports add, scale, abs, and disable."""

    spec = _two_joint_spec()
    cfg = ObservationCfg(
        groups={
            "policy": ObsGroupCfg(
                enable_corruption=True,
                terms={
                    "hip": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.hip.joint_position"},
                        noise=GaussianNoiseCfg(mean=0.1, std=0.2, operation="add"),
                    ),
                    "knee": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.knee.joint_position"},
                        noise=UniformNoiseCfg(n_min=0.8, n_max=1.2, operation="scale"),
                    ),
                    "hip_v": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.hip.joint_velocity"},
                        noise=GaussianNoiseCfg(mean=3.0, std=0.0, operation="abs"),
                    ),
                    "knee_v": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.knee.joint_velocity"},
                        noise=UniformNoiseCfg(n_min=0.0, n_max=0.0, operation="add"),
                    ),
                },
            )
        }
    )
    inputs = PlanInputs(
        raw_state={
            "robot.joint.hip.joint_position": torch.tensor([[1.0], [2.0]]),
            "robot.joint.knee.joint_position": torch.tensor([[10.0], [-10.0]]),
            "robot.joint.hip.joint_velocity": torch.tensor([[5.0], [6.0]]),
            "robot.joint.knee.joint_velocity": torch.tensor([[7.0], [8.0]]),
        }
    )

    mgr1 = ObservationManager(cfg, spec, policy_width=4, observation_shapes=SCALAR_SHAPES)
    mgr2 = ObservationManager(cfg, spec, policy_width=4, observation_shapes=SCALAR_SHAPES)
    mgr1.enable_corruption(torch.Generator().manual_seed(99))
    mgr2.enable_corruption(torch.Generator().manual_seed(99))

    global_state_before = torch.random.get_rng_state()
    out1 = mgr1.compute_group("policy", inputs)
    global_state_after = torch.random.get_rng_state()
    assert torch.equal(global_state_before, global_state_after)

    out2 = mgr2.compute(inputs)["policy"]
    assert torch.equal(out1, out2)

    # abs with std=0.0 replaces slice with exact mean; no-op add(0,0) leaves knee_v untouched.
    assert torch.equal(out1[:, 2], torch.tensor([3.0, 3.0]))
    assert torch.equal(out1[:, 3], torch.tensor([7.0, 8.0]))

    # Disabling corruption restores clean observations.
    mgr1.enable_corruption(None)
    assert not mgr1.corruption_enabled
    clean = mgr1.compute_group("policy", inputs)
    assert torch.equal(clean, torch.tensor([[1.0, 10.0, 5.0, 7.0], [2.0, -10.0, 6.0, 8.0]]))
