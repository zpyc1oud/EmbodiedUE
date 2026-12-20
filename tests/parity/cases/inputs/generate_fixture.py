import json
from dataclasses import replace
from pathlib import Path

from kinegen.core.inputs.serialization import parse_input_contract
from kinegen.core.mdp.plan import ObservationPlan, PlanOp
from kinegen.policy.artifact import PolicyArtifact


def generate(directory: Path) -> None:
    source = PolicyArtifact.read(directory.parent / "controller/cartpole_controller.onnx")
    contract = json.loads((directory / "contract.json").read_text(encoding="utf-8"))
    observation = ObservationPlan(
        state_requirements=("input.ground.clearance", "robot.joint.pole.joint_position"),
        ops=(
            PlanOp(op="select", inputs=(), output="cart_pos", width=1, params={"field": "input.ground.clearance"}),
            *source.observation_plan.ops[1:],
        ),
        groups=source.observation_plan.groups,
        group_widths=source.observation_plan.group_widths,
    )
    replace(source, observation_plan=observation, input_requirements=parse_input_contract(contract)).write(
        directory / "controller_inputs.onnx"
    )


if __name__ == "__main__":
    generate(Path(__file__).parent)
