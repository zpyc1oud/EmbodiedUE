# EmbodiedUE

Build a zero-code physics-driven robot AI plugin and training platform for Unreal Engine 5.8 game developers.
Train control policies in UE 5.8 Chaos and deploy them via `UERLEngine` + `NNERuntimeORT` with zero Python runtime dependency.
Keep implemented capabilities strictly separate from intended behavior.

## Product North Star

- **UE 5.8 Game Developers (`UERLEngine`)**: Minimize intrusion into standard UE workflows (`APawn`, `AIController`, `NavMesh`, Enhanced Input, existing Physics settings) and progress toward plug-and-play pretrained robot policies with zero Python runtime dependency.
- **RL & Policy Trainers (`src/uerl` + `UERLTraining`)**: Preserve Isaac Lab-style Python ergonomics natively inside UE 5.8 Chaos so trainers focus on tasks, rewards, and curricula without writing UE C++ or Chaos solver code.
- **Agent-Assisted Training**: Keep `uerl` CLI commands, configurations, diagnostics, and `.uerlpol` artifacts structured and machine-actionable so a user-facing Agent training skill (`#82`) can help game developers train, diagnose, and export policies.
- **Live Roadmap**: Track milestones, priorities, and active direction issues (`#53`, `#81`, `#82`) in [GitHub Issue #51](https://github.com/zpyc1oud/EmbodiedUE/issues/51).

## Mandatory development workflow (UE-adapted Superpowers)

### 1. Startup self-check (non-skippable)
- Read-only requests (questions, code review, architecture analysis): answer directly without entering the edit workflow.
- For any task that modifies code, config, or docs, the first line of the opening reply before editing MUST declare:
  `[Workflow] Tier <1/2/3> | Skills: <list or none> | Design Gate: <yes/no>`
- Whenever a skill applies below, read `.agents/skills/<name>/SKILL.md` before acting; never skip from memory.

### 2. Three-tier routing and skill chains

| Tier | Scope | Required workflow and skill chain | Design approval gate |
|---|---|---|---|
| **Tier 1** | Docs, copy, single-file non-logic config | Skip Superpowers ceremony; edit directly -> run `scripts/check_docs.py`. | No (execute to completion) |
| **Tier 2** | Single-layer routine work: pure Python / tooling / tests, or localized single-module UE C++ / Demo fixes & small changes | **Bug fix**: invoke `systematic-debugging` first -> add failing regression test -> fix.<br>**Small feature / refactor**: Python follows `test-driven-development`; list a short checklist if >3 steps.<br>**Closeout**: run required static checks & targeted tests, then execute `verification-before-completion` (`deslop` optional on larger diffs). | No (execute to completion) |
| **Tier 3** | Cross-layer (Python + C++), protocol, artifact format, physics contract, new plan operator, or new module / major refactor (including UE plugin & Demo gameplay subsystems) | 1. `brainstorming`: inspect existing code -> compare approaches -> write spec to `docs/superpowers/specs/YYYY-MM-DD-<topic>-design.md`.<br>2. `writing-plans`: write plan to `docs/superpowers/plans/YYYY-MM-DD-<topic>.md`, then proceed directly to execution.<br>3. Implement: `subagent-driven-development` or `executing-plans` (new/changed plan operators MUST also run `embodied-operator-admission`).<br>4. Review & verify: `requesting-code-review` (cap automated review-fix loops at **2 rounds**, then escalate to the user) -> `embodied-ue-validation` for UE changes -> `verification-before-completion`. | **Yes** (pause once on spec approval; once approved, proceed through plan + implementation + verification without extra pauses unless scope changes; skip if user already gave a complete spec or opted out) |

- If a Tier 2 task expands into a cross-layer contract change or major refactor mid-flight, stop and promote it to Tier 3.
- For branch closeout or PR preparation, run `finishing-a-development-branch` and `embodied-pr-evidence`.

### 3. Project overrides for upstream Superpowers (this section takes precedence)
- **Worktrees (overrides `using-git-worktrees` / `writing-plans`)**: Never create a new `.worktrees/` UE compile checkout for small C++ edits. Reuse the active checkout or the single persistent validation worktree (`embodied-ue-validation`). Use isolated worktrees only when parallel isolation will not trigger redundant full UE builds.
- **TDD (overrides `test-driven-development`)**: Enforce red-green TDD for Python, protocol, and pure operator work. For UE C++, batch edits by cohesive unit before building `UERLHostEditor` and running targeted Automation/E2E rather than recompiling every few lines.
- **Subagent dispatch (overrides `subagent-driven-development`)**: Dispatch subagents only for 2+ independent, contract-bounded tasks. Run tightly coupled cross-module work or small edits directly in-session via `executing-plans`.
- **Pause vs. continuous execution**: Outside the Tier 3 spec gate and explicit user-approval actions (public API/contract changes, destructive actions, external git/PR actions), execute approved work continuously through verification without stopping to ask whether to continue.

### 4. Domain skill triggers
- `embodied-operator-admission`: adding or changing any observation/action plan operator (dual Python/C++ implementation + independent parity fixtures + mandatory negative self-check in the same change set).
- `embodied-ue-validation`: Windows/UE 5.8 C++, Chaos physics, plugin content, or E2E verification under 16 GB RAM sharding limits.
- `embodied-pr-evidence`: generating PR validation Markdown from `summary.yaml` before Draft-to-Ready or merge to `main`.
- `ue-blueprint-cpp-interop` / `ue-editor-tools` / `ue-physics-collision`: read the matching skill before writing UE reflection/Blueprint interop, Editor tooling, or Chaos collision/query code.

## Architecture & product contracts

- `UERLEngine` must never hardcode robot-specific logic (`PhantomX`, `CartPole`, `Go2`, etc.) or depend on `UERLTraining`. Enforced mechanically by `scripts/check_arch_boundaries.py --strict`.
- Training and deployment couple only through the policy artifact contract; high-frequency physics observations and actuation stay in native C++.
- Game-developer surfaces in `UERLEngine` must isolate RL/training internals and follow UE 5.8 native asset/component/workflow conventions (non-intrusive physics, `UPawnMovementComponent` locomotion target, UE-native units on game-facing Details/APIs; see `docs/ue58-native-architecture.md`).
- A `Session` owns `physics_dt` and an inclusive `decimation` range; each `Step` carries `step_decimation` in that range.
- Contact observations are geometric support values (`0` or `1`) at the final completed solver step of the control window.
- **Pre-1.0 zero-compatibility iron law**: Before `v0.1.0`, delete obsolete formats, dual export/checkpoint paths, and legacy scripts outright. Never add compatibility shims, migration wrappers, or feature flags for unreleased local artifacts.
- The contribution workflow does not extend the user's action authorization.

## Required verification gates (additive by scope)

1. **Docs / native skills**:
   ```powershell
   uv run python scripts/check_docs.py
   ```
2. **Python / CLI / config / tooling / cross-layer**:
   ```powershell
   uv run python scripts/check_arch_boundaries.py --strict
   uv run python scripts/check_docs.py
   uv run ruff check src scripts tests
   uv run mypy src tests
   uv run pytest -q
   ```
3. **UE C++ / Chaos / protocol / operators / Demo (Windows UE 5.8 host)**:
   ```powershell
   & "$env:UE_ROOT\Engine\Build\BatchFiles\Build.bat" UERLHostEditor Win64 Development (Resolve-Path engine/UERLHost.uproject).Path -WaitMutex
   uv run python scripts/run_e2e.py --suite worker -k <pattern>       # targeted E2E during iteration
   uv run python scripts/run_all_tests.py --fast --timeout 2400       # full merge gate (16 GB RAM-safe preset)
   ```
4. **PR validation evidence (never hand-transcribe results)**:
   ```powershell
   uv run python scripts/generate_pr_evidence.py --summary .scratch/test-runs/<run-id>/summary.yaml --strict
   ```
- **Reporting floor**: Never claim an unexecuted check passed; distinguish unit test passes from real Windows/UE execution; mark unexecuted or environment-blocked checks as `Blocked` and list caveats under `Limitations`.

## Scope limits

- Assume a cooperating operator on their own machine unless an adversary is explicitly stated.
- Add hashes/fingerprints only when they replace a materially more expensive operation and change the next action.
- Handle unusual inputs only when supported project interfaces or real project data can reach them.
- Before adding any check, identify the concrete failure it catches and the action that changes; otherwise omit it.
- Report verified facts directly; group caveats under `Limitations`; do not invent findings.

## Guide routing

- Setup, commands, and layout: `README.md`
- Domain contracts, timing, and plan operators: `docs/architecture.md`
- Target UE 5.8 native product form & deployment refactor: `docs/ue58-native-architecture.md`
- Training, evaluation, and video: `docs/training.md`
- Deployment and Blueprint integration (current baseline): `docs/deployment.md`
- Contribution workflow, batch validation, and release: `CONTRIBUTING.md`
- Test layers and conventions: `tests/README.md`
