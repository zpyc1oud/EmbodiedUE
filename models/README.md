# Robot behaviors for Unreal Engine 5.8

Choose **Tools → KineGen (UERL) → Import ONNX Policy...** and select a file from this folder. Set **Target Mesh** on the imported asset and use the same mesh on your robot Pawn. Assign the asset under **Robot Movement → Default Behavior**. See [Blueprint setup](../README.md#blueprint).

| Behavior | Target Mesh | Test route on L_Go2Rough | Forward travel in 8 s | Lateral drift |
| --- | --- | --- | ---: | ---: |
| [G1](G1-Rough.onnx) | /Game/Robots/G1/SK_G1 | Uneven ground, row 1 column 13 | 3.58 m | 0.23 m |
| [Go2](Go2-Rough.onnx) | /Game/Robots/Go2/SK_Go2 | Descending stairs, row 4 column 1 | 2.28 m | 0.34 m |

Both behaviors need a baked HeightField covering the route. Run `UERL.CheckProject` in the editor console to verify your physics settings. The models use 5 ms physics steps and a 20 ms control interval.

We tested these files with a 50 cm/s forward command in Windows UE 5.8.3 game mode. Each 50 fps test recorded 300 control steps with changing 187-point height scans. The table shows separate fixed 100 fps runs. Both robots can fall on difficult terrain. Steering, variable frame rates and packaged builds remain unverified.

The [training bundles](../checkpoints/README.md) document earlier experiments. The Go2 policy there has different weights.
