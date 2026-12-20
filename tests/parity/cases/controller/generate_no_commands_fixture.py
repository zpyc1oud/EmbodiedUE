from dataclasses import replace
from pathlib import Path

from kinegen.core.mdp.plan import PlanOp
from kinegen.policy.artifact import ControlInterface, PolicyArtifact


def main() -> None:
    directory = Path(__file__).resolve().parent
    source = PolicyArtifact.read(directory / "cartpole_controller.onnx")
    field = "robot.joint.cart.joint_velocity"
    ops = tuple(
        PlanOp("select", (), op.output, op.width, {"field": field}) if op.op == "command" else op
        for op in source.observation_plan.ops
    )
    plan = replace(
        source.observation_plan,
        ops=ops,
        state_requirements=(*source.observation_plan.state_requirements, field),
    )
    replace(
        source,
        observation_plan=plan,
        control_interface=ControlInterface(kind="custom", channels=()),
    ).write(directory / "cartpole_no_commands.onnx")


if __name__ == "__main__":
    main()
