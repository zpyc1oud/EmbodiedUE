# Third-party notices

Original KineGen project code, documentation, and configuration use [Apache-2.0](LICENSE).
Third-party dependencies and Unreal Engine retain their respective licenses.

## Python dependencies

Dependencies are declared in [pyproject.toml](pyproject.toml) and resolved in [uv.lock](uv.lock).

| Dependency / inspected version | License |
|---|---|
| rsl-rl-lib 5.4.2 | BSD-3-Clause (ETH Zurich and NVIDIA CORPORATION & AFFILIATES) |
| PyTorch 2.11.0 (`cpu` / `cu128` optional extras) | BSD-3-Clause |
| torchvision 0.26.0 (`cpu` / `cu128` optional extras) | BSD-3-Clause |
| NumPy 2.4.6 | BSD-3-Clause / MIT / Zlib / CC0-1.0 |
| PyYAML 6.0.3 | MIT |
| imageio-ffmpeg 0.6.0 | BSD-2-Clause (Python wrapper; FFmpeg binary retains its own license) |
| Pillow 12.3.0 | MIT-CMU |
| ONNX 1.16+ | Apache-2.0 |
| ONNX Runtime 1.29.0 | MIT |
| TensorBoard 2.16+ | Apache-2.0 |

## Engine

- **Unreal Engine 5.8**: Separately acquired prerequisite; `engine/` contains project and plugin files rather than a bundled engine distribution. Follow the applicable [UE agreement](https://www.unrealengine.com/eula/unreal).

## Go2 rough terrain

The host assets in `engine/Content/Go2Rough` were generated with seed 42 from
[Isaac Lab's Go2 rough terrain configuration](https://github.com/isaac-sim/IsaacLab/blob/8fb6c167aac666b65fa3dc9c970c806c47d4b747/source/isaaclab_tasks/isaaclab_tasks/core/velocity/config/go2/rough_env_cfg.py).
See the [BSD-3-Clause license](engine/Content/Go2Rough/IsaacLab-LICENSE.txt).
