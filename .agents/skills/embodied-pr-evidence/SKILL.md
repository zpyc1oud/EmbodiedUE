---
name: embodied-pr-evidence
description: Generate factual PR validation Markdown directly from runner summary.yaml and enforce Draft-to-Ready review gates.
---

# EmbodiedUE PR Evidence & Review Gate

Use this skill before converting a Draft PR to Ready for review or merging into `main`. Never paraphrase or hand-type test outcomes from memory.

## Procedure

1. **Confirm clean working tree and exact revision.**
   ```powershell
   git status --short
   git rev-parse HEAD
   ```
   If the tree is dirty, commit or revert pending edits and re-run affected checks so the tested commit matches the PR HEAD.

2. **Verify static checks and architecture boundaries.**
   ```powershell
   uv run python scripts/check_arch_boundaries.py --strict
   uv run python scripts/check_docs.py
   uv run ruff check src scripts tests
   uv run mypy src tests
   ```

3. **Generate the PR evidence block from `summary.yaml`.**
   - Full Windows/UE validation (every stage must be `Passed`, clean tree required):
     ```powershell
     uv run python scripts/generate_pr_evidence.py --summary .scratch/test-runs/<run-id>/summary.yaml --strict
     ```
   - CPU-only / Linux host (UE stages honestly marked `Blocked`, zero `Failed`, clean tree):
     ```powershell
     uv run python scripts/generate_pr_evidence.py --summary .scratch/test-runs/<run-id>/summary.yaml --strict --allow-blocked
     ```

4. **Paste the generated block verbatim into the PR description.**
   - Every stage must display one of `Passed`, `Failed`, or `Blocked`.
   - Keep Draft status if any required UE/runtime stage for your risk boundary is `Blocked` or `Failed`.

5. **Promote Draft -> Ready only when acceptance criteria are met.**
   - Link the governing GitHub Issue (use closing keywords only when full acceptance scope is complete).
   - Ensure no generated `runs/` outputs, private host paths, or unauthorized third-party assets appear in `git diff`.

## Error Recovery

| Failure | Likely Cause | Recovery Action |
|---|---|---|
| `generate_pr_evidence.py --strict` exits `1` on `Dirty` | Uncommitted edits existed when `run_all_tests.py` ran | Commit or discard changes and re-run the affected validation suite on the clean commit |
| `generate_pr_evidence.py --strict` exits `1` on `Blocked` | UE stages did not run on this machine or an earlier stage failed | Keep PR in Draft and request Windows/UE validation, or pass `--allow-blocked` only for pure-Python/doc PRs |
| `summary.yaml` missing `git` metadata | Report produced by an older runner script | Re-run with the updated `scripts/run_all_tests.py` or `scripts/run_e2e.py` |
| Docs check fails on new Markdown file | Untracked file or broken relative anchor | Stage new `.md` files (`git add`), fix reported line numbers, and re-run `scripts/check_docs.py` |
