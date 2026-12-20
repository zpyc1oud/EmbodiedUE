from unittest.mock import Mock, call

import numpy as np
import pytest

from tests.e2e.support import phase1
from tests.e2e.support.worker_runner import N


@pytest.mark.parametrize(
    "change", ["none", "within_tolerance", "equal_peak", "local_scale", "reset_slot", "nonfinite", "missing_frame"]
)
def test_repeatability_checks_each_state_and_reset_even_with_equal_position_peaks(
    change: str,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    def trial(modified: bool) -> dict[str, object]:
        states = np.zeros((3, N, 4), dtype=np.float32)
        states[1:, 0, 2] = [1.0, 0.02]
        states[1:, 0, 3] = [0.05, 0.01]
        states[1, 1, 3] = 2.0
        resets = np.zeros((2, N), dtype=np.bool_)
        resets[1, 0] = True
        if modified:
            if change == "within_tolerance":
                states[-1, 0, 2] += 0.009
            elif change == "equal_peak":
                states[-1, 0, 2] = 0.009
            elif change == "local_scale":
                states[-1, 0, 3] += 0.005
            elif change == "reset_slot":
                resets[1, :2] = [False, True]
            elif change == "nonfinite":
                states[1, 3, 1] = np.nan
            elif change == "missing_frame":
                states = states[:-1]
        return {
            "steps": 2,
            "max_cart_pos": 1.0,
            "trajectory": tuple(frame.tobytes() for frame in states),
            "reset_masks": tuple(mask.tobytes() for mask in resets),
        }

    session = Mock(side_effect=[trial(False), trial(False), trial(True)])
    host = Mock()
    monkeypatch.setattr(phase1, "run_session", session)
    assert phase1.run_repeat(runs=3, steps=2, shared_host=host) is (change in {"none", "within_tolerance"})
    assert session.call_args_list == [call(num_steps=2, shared_host=host)] * 3
