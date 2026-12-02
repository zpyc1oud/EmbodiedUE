---
name: embodied-ue-validation
description: Run Windows/UE 5.8 batch integration validation cleanly under 16 GB RAM sharding limits using a persistent validation worktree.
---

# EmbodiedUE Windows/UE Validation

Use this skill for UE C++, Chaos physics, plugin, or E2E verification before merging into `main` or closing an `integration/<batch>` branch.

## Procedure

1. **Reuse one persistent UE validation worktree.**
   - Never spin up a fresh UE worktree for small C++ edits (recompiling UE Editor from scratch wastes disk and time).
   - Keep one dedicated validation checkout (e.g., `E:/EmbodiedUE-validation`) with preserved `Intermediate/` and `Binaries/`, and verify no stale UE worker process is running.

2. **Run fast CPU preflight first.**
   ```powershell
   uv run python scripts/check_arch_boundaries.py --strict
   uv run python scripts/check_docs.py
   uv run ruff check src scripts tests
   uv run mypy src tests
   uv run pytest -q
   ```

3. **Build `UERLHostEditor` once for the candidate commit.**
   ```powershell
   & "$env:UE_ROOT\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development (Resolve-Path engine/UERLHost.uproject).Path -WaitMutex
   ```

4. **Run targeted Automation/E2E during iteration, then full gate before merge.**
   - Targeted E2E:
     ```powershell
     uv run python scripts/run_e2e.py --suite ue -k physical
     ```
   - Full validation with 16 GB RAM-safe preset (`--fast` uses `--e2e-jobs 2`, keeps Python and UE Automation serial so `torch` cold loads and concurrent Chaos Editors do not thrash RAM):
     ```powershell
     uv run python scripts/run_all_tests.py --fast --timeout 2400
     ```

5. **Preserve the generated `summary.yaml` and logs.**
   - Record the report path printed as `Test report: <dir>/summary.yaml`.
   - Hand that path directly to `embodied-pr-evidence` to render the PR validation block.

## Error Recovery

| Failure | Likely Cause | Recovery Action |
|---|---|---|
| Exit code `2` before UE stages (`blocked`) | Missing `UE_ROOT` / `UnrealEditor-Cmd.exe` or unbuilt Editor | Set `$env:UE_ROOT`, run `Build.bat UERLHostEditor`, and re-run; never report blocked as passed |
| Exit code `124` (`timed_out`) or OOM during parallel runs | Over-subscribed `--automation-jobs` or `--e2e-jobs > 2` on 16 GB RAM | Drop to `--fast` (or serial default without `--fast`), ensure heavy terrain tests stay serialized |
| Unreal Trace Server port `1985` lock or hung worker | Stray `UnrealEditor-Cmd.exe` from an interrupted manual launch | Verify headless flags `-notraceserver -trace=none -traceautostart=false`; terminate only stale owned test processes |
| Incremental C++ build behaves inconsistently | Stale UHT generated headers after UPROPERTY/UCLASS rename | Delete `Intermediate/Build/Win64/UnrealEditor/Inc/<Module>` and rebuild once |
