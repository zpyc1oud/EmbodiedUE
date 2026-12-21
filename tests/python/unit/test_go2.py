import pytest

from kinegen.tasks.go2.config import Go2TaskConfig
from kinegen.tasks.registry import create_default_registry


@pytest.mark.parametrize(
    ("task_id", "iterations", "air", "orientation", "hidden"),
    [
        ("KineGen-Go2-Flat", 300, 0.25, -2.5, [128] * 3),
        ("KineGen-Go2-Rough", 1500, 0.01, 0.0, [512, 256, 128]),
    ],
)
def test_go2_recipe(task_id: str, iterations: int, air: float, orientation: float, hidden: list[int]) -> None:
    registry = create_default_registry()
    cfg = registry.create_task_config(task_id)
    assert isinstance(cfg, Go2TaskConfig)
    worker = registry.create_worker_config(task_id)
    runner = registry.create_runner_config(task_id)
    assert worker.physics_dt == 0.005 and worker.decimation == (4, 4)
    assert worker.slot_count == 4096 and worker.run_seed == 42
    assert cfg.max_episode_duration_s == 20.0
    assert runner.max_iterations == iterations and runner.rollout_length == 24
    dims = runner.parameters["hidden_dims"]
    assert isinstance(dims, (list, tuple)) and list(dims) == hidden
    assert cfg.reward.feet_air_time == air and cfg.reward.flat_orientation_l2 == orientation
    assert cfg.reward.track_lin_vel_xy_exp == 1.5 and cfg.reward.dof_torques_l2 == -0.0002
    assert bool(worker.inputs) == cfg.rough
    assert (registry.resolve(task_id).curriculum_factory is not None) == cfg.rough
    if cfg.rough:
        offsets = worker.inputs[0].parameters["offsets_m"]
        assert isinstance(offsets, tuple) and len(offsets) == 187


def test_player_controller_uses_go2_control_interface() -> None:
    from kinegen.assets.robots.go2 import GO2_BODIES, GO2_CFG, GO2_JOINTS
    from kinegen.core.config.robot import ConstraintFrame, JointTopology, ObsType, RobotTopology, merge_robot_spec
    from kinegen.core.direct.robot_observation import ObservationShapeTable
    from kinegen.tasks.controllers import PlayerVelocityController, create_play_controller
    from kinegen.tasks.go2.task import Go2Task

    topology = RobotTopology(
        body_names=GO2_BODIES,
        body_motion_types=tuple("simulated" for _ in GO2_BODIES),
        root_body_index=0,
        fixed_base=False,
        joints=tuple(
            JointTopology(
                name=name,
                parent_body_index=0,
                child_body_index=1 + (i % (len(GO2_BODIES) - 1)),
                degrees_of_freedom=1,
                coordinate="twist",
                coordinate_type="revolute",
                unit="rad",
                lower_limit=-3.14,
                upper_limit=3.14,
                child_frame=ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)),
                parent_frame=ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)),
                default_position=0.0,
            )
            for i, name in enumerate(GO2_JOINTS)
        ),
    )
    spec = merge_robot_spec(GO2_CFG.to_robot_config(), topology)
    shapes = ObservationShapeTable(
        {
            ObsType.BODY_POSE: (7,),
            ObsType.BODY_LINEAR_VELOCITY: (3,),
            ObsType.BODY_ANGULAR_VELOCITY: (3,),
            ObsType.JOINT_POSITION: (1,),
            ObsType.JOINT_VELOCITY: (1,),
            ObsType.CONTACT_FORCE: (1,),
            ObsType.CONTACT: (1,),
            ObsType.GROUND_CLEARANCE: (1,),
        }
    )
    task = Go2Task(Go2TaskConfig(), robot_spec=spec, observation_shapes=shapes)
    controller = create_play_controller("player", task, batch_size=2)
    assert isinstance(controller, PlayerVelocityController)


def test_go2_task_step_uses_shared_mdp_rewards_terminations_and_commands() -> None:
    import torch

    from kinegen.assets.robots.go2 import GO2_BODIES, GO2_CFG, GO2_FEET, GO2_JOINTS
    from kinegen.core.config.robot import ConstraintFrame, JointTopology, ObsType, RobotTopology, merge_robot_spec
    from kinegen.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD
    from kinegen.core.direct.robot_observation import ObservationShapeTable
    from kinegen.core.direct.types import PhysicalCommandBatch, StepContext
    from kinegen.core.mdp.lib.commands import UniformVelocityCommand
    from kinegen.tasks.go2.task import Go2Task

    topology = RobotTopology(
        body_names=GO2_BODIES,
        body_motion_types=tuple("simulated" for _ in GO2_BODIES),
        root_body_index=0,
        fixed_base=False,
        joints=tuple(
            JointTopology(
                name=name,
                parent_body_index=0,
                child_body_index=1 + (i % (len(GO2_BODIES) - 1)),
                degrees_of_freedom=1,
                coordinate="twist",
                coordinate_type="revolute",
                unit="rad",
                lower_limit=-3.14,
                upper_limit=3.14,
                child_frame=ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)),
                parent_frame=ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0)),
                default_position=0.0,
            )
            for i, name in enumerate(GO2_JOINTS)
        ),
    )
    spec = merge_robot_spec(GO2_CFG.to_robot_config(), topology)
    shapes = ObservationShapeTable(
        {
            ObsType.BODY_POSE: (7,),
            ObsType.BODY_LINEAR_VELOCITY: (3,),
            ObsType.BODY_ANGULAR_VELOCITY: (3,),
            ObsType.JOINT_POSITION: (1,),
            ObsType.JOINT_VELOCITY: (1,),
            ObsType.CONTACT_FORCE: (1,),
            ObsType.CONTACT: (1,),
            ObsType.GROUND_CLEARANCE: (1,),
        }
    )
    task = Go2Task(Go2TaskConfig(), batch_size=2, robot_spec=spec, observation_shapes=shapes)
    assert isinstance(task.command_source, UniformVelocityCommand)

    def make_state(*, base_force: float, foot_force: float) -> dict[str, torch.Tensor]:
        state: dict[str, torch.Tensor] = {
            "robot.body.base.body_pose": torch.tensor(
                [[0.0, 0.0, 0.35, 0.0, 0.0, 0.0, 1.0], [0.0, 0.0, 0.35, 0.0, 0.0, 0.0, 1.0]]
            ),
            "robot.body.base.body_linear_velocity": torch.tensor([[0.5, 0.0, 0.0], [0.5, 0.0, 0.0]]),
            "robot.body.base.body_angular_velocity": torch.zeros((2, 3)),
            "robot.body.base.contact_force": torch.tensor([[base_force], [0.0]]),
        }
        for foot in GO2_FEET:
            state[f"robot.body.{foot.lower()}.contact_force"] = torch.full((2, 1), foot_force)
        for joint in GO2_JOINTS:
            low = joint.lower()
            state[f"robot.joint.{low}.joint_position"] = torch.zeros((2, 1))
            state[f"robot.joint.{low}.joint_velocity"] = torch.zeros((2, 1))
        return state

    raw = make_state(base_force=0.0, foot_force=0.0)
    task.on_reset(torch.tensor([True, True]), raw)

    transition = make_state(base_force=5.0, foot_force=2.0)
    ctx = StepContext(
        raw_state=raw,
        transition_state=transition,
        policy_actions=torch.zeros((2, len(GO2_JOINTS))),
        previous_policy_actions=torch.zeros((2, len(GO2_JOINTS))),
        physical_command=PhysicalCommandBatch({ROBOT_ACTUATOR_TARGET_FIELD: torch.zeros((2, len(GO2_JOINTS)))}),
        state_valid=torch.tensor([True, True]),
        slot_fault_code=torch.zeros(2, dtype=torch.int32),
        episode_steps=torch.tensor([1, 1], dtype=torch.long),
        episode_elapsed_s=torch.tensor([0.02, 0.02]),
        transition_dt=0.02,
    )
    ctx = task.context_with_command(ctx)
    terms = task.compute_terminations(ctx)
    assert terms.terminated.tolist() == [True, False]
    rewards = task.compute_rewards(ctx, terms)
    assert rewards.shape == (2,)
    assert torch.isfinite(rewards).all()
    metrics = task.collect_metrics(ctx, terms)
    assert "go2/linear_velocity_error" in metrics

    unbound = Go2Task(Go2TaskConfig(), batch_size=2)
    unbound.align_batch(4)
    assert isinstance(unbound.command_source, UniformVelocityCommand)
    assert unbound.command_source.batch_size == 4
