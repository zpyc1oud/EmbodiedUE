from __future__ import annotations

from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from typing import TypeVar, cast

import numpy as np

from tests.e2e.support.phase1 import run_negative_gate, run_repeat, run_stability
from tests.e2e.support.shared_host import SharedWorkerPool
from tests.e2e.support.socket_negative import (
    run_active_step_timeout,
    run_envelope_error_matrix,
    run_initialize_failure,
    run_invalid_attached_config,
    run_post_ready_disconnect,
    run_pre_ready_shutdown,
    run_reset_failure,
    run_timeout_and_half_close,
)
from tests.e2e.support.worker_runner import run_pie_attach, run_session

_T = TypeVar("_T")


def _run_concurrent(tasks: list[Callable[[], _T]], *, max_workers: int = 2) -> list[_T]:
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futures = [pool.submit(task) for task in tasks]
        return [future.result() for future in futures]


def test_initialize_releases_one_physics_frame_without_starting_an_episode() -> None:
    stats = run_session(num_steps=0)

    assert stats["initialize_stabilization_frames"] == [1]
    assert stats["initialize_flow_ordered"] is True
    assert np.all(stats["initial_episode_indices"] == 0)
    assert stats["final_step_count"] == 0
    print("[VERIFY] Initialize stabilization owns one physics frame and no Task episode")


def test_normal_worker_step_reset_chain(shared_ue_host: SharedWorkerPool) -> None:
    stats = run_session(num_steps=200, shared_host=shared_ue_host)

    assert stats["steps"] == 200
    assert cast(int, stats["resets"]) > 0
    assert cast(float, stats["max_cart_pos"]) > 0.01
    print("[VERIFY] real Cart-Pole Step/Reset chain completes")


def test_invalid_physics_gate_is_rejected() -> None:
    assert run_negative_gate() is True
    print("[VERIFY] invalid physics gate is rejected")


def test_same_input_is_repeatable(shared_ue_host: SharedWorkerPool) -> None:
    assert run_repeat(runs=3, steps=120, shared_host=shared_ue_host) is True
    print("[VERIFY] repeated runs are deterministic within tolerance")


def test_long_running_worker_remains_stable(shared_ue_host: SharedWorkerPool) -> None:
    assert run_stability(steps=600, shared_host=shared_ue_host) is True
    print("[VERIFY] bounded long-run stability holds")


def test_destructive_envelope_errors_are_stable(shared_ue_host: SharedWorkerPool) -> None:

    run_envelope_error_matrix(shared_host=shared_ue_host)
    print("[VERIFY] state, sequence, session, config, key, and layout errors are stable")


def test_timeout_and_half_close_fail_fast() -> None:
    max_timeout_disconnect_s, pre_ready_s, post_ready_s, active_s = _run_concurrent(
        [
            lambda: max(run_timeout_and_half_close().values()),
            run_pre_ready_shutdown,
            run_post_ready_disconnect,
            run_active_step_timeout,
        ],
        max_workers=2,
    )
    assert max_timeout_disconnect_s <= 2.5
    assert pre_ready_s <= 2.5
    assert post_ready_s <= 2.5
    assert active_s <= 6.0
    print("[VERIFY] timeout, half-close, disconnect, and active cancellation fail fast")


def test_none_and_viewport_share_one_physics_path() -> None:
    headless, viewport = _run_concurrent(
        [
            lambda: run_session(num_steps=60, presentation="none"),
            lambda: run_session(num_steps=60, presentation="viewport"),
        ],
        max_workers=2,
    )

    assert headless["trajectory"] == viewport["trajectory"]
    assert headless["contract"] == viewport["contract"]
    assert headless["map"] == viewport["map"]
    assert headless["final_step_count"] == viewport["final_step_count"] == 60
    assert headless["fixed_step_log_count"] == viewport["fixed_step_log_count"] == 3
    assert headless["rhi"] == "Null"
    assert viewport["rhi"] == "D3D"
    assert viewport["viewport_window"] is True
    assert headless["return_code"] == viewport["return_code"] == 0
    print("[VERIFY] NONE and VIEWPORT produce the same fixed-step trajectory")


def test_attached_shutdown_preserves_host_process() -> None:
    stats = run_session(num_steps=20, presentation="viewport", attached=True)

    assert stats["host_survived_shutdown"] is True
    assert stats["port_released"] is True
    print("[VERIFY] attached Shutdown leaves the UE host alive")


def test_failure_cleanup_respects_process_ownership() -> None:
    results = _run_concurrent(
        [
            run_initialize_failure,
            lambda: run_reset_failure(attached=False),
            lambda: run_reset_failure(attached=True),
            run_invalid_attached_config,
        ],
        max_workers=2,
    )
    assert all(results)
    print("[VERIFY] WorkerFatal and invalid attach close only owned resources")


def test_editor_pie_attach_can_restart_session() -> None:
    assert run_pie_attach() is True
    print("[VERIFY] Editor/PIE attach public surface is reusable")
