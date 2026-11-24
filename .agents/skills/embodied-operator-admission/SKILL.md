---
name: embodied-operator-admission
description: Enforce dual-language Python/C++ implementation, reviewed parity corpus values, and negative self-check when adding or changing a UERL plan operator.
---

# EmbodiedUE Plan Operator Admission

Use this skill whenever adding a new observation/action plan operator or changing the numerical contract of an existing operator. All four deliverables must land in the same change set.

## Procedure

1. **Read the contract first.**
   Check [docs/architecture.md](../../../docs/architecture.md#operators) for quaternion ordering (`xyzw`), source vs transform op signatures, and strict compile-time width rules.

2. **Implement the Python operator.**
   - Register the operator in `src/uerl/core/mdp/operators.py`.
   - If it is a source operator, add runtime wiring in `src/uerl/core/mdp/executor.py`.
   - Keep `src/uerl/core/mdp/` free of imports from `uerl.tasks` or `uerl.cli`.

3. **Implement the matching C++ operator.**
   - Register the operator via `RegisterPlanOperator` in `engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyOperators.cpp`.
   - If it is a source operator, wire inputs in `UERLPolicyPlanRuntime.cpp` / `UERLPolicyController.cpp`.
   - Keep `UERLEngine` strictly robot-agnostic (zero robot/bone name literals).

4. **Author independent reviewed parity fixtures.**
   - Add at least one case under `tests/parity/cases/<operator>/`.
   - Compute `expected` floating-point outputs independently (never copy one implementation's output as ground truth for the other).
   - For rotational operators, include an asymmetric non-axis-aligned rotation that catches `xyzw`/`wxyz` swaps.

5. **Run both Python parity and static boundary gates.**
   ```powershell
   uv run pytest tests/parity/test_operator_parity.py tests/python/unit/test_plan_operators.py -q
   uv run python scripts/check_arch_boundaries.py --strict
   ```

6. **Run the native UE Automation parity suite (Windows/UE 5.8 host).**
   ```powershell
   & "$env:UE_ROOT\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development (Resolve-Path engine/UERLHost.uproject).Path -WaitMutex
   & "$env:UE_ROOT\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" (Resolve-Path engine/UERLHost.uproject).Path /Engine/Maps/Entry "-ExecCmds=Automation RunTests UERL.Unit.Policy;Quit" -unattended -nullrhi -nosound -NoSplash
   ```

7. **Perform the mandatory negative self-check.**
   - Temporarily inject a deliberate defect (e.g., sign flip or wrong axis index) into either Python or C++.
   - Re-run the parity test and confirm it **fails** on the new fixture.
   - Revert the temporary defect, re-run to confirm green, and record the negative check in the PR/Issue.

## Error Recovery

| Failure | Likely Cause | Recovery Action |
|---|---|---|
| `test_operator_parity.py` fails with `> 1e-6` drift | `xyzw` vs `wxyz` quaternion mismatch or broadcast shape bug | Compare intermediate values against hand-calculated scalar formula; inspect `FQuat(Q[0], Q[1], Q[2], Q[3])` |
| `check_arch_boundaries.py` fails (`CPP_ROBOT_HARDCODE`) | Robot-specific literal leaked into `UERLPolicyOperators.cpp` | Move robot-specific defaults into plan `params` (compiled from Python `RobotConfig`) |
| Negative self-check still passes | Fixture input is symmetric (zeros/identity) or case not picked up | Replace fixture values with asymmetric non-zero vectors and verify pytest collected the new file |
| UE build fails with missing symbol | Operator file missing `UERLPOLICY_API` or header include | Check `UERLPolicyOperators.h` exports and rebuild `UERLHostEditor` |
