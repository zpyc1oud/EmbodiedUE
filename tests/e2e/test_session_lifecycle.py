"""Verify the formal UERLSession against real UE."""

from __future__ import annotations

import socket
from pathlib import Path
from typing import Any

import numpy as np

from tests.e2e.support.worker_runner import TRAIN_MAP, UE_CMD, UPROJECT
from uerl import ResolvedRunConfig, UERLSession
from uerl.core.codec import Layout, sha256_json
from uerl.core.config.canonical import canonical_json, sha256_hex
from uerl.core.config.yaml_loader import load_unique_yaml
from uerl.core.direct import (
    ObservationShapeTable,
    SessionSchema,
    robot_actuator_action_schema,
    robot_observation_schema,
)
from uerl.runtime.session import WorkerProcessController
from uerl.tasks.cartpole import CARTPOLE_TASK_ID
from uerl.training import build_launch_overrides, build_run_config


def _free_port() -> int:
    """Reserve one local TCP port for a Worker launch."""

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return int(probe.getsockname()[1])


def _resolved_config(
    port: int,
    run_directory: Path,
) -> ResolvedRunConfig:
    """Resolve the canonical Generic CartPole product for a raw Session test."""

    overrides = build_launch_overrides(
        ue_executable=Path(UE_CMD),
        project=Path(UPROJECT),
        map_name=TRAIN_MAP,
        port=port,
    )
    overrides.update({"worker.slot_count": "2", "logging.run_directory": str(run_directory)})
    return build_run_config(CARTPOLE_TASK_ID, overrides=overrides)


def _batch_zero(layout: Layout, field_name: str) -> bytes:
    """Build a zeroed field-major batch for one negotiated layout."""

    payload = bytearray(layout.payload_length)
    segment = layout.segment(field_name)
    values = np.zeros(segment.byte_length // 4, dtype="<f4")
    payload[segment.offset : segment.offset + segment.byte_length] = values.tobytes()
    return bytes(payload)


def _step_action(layout: Layout, *, step_decimation: int) -> bytes:
    """Move the two Slots differently and write an in-range decimation."""

    payload = bytearray(_batch_zero(layout, "robot.actuator.target"))
    target = layout.segment("robot.actuator.target")
    payload[target.offset : target.offset + target.byte_length] = np.asarray([50.0, -25.0], dtype="<f4").tobytes()
    segment = layout.segment("step_decimation")
    payload[segment.offset : segment.offset + segment.byte_length] = np.asarray(
        [step_decimation], dtype="<i4"
    ).tobytes()
    return bytes(payload)


def _reset_one(layout: Layout) -> bytes:
    """Build a reset mask selecting Slot 0."""

    payload = bytearray(layout.payload_length)
    segment = layout.segment("system.reset_mask")
    payload[segment.offset] = 1
    return bytes(payload)


def _drive_formal_session(
    config: ResolvedRunConfig, *, perform_reset: bool = True,
) -> tuple[dict[str, Any], dict[str, Any], dict[str, np.ndarray[Any, np.dtype[np.float32]]]]:
    """Drive one formal Session and return its persisted Manifest and response."""

    session = UERLSession.open(
        config,
        process_controller=WorkerProcessController(),
    )
    try:
        empty_schema = SessionSchema((), ())
        session.describe(empty_schema.as_request())
        robot_spec = session.described_robot_spec
        assert robot_spec is not None
        observation_shapes = ObservationShapeTable.from_descriptor(session.descriptor)
        schema = SessionSchema(
            robot_observation_schema(robot_spec, observation_shapes),
            robot_actuator_action_schema(robot_spec),
        )
        result = session.initialize(schema.as_request())
        layouts = {
            item["layout_kind"]: Layout.parse(item, batch_size=config.worker.slot_count)
            for item in result.response["layouts"]
        }
        manifest_path = config.logging.run_directory / "manifest.yaml"
        assert manifest_path.exists()
        manifest = load_unique_yaml(manifest_path.read_text(encoding="utf-8"))
        assert isinstance(manifest, dict)
        assert manifest["resolved_config"]["normalized_hash"] == config.normalized_hash
        assert manifest["run_seed"] == config.worker.run_seed
        assert manifest["effective_worker_config"] == result.response["effective_worker_config"]
        assert result.response["effective_worker_config_hash"] == sha256_json(
            result.response["effective_worker_config"]
        )
        manifest_identity = dict(manifest)
        manifest_identity.pop("run_directory")
        assert session.manifest_hash == sha256_hex(canonical_json(manifest_identity))
        session.acknowledge_ready()
        _, step_payload = session.step(
            layouts["step_action"].layout_id,
            _step_action(
                layouts["step_action"],
                step_decimation=int(config.worker.decimation[0]),
            ),
        )
        assert len(step_payload) == layouts["step_result"].payload_length
        if perform_reset:
            _, reset_payload = session.reset(
                layouts["reset_request"].layout_id, _reset_one(layouts["reset_request"]),
            )
            reset_layout = layouts["reset_result"]
            assert len(reset_payload) == reset_layout.payload_length
            assert reset_payload[reset_layout.segment("system.reset_mask").offset] == 1
            episodes = np.frombuffer(reset_payload, dtype="<u8", count=2,
                                     offset=reset_layout.segment("system.episode_index").offset)
            np.testing.assert_array_equal(episodes, [1, 0])
            for descriptor in schema.state_requirements:
                name = str(descriptor["name"])
                before_segment = layouts["step_result"].segment(name)
                after_segment = reset_layout.segment(name)
                before = np.frombuffer(step_payload, dtype="<f4", count=before_segment.byte_length // 4,
                                       offset=before_segment.offset).reshape(2, -1)
                after = np.frombuffer(reset_payload, dtype="<f4", count=after_segment.byte_length // 4,
                                      offset=after_segment.offset).reshape(2, -1)
                # Wire ResetResult deliberately zero-fills unselected rows.
                np.testing.assert_array_equal(after[1], 0.0, err_msg=f"wire padding Slot1 {name}")
                np.testing.assert_allclose(after[0], 0.0, atol=1e-5, rtol=0, err_msg=f"reset Slot0 {name}")
                if name == "robot.joint.cart.joint_velocity":
                    assert abs(float(before[0, 0])) > 1e-4, "selected Slot must move before reset"

        # A subsequent Step observes both physical Slots. Compare Slot1 with a
        # separate, identical two-Step run that performs no intervening Reset.
        _, next_payload = session.step(
            layouts["step_action"].layout_id,
            _step_action(layouts["step_action"], step_decimation=int(config.worker.decimation[0])),
        )
        untouched = {}
        for descriptor in schema.state_requirements:
            name = str(descriptor["name"])
            segment = layouts["step_result"].segment(name)
            untouched[name] = np.frombuffer(next_payload, dtype="<f4", count=segment.byte_length // 4,
                                            offset=segment.offset).reshape(2, -1)[1].copy()
        assert abs(float(untouched["robot.joint.cart.joint_velocity"][0])) > 1e-4
        return manifest, result.response, untouched

    finally:
        session.close("p1_e2e")


def test_formal_session_completes_real_ue_initialize_step_reset_shutdown(tmp_path: Path) -> None:
    """Prove the formal Session path and repeatability against real headless UE."""

    port = _free_port()
    config = _resolved_config(port, tmp_path / "run")
    first_manifest, first_response, after_sparse = _drive_formal_session(config)
    second_manifest, second_response, without_reset = _drive_formal_session(config, perform_reset=False)
    for name, expected in without_reset.items():
        # Float32 roundoff budget for two same-host fixed steps; well below the
        # independently required 1e-4 motion, so an accidental reset is visible.
        np.testing.assert_allclose(after_sparse[name], expected, atol=1e-6, rtol=0,
                                   err_msg=f"physical unselected Slot1 {name}")

    for key in (
        "resolved_config",
        "run_seed",
        "effective_worker_config",
        "selected_protocol",
        "schema_hashes",
        "layout_hashes",
        "seed_derivation_version",
    ):
        assert first_manifest[key] == second_manifest[key]
    assert first_response["effective_worker_config_hash"] == second_response["effective_worker_config_hash"]
    print("[VERIFY] VC-006: init=1 step=2 reset=1 shutdown=1 sparse_reset=VERIFIED")
    print("[VERIFY] VC-009: config_hash=EQUAL manifest_contract=EQUAL seed_derivation=EQUAL")
