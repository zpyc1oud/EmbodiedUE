# M2 Test Review Repair Implementation Plan

> **For agentic workers:** Use the existing checkout and serialize UE builds and test processes. The boxes describe the implementation and verification order.

**Goal** Restore the M2 validation gate and test the behavior users see in Details.

**Architecture** Use existing UE Automation fixtures and PropertyEditor APIs. Default Python discovery includes the standalone demo task. The native demo case runs under its own project.

**Spec** [M2 test review repair design](../specs/2026-11-29-m2-test-review-repair-design.md)

## Constraints

- UE 5.8, existing active checkout for `UERLHostEditor`, with existing BossArena working-tree changes preserved.
- Keep existing physical tolerances and independent ground-truth measurements. Keep `UERLEngine` robot-agnostic.
- Keep automated review within two rounds. Keep changes local.

## Tasks

- [x] Restore current runner registrations and fix the CLI Ruff error. Replace the stale component assertion with coverage for the deployed entry point and its custom ground trace setting. Run targeted tooling tests and both component cases.
- [x] Correct the existing PhantomX and CartPole tests. Assert the actual physics-thread target and isolate the direct torque fixture. Use the reproduced failures at `14dff4c` as the baseline and rerun both unchanged case names.
- [x] Tighten the movement pause assertion and editor reimport fixture. Assert no traced control frames while effective time dilation is zero, then assert resumed progress. Reimport another valid artifact into the same asset and assert exact replacement bytes.
- [x] Add real DetailsView assertions for registered layouts, hidden bytes, refreshed validation and runtime fault presentation. Align speed display units and confirm all three panels visually on the rebuilt editor.
- [x] Wire BossArena test discovery for Python and run the native test under `BossArenaEditor`. Validate from canonical plugins while preserving the local demo project and plugin directory.
- [x] Run the static checks, Python, native UE Automation and affected E2E. Retain build, automation and screenshot evidence and review the resulting diff.
