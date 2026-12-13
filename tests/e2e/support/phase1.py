"""Run bounded UE Worker regressions over the target SocketBridge."""

from __future__ import annotations

import argparse
import sys
from typing import TYPE_CHECKING, cast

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
    """Compare bounded same-machine runs against the documented spread tolerance.

    Args:
        runs: Number of independent Worker runs.
        steps: Steps executed by each run.
        shared_host: Optional persistent host pool for reusing one UE process.

    Returns:
        ``True`` when every run completes and maximum-cart-position spread is
        within the repeatability tolerance.
    """

    results = [run_session(num_steps=steps, shared_host=shared_host) for _ in range(runs)]
    positions = [float(cast(float, result["max_cart_pos"])) for result in results]
    spread = max(positions) - min(positions)
    relative = spread / max(abs(max(positions)), 1e-9)
    print(f"[VERIFY] repeatability relative spread={relative:.2e}")
    return all(result["steps"] == steps for result in results) and relative <= 1e-2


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
