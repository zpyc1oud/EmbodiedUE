import json
from pathlib import Path

import pytest
from torch.utils.tensorboard import SummaryWriter

from scripts.reports.benchmark_stats import memory_stats, train_stats, worker_stats


def test_rollout_and_worker_windows_exclude_same_warmup(tmp_path: Path) -> None:
    (tmp_path / "resolved_config.yaml").write_text(
        "resolved_config:\n  task_id: example\n"
        "  worker: {slot_count: 4, run_seed: 42, physics_dt: 0.005, decimation: [4, 4]}\n"
        "  runner: {rollout_length: 2, device: cpu}\n"
    )
    (tmp_path / "manifest.yaml").write_text("git_identity: {dirty: true}")
    with SummaryWriter(str(tmp_path / "rsl_rl")) as writer:
        for i in range(2):
            writer.add_scalar("Perf/collection_time", 30 if not i else 3, i)
            writer.add_scalar("Perf/learning_time", 10 if not i else 1, i)
    (tmp_path / "stage_latency.jsonl").write_text(
        "".join(
            json.dumps({"iteration": i, "steps": 2, "stage_mean_s": {"reward_term": t}}) + "\n"
            for i, t in enumerate([9, 0.1])
        )
    )
    (tmp_path / "worker_stage_latency.jsonl").write_text(
        '{"request_type":"reset"}\n'
        + "".join(json.dumps({"request_type": "step", "physics_frame_s": t}) + "\n" for t in [5, 6, 0.25, 0.75])
    )
    (tmp_path / "memory.jsonl").write_text(
        '{"active": false, "elapsed_s": 0, "ue_pid": 1, "ue_private": 2097152}\n'
        '{"active": true, "elapsed_s": 1, "ue_pid": 1, "ue_private": 1048576}\n'
    )
    result = train_stats(tmp_path, 1, 2)
    assert result["slot_transitions_per_wall_second"] == 2
    assert result["learning_s"] == 0.5
    assert result["worker_mean_s"]["physics_frame_s"] == 0.5
    assert result["stage_mean_s"]["reward_term"] == 0.1
    assert result["memory"]["ue_private"] == {"peak_mib": 1, "median_mib": 1, "whole_run_peak_mib": 2}
    with pytest.raises(ValueError, match="expected"):
        worker_stats(tmp_path, 2, 3)


def test_missing_worker_must_not_report_zero_memory(tmp_path: Path) -> None:
    (tmp_path / "memory.jsonl").write_text('{"active":true,"python_rss":100}\n')
    with pytest.raises(ValueError, match="no active UE"):
        memory_stats(tmp_path)
