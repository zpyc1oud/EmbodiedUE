from dataclasses import replace
from pathlib import Path

import pytest

from kinegen.core.inputs import HeightFieldFactory, HeightMap, RayGroundFactory
from kinegen.core.inputs.serialization import input_contract, parse_input_contract
from kinegen.errors import ConfigError
from kinegen.policy.artifact import PolicyArtifact
from kinegen.tasks.registry import create_default_registry


@pytest.mark.parametrize("robot", ["PhantomX", "Go2", "G1"])
def test_rough_uses_height_field(robot: str, tmp_path: Path) -> None:
    registry = create_default_registry(external_tasks=())
    rough = registry.resolve(f"KineGen-{robot}-Rough")
    grid = HeightFieldFactory().validate(rough.worker_config_factory().inputs[0])
    assert grid.fields[0].name == "input.height_map.clearance"
    assert grid.fields[0].width == 187
    assert grid.spec.attachment == ("torso_link" if robot == "G1" else "root")
    assert grid.spec.parameters["alignment"] == "yaw"
    assert grid.spec.parameters["offsets_m"] == HeightMap().resolve("height_map").spec.parameters["offsets_m"]
    assert parse_input_contract(input_contract((grid,))) == (grid,)

    # Policy metadata persists the selected provider, not the map or a ray fallback.
    fixture = Path(__file__).parents[2] / "parity/cases/controller/cartpole_controller.onnx"
    artifact = replace(PolicyArtifact.read(fixture), input_requirements=(grid,))
    path = tmp_path / "policy.onnx"
    artifact.write(path)
    assert PolicyArtifact.read(path).input_requirements == (grid,)


def test_third_party_robot_or_map_does_not_require_builtin_task_names() -> None:
    sensor = HeightMap(size=(0.4, 0.2), resolution=0.2, output="height")
    field = sensor.resolve("lookahead", attachment="body_mount", ground="floor")
    assert field.spec.provider_id == "uerl.height_field"
    assert field.spec.scene_bindings == ("floor",)
    assert field.spec.attachment == "body_mount"
    assert field.fields[0].width == 6
    with pytest.raises(ConfigError, match=r"uerl\.ray_ground"):
        RayGroundFactory().validate(field.spec)
    ray = sensor.resolve("lookahead", backend="ray")
    assert ray.spec.provider_id == "uerl.ray_ground"
