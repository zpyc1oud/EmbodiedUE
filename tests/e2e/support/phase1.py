"""Run bounded UE Worker regressions over the target SocketBridge."""

from __future__ import annotations

import argparse
import sys
from typing import TYPE_CHECKING, cast

import numpy as np

from tests.e2e.support.host import worker_log_path
from tests.e2e.support.worker_runner import SEED, N, _free_port, _launch, _stop_process, run_session
from tests.protocol.support.socket_client import SocketBridgeClient, SocketBridgeError

if TYPE_CHECKING:
    from tests.e2e.support.shared_host import SharedWorkerPool


def run_negative_gate() -> bool:
    """Launch a bad-physics Worker and verify Initialize rejects it cleanly.

    Returns:
        ``True`` when the Worker reports the expected configuration rejection.
    """

    port = _free_port()
    log_path = worker_log_path("_ue_worker_negative")
    with open(log_path, "w", encoding="utf-8", errors="replace") as log_file:
        proc = _launch(port, log_file, ["-uerlforcebadgate=1"])
        rejected = False
        client = SocketBridgeClient("127.0.0.1", port, N, SEED)
        try:
            client.connect(timeout_s=120.0)
            try:
                client.initialize()
            except SocketBridgeError as exc:
                rejected = "CONFIG_REJECTED" in str(exc)
                print(f"[VERIFY] invalid physics gate rejected: {exc}")
        finally:
            try:
                if client.sock is not None:
                    client.sock.close()
            finally:
                return_code = _stop_process(proc)
    if return_code == 0 and not rejected:
        raise AssertionError("forced physics gate failure was not rejected")
    return rejected


def run_repeat(
    runs: int = 3,
    steps: int = 120,
    *,
    shared_host: SharedWorkerPool | None = None,
) -> bool:
    results = [run_session(num_steps=steps, shared_host=shared_host) for _ in range(runs)]
    frames = [cast(tuple[bytes, ...], result["trajectory"]) for result in results]
    masks = [cast(tuple[bytes, ...], result["reset_masks"]) for result in results]
    if any(result["steps"] != steps for result in results) or any(len(run) != steps + 1 for run in frames):
        return False
    if any(len(run) != steps or run != masks[0] for run in masks):
        return False
    traces = np.stack([np.frombuffer(b"".join(run), dtype=np.float32).reshape(steps + 1, N, 4) for run in frames])
    if not np.isfinite(traces).all():
        return False
    peaks = [cast(float, result["max_cart_pos"]) for result in results]
    peak_spread = (max(peaks) - min(peaks)) / max(max(peaks), 1e-9)
    scale = np.maximum(np.abs(traces).max(axis=(0, 1)), 1e-9)
    relative = (np.ptp(traces, axis=0) / scale).max()
    print(f"[VERIFY] peak spread={peak_spread:.2e}, maximum per-slot, per-channel spread={relative:.2e}")
    return peak_spread <= 1e-2 and bool(relative <= 1e-2)


def run_stability(
    steps: int = 1000,
    *,
    shared_host: SharedWorkerPool | None = None,
) -> bool:
    """Run a bounded Worker trajectory and require progress plus physical motion.

    Args:
        steps: Number of external steps to execute.
        shared_host: Optional persistent host pool for reusing one UE process.

    Returns:
        ``True`` when the Worker completes all steps and observes non-zero cart
        motion.
    """

    result = run_session(num_steps=steps, shared_host=shared_host)
    return cast(int, result["steps"]) == steps and float(cast(float, result["max_cart_pos"])) > 0.01


def main(argv: list[str] | None = None) -> int:
    """Run selected phase regressions and return a process-style status code."""

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", nargs="?", choices=("all", "negative", "repeat", "stability"), default="all")
    mode = parser.parse_args(argv).mode
    results: dict[str, bool] = {}
    if mode in ("negative", "all"):
        results["negative_gate"] = run_negative_gate()
    if mode in ("repeat", "all"):
        results["repeatability"] = run_repeat()
    if mode in ("stability", "all"):
        results["stability"] = run_stability()
    for name, passed in results.items():
        print(f"[RESULT] {name}: {'PASS' if passed else 'FAIL'}")
    return 0 if all(results.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
