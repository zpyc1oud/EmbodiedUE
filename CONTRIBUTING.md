# Contributing

[Project home](README.md)

## Contents

- [Contributing](#contributing)
- [Contribution workflow](#contribution-workflow)
- [Validate a feature batch](#batch-validation)

<a id="contributing"></a>

<a id="contributing-contributing"></a>
## Contributing

Original code, documentation, and configuration are licensed under [Apache-2.0](LICENSE).
Third-party rights remain separate; see [third-party notices](THIRD_PARTY_NOTICES.md) and [release readiness](docs/release-readiness.md).

<a id="contributing-propose-a-focused-change"></a>
### Propose a focused change

- Open or reuse a focused [GitHub Issue](https://github.com/zpyc1oud/EmbodiedUE/issues) before implementation.
- Keep one coherent outcome per PR; link an RFC for public-contract or architecture changes.
- Keep `UERLEngine` robot-agnostic and decoupled from `UERLTraining` (enforced by `scripts/check_arch_boundaries.py --strict`).
- New plan operators must follow [operator admission](docs/architecture.md#operators) (`embodied-operator-admission`).

<a id="contributing-develop-locally"></a>
### Develop locally

```powershell
uv sync --locked --group dev
uv run python scripts/check_arch_boundaries.py --strict
uv run python scripts/check_docs.py
uv run ruff check src scripts tests
uv run mypy src tests
uv run pytest -q
```

Local hooks (`.pre-commit-config.yaml`) run fast static checks on `pre-commit` and Python unit/parity/tooling tests on `pre-push`.
Full Windows/UE validation is an explicit merge/batch gate rather than a `pre-push` blocker.

<a id="contributing-documentation-and-examples"></a>
<a id="contributing-check-documentation"></a>
### Documentation and examples

- Primary docs are English; keep `README.zh-CN.md` aligned on commands, Task IDs, defaults, and support claims.
- Keep docs concise: prefer automated gates (`check_arch_boundaries.py`, `check_docs.py`, `generate_pr_evidence.py`) over prose prohibitions.
- Run `uv run python scripts/check_docs.py` after any Markdown, CLI, or native `embodied-*` skill edit.

<a id="contributing-review-evidence"></a>
### Review evidence

Generate PR validation blocks directly from runner `summary.yaml` instead of transcribing results manually:

```powershell
uv run python scripts/generate_pr_evidence.py --summary .scratch/test-runs/<run-id>/summary.yaml --strict
```

Every stage must report **Passed**, **Failed**, or **Blocked** alongside the exact Git commit and working-tree state (`Clean`/`Dirty`).
Never commit `runs/` outputs, credentials, private host paths, or unauthorized third-party assets.

<a id="contribution-workflow"></a>

<a id="contribution-workflow-contribution-workflow"></a>
## Contribution workflow

1. **Branch**: Target `main` on a short-lived branch, or `integration/<batch>` for shared UE batch validation.
2. **Draft -> Ready**: Open a Draft PR with the linked Issue and generated evidence block; move to Ready once required checks for your risk boundary pass.
3. **Validation matrix**:

<a id="contribution-workflow-4-select-validation-by-the-changed-behavior"></a>
| Change | Required evidence before merge to `main` |
|---|---|
| Docs / native skills | `scripts/check_docs.py` |
| Python, CLI, config, tooling | `check_arch_boundaries.py --strict`, Ruff, Mypy, `pytest -q` |
| Protocol, plans, operators, artifact format | Above + parity corpus + UE Editor build & affected native/E2E tests |
| UE C++, Chaos physics, plugin content | Windows UE 5.8 Editor build, UE Automation, real UE E2E (`scripts/run_all_tests.py --fast`) |
| Training, export, deployment | Real run -> offline export -> in-game/packaged validation |

GitHub Actions (`.github/workflows/static-checks.yml`) runs Ruff, Mypy, `check_docs.py`, `check_arch_boundaries.py --strict`, and Python `pytest -q` on Ubuntu.
Windows/UE native builds and Chaos checks remain maintainer/host gates.

<a id="contribution-workflow-7-release-from-verified-code"></a>
### Release checklist

1. Align version across `pyproject.toml`, `.uplugin` files, `CHANGELOG.md`, and release tags.
2. Freeze the candidate commit with clean-host Windows/UE build, test, and packaging evidence.
3. Verify release checklist criteria in [release readiness](docs/release-readiness.md) before tagging.

<a id="batch-validation"></a>

<a id="batch-validation-validate-a-feature-batch"></a>
## Validate a feature batch

Use one persistent Windows validation worktree (e.g., `E:/EmbodiedUE-validation`) and an `integration/<batch>` branch when sharing expensive UE builds across multiple reviewed PRs (see `embodied-ue-validation`):

1. Merge reviewed PRs (passing static & Python gates) into `integration/<batch>` in dependency order.
2. Freeze the candidate commit, build `UERLHostEditor` once, and run:
   ```powershell
   uv run python scripts/run_all_tests.py --fast --timeout 2400
   uv run python scripts/generate_pr_evidence.py --summary <report-dir>/summary.yaml --strict
   ```
3. Fix any failure via a linked repair commit before re-freezing; merge `integration/<batch>` into `main` only when the tested commit matches the merged tree.
