"""Check provider contracts with independent, externally defined factories."""

from dataclasses import replace

import pytest
import yaml

from uerl.core.inputs import InputField, InputRegistry, InputSpec, ResolvedInput
from uerl.errors import ConfigError


class ConstantFactory:
    provider_id = "example.constant"
    version = 1

    def validate(self, spec: InputSpec) -> ResolvedInput:
        unknown = set(spec.parameters) - {"value"}
        if unknown:
            raise ConfigError(f"unknown constant parameters: {unknown}", code="TEST_PARAMETER")
        effective = replace(spec, parameters={"value": spec.parameters.get("value", 3.0)})
        return ResolvedInput(
            effective, (InputField(f"input.{spec.name}.value", (2, 3), "m", "body", "position", self.provider_id),)
        )


def test_nested_configuration_is_frozen_and_yaml_round_trip_preserves_types() -> None:
    raw = {"pattern": [[1.0, 2.0], [3.0, 4.0]], "flags": {"enabled": True}}
    spec = InputSpec("scan", "example.ray", 1, parameters=raw, scene_bindings=("ground",))
    raw["pattern"][0][0] = 90.0  # type: ignore[index]
    restored = InputSpec.from_mapping(yaml.safe_load(yaml.safe_dump(spec.to_mapping())))
    assert restored.to_mapping()["parameters"] == {
        "pattern": [[1.0, 2.0], [3.0, 4.0]],
        "flags": {"enabled": True},
    }
    with pytest.raises(TypeError):
        spec.parameters["other"] = 1  # type: ignore[index]


def test_external_factory_compiles_literal_offsets_and_effective_defaults() -> None:
    registry = InputRegistry()
    registry.register(ConstantFactory())
    result = registry.compile(
        [InputSpec("left", "example.constant", 1), InputSpec("right", "example.constant", 1, parameters={"value": 9.0})]
    )
    assert [binding.offset for binding in result.fields] == [0, 6]
    assert [binding.descriptor.name for binding in result.fields] == ["input.left.value", "input.right.value"]
    assert result.width == 12
    assert result.inputs[0].spec.parameters["value"] == 3.0
    assert result.inputs[1].spec.parameters["value"] == 9.0


def test_unavailable_version_and_duplicate_registration_fail_before_binding() -> None:
    registry = InputRegistry()
    registry.register(ConstantFactory())
    with pytest.raises(ConfigError, match="already registered"):
        registry.register(ConstantFactory())
    with pytest.raises(ConfigError, match="not installed or version"):
        registry.compile([InputSpec("scan", "example.constant", 2)])
    with pytest.raises(ConfigError, match="duplicate input instance"):
        registry.compile([InputSpec("same", "example.constant", 1)] * 2)


@pytest.mark.parametrize(
    "change",
    [
        {"sampling": "async"},
        {"missing_data": "zero"},
        {"provider_version": True},
        {"scene_bindings": ("ground", "ground")},
        {"parameters": {"height": float("nan")}},
    ],
)
def test_unsupported_contracts_fail_with_field_path(change: dict[str, object]) -> None:
    values = {"name": "scan", "provider_id": "example.constant", "provider_version": 1, **change}
    with pytest.raises(ConfigError) as error:
        InputSpec.from_mapping(values)
    assert error.value.path


def test_factory_cannot_change_identity_or_publish_duplicate_outputs() -> None:
    class IdentityFactory(ConstantFactory):
        def validate(self, spec: InputSpec) -> ResolvedInput:
            return super().validate(replace(spec, name="changed"))

    registry = InputRegistry()
    registry.register(IdentityFactory())
    with pytest.raises(ConfigError, match="changed input identity"):
        registry.compile([InputSpec("scan", "example.constant", 1)])

    class DuplicateFactory(ConstantFactory):
        def validate(self, spec: InputSpec) -> ResolvedInput:
            return ResolvedInput(spec, (InputField("same", (1,), "1", "body", "value", self.provider_id),))

    registry = InputRegistry()
    registry.register(DuplicateFactory())
    with pytest.raises(ConfigError, match="multiple producers"):
        registry.compile([InputSpec("a", "example.constant", 1), InputSpec("b", "example.constant", 1)])


def test_field_shape_and_dtype_have_explicit_numeric_bounds() -> None:
    with pytest.raises(ConfigError, match="positive integers"):
        InputField("x", (True,), "m", "body", "position", "test")
    with pytest.raises(ConfigError, match="int32"):
        InputField("x", (2**30, 4), "m", "body", "position", "test")
    with pytest.raises(ConfigError, match="float32"):
        InputField("x", (2,), "m", "body", "position", "test", dtype="uint8")


def test_case_only_output_duplicates_match_native_field_name_rules() -> None:
    spec = InputSpec("scan", "example.constant", 1)
    with pytest.raises(ConfigError, match="unique"):
        ResolvedInput(
            spec,
            (
                InputField("Height", (1,), "m", "body", "height", "test"),
                InputField("height", (1,), "m", "body", "height", "test"),
            ),
        )


def test_provider_parameter_typo_is_not_silently_ignored() -> None:
    registry = InputRegistry()
    registry.register(ConstantFactory())
    with pytest.raises(ConfigError, match="unknown constant parameters"):
        registry.compile([InputSpec("scan", "example.constant", 1, parameters={"vaule": 9.0})])


def test_ray_factory_records_effective_parameters_and_distinct_output_meaning() -> None:
    from uerl.core.inputs import RayGroundFactory

    registry = InputRegistry()
    registry.register(RayGroundFactory())
    result = registry.compile(
        [
            InputSpec(
                "scan", "uerl.ray_ground", 1, attachment="root", parameters={"offsets_m": [[0.0, 0.0], [0.75, 0.0]]}
            ),
            InputSpec("clearance", "uerl.ray_ground", 1, attachment="root", parameters={"output": "clearance"}),
        ]
    )
    assert result.inputs[0].spec.to_mapping()["parameters"] == {
        "offsets_m": [[0.0, 0.0], [0.75, 0.0]],
        "start_height_m": 1.0,
        "end_depth_m": 2.0,
        "alignment": "yaw",
        "output": "height",
    }
    assert result.inputs[0].spec.scene_bindings == ("ground",)
    assert result.fields[0].descriptor.shape == (2,)
    assert result.fields[0].descriptor.semantic == "terrain_height"
    assert result.fields[1].descriptor.semantic == "ground_clearance"
    assert result.fields[1].offset == 2


@pytest.mark.parametrize(
    "parameters",
    [
        {"offsets_m": []},
        {"offsets_m": [[1.0, 2.0, 3.0]]},
        {"alignment": "full"},
        {"output": "camera"},
        {"start_height_m": -1.0},
        {"start_height_m": True},
        {"start_heigth_m": 1.0},
    ],
)
def test_ray_factory_rejects_unsupported_parameter_values(parameters: dict[str, object]) -> None:
    from uerl.core.inputs import RayGroundFactory

    with pytest.raises(ConfigError):
        RayGroundFactory().validate(InputSpec("scan", "uerl.ray_ground", 1, attachment="root", parameters=parameters))


def test_direct_task_compiles_declared_ray_input_into_export_contract() -> None:
    import torch

    from uerl.core.config.entity import RobotEntityCfg
    from uerl.core.config.robot import (
        ActuatorSpec,
        ConstraintFrame,
        JointTopology,
        ObservationSpec,
        ObsType,
        RobotSpec,
        RobotTopology,
    )
    from uerl.core.direct.manager_task import ManagerBasedTask
    from uerl.core.direct.robot_observation import ObservationShapeTable
    from uerl.core.direct.task import DirectTask, DirectTaskCfg
    from uerl.core.inputs import RayGroundFactory
    from uerl.core.mdp import lib as mdp
    from uerl.core.mdp.terms import (
        ActionCfg,
        ActionTermCfg,
        DoneTermCfg,
        ObservationCfg,
        ObsGroupCfg,
        ObsTermCfg,
        RewardCfg,
        RewTermCfg,
        TerminationCfg,
    )
    from uerl.policy.artifact import ArtifactTiming, ControlChannelSpec, ControlInterface, LocomotionMapping
    from uerl.training.export import robot_runtime_from_actuators
    from uerl.training.export_contract import (
        ActorRecipe,
        ExportContract,
        export_contract_from_yaml,
        export_contract_to_yaml,
    )

    ray = RayGroundFactory().validate(
        InputSpec(
            "terrain_scan",
            "uerl.ray_ground",
            1,
            attachment="root",
            parameters={"offsets_m": [[0.0, 0.0], [1.5, 0.0], [3.0, 0.0]]},
        )
    )
    frame = ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0))
    spec = RobotSpec(
        actuators=(
            ActuatorSpec(
                joint="hip",
                joint_index=0,
                body_index=1,
                coordinate_type="revolute",
                coordinate="twist",
                target_mode="position",
                target_unit="rad",
                stiffness=100.0,
                damping=5.0,
                effort_limit=50.0,
                default_pos=0.0,
                action_scale=0.5,
                index=0,
            ),
        ),
        observations=(
            ObservationSpec(
                type=ObsType.JOINT_POSITION,
                target="hip",
                target_kind="joint",
                body_index=1,
                joint_index=0,
                unit="rad",
                index=0,
            ),
        ),
        reset=(),
        body_names=("base_link", "leg"),
        topology=RobotTopology(
            body_names=("base_link", "leg"),
            body_motion_types=("simulated", "simulated"),
            root_body_index=0,
            fixed_base=False,
            joints=(
                JointTopology(
                    name="hip",
                    parent_body_index=0,
                    child_body_index=1,
                    degrees_of_freedom=1,
                    coordinate="twist",
                    coordinate_type="revolute",
                    unit="rad",
                    lower_limit=-1.0,
                    upper_limit=1.0,
                    child_frame=frame,
                    parent_frame=frame,
                    default_position=0.0,
                ),
            ),
        ),
    )
    shapes = ObservationShapeTable({ObsType.JOINT_POSITION: ()})
    cfg = DirectTaskCfg(
        task=DirectTask().config,
        actions=ActionCfg(terms={"hip": ActionTermCfg(entity=RobotEntityCfg(joint_names="hip"), scale=0.5)}),
        observations=ObservationCfg(
            groups={
                "policy": ObsGroupCfg(
                    terms={
                        "jpos": ObsTermCfg(op="select", params={"field": "robot.joint.hip.joint_position"}),
                        "scan": ObsTermCfg(op="select", params={"field": "input.terrain_scan.height"}),
                    },
                    members=("jpos", "scan"),
                )
            }
        ),
        terminations=TerminationCfg(
            terms={
                "timeout": DoneTermCfg(
                    func=mdp.terminations.time_out_seconds, time_out=True, params={"max_seconds": 1.0}
                )
            }
        ),
        rewards=RewardCfg(terms={"alive": RewTermCfg(func=mdp.rewards.is_alive, weight=1.0)}),
        control_interface=ControlInterface(
            kind="planar_locomotion",
            channels=(
                ControlChannelSpec(
                    name="velocity",
                    width=3,
                    default_values=(0.0, 0.0, 0.0),
                    recommended_min=(-1.0, 0.0, -1.0),
                    recommended_max=(1.0, 0.0, 1.0),
                    units=("m/s", "m/s", "rad/s"),
                ),
            ),
            locomotion=LocomotionMapping(channel="velocity", forward_index=0, lateral_index=1, yaw_rate_index=2),
        ),
    )
    task = ManagerBasedTask(
        cfg,
        robot_spec=spec,
        observation_shapes=shapes,
        extra_field_widths={"input.terrain_scan.height": 3},
    )
    assert "input.terrain_scan.height" in task.observation_plan.state_requirements
    obs = task.build_observations(
        {
            "robot.joint.hip.joint_position": torch.tensor([[0.25]]),
            "input.terrain_scan.height": torch.tensor([[0.1, 0.2, 0.3]]),
        },
        torch.tensor([True]),
        torch.zeros((1, 1)),
    )["policy"]
    assert obs.shape == (1, 4)
    assert torch.allclose(obs, torch.tensor([[0.25, 0.1, 0.2, 0.3]]))

    contract = ExportContract(
        task_id="test-ray-task",
        actor=ActorRecipe("test:Actor", (8, 8), "elu", True, ("policy",)),
        robot_id="test.robot",
        observation_plan=task.observation_plan,
        action_plan=task.action_plan,
        input_requirements=(ray,),
        observation_group_widths={"policy": 4},
        num_actions=1,
        control_interface=task.control_interface,
        robot_runtime=robot_runtime_from_actuators(spec.actuators),
        timing=ArtifactTiming(1 / 60, 1, 1),
    )
    restored = export_contract_from_yaml(export_contract_to_yaml(contract))
    assert restored.observation_plan.state_requirements == task.observation_plan.state_requirements
    assert len(restored.input_requirements) == 1
    assert restored.input_requirements[0].fields[0].name == "input.terrain_scan.height"
