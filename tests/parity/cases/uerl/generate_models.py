"""Rebuild only Gate A's synthetic models, never their independent scalar answers.

Run this file with the locked Python environment. Layout A uses the real legacy
VM. Layout B's descriptors are deliberately reversed. C is a test-only fan-out,
not an alternate deploy contract. All models share one linear actor.
"""

from pathlib import Path

import onnx

from uerl.core.mdp.plan import ActionPlan, ObservationPlan, PlanOp
from uerl.policy.artifact import (
    ArtifactMetadata,
    ArtifactTiming,
    ControlChannelSpec,
    ControlInterface,
    LocomotionMapping,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)

_WEIGHTS = """float[12,2] weights = {
     1,    0,     0,   -0.5,   0.5,  0,
     1,    0,     0,    1,
     0.5,  0,     0,   -1,    -0.25, 0.5,
     0.25, 0,     0,   -0.25,
     0.5,  0,     0,   -0.25
}"""
_SPLIT = """float[1,4] quat, float[1,3] linear_velocity, float[1,1] right, float[1,1] left,
            float[1,3] velocity, float[1,1] elapsed, float[1,2] prev_action"""
_UNPACK = """quat, linear_velocity, right, left, velocity, elapsed = Split <axis=1> (raw_frame, widths)"""


def _model(signature: str, constants: str, body: str) -> bytes:
    model = onnx.parser.parse_model(
        f'<ir_version: 8, opset_import: ["" : 18]> probe {signature} <{_WEIGHTS}{constants}> {{ {body} }}'
    )
    onnx.checker.check_model(model)
    return bytes(model.SerializeToString())


def _legacy() -> PolicyArtifact:
    names = (
        "robot.body.base_link.body_quat",
        "robot.body.base_link.body_linear_velocity",
        "robot.joint.right.joint_position",
        "robot.joint.left.joint_position",
    )
    plan = ObservationPlan(
        state_requirements=names,
        ops=(
            PlanOp("select", (), "quat", 4, {"field": names[0]}),
            PlanOp("select", (), "linear_velocity", 3, {"field": names[1]}),
            PlanOp("select", (), "right", 1, {"field": names[2]}),
            PlanOp("select", (), "left", 1, {"field": names[3]}),
            PlanOp("rotate_inverse", ("quat", "linear_velocity"), "body_velocity", 3),
            PlanOp("command", (), "cmd", 3, {"channel": "velocity", "width": 3}),
            PlanOp("phase_clock", (), "phase", 2, {"frequency_hz": 2.0}),
            PlanOp("previous_action", (), "prev", 2, {"width": 2}),
        ),
        groups={"policy": ("body_velocity", "right", "left", "cmd", "phase", "prev")},
        group_widths={"policy": 12},
    )
    action = ActionPlan(
        ops=(
            PlanOp("policy_action", (), "raw", 2, {"width": 2}),
            PlanOp("clip", ("raw",), "clipped", 2, {"low": -1.0, "high": 1.0}),
            PlanOp("scale", ("clipped",), "scaled", 2, {"factor": 0.5}),
            PlanOp("offset", ("scaled",), "robot.actuator.target", 2, {"bias": (0.125, -0.25)}),
        ),
        command_fields=("robot.actuator.target",),
        policy_width=2,
    )
    return PolicyArtifact(
        format_version=1,
        task_id="probe.synthetic",
        robot_id="fixture",
        timing=ArtifactTiming(0.005, 4, 4),
        metadata=ArtifactMetadata("synthetic", {"commit": "not-a-run", "ref": "fixtures", "dirty": False}),
        observation_plan=plan,
        action_plan=action,
        robot_runtime=RobotRuntime(
            (
                RobotRuntimeActuator("right", 10, 1, 8, 0.125),
                RobotRuntimeActuator("left", 10, 1, 8, -0.25),
            )
        ),
        control_interface=ControlInterface(
            kind="planar_locomotion",
            channels=(ControlChannelSpec("velocity", 3, (0, 0, 0), (-2, -2, -2), (2, 2, 2), ("m/s", "m/s", "rad/s")),),
            locomotion=LocomotionMapping("velocity", forward_index=0, lateral_index=1, yaw_rate_index=2),
        ),
        onnx=_model("(float[1,12] obs) => (float[1,2] actions)", "", "actions = MatMul(obs, weights)"),
    )


def _graph(layout: str) -> bytes:
    inputs = "float[1,13] raw_frame"
    outputs = "float[1,2] actuator_targets, float[1,2] policy_action"
    constants = ", int64[6] widths = {4,3,1,1,3,1}"
    unpack = _UNPACK
    if layout == "packed":
        inputs = "float[1,2] prev_action, " + inputs
        outputs = "float[1,2] policy_action, float[1,2] actuator_targets"
    elif layout == "stateless":
        constants += ", float[1,2] prev_action = {0,0}"
    elif layout == "split":
        inputs, constants, unpack = _SPLIT, "", ""
    else:
        raise ValueError(layout)
    # Inverse rotation q^-1 v q via dot and cross products, not an oracle.
    return _model(
        f"({inputs}) => ({outputs})",
        constants
        + """, int64[2] parts = {3,1}, int64[3] yzx = {1,2,0}, int64[3] zxy = {2,0,1},
            int64[1] axis = {1}, float one = {1.0}, float two = {2.0}, float minus_one = {-1.0},
            float tau = {6.283185307179586}, float scale = {0.5}, float[2] pose = {0.125,-0.25}""",
        unpack
        + """
        xyz, w = Split <axis=1> (quat, parts)
        a = Gather <axis=1> (xyz, yzx)
        b = Gather <axis=1> (xyz, zxy)
        c = Gather <axis=1> (linear_velocity, yzx)
        d = Gather <axis=1> (linear_velocity, zxy)
        ad = Mul(a,d)
        bc = Mul(b,c)
        cross = Sub(ad,bc)
        product = Mul(xyz,linear_velocity)
        dot = ReduceSum <keepdims=1> (product,axis)
        two_xyz = Mul(two,xyz)
        projected = Mul(two_xyz,dot)
        two_w = Mul(two,w)
        skew = Mul(two_w,cross)
        twice_squared = Mul(two_w,w)
        factor = Sub(twice_squared,one)
        base = Mul(linear_velocity,factor)
        diff = Sub(base,skew)
        rotated = Add(diff,projected)
        cycles = Mul(elapsed,two)
        whole = Floor(cycles)
        phase = Sub(cycles,whole)
        angle = Mul(phase,tau)
        s = Sin(angle)
        k = Cos(angle)
        obs = Concat <axis=1> (rotated,right,left,velocity,s,k,prev_action)
        policy_action = MatMul(obs,weights)
        clipped = Clip(policy_action,minus_one,one)
        delta = Mul(clipped,scale)
        actuator_targets = Add(delta,pose)
        """,
    )


def generate(directory: Path) -> None:
    legacy = _legacy()
    legacy.validate()
    legacy.write(directory / "legacy.uerlpol")
    for layout in ("packed", "stateless", "split"):
        (directory / f"{layout}.onnx").write_bytes(_graph(layout))


if __name__ == "__main__":
    generate(Path(__file__).resolve().parent)
