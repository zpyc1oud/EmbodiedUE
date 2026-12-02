# Security

## Intended deployment

The Worker protocol connects cooperating processes on a developer-controlled machine.
The documented training procedure uses local TCP.
The protocol is not a hardened multi-tenant service or a public network API.
Keep Worker endpoints inside that trust boundary.

Checkpoints, ONNX policies, `.uerlpol` files, UE assets, and plugins can contain executable data or data that affects a parser.
Load artifacts only from trusted sources.
Deployment commands copy files and change project settings.
Before execution, examine the target paths.
Use version control to recover project files.

## Reporting an issue

Report suspected vulnerabilities or exposed credentials privately via GitHub Private Vulnerability Reporting:
<https://github.com/zpyc1oud/EmbodiedUE/security/advisories/new>.
Do not open public Issues or Pull Requests with exploit details or secret values.

Include the affected version or commit, component, impact, and a minimal reproduction.
Remove sensitive data from the report.
For ordinary bugs, use [Contributing](CONTRIBUTING.md#contributing).

If a credential is exposed, the owner should revoke or rotate it.
The owner should also examine the affected repository history.
A change to the current file does not remove the historical exposure.
