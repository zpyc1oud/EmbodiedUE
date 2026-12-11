#include "Misc/AutomationTest.h"

#include "AIController.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "GameFramework/WorldSettings.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Navigation/PathFollowingComponent.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PreviewScene.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyRuntimeHost.h"
#include "UERLRobotMovementComponent.h"
#include "UERLRobotPawn.h"
#if WITH_EDITOR
#include "StaticMeshCompiler.h"
#endif
#if WITH_GAMEPLAY_DEBUGGER
#include "GameplayDebugger.h"
#include "UERLGameplayDebuggerCategory.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLRobotLocomotionBridgeMathTest,
	"UERL.Unit.Policy.RobotMovement.LocomotionBridgeMath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotLocomotionBridgeMathTest::RunTest(const FString& Parameters)
{
	(void)Parameters;

	// 1. OrientToMovement: aligned forward input yields full forward speed and zero yaw rate.
	{
		FUERLLocomotionBridgeInput In;
		In.DesiredWorldMove = FVector(1.0, 0.0, 0.0);
		In.RobotYawDegrees = 0.0f;
		In.RotationMode = EUERLRobotRotationMode::OrientToMovement;
		In.bSupportsStrafe = true;
		In.MaxForwardSpeedCmPerSec = 50.0f;
		In.MaxStrafeSpeedCmPerSec = 30.0f;
		In.MaxTurnRateDegPerSec = 60.0f;
		const FUERLLocomotionCommandUE Cmd = UUERLRobotMovementComponent::ComputeLocomotionCommandUE(In);
		TestTrue(TEXT("aligned forward produces +50 cm/s"), FMath::IsNearlyEqual(Cmd.ForwardCmPerSec, 50.0f, 1e-3f));
		TestTrue(TEXT("aligned forward produces 0 strafe"), FMath::IsNearlyEqual(Cmd.StrafeCmPerSec, 0.0f, 1e-3f));
		TestTrue(TEXT("aligned forward produces 0 yaw rate"), FMath::IsNearlyEqual(Cmd.YawRateDegPerSec, 0.0f, 1e-3f));
	}

	// 2. OrientToMovement past ReverseAngleThreshold (180 deg behind): turns in place with zero translation.
	{
		FUERLLocomotionBridgeInput In;
		In.DesiredWorldMove = FVector(-1.0, 0.05, 0.0);
		In.RobotYawDegrees = 0.0f;
		In.RotationMode = EUERLRobotRotationMode::OrientToMovement;
		In.bSupportsStrafe = true;
		In.MaxForwardSpeedCmPerSec = 50.0f;
		In.MaxStrafeSpeedCmPerSec = 30.0f;
		In.MaxTurnRateDegPerSec = 60.0f;
		In.ReverseAngleThresholdDeg = 135.0f;
		const FUERLLocomotionCommandUE Cmd = UUERLRobotMovementComponent::ComputeLocomotionCommandUE(In);
		TestTrue(TEXT("reverse angle suppresses forward speed"), FMath::IsNearlyEqual(Cmd.ForwardCmPerSec, 0.0f, 1e-3f));
		TestTrue(TEXT("reverse angle suppresses strafe speed"), FMath::IsNearlyEqual(Cmd.StrafeCmPerSec, 0.0f, 1e-3f));
		TestTrue(TEXT("reverse angle commands max turn rate"), FMath::IsNearlyEqual(FMath::Abs(Cmd.YawRateDegPerSec), 60.0f, 1e-3f));
	}

	// 3. Non-holonomic 2-DOF (bSupportsStrafe = false): diagonal move zeroes strafe cleanly.
	{
		FUERLLocomotionBridgeInput In;
		In.DesiredWorldMove = FVector(0.7071, 0.7071, 0.0);
		In.RobotYawDegrees = 0.0f;
		In.RotationMode = EUERLRobotRotationMode::OrientToMovement;
		In.bSupportsStrafe = false;
		In.MaxForwardSpeedCmPerSec = 50.0f;
		In.MaxStrafeSpeedCmPerSec = 30.0f;
		In.MaxTurnRateDegPerSec = 60.0f;
		const FUERLLocomotionCommandUE Cmd = UUERLRobotMovementComponent::ComputeLocomotionCommandUE(In);
		TestTrue(TEXT("non-holonomic strafe is strictly zero"), FMath::IsNearlyEqual(Cmd.StrafeCmPerSec, 0.0f, 1e-5f));
		TestTrue(TEXT("non-holonomic commands positive forward"), Cmd.ForwardCmPerSec > 20.0f);
		TestTrue(TEXT("non-holonomic turns clockwise (+Y is +Yaw in UE Z-up)"), Cmd.YawRateDegPerSec > 0.0f);
	}

	// 4. FaceControllerYaw: strafes right (+Y) while turning toward controller yaw.
	{
		FUERLLocomotionBridgeInput In;
		In.DesiredWorldMove = FVector(0.0, 1.0, 0.0);
		In.RobotYawDegrees = 0.0f;
		In.bHasControllerYaw = true;
		In.ControllerYawDegrees = 30.0f;
		In.RotationMode = EUERLRobotRotationMode::FaceControllerYaw;
		In.bSupportsStrafe = true;
		In.MaxForwardSpeedCmPerSec = 50.0f;
		In.MaxStrafeSpeedCmPerSec = 30.0f;
		In.MaxTurnRateDegPerSec = 90.0f;
		const FUERLLocomotionCommandUE Cmd = UUERLRobotMovementComponent::ComputeLocomotionCommandUE(In);
		TestTrue(TEXT("FaceControllerYaw clamps strafe to +30 cm/s"), FMath::IsNearlyEqual(Cmd.StrafeCmPerSec, 30.0f, 1e-3f));
		TestTrue(TEXT("FaceControllerYaw turns toward +30 deg"), Cmd.YawRateDegPerSec > 10.0f);
	}

	// 5. Manual mode respects explicit velocities and clamps against limits.
	{
		FUERLLocomotionBridgeInput In;
		In.RotationMode = EUERLRobotRotationMode::Manual;
		In.bSupportsStrafe = true;
		In.MaxForwardSpeedCmPerSec = 50.0f;
		In.MaxStrafeSpeedCmPerSec = 20.0f;
		In.MaxTurnRateDegPerSec = 45.0f;
		In.ManualForwardCmPerSec = 100.0f;
		In.ManualStrafeCmPerSec = -50.0f;
		In.ManualYawRateDegPerSec = 90.0f;
		const FUERLLocomotionCommandUE Cmd = UUERLRobotMovementComponent::ComputeLocomotionCommandUE(In);
		TestTrue(TEXT("manual forward clamped"), FMath::IsNearlyEqual(Cmd.ForwardCmPerSec, 50.0f, 1e-3f));
		TestTrue(TEXT("manual strafe clamped"), FMath::IsNearlyEqual(Cmd.StrafeCmPerSec, -20.0f, 1e-3f));
		TestTrue(TEXT("manual yaw clamped"), FMath::IsNearlyEqual(Cmd.YawRateDegPerSec, 45.0f, 1e-3f));
	}

	AddInfo(TEXT("[VERIFY] UUERLRobotMovementComponent locomotion bridge math covers OrientToMovement, ReverseAngle, 2-DOF, FaceControllerYaw, Manual"));
	return true;
}


#endif
