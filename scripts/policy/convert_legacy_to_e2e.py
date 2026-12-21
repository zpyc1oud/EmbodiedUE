from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Any

import onnx

from kinegen.core.inputs.serialization import parse_input_contract
from kinegen.core.mdp.plan import ActionPlan, ObservationPlan
from kinegen.policy.artifact import (
    POLICY_METADATA_KEY,
    ArtifactMetadata,
    ArtifactTiming,
    ControlInterface,
    PolicyArtifact,
    RobotRuntime,
)
from kinegen.policy.e2e_graph import build_e2e_artifact


def convert_legacy_onnx_bytes(data: bytes) -> PolicyArtifact:
    model = onnx.load_from_string(data)
    meta_entries = [entry.value for entry in model.metadata_props if entry.key == POLICY_METADATA_KEY]
    if len(meta_entries) != 1:
        raise ValueError(f"expected single {POLICY_METADATA_KEY!r} metadata entry, got {len(meta_entries)}")
    payload: dict[str, Any] = json.loads(meta_entries[0])
    if "frame_layout" in payload and "output_layout" in payload and "format_version" not in payload:
        return PolicyArtifact.from_bytes(data)

    observation_plan = ObservationPlan.from_json(payload["observation_plan"])
    action_plan = ActionPlan.from_json(payload["action_plan"])
    robot_runtime = RobotRuntime.from_json(payload["robot_runtime"])
    control_interface = ControlInterface.from_json(payload["control_interface"], path="control_interface")
    timing = ArtifactTiming.from_json(payload["timing"])
    metadata = ArtifactMetadata.from_json(payload["metadata"])
    requirements = parse_input_contract(payload["input_contract"]) if "input_contract" in payload else ()

    return build_e2e_artifact(
        task_id=str(payload["task_id"]),
        robot_id=str(payload["robot_id"]),
        observation_plan=observation_plan,
        action_plan=action_plan,
        robot_runtime=robot_runtime,
        control_interface=control_interface,
        timing=timing,
        actor_onnx=data,
        metadata=metadata,
        input_requirements=requirements,
    )


def main() -> None:
    parser = argparse.ArgumentParser(description="Convert legacy actor-only ONNX artifact to end-to-end ONNX.")
    parser.add_argument("src", type=Path, help="Input legacy policy .onnx path")
    parser.add_argument("dst", type=Path, nargs="?", help="Output end-to-end .onnx path (defaults to in-place)")
    args = parser.parse_args()
    dst: Path = args.dst if args.dst is not None else args.src
    artifact = convert_legacy_onnx_bytes(args.src.read_bytes())
    artifact.write(dst)
    frame_width = sum(slot.width for slot in artifact.frame_layout)
    print(f"wrote {dst} (frame_width={frame_width}, actuators={len(artifact.output_layout)})")


if __name__ == "__main__":
    main()
