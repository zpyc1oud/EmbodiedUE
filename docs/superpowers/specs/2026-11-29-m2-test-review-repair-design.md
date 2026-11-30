# M2 test review repair design

This change addresses the failures and false positives found on `feat/m2-v01-release` at `14dff4c`. The release gate must exercise the current native components and both supported torque paths. An editor user must be able to tell whether configuration is ready and whether a policy actually started.

The chosen approach is to repair the existing test fixtures and their assertions, cover Details through the real PropertyEditor view, and give each test its owning project and runner. A test-only change would leave the misleading Details status in the editor. A new general-purpose UI or multi-project runner would add machinery beyond the review findings.

- Verify the Chaos solver target and feedback independently and preserve the reviewed tolerances. Isolate direct and held solver torque paths in the CartPole fixture.
- Prove the deployed component forwards the configured ground trace channel. Verify the real zero-time-dilation branch through completed policy windows. Reimport a demonstrably different valid artifact into the original asset and check the replacement.
- Keep the existing Details customization and controls. Make runtime failure and its reason visible without a green Ready banner. Use `cm/s` consistently in editable speed fields and the summary. Exercise the registered layouts and refresh with PropertyEditor.
- Run the demo training test by default and register the BossArena native case with the standalone project it requires. Preserve existing local project changes and reuse the active checkout for `UERLHostEditor` compilation.

No compatibility shims, tolerance increases, or new plan operators. Release integration actions are outside this local change.
