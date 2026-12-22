from dataclasses import replace
from pathlib import Path

import pytest

from kinegen.core.inputs import HeightFieldFactory, HeightMap, RayGroundFactory
from kinegen.core.inputs.serialization import input_contract, parse_input_contract
from kinegen.errors import ConfigError
from kinegen.policy.artifact import PolicyArtifact
from kinegen.tasks.registry import create_default_registry


@pytest.mark.parametrize(("robot", "output"), [("PhantomX", "height"), ("Go2", "clearance")])
def test_baked_rough_only_changes_terrain_source(robot: str, output: str, tmp_path: Path) -> None:
    registry = create_default_registry(external_tasks=())
    base = registry.resolve(f"KineGen-{robot}-Rough")
    baked = registry.resolve(f"KineGen-{robot}-Rough-HeightField")
    ray_worker, field_worker = base.worker_config_factory(), baked.worker_config_factory()
    assert replace(field_worker, inputs=ray_worker.inputs) == ray_worker
    assert base.runner_config_factory() == baked.runner_config_factory()
    assert base.task_config_factory() == baked.task_config_factory()
    ray = RayGroundFactory().validate(ray_worker.inputs[0])
    grid = HeightFieldFactory().validate(field_worker.inputs[0])
    assert replace(grid.spec, provider_id=ray.spec.provider_id) == ray.spec
    assert replace(grid.fields[0], source=ray.fields[0].source) == ray.fields[0]
    assert grid.fields[0].name == f"input.height_map.{output}"
    assert grid.fields[0].width == 187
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
