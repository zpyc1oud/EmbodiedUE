# EmbodiedUE

Build a zero-code physics-driven robot AI plugin and training platform for Unreal Engine 5.8 game developers.
Train control policies in UE 5.8 Chaos and deploy them via `UERLEngine` + `NNERuntimeORT` with zero Python runtime dependency.
Keep implemented capabilities strictly separate from intended behavior.

## Guide routing

- Setup, commands, and layout: `README.md`
- Domain contracts, timing, and plan operators: `docs/architecture.md`
- Target UE 5.8 native product form & deployment refactor: `docs/ue58-native-architecture.md`
- Training, evaluation, and video: `docs/training.md`
- Deployment and Blueprint integration (current baseline): `docs/deployment.md`
- Contribution workflow, batch validation, and release: `CONTRIBUTING.md`
- Test layers and conventions: `tests/README.md`

Native skills (`.agents/skills/embodied-*`):
- `embodied-operator-admission` — dual Python/C++ plan operator admission & negative self-check
- `embodied-ue-validation` — Windows/UE batch validation & 16 GB RAM sharding
- `embodied-pr-evidence` — automated `summary.yaml` -> PR evidence Markdown & review gate

The contribution workflow does not extend the user's action authorization.

## Architecture & product contracts

- `UERLEngine` must never hardcode robot-specific logic (`PhantomX`, `CartPole`, `Go2`, etc.) or depend on `UERLTraining`. Enforced mechanically by `scripts/check_arch_boundaries.py --strict`.
- Training and deployment couple only through the policy artifact contract; high-frequency physics observations and actuation stay in native C++.
- Game-developer surfaces in `UERLEngine` must isolate RL/training internals and follow UE 5.8 native asset/component/workflow conventions (non-intrusive physics, `UPawnMovementComponent` locomotion target, UE-native units on game-facing Details/APIs; see `docs/ue58-native-architecture.md`).
- A `Session` owns `physics_dt` and an inclusive `decimation` range; each `Step` carries `step_decimation` in that range.
- Contact observations are geometric support values (`0` or `1`) at the final completed solver step of the control window.

## Workflow routing rules

1. **Superpowers 3-tier trigger**:
   - **Docs / copy / single-file config**: skip Superpowers ceremony; edit directly and run `scripts/check_docs.py`.
   - **Routine Python / tooling / single-layer fix**: execute in one session with targeted tests and static checks.
   - **Cross-layer (Python + C++), protocol/artifact/physics contract, or new operator**: run design -> plan -> implement -> verify; cap automated review loops at **2 rounds** before escalating to the user.
2. **UE Worktree rule**:
   - Never create a new UE compile worktree for small C++ edits. Reuse the active checkout or the single persistent validation worktree (`embodied-ue-validation`).
3. **Pre-1.0 zero-compatibility iron law**:
   - Before `v0.1.0`, delete obsolete formats, dual export/checkpoint paths, and legacy scripts outright. Never add compatibility shims, migration wrappers, or feature flags for unreleased local artifacts.

## Scope limits

- Assume a cooperating operator on their own machine unless an adversary is explicitly stated.
- Add hashes/fingerprints only when they replace a materially more expensive operation and change the next action.
- Handle unusual inputs only when supported project interfaces or real project data can reach them.
- Before adding any check, identify the concrete failure it catches and the action that changes; otherwise omit it.
- Report verified facts directly; group caveats under Limitations; do not invent findings.
