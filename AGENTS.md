# EmbodiedUE

Physics-driven robot AI plugin and RL training platform for Unreal Engine 5.8 (`UERLEngine` runtime via `NNERuntimeORT` with zero Python dependency; `src/uerl` + `UERLTraining` Python/`rsl-rl` backend).

## Machine-readable entry points (read first)

- Capability index (CLI, operators, plugins, commandlets, gates): `docs/feature-map.yaml`
- Protocol lifecycle state chart: `docs/session-state-chart.md`
- Roadmap: [GitHub Issue #51](https://github.com/zpyc1oud/EmbodiedUE/issues/51)

## Irreducible engineering judgment

- **Product split**: Keep `UERLEngine` non-intrusive for UE 5.8 game developers (standard `APawn`, `AIController`, `NavMesh`, Enhanced Input, UE-native units on game-facing APIs) and keep training ergonomics Isaac-Lab-style in pure Python. Training and deployment couple only through `.uerlpol`.
- **Pre-1.0 zero-compatibility iron law**: Delete obsolete formats, dual export/checkpoint paths, and legacy scripts outright. Never add compatibility shims or migration wrappers for unreleased local artifacts.
- **Physics & timing semantics**: A `Session` owns `physics_dt` and an inclusive `decimation` range; each `Step` carries `step_decimation` in that range. Contact observations are geometric support values (`0` or `1`) at the final completed solver step.
- **Honest reporting floor**: Never claim an unexecuted check passed. Distinguish Linux Python passes from real Windows UE 5.8 execution; mark unexecuted or environment-blocked checks as `Blocked` and list caveats under `Limitations`.
- **Scope discipline**: Assume a cooperating operator on their own machine unless an adversary is stated. Before adding a check or abstraction, identify the concrete failure it catches; do not invent findings or expand scope without approval.
- **UE worktree rule**: Never create redundant `.worktrees/` full UE compile checkouts for small C++ edits; batch cohesive C++ edits before running `Build.bat`.

## Deterministic verification gates

All architectural boundaries (11 rules: plugin split, Build.cs closure, robot hardcode ban, plugin asset refs, Python package direction, stale-surface ban, operator parity, Chaos confinement, escape-hatch ratchet, C++ header hygiene, Blueprint `Category=`) are enforced mechanically by `scripts/check_arch_boundaries.py --strict`.

1. **Select minimal impacted tests from `git diff`**:
   ```powershell
   uv run python scripts/dev.py test impacted --base main
   ```
2. **Full CI-equivalent static suite (boundaries, docs, ruff, mypy, non-UE pytest)**:
   ```powershell
   uv run python scripts/dev.py check static
   ```
3. **Windows UE 5.8 C++ / Chaos / E2E & PR evidence**:
   ```powershell
   & "$env:UE_ROOT\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development (Resolve-Path engine/UERLHost.uproject).Path -WaitMutex
   uv run python scripts/dev.py test all --fast --timeout 2400
   uv run python scripts/dev.py evidence render --summary .scratch/test-runs/<run-id>/summary.yaml --strict
   ```

## Domain skills (load only when matching)

- `embodied-operator-admission`: adding/changing plan operators (independent expected values + mandatory negative self-check).
- `embodied-ue-validation`: Windows/UE 5.8 C++, Chaos, and 16 GB RAM-sharded E2E validation.
- `embodied-pr-evidence`: rendering PR validation Markdown from `summary.yaml` before Ready/merge.

## Guide routing

- Setup & overview: `README.md`
- Architecture & operators: `docs/architecture.md` · `docs/ue58-native-architecture.md`
- Training & deployment: `docs/training.md` · `docs/deployment.md` · `docs/extending.md`
- Contribution & troubleshooting: `CONTRIBUTING.md` · `docs/troubleshooting.md`
