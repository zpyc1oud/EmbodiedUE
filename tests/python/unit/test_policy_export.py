"""Verify policy export binds DirectTask plans with RSL-RL ONNX into .uerlpol."""

from __future__ import annotations

from dataclasses import replace
from pathlib import Path
from typing import cast

import numpy as np
import onnxruntime as ort
import pytest
import torch
import yaml
from rsl_rl.models.mlp_model import MLPModel
from tensordict import TensorDict

from tests.python.builders import (
    build_sample_action_plan as _action_plan,
)
from tests.python.builders import (
    build_sample_observation_plan as _observation_plan,
)
from tests.python.builders import (
    build_sample_policy_metadata as _metadata,
)
from tests.python.builders import (
    build_sample_robot_runtime as _robot_runtime,
)
from tests.python.builders import (
    build_tiny_mlp_onnx,
)
from uerl.application.run_config import build_run_config
from uerl.core.direct.manager_task import ManagerBasedTask
from uerl.core.direct.task import DirectTask
from uerl.core.inputs import InputField, InputSpec, ResolvedInput
from uerl.core.mdp.executor import PlanExecutor, PlanInputs
from uerl.core.mdp.terms import ObservationCfg
from uerl.errors import ConfigError
from uerl.policy.artifact import (
    ARTIFACT_FORMAT_VERSION,
    ArtifactTiming,
    ControlChannelSpec,
    ControlInterface,
    LocomotionMapping,
    PolicyArtifact,
)
from uerl.training.export import _export_policy_artifact, export_policy, export_policy_offline
from uerl.training.export_contract import (
    EXPORT_CONTRACT_SCHEMA_VERSION,
    ActorRecipe,
    ExportContract,
    export_contract_from_yaml,
    load_export_contract,
    write_export_contract,
)
from uerl.training.rsl_rl import UERLOnPolicyRunner
from uerl.training.rsl_rl.config import build_rsl_rl_train_config


def _make_rsl_deterministic_export(
    tmp_path: Path,
) -> tuple[ort.InferenceSession, np.ndarray, np.ndarray, float, torch.nn.Module]:
    """Export a real RSL-RL MLP wrapper with normalization and a non-zero Gaussian std."""

    torch.manual_seed(20260911)
    model = MLPModel(
        obs=TensorDict({"policy": torch.zeros((1, 4), dtype=torch.float32)}, batch_size=[1]),
        obs_groups={"actor": ["policy"]},
        obs_set="actor",
        output_dim=2,
        hidden_dims=(8, 8),
        activation="elu",
        obs_normalization=True,
        distribution_cfg={
            "class_name": "rsl_rl.modules.distribution:GaussianDistribution",
            "init_std": 0.5,
            "learn_std": False,
        },
    )
    model.eval()
    with torch.no_grad():
        model.obs_normalizer._mean.copy_(torch.tensor([[0.25, -0.5, 1.0, 0.75]]))
        model.obs_normalizer._std.copy_(torch.tensor([[0.5, 1.5, 2.0, 0.75]]))

    observation = np.asarray([[0.75, -1.25, 2.5, -0.25]], dtype=np.float32)
    observation_tensor = torch.from_numpy(observation)
    reference = (
        model(
            TensorDict({"policy": observation_tensor}, batch_size=[1]),
            stochastic_output=False,
        )
        .detach()
        .cpu()
        .numpy()
    )

    # The model has a non-zero exploration std, but the export wrapper must use
    # the deterministic output transform and keep normalization inside the graph.
    model(
        TensorDict({"policy": observation_tensor}, batch_size=[1]),
        stochastic_output=True,
    )
    std = float(model.output_std.detach().cpu().reshape(-1)[0])
    onnx_model = model.as_onnx(verbose=False)
    onnx_model.eval()
    onnx_path = tmp_path / "rsl_deterministic.onnx"
    torch.onnx.export(
        onnx_model,
        (observation_tensor,),
        str(onnx_path),
        export_params=True,
        opset_version=18,
        input_names=["obs"],
        output_names=["actions"],
    )
    session = ort.InferenceSession(str(onnx_path), providers=["CPUExecutionProvider"])
    return session, observation, reference, std, onnx_model


def test_ac_py_unit_export_006_rsl_onnx_is_bitwise_stable_for_nonzero_observation(
    tmp_path: Path,
) -> None:
    """AC_PY_UNIT_EXPORT_006: repeated ONNX inference is byte-identical."""

    session, observation, reference, std, _ = _make_rsl_deterministic_export(tmp_path)
    outputs = [session.run(["actions"], {"obs": observation})[0] for _ in range(3)]

    assert np.any(observation != 0.0)
    assert std == pytest.approx(0.5, abs=1.0e-7)
    assert outputs[0].tobytes() == outputs[1].tobytes() == outputs[2].tobytes()
    np.testing.assert_allclose(outputs[0], reference, atol=2.0e-5, rtol=2.0e-5)


def test_ac_py_unit_export_007_deterministic_reference_rejects_fixed_noise(tmp_path: Path) -> None:
    """AC_PY_UNIT_EXPORT_007: ONNX matches PyTorch, while injected noise does not."""

    session, observation, reference, _, onnx_model = _make_rsl_deterministic_export(tmp_path)
    output = session.run(["actions"], {"obs": observation})[0]
    np.testing.assert_allclose(output, reference, atol=2.0e-5, rtol=2.0e-5)

    class _FixedNoiseExport(torch.nn.Module):
        def __init__(self, base: torch.nn.Module) -> None:
            super().__init__()
            self.base = base

        def forward(self, values: torch.Tensor) -> torch.Tensor:
            return cast(torch.Tensor, self.base(values)) + 0.125

    # A fixed non-zero perturbation is a concrete wrong export; it must not be
    # accepted by the same deterministic reference tolerance.
    wrong_path = tmp_path / "rsl_wrong_noise.onnx"
    wrong_model = _FixedNoiseExport(onnx_model).eval()
    observation_tensor = torch.from_numpy(observation)
    torch.onnx.export(
        wrong_model,
        (observation_tensor,),
        str(wrong_path),
        export_params=True,
        opset_version=18,
        input_names=["obs"],
        output_names=["actions"],
    )
    wrong_session = ort.InferenceSession(str(wrong_path), providers=["CPUExecutionProvider"])
    wrong_output = wrong_session.run(["actions"], {"obs": observation})[0]
    assert not np.allclose(wrong_output, reference, atol=2.0e-5, rtol=2.0e-5)


def _make_onnx(input_width: int, output_width: int) -> bytes:
    return build_tiny_mlp_onnx(input_width, output_width)


def _timing() -> ArtifactTiming:
    return ArtifactTiming(1.0 / 60.0, 1, 1)


def _bound_manager_task() -> ManagerBasedTask:
    """Create a real Manager Task whose capability can safely authorize export."""

    from tests.python.unit.test_cartpole_product_task import CARTPOLE_SHAPES, _robot_spec
    from uerl.tasks.cartpole import CartPoleTaskConfig, create_cartpole_task

    task = create_cartpole_task(CartPoleTaskConfig())
    task.bind_robot_spec(_robot_spec(), observation_shapes=CARTPOLE_SHAPES)
    return task


class _FakeOnnxRunner:
    """Test-only runner: writes a fixed ONNX file via export_policy_to_onnx."""

    def __init__(self, onnx_bytes: bytes, *, fail: bool = False) -> None:
        self._onnx_bytes = onnx_bytes
        self._fail = fail
        self.export_calls = 0
        self.last_export_path: Path | None = None

    def export_policy_to_onnx(
        self,
        path: str,
        filename: str = "policy.onnx",
        verbose: bool = False,
    ) -> None:
        del verbose
        self.export_calls += 1
        target_dir = Path(path)
        target_dir.mkdir(parents=True, exist_ok=True)
        target = target_dir / filename
        target.write_bytes(self._onnx_bytes)
        self.last_export_path = target
        if self._fail:
            raise RuntimeError("forced export failure")


def test_ac_py_unit_export_001_artifact_read_validate_matches_plan_widths(tmp_path: Path) -> None:
    """AC_PY_UNIT_EXPORT_001: exported artifact is readable/valid; widths match ONNX."""

    # Arrange
    task = _bound_manager_task()
    assert task.robot_spec is not None
    observation_plan = task.observation_plan
    action_plan = task.action_plan
    obs_width = observation_plan.group_widths["policy"]
    act_width = action_plan.policy_width
    onnx_bytes = _make_onnx(obs_width, act_width)
    runner = _FakeOnnxRunner(onnx_bytes)
    output = tmp_path / "policy.uerlpol"

    # Act
    written = export_policy(
        task=task,
        runner=runner,
        output=output,
        metadata=_metadata(),
        robot_runtime=_robot_runtime(actuator_count=len(task.robot_spec.actuators)),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
    )
    restored = PolicyArtifact.read(output)
    restored.validate()

    # Assert
    assert written.format_version == ARTIFACT_FORMAT_VERSION
    assert restored.onnx == onnx_bytes
    assert restored.timing == _timing()
    assert restored.observation_plan.group_widths["policy"] == obs_width
    assert restored.action_plan.policy_width == act_width
    assert runner.export_calls == 1


def test_ac_py_unit_export_002_takes_direct_task_objects_not_rebuild(tmp_path: Path) -> None:
    """AC_PY_UNIT_EXPORT_002: returned and saved plans preserve the supported Task declaration."""

    from tests.python.unit.test_cartpole_product_task import CARTPOLE_SHAPES, _robot_spec
    from uerl.tasks.cartpole import CartPoleTaskConfig, build_cartpole_composed_cfg

    # A supported Manager declaration deliberately differs from CartPole defaults.
    spec = _robot_spec()
    cfg = build_cartpole_composed_cfg(CartPoleTaskConfig(), spec)
    policy = cfg.observations.groups["policy"]
    policy = replace(
        policy,
        members=("cart_vel", "cart_pos", "pole_vel", "pole_pos"),
        terms={**policy.terms, "pole_pos": replace(policy.terms["pole_pos"], scale=2.0, clip=(-1.0, 1.0))},
    )
    task = ManagerBasedTask(
        replace(cfg, observations=ObservationCfg(groups={"policy": policy})),
        robot_spec=spec,
        batch_size=2,
        observation_shapes=CARTPOLE_SHAPES,
    )
    assert task.robot_spec is not None
    observation_plan = task.observation_plan
    action_plan = task.action_plan
    runner = _FakeOnnxRunner(_make_onnx(observation_plan.group_widths["policy"], action_plan.policy_width))
    output = tmp_path / "policy.uerlpol"

    # Act
    artifact = export_policy(
        task=task,
        runner=runner,
        output=output,
        metadata=_metadata(),
        robot_runtime=_robot_runtime(actuator_count=len(task.robot_spec.actuators)),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
    )

    # Assert object identity excludes reconstruction from task config.
    assert artifact.observation_plan is observation_plan
    assert artifact.action_plan is action_plan

    # Validate the shipped file, not only the object returned by the service.
    restored = PolicyArtifact.read(output)
    assert restored.observation_plan.groups["policy"] == ("cart_vel", "cart_pos", "pole_vel", "pole_pos")
    inputs = PlanInputs(
        raw_state={
            "robot.joint.pole.joint_position": torch.tensor([[0.6], [-0.2]]),
            "robot.joint.pole.joint_velocity": torch.tensor([[2.0], [-6.0]]),
            "robot.joint.cart.joint_position": torch.tensor([[3.0], [7.0]]),
            "robot.joint.cart.joint_velocity": torch.tensor([[4.0], [-8.0]]),
        }
    )
    processed = PlanExecutor(restored.observation_plan).execute(inputs)["policy"]
    # Absolute tolerance covers float32 scaling and representation of the -0.4 literal.
    torch.testing.assert_close(
        processed, torch.tensor([[4.0, 3.0, 2.0, 1.0], [-8.0, 7.0, -6.0, -0.4]]), rtol=0, atol=1e-7
    )


def test_ac_py_unit_export_003_same_checkpoint_yields_identical_artifact_bytes(
    tmp_path: Path,
) -> None:
    """AC_PY_UNIT_EXPORT_003: identical inputs → bitwise-identical artifact bytes.

    ArtifactMetadata has no timestamps; fixed metadata + fixed ONNX bytes make
    byte identity the primary criterion (no degradation to inference-output
    comparison needed for this fake-runner path).
    """

    # Arrange
    onnx_bytes = _make_onnx(4, 2)
    observation_plan = _observation_plan(4)
    action_plan = _action_plan(2)
    metadata = _metadata()
    first_out = tmp_path / "a.uerlpol"
    second_out = tmp_path / "b.uerlpol"

    # Act
    _export_policy_artifact(
        observation_plan=observation_plan,
        action_plan=action_plan,
        runner=_FakeOnnxRunner(onnx_bytes),
        output=first_out,
        metadata=metadata,
        robot_runtime=_robot_runtime(actuator_count=2),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
        control_interface=ControlInterface(kind="custom", channels=()),
    )
    _export_policy_artifact(
        observation_plan=observation_plan,
        action_plan=action_plan,
        runner=_FakeOnnxRunner(onnx_bytes),
        output=second_out,
        metadata=metadata,
        robot_runtime=_robot_runtime(actuator_count=2),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
        control_interface=ControlInterface(kind="custom", channels=()),
    )

    # Assert
    assert first_out.read_bytes() == second_out.read_bytes()


def test_ac_py_unit_export_004_onnx_segment_matches_runner_file_bytes(tmp_path: Path) -> None:
    """AC_PY_UNIT_EXPORT_004: artifact ONNX bytes == runner.export_policy_to_onnx output.

    Proves the exporter did not re-serialize, quantize, or otherwise transform
    weights between RSL-RL's file and the artifact segment.
    """

    # Arrange
    onnx_bytes = _make_onnx(4, 2)
    runner = _FakeOnnxRunner(onnx_bytes)
    observation_plan = _observation_plan(4)
    action_plan = _action_plan(2)
    output = tmp_path / "policy.uerlpol"

    # Act
    artifact = _export_policy_artifact(
        observation_plan=observation_plan,
        action_plan=action_plan,
        runner=runner,
        output=output,
        metadata=_metadata(),
        robot_runtime=_robot_runtime(actuator_count=2),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
        control_interface=ControlInterface(kind="custom", channels=()),
    )

    # Assert — byte identity with what the runner wrote (captured before cleanup).
    assert artifact.onnx == onnx_bytes
    restored = PolicyArtifact.read(output)
    assert restored.onnx == onnx_bytes


def test_ac_py_unit_export_005_temp_files_cleaned_on_success_and_failure(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """AC_PY_UNIT_EXPORT_005: temporary export directory is removed on both paths."""

    import tempfile

    created: list[Path] = []
    real_mkdtemp = tempfile.mkdtemp

    def tracking_mkdtemp(
        suffix: str | None = None,
        prefix: str | None = None,
        dir: str | None = None,
    ) -> str:
        path = Path(real_mkdtemp(suffix=suffix, prefix=prefix, dir=dir))
        created.append(path)
        return str(path)

    monkeypatch.setattr(tempfile, "mkdtemp", tracking_mkdtemp)

    observation_plan = _observation_plan(4)
    action_plan = _action_plan(2)
    onnx_bytes = _make_onnx(4, 2)
    success_out = tmp_path / "ok.uerlpol"
    fail_out = tmp_path / "fail.uerlpol"

    # Act — success path
    _export_policy_artifact(
        observation_plan=observation_plan,
        action_plan=action_plan,
        runner=_FakeOnnxRunner(onnx_bytes),
        output=success_out,
        metadata=_metadata(),
        robot_runtime=_robot_runtime(actuator_count=2),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
        control_interface=ControlInterface(kind="custom", channels=()),
    )
    # Act — failure path (runner writes then raises)
    with pytest.raises(RuntimeError, match="forced export failure"):
        _export_policy_artifact(
            observation_plan=observation_plan,
            action_plan=action_plan,
            runner=_FakeOnnxRunner(onnx_bytes, fail=True),
            output=fail_out,
            metadata=_metadata(),
            robot_runtime=_robot_runtime(actuator_count=2),
            timing=_timing(),
            task_id="cartpole.balance",
            robot_id="cartpole",
            control_interface=ControlInterface(kind="custom", channels=()),
        )

    # Assert
    assert len(created) == 2
    for path in created:
        assert not path.exists(), f"temp export dir left behind: {path}"
    assert success_out.is_file()
    assert not fail_out.exists()


def test_export_capability_rejects_python_only_task_before_onnx_export(tmp_path: Path) -> None:
    """Unsupported Python task math must fail before the expensive exporter runs."""

    task = DirectTask()
    runner = _FakeOnnxRunner(b"not reached")

    with pytest.raises(ConfigError) as raised:
        export_policy(
            task=task,
            runner=runner,
            output=tmp_path / "unsupported.uerlpol",
            metadata=_metadata(),
            robot_runtime=_robot_runtime(actuator_count=1),
            timing=_timing(),
            task_id="python.only",
            robot_id="test.robot",
        )

    assert raised.value.code == "TASK_CAPABILITY_UNSUPPORTED"
    assert raised.value.path == "task.capabilities.export"
    assert "Manager-generated" in str(raised.value)
    assert runner.export_calls == 0
    assert not (tmp_path / "unsupported.uerlpol").exists()


def test_export_capability_rejects_unknown_before_onnx_export(
    tmp_path: Path,
    capsys: pytest.CaptureFixture[str],
) -> None:
    """An unresolved Manager export status cannot proceed as an assumption."""

    from uerl.tasks.cartpole import CartPoleTaskConfig, create_cartpole_task

    task = create_cartpole_task(CartPoleTaskConfig())
    runner = _FakeOnnxRunner(b"not reached")

    with pytest.raises(ConfigError) as raised:
        export_policy(
            task=task,
            runner=runner,
            output=tmp_path / "unknown.uerlpol",
            metadata=_metadata(),
            robot_runtime=_robot_runtime(actuator_count=1),
            timing=_timing(),
            task_id="cartpole.unbound",
            robot_id="test.robot",
        )

    assert raised.value.code == "TASK_CAPABILITY_UNKNOWN"
    assert raised.value.path == "task.capabilities.export"
    assert "after binding" in str(raised.value)
    assert "export=unknown" in capsys.readouterr().out
    assert runner.export_calls == 0
    assert not (tmp_path / "unknown.uerlpol").exists()


def test_export_contract_yaml_round_trip_and_tamper_rejection(tmp_path: Path) -> None:
    """Persist and validate ExportContract schema and observation group widths."""

    obs_plan = _observation_plan(4)
    action_plan = _action_plan(2)
    contract = ExportContract(
        task_id="UERL-CartPole-Direct-v0",
        robot_id="uerl.robot.cartpole",
        actor=ActorRecipe("test:Actor", (8, 8), "elu", True, ("left", "right")),
        observation_plan=obs_plan,
        action_plan=action_plan,
        input_requirements=(
            ResolvedInput(
                spec=InputSpec(name="cart_position", provider_id="uerl.test", provider_version=1),
                fields=(
                    InputField(
                        name="cart_position.value",
                        shape=(3,),
                        unit="m",
                        frame="world",
                        semantic="position",
                        source="input",
                    ),
                ),
            ),
        ),
        observation_group_widths={"policy": 4, "left": 2, "right": 2},
        num_actions=2,
        robot_runtime=_robot_runtime(),
        timing=_timing(),
        control_interface=ControlInterface(kind="custom", channels=()),
    )
    path = tmp_path / "export_contract.yaml"
    write_export_contract(path, contract)
    loaded = load_export_contract(path)

    assert loaded == contract
    payload = yaml.safe_load(path.read_text(encoding="utf-8"))
    assert export_contract_from_yaml(yaml.safe_dump(payload, sort_keys=True)) == contract
    for section, key in (("robot_runtime", "actuators"), ("input_contract", "requirements"), ("timing", "physics_dt")):
        changed = yaml.safe_load(path.read_text(encoding="utf-8"))
        if section == "timing":
            changed[section][key] *= 2
        elif section == "input_contract":
            changed[section][key][0]["fields"][0]["unit"] = "cm"
        else:
            changed[section][key].reverse()
        with pytest.raises(ConfigError, match="binding"):
            export_contract_from_yaml(yaml.safe_dump(changed))

    payload["actor"]["obs_groups"].reverse()
    with pytest.raises(ConfigError, match="binding"):
        export_contract_from_yaml(yaml.safe_dump(payload))
    del payload["binding_sha256"]
    with pytest.raises(ConfigError, match="binding_sha256"):
        export_contract_from_yaml(yaml.safe_dump(payload))
    del payload["timing"], payload["robot_runtime"]
    payload["schema_version"] = 2
    with pytest.raises(ConfigError, match="original matching version") as old:
        export_contract_from_yaml(yaml.safe_dump(payload))
    assert old.value.code == "UNSUPPORTED_EXPORT_CONTRACT_SCHEMA"

    tampered = path.read_text(encoding="utf-8").replace(
        "observation_group_widths:\n  policy: 4",
        "observation_group_widths:\n  policy: 5",
    )
    with pytest.raises(ConfigError) as raised:
        export_contract_from_yaml(tampered, path=str(path))
    assert raised.value.code == "EXPORT_CONTRACT_INVALID"

    bad_schema = path.read_text(encoding="utf-8").replace("schema_version: 3", "schema_version: 99")
    with pytest.raises(ConfigError) as schema_err:
        export_contract_from_yaml(bad_schema, path=str(path))
    assert schema_err.value.code == "UNSUPPORTED_EXPORT_CONTRACT_SCHEMA"


@pytest.mark.parametrize(
    ("keep_keys", "missing"),
    [
        (None, None),
        (("actor_state_dict", "infos"), None),
        (("actor_state_dict",), "infos"),
        (("infos",), "actor_state_dict"),
    ],
)
def test_export_policy_offline_matches_pytorch_actor_with_obs_normalization(
    tmp_path: Path, keep_keys: tuple[str, ...] | None, missing: str | None
) -> None:
    """Export one real normalized checkpoint offline and verify ONNX parity."""

    from rsl_rl.env import VecEnv

    class _TrainDirectEnvStub:
        def curriculum_state_dict(self) -> dict[str, object]:
            return {}

    class _TrainVecEnvStub(VecEnv):  # type: ignore[misc]
        def __init__(self) -> None:
            self.direct_env = _TrainDirectEnvStub()
            self.num_envs = 2
            self.num_actions = 2
            self.max_episode_length = 10
            self.device = "cpu"
            self.cfg = object()

        def get_observations(self) -> TensorDict:
            return TensorDict({"policy": torch.zeros((2, 4), dtype=torch.float32)}, batch_size=[2])

        def step(self, actions: torch.Tensor) -> tuple[TensorDict, torch.Tensor, torch.Tensor, dict[str, object]]:
            del actions
            raise NotImplementedError

        def reset(self, *, seed: int | None = None) -> tuple[TensorDict, dict[str, object]]:
            del seed
            return self.get_observations(), {}

    torch.manual_seed(20260912)
    base_cfg = build_run_config(
        "UERL-CartPole-Direct-v0",
        overrides={
            "worker.slot_count": "2",
            "runner.device": "cpu",
            "logging.run_directory": str(tmp_path / "run"),
        },
    )
    params = dict(base_cfg.runner.parameters)
    params["hidden_dims"] = (8, 8)
    params["obs_normalization"] = True
    train_cfg = replace(base_cfg, runner=replace(base_cfg.runner, parameters=params))
    train_config = build_rsl_rl_train_config(train_cfg)
    recipe = ActorRecipe.from_train_config(train_config)
    runner = UERLOnPolicyRunner(
        _TrainVecEnvStub(),
        train_config,
        log_dir=None,
        device="cpu",
    )
    sample_obs = TensorDict(
        {"policy": torch.tensor([[1.5, -0.5, 0.25, -2.0], [0.5, 1.5, -1.25, 0.0]])},
        batch_size=[2],
    )
    runner.alg.actor.update_normalization(sample_obs)
    checkpoint = tmp_path / "model_final.pt"
    contract = ExportContract(
        task_id=train_cfg.task_id,
        robot_id=train_cfg.worker.robot_id,
        actor=recipe,
        observation_plan=_observation_plan(4),
        action_plan=_action_plan(2),
        input_requirements=(),
        observation_group_widths={"policy": 4},
        num_actions=2,
        robot_runtime=_robot_runtime(),
        timing=ArtifactTiming(train_cfg.worker.physics_dt, *train_cfg.worker.decimation),
        control_interface=ControlInterface(kind="custom", channels=()),
    )
    runner.export_binding_sha256 = contract.binding_sha256
    runner.save(str(checkpoint), infos={"uerl_direct_env_random": {"seed": 7}})
    if keep_keys is not None:
        # No optimizer, critic, iteration or curriculum is consumed by the exported actor.
        payload = torch.load(checkpoint, map_location="cpu", weights_only=False)
        torch.save({name: payload[name] for name in keep_keys}, checkpoint)

    output = tmp_path / "offline.uerlpol"
    export_cfg = build_run_config(
        "UERL-CartPole-Direct-v0",
        overrides={
            "worker.slot_count": "1",
            "runner.device": "cpu",
            "logging.run_directory": str(tmp_path / "run"),
        },
    )
    export_params = dict(export_cfg.runner.parameters)
    export_params["hidden_dims"] = (8, 8)
    export_params["obs_normalization"] = True
    export_params["learning_rate"] = 0.00123
    export_params["init_std"] = 0.9
    export_cfg = replace(export_cfg, runner=replace(export_cfg.runner, parameters=export_params))

    def export() -> PolicyArtifact:
        return export_policy_offline(
            contract=contract,
            checkpoint=checkpoint,
            config=export_cfg,
            output=output,
            metadata=_metadata(),
            robot_runtime=contract.robot_runtime,
            timing=contract.timing,
        )

    if missing is not None:
        with pytest.raises(ConfigError) as error:
            export()
        assert error.value.code == "INVALID_CHECKPOINT"
        assert error.value.path == missing
        assert not output.exists()
        return

    artifact = export()
    reloaded = PolicyArtifact.read(output)
    assert reloaded.task_id == artifact.task_id

    policy = runner.get_inference_policy(device="cpu")
    ort_session = ort.InferenceSession(reloaded.onnx, providers=["CPUExecutionProvider"])
    for probe in (
        np.array([[0.3, -0.7, 1.1, 0.2]], dtype=np.float32),
        np.array([[-0.4, 0.8, -0.2, 0.9]], dtype=np.float32),
    ):
        ort_out = ort_session.run(None, {ort_session.get_inputs()[0].name: probe})[0]
        with torch.no_grad():
            torch_out = policy(TensorDict({"policy": torch.from_numpy(probe)}, batch_size=[1])).numpy()
        np.testing.assert_allclose(ort_out, torch_out, atol=2e-5, rtol=2e-5)


def test_phantomx_composed_cfg_declares_planar_locomotion_control_interface() -> None:
    """PhantomX composed configs declare planar_locomotion bounds in SI units."""

    from tests.python.builders import build_phantomx_robot_spec
    from uerl.tasks.phantomx.composed import build_phantomx_walk_cfg
    from uerl.tasks.phantomx.config import PhantomXCommandConfig, PhantomXTaskConfig

    spec = build_phantomx_robot_spec()
    default_cfg = build_phantomx_walk_cfg(PhantomXTaskConfig(), spec)
    expected_default = ControlInterface(
        kind="planar_locomotion",
        coordinate_frame="ue_left_handed_z_up",
        channels=(
            ControlChannelSpec(
                name="velocity",
                width=3,
                default_values=(0.0, 0.0, 0.0),
                recommended_min=(-0.5, 0.0, -1.0),
                recommended_max=(0.5, 0.0, 1.0),
                units=("m/s", "m/s", "rad/s"),
            ),
        ),
        locomotion=LocomotionMapping(
            channel="velocity",
            forward_index=0,
            lateral_index=1,
            yaw_rate_index=2,
        ),
    )
    assert default_cfg.control_interface == expected_default
    custom_params = PhantomXTaskConfig(
        max_yaw_rate=1.0,
        command=PhantomXCommandConfig(
            initial_speed_max=0.4,
            post_turn_speed_max=0.8,
            lateral_speed_min=-0.3,
            lateral_speed_max=0.2,
            yaw_rate_min=-1.5,
            yaw_rate_max=0.5,
        ),
    )
    custom_cfg = build_phantomx_walk_cfg(custom_params, spec)
    assert custom_cfg.control_interface is not None
    assert custom_cfg.control_interface.channels[0].recommended_min == (-0.8, -0.3, -1.5)
    assert custom_cfg.control_interface.channels[0].recommended_max == (0.8, 0.3, 1.5)


def test_cartpole_composed_cfg_declares_custom_empty_control_interface() -> None:
    """CartPole composed config explicitly declares a zero-channel custom ControlInterface."""

    from tests.python.unit.test_cartpole_product_task import _robot_spec
    from uerl.tasks.cartpole import CartPoleTaskConfig, build_cartpole_composed_cfg

    cfg = build_cartpole_composed_cfg(CartPoleTaskConfig(), _robot_spec())
    assert cfg.control_interface == ControlInterface(kind="custom", channels=())


def test_export_contract_round_trips_control_interface_v3(tmp_path: Path) -> None:
    """ExportContract schema v3 round-trips control_interface and rejects schema v1."""

    assert EXPORT_CONTRACT_SCHEMA_VERSION == 3
    control_interface = ControlInterface(
        kind="planar_locomotion",
        channels=(
            ControlChannelSpec(
                name="velocity",
                width=3,
                default_values=(0.0, 0.0, 0.0),
                recommended_min=(-0.5, 0.0, -1.0),
                recommended_max=(0.5, 0.0, 1.0),
                units=("m/s", "m/s", "rad/s"),
            ),
        ),
        locomotion=LocomotionMapping(
            channel="velocity",
            forward_index=0,
            lateral_index=1,
            yaw_rate_index=2,
        ),
    )
    contract = ExportContract(
        task_id="UERL-PhantomX-Walk-v0",
        robot_id="uerl.robot.skeletal_mesh",
        actor=ActorRecipe("test:Actor", (8, 8), "elu", True, ("policy",)),
        observation_plan=_observation_plan(4),
        action_plan=_action_plan(2),
        input_requirements=(),
        observation_group_widths={"policy": 4},
        num_actions=2,
        robot_runtime=_robot_runtime(),
        timing=_timing(),
        control_interface=control_interface,
    )
    path = tmp_path / "export_contract.yaml"
    write_export_contract(path, contract)
    loaded = load_export_contract(path)
    assert loaded == contract
    assert loaded.control_interface == control_interface

    v1_yaml = path.read_text(encoding="utf-8").replace("schema_version: 3", "schema_version: 1", 1)
    with pytest.raises(ConfigError) as v1_err:
        export_contract_from_yaml(v1_yaml, path=str(path))
    assert v1_err.value.code == "UNSUPPORTED_EXPORT_CONTRACT_SCHEMA"

    # Realistic v1 export_contract.yaml has schema_version: 1 and omits control_interface.
    realistic_v1_yaml = v1_yaml.split("\ncontrol_interface:", 1)[0] + "\n"
    assert "control_interface" not in realistic_v1_yaml
    with pytest.raises(ConfigError) as realistic_v1_err:
        export_contract_from_yaml(realistic_v1_yaml, path=str(path))
    assert realistic_v1_err.value.code == "UNSUPPORTED_EXPORT_CONTRACT_SCHEMA"


def test_export_policy_requires_declared_control_interface_on_task(tmp_path: Path) -> None:
    """Tasks without DirectTaskCfg.control_interface fail export unless explicitly provided."""

    from tests.python.unit.test_cartpole_product_task import CARTPOLE_SHAPES, _robot_spec
    from uerl.tasks.cartpole import CartPoleTaskConfig, build_cartpole_composed_cfg

    spec = _robot_spec()
    cfg = replace(build_cartpole_composed_cfg(CartPoleTaskConfig(), spec), control_interface=None)
    task = ManagerBasedTask(cfg, robot_spec=spec, observation_shapes=CARTPOLE_SHAPES)

    assert task.clean_export_declarations is None
    with pytest.raises(ConfigError) as prop_err:
        _ = task.control_interface
    assert prop_err.value.code == "MISSING_CONTROL_INTERFACE"
    assert prop_err.value.path == "control_interface"

    runner = _FakeOnnxRunner(_make_onnx(task.observation_plan.group_widths["policy"], task.action_plan.policy_width))
    with pytest.raises(ConfigError) as export_err:
        export_policy(
            task=task,
            runner=runner,
            output=tmp_path / "missing_ci.uerlpol",
            metadata=_metadata(),
            robot_runtime=_robot_runtime(actuator_count=len(spec.actuators)),
            timing=_timing(),
            task_id="cartpole.balance",
            robot_id="cartpole",
        )
    assert export_err.value.code == "MISSING_CONTROL_INTERFACE"
    assert export_err.value.path == "control_interface"
    assert runner.export_calls == 0

    explicit_ci = ControlInterface(kind="custom", channels=())
    artifact = export_policy(
        task=task,
        runner=runner,
        output=tmp_path / "explicit_ci.uerlpol",
        metadata=_metadata(),
        robot_runtime=_robot_runtime(actuator_count=len(spec.actuators)),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
        control_interface=explicit_ci,
    )
    assert artifact.control_interface == explicit_ci
    assert PolicyArtifact.read(tmp_path / "explicit_ci.uerlpol").control_interface == explicit_ci


def _build_recurrent_onnx_bytes(*, multi_input: bool, obs_width: int = 4, act_width: int = 2) -> bytes:
    """Build a minimal valid ONNX graph with recurrent hidden-state IO tensors."""

    from onnx import TensorProto, helper

    w = np.eye(obs_width, act_width, dtype=np.float32)
    nodes = [helper.make_node("MatMul", ["obs", "W"], ["actions"])]
    inputs = [helper.make_tensor_value_info("obs", TensorProto.FLOAT, ["N", obs_width])]
    if multi_input:
        inputs.append(helper.make_tensor_value_info("h_in", TensorProto.FLOAT, ["N", act_width]))
        nodes.append(helper.make_node("Identity", ["h_in"], ["h_out"]))
    else:
        nodes.append(helper.make_node("Identity", ["actions"], ["h_out"]))
    outputs = [
        helper.make_tensor_value_info("actions", TensorProto.FLOAT, ["N", act_width]),
        helper.make_tensor_value_info("h_out", TensorProto.FLOAT, ["N", act_width]),
    ]
    graph = helper.make_graph(
        nodes,
        "recurrent_policy",
        inputs,
        outputs,
        [helper.make_tensor("W", TensorProto.FLOAT, list(w.shape), w.flatten().tolist())],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 18)])
    return bytes(model.SerializeToString())


def test_export_policy_verifies_ort_pytorch_parity_pass_and_rejects_mismatch(tmp_path: Path) -> None:
    """Export runs ORT numerical parity against PyTorch policy and rejects divergent exports."""

    torch.manual_seed(20260913)
    model = MLPModel(
        obs=TensorDict({"policy": torch.zeros((1, 4), dtype=torch.float32)}, batch_size=[1]),
        obs_groups={"actor": ["policy"]},
        obs_set="actor",
        output_dim=2,
        hidden_dims=(8, 8),
        activation="elu",
        obs_normalization=True,
    ).eval()
    with torch.no_grad():
        model.obs_normalizer._mean.copy_(torch.tensor([[0.1, -0.2, 0.3, -0.4]]))
        model.obs_normalizer._std.copy_(torch.tensor([[0.8, 1.2, 0.9, 1.1]]))

    class _ParityRunner:
        def __init__(self, export_module: torch.nn.Module, ref_model: MLPModel) -> None:
            self._export_module = export_module
            self._ref_model = ref_model

        def export_policy_to_onnx(self, path: str, filename: str = "policy.onnx", verbose: bool = False) -> None:
            del verbose
            torch.onnx.export(
                self._export_module.eval(),
                (torch.zeros((1, 4), dtype=torch.float32),),
                str(Path(path) / filename),
                export_params=True,
                opset_version=18,
                input_names=["obs"],
                output_names=["actions"],
            )

        def get_inference_policy(self, device: str | None = None) -> MLPModel:
            del device
            return self._ref_model

    good_out = tmp_path / "parity_ok.uerlpol"
    artifact = _export_policy_artifact(
        observation_plan=_observation_plan(4),
        action_plan=_action_plan(2),
        runner=_ParityRunner(model.as_onnx(verbose=False), model),
        output=good_out,
        metadata=_metadata(),
        robot_runtime=_robot_runtime(actuator_count=2),
        timing=_timing(),
        task_id="cartpole.balance",
        robot_id="cartpole",
        control_interface=ControlInterface(kind="custom", channels=()),
    )
    assert good_out.is_file()
    assert PolicyArtifact.read(good_out).onnx == artifact.onnx

    class _ShiftedExport(torch.nn.Module):
        def __init__(self, base: torch.nn.Module) -> None:
            super().__init__()
            self.base = base

        def forward(self, values: torch.Tensor) -> torch.Tensor:
            return cast(torch.Tensor, self.base(values)) + 0.125

    bad_out = tmp_path / "parity_fail.uerlpol"
    with pytest.raises(ConfigError) as raised:
        _export_policy_artifact(
            observation_plan=_observation_plan(4),
            action_plan=_action_plan(2),
            runner=_ParityRunner(_ShiftedExport(model.as_onnx(verbose=False)), model),
            output=bad_out,
            metadata=_metadata(),
            robot_runtime=_robot_runtime(actuator_count=2),
            timing=_timing(),
            task_id="cartpole.balance",
            robot_id="cartpole",
            control_interface=ControlInterface(kind="custom", channels=()),
        )
    assert raised.value.code == "EXPORT_ONNX_PARITY_MISMATCH"
    assert raised.value.path == "onnx"
    assert not bad_out.exists()


def test_export_policy_rejects_multi_input_and_multi_output_recurrent_models(tmp_path: Path) -> None:
    """Multi-input and multi-output (recurrent) ONNX graphs are rejected before writing artifacts."""

    multi_in_out = tmp_path / "recurrent_multi_in.uerlpol"
    with pytest.raises(ConfigError) as in_err:
        _export_policy_artifact(
            observation_plan=_observation_plan(4),
            action_plan=_action_plan(2),
            runner=_FakeOnnxRunner(_build_recurrent_onnx_bytes(multi_input=True)),
            output=multi_in_out,
            metadata=_metadata(),
            robot_runtime=_robot_runtime(actuator_count=2),
            timing=_timing(),
            task_id="cartpole.balance",
            robot_id="cartpole",
            control_interface=ControlInterface(kind="custom", channels=()),
        )
    assert in_err.value.code == "EXPORT_UNSUPPORTED_RECURRENT_MODEL"
    assert in_err.value.path == "onnx.input"
    assert not multi_in_out.exists()

    multi_out_path = tmp_path / "recurrent_multi_out.uerlpol"
    with pytest.raises(ConfigError) as out_err:
        _export_policy_artifact(
            observation_plan=_observation_plan(4),
            action_plan=_action_plan(2),
            runner=_FakeOnnxRunner(_build_recurrent_onnx_bytes(multi_input=False)),
            output=multi_out_path,
            metadata=_metadata(),
            robot_runtime=_robot_runtime(actuator_count=2),
            timing=_timing(),
            task_id="cartpole.balance",
            robot_id="cartpole",
            control_interface=ControlInterface(kind="custom", channels=()),
        )
    assert out_err.value.code == "EXPORT_UNSUPPORTED_RECURRENT_MODEL"
    assert out_err.value.path == "onnx.output"
    assert not multi_out_path.exists()
