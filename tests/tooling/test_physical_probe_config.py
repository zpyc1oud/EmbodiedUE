import csv
import re
import struct
from collections.abc import Mapping, Sequence
from pathlib import Path
from typing import cast

import numpy as np
import pytest

from kinegen.core.codec.batch import Layout, Segment
from kinegen.core.config import LaunchMode
from tests.e2e.support.physical_probe import JOINTS, assert_native_exchange, build_probe_config, decode_wire_state


@pytest.mark.parametrize("slots", [1, 2])
@pytest.mark.parametrize("decimation", [1, 4])
@pytest.mark.parametrize("generated", [False, True])
def test_physical_probe_resolves_a_supported_ground_and_fixed_clock(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    slots: int,
    decimation: int,
    generated: bool,
) -> None:
    from kinegen.host import profile as host_profile_module

    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text("ue_root = 'UE'\nproject = 'host/project.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    config = build_probe_config(tmp_path / "run", slots, decimation, generated_flat=generated)
    assert config.session.mode == LaunchMode.LAUNCH
    assert config.worker.slot_count == slots
    assert config.worker.decimation == (decimation, decimation)
    assert config.worker.physics_dt == pytest.approx(0.005)
    assert config.session.map_path == ("/Engine/Maps/Entry" if generated else "/Game/Maps/NewMap")
    if generated:
        assert config.worker.terrain_config["num_levels"] == 1
        assert config.worker.terrain_config["physics_collision"] is True
        tiers = config.worker.terrain_config["tiers"]
        assert isinstance(tiers, Sequence) and isinstance(tiers[0], Mapping) and tiers[0]["primitive"] == "plane"
        terrain = config.worker.terrain_config
        environment = cast(Mapping[str, float], config.worker.environment_config)
        columns = int(environment["environment.columns"])
        cell_size = cast(Sequence[float], terrain["cell_size"])
        border = cast(float, terrain["border_width"])
        for slot in range(slots):
            x = environment["environment.origin_x_m"] + (slot % columns) * environment["environment.spacing_x_m"]
            y = environment["environment.origin_y_m"] + (slot // columns) * environment["environment.spacing_y_m"]
            assert abs(x) + border <= cell_size[0] / 2
            assert abs(y) + border <= cell_size[1] / 2
    else:
        assert not config.worker.terrain_config


@pytest.mark.parametrize("generated", [False, True])
def test_physical_probe_attaches_to_the_port_selected_by_the_shared_host(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    generated: bool,
) -> None:
    from kinegen.host import profile as host_profile_module

    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text("ue_root = 'UE'\nproject = 'host/project.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)
    config = build_probe_config(tmp_path, 1, 4, generated_flat=generated, attach_port=45454)
    assert config.session.mode == LaunchMode.ATTACH
    assert config.session.port == 45454
    assert config.session.map_path == ("/Engine/Maps/Entry" if generated else "/Game/Maps/NewMap")


@pytest.mark.parametrize("valid,fault", [(1, 0), (0, 0), (1, 3)])
def test_physical_wire_capture_rejects_invalid_or_faulted_rows(valid: int, fault: int) -> None:
    layout = Layout(
        "step_result",
        24,
        0,
        "unused-by-capture",
        (
            Segment("system.state_valid", "uint8", (2,), 0, 2),
            Segment("system.slot_fault_code", "uint16", (2,), 8, 4),
            Segment("robot.joint.test.joint_position", "float32", (2, 1), 16, 8),
        ),
    )
    payload = bytearray(24)
    struct.pack_into("<2B", payload, 0, 1, valid)
    struct.pack_into("<2H", payload, 8, 0, fault)
    struct.pack_into("<2f", payload, 16, 0.25, -0.5)
    names = ("robot.joint.test.joint_position",)
    if valid == 1 and fault == 0:
        assert decode_wire_state(bytes(payload), layout, names, 2)[names[0]].tolist() == [[0.25], [-0.5]]
    else:
        with pytest.raises(AssertionError):
            decode_wire_state(bytes(payload), layout, names, 2)


_POSITION = "robot.joint.c1_rf.joint_position"
_LINEAR_VELOCITY = "robot.body.c1_rf.body_linear_velocity[0]"


@pytest.mark.parametrize(
    "decimation, fault, reason",
    [
        (1, None, None),
        (1, "sequence", "wrong physical transaction"),
        (1, "frame", "wrong completed solver-frame count"),
        (1, "native", re.escape(_POSITION)),
        (1, "staged", re.escape(f"staging/wire mismatch: {_POSITION}")),
        (1, "missing", "missing or extra native physical rows"),
        (1, "duplicate", "missing or duplicate physical fields"),
        (1, "nan", "nan"),
        (1, "phase", "(?s)reset.*step|step.*reset"),
        (1, "reset_clock", "wrong completed solver-frame count"),
        (4, None, None),
        (4, "frame", "wrong completed solver-frame count"),
        (4, "time", r"0\.02"),
        (4, "unit", re.escape(_LINEAR_VELOCITY)),
        (4, "swapped", re.escape(_POSITION)),
    ],
)
def test_native_exchange_oracle_rejects_corrupted_physical_capture(
    tmp_path: Path, decimation: int, fault: str | None, reason: str | None
) -> None:
    names = [f"robot.joint.{joint}.{quantity}" for joint in JOINTS for quantity in ("joint_position", "joint_velocity")]
    widths = dict.fromkeys(names, 1)
    widths.update(
        {
            f"robot.body.{joint}.{quantity}": width
            for joint in JOINTS
            for quantity, width in (("body_pose", 7), ("body_linear_velocity", 3), ("body_angular_velocity", 3))
        }
    )
    rows: list[list[float | str]] = []
    exchanges = []
    completed = (101, 0.505) if decimation == 1 else (104, 0.520)
    for step, phase in enumerate(("reset", "step", "reset")):
        frame, timestamp = (100, 0.500) if step == 0 else completed
        if fault == "frame" and step > 0:
            frame = 102 if decimation == 1 else 101
        elif fault == "time" and step > 0:
            timestamp = 0.505
        elif fault == "reset_clock" and step == 2:
            frame += 1
        state = {
            name: np.asarray([[np.float32((i + 1) * 0.01 + c * 0.02 + step * 0.03) for c in range(width)]])
            for i, (name, width) in enumerate(widths.items())
        }
        exchanges.append((10 + step, phase, state))
        for name, width in widths.items():
            for component in range(width):
                value = float(state[name][0, component])
                label = name if width == 1 else f"{name}[{component}]"
                rows.append([10 + step, frame, timestamp, 0.005, phase, label, value, value])

    fields = {row[5]: row for row in rows if row[4] == "step"}
    position = fields[_POSITION]
    if fault == "sequence":
        position[0] = 9
    elif fault == "native":
        position[6] = 0.5
    elif fault == "staged":
        position[7] = 0.5
    elif fault == "missing":
        rows.pop()
    elif fault == "duplicate":
        position[5] = "robot.joint.c1_rf.joint_velocity"
    elif fault == "phase":
        position[4] = "reset"
    elif fault == "nan":
        position[6] = float("nan")
    elif fault == "unit":
        velocity = fields[_LINEAR_VELOCITY]
        velocity[6] = float(velocity[6]) * 100
    elif fault == "swapped":
        speed = fields["robot.joint.c1_rf.joint_velocity"]
        position[6], speed[6] = speed[6], position[6]

    path = tmp_path / "capture.csv"
    with path.open("w", newline="", encoding="utf-8") as stream:
        csv.writer(stream).writerows(rows)
    if reason is None:
        assert_native_exchange(path, exchanges, decimation)
    else:
        with pytest.raises(AssertionError, match=reason):
            assert_native_exchange(path, exchanges, decimation)
