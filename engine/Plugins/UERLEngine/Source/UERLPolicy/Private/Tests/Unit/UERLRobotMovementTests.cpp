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

namespace UERLRobotMovementTestsPrivate
{
	struct FSyncPhysicsGuard
	{
		FSyncPhysicsGuard(float SubstepDt = 0.005f, int32 Substeps = 10)
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			OldAsync = Settings->bTickPhysicsAsync;
			OldAsyncDt = Settings->AsyncFixedTimeStepSize;
			OldSubstepping = Settings->bSubstepping;
			OldSubsteppingAsync = Settings->bSubsteppingAsync;
			OldSubstepDt = Settings->MaxSubstepDeltaTime;
			OldMaxSubsteps = Settings->MaxSubsteps;
			OldMinDt = Settings->MinPhysicsDeltaTime;

			Settings->bTickPhysicsAsync = false;
			Settings->bSubstepping = true;
			Settings->bSubsteppingAsync = false;
			Settings->MaxSubstepDeltaTime = SubstepDt;
			Settings->MaxSubsteps = Substeps;
			Settings->MinPhysicsDeltaTime = 0.0f;
		}

		~FSyncPhysicsGuard()
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			Settings->bTickPhysicsAsync = OldAsync;
			Settings->AsyncFixedTimeStepSize = OldAsyncDt;
			Settings->bSubstepping = OldSubstepping;
			Settings->bSubsteppingAsync = OldSubsteppingAsync;
			Settings->MaxSubstepDeltaTime = OldSubstepDt;
			Settings->MaxSubsteps = OldMaxSubsteps;
			Settings->MinPhysicsDeltaTime = OldMinDt;
		}

		bool OldAsync = false;
		float OldAsyncDt = 0.0f;
		bool OldSubstepping = false;
		bool OldSubsteppingAsync = false;
		float OldSubstepDt = 0.0f;
		int32 OldMaxSubsteps = 0;
		float OldMinDt = 0.0f;
	};

	inline AStaticMeshActor* SpawnGroundBox(UWorld& World, const FVector& Location = FVector(0.0, 0.0, -50.0), const FVector& Scale = FVector(20.0, 20.0, 0.5))
	{
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!Cube)
		{
			return nullptr;
		}
#if WITH_EDITOR
		if (Cube->IsCompiling())
		{
			FStaticMeshCompilingManager::Get().FinishCompilation({ Cube });
		}
#endif
		AStaticMeshActor* Box = World.SpawnActor<AStaticMeshActor>(
			AStaticMeshActor::StaticClass(), Location, FRotator::ZeroRotator);
		if (!Box)
		{
			return nullptr;
		}
		UStaticMeshComponent* Comp = Box->GetStaticMeshComponent();
		Comp->SetStaticMesh(Cube);
		Comp->SetMobility(EComponentMobility::Static);
		Comp->SetCollisionObjectType(ECC_WorldStatic);
		Comp->SetCollisionResponseToAllChannels(ECR_Block);
		Comp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Comp->SetWorldScale3D(Scale);
		return Box;
	}

	inline UUERLPolicyAsset* LoadPhantomXPolicyAsset(FAutomationTestBase& Test)
	{
		const FString ArtifactPath = FPaths::ProjectContentDir() / TEXT("UERLHost/Policies/PhantomXContinuousSmooth.uerlpol");
		TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *ArtifactPath))
		{
			Test.AddError(FString::Printf(TEXT("PhantomX artifact not found: %s"), *ArtifactPath));
			return nullptr;
		}
		UUERLPolicyAsset* Asset = NewObject<UUERLPolicyAsset>(GetTransientPackage());
		FString Error;
		if (!Asset->SetImportedBytes(Bytes, Error))
		{
			Test.AddError(FString::Printf(TEXT("SetImportedBytes failed: %s"), *Error));
			return nullptr;
		}
		Asset->TargetMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/PhantomX/SK_PhantomX.SK_PhantomX"));
		if (!Asset->TargetMesh)
		{
			Test.AddError(TEXT("PhantomX SkeletalMesh unavailable"));
			return nullptr;
		}
		return Asset;
	}

	inline void TickWorld(UWorld* World, float DeltaSeconds)
	{
		World->Tick(ELevelTick::LEVELTICK_All, DeltaSeconds);
		++GFrameCounter;
	}
}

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLRobotPawnZeroCodeAndNavTest,
	"UERL.Integration.Policy.RobotMovement.ZeroCodeStandingNavInputAndAIController",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotPawnZeroCodeAndNavTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLRobotMovementTestsPrivate;
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	UUERLPolicyAsset* Asset = LoadPhantomXPolicyAsset(*this);
	if (!Asset)
	{
		return false;
	}

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World))
	{
		return false;
	}
	AStaticMeshActor* Ground = SpawnGroundBox(*World);
	if (!TestNotNull(TEXT("ground created"), Ground))
	{
		return false;
	}
	Ground->GetStaticMeshComponent()->SetCollisionResponseToChannel(ECC_Visibility, ECR_Ignore);

	// Spawn AUERLRobotPawn 18 cm above floor Z=-25 (at Z=-7.0).
	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
		AUERLRobotPawn::StaticClass(),
		FVector(0.0, 0.0, -7.0),
		FRotator::ZeroRotator,
		SpawnParams);
	if (!TestNotNull(TEXT("AUERLRobotPawn spawned"), Pawn)
		|| !TestNotNull(TEXT("RobotMesh is RootComponent"), Pawn->RobotMesh.Get())
		|| !TestNotNull(TEXT("RobotMovement created"), Pawn->RobotMovement.Get())
		|| !TestNotNull(TEXT("CameraAnchor created"), Pawn->CameraAnchor.Get()))
	{
		return false;
	}

	TestEqual(TEXT("APawn::GetMovementComponent returns UUERLRobotMovementComponent"),
		Pawn->GetMovementComponent(), static_cast<UPawnMovementComponent*>(Pawn->RobotMovement.Get()));
	TestEqual(TEXT("RobotMesh is Pawn RootComponent"),
		Pawn->GetRootComponent(), static_cast<USceneComponent*>(Pawn->RobotMesh.Get()));

	// Zero-code setup: assign TargetMesh & DefaultBehavior, leave bAutoActivate=true, ZERO command calls!
	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);
	Pawn->RobotMovement->DefaultBehavior = Asset;
	Pawn->RobotMovement->GroundTraceChannel = UEngineTypes::ConvertToTraceType(ECC_Camera);
	TestTrue(TEXT("EstimateNavPropsFromMesh computes positive agent bounds"),
		Pawn->RobotMovement->EstimateNavPropsFromMesh());
	float RadiusBefore = 0.0f;
	float HalfHeightBefore = 0.0f;
	Pawn->RobotMovement->GetSimpleCollisionCylinder(RadiusBefore, HalfHeightBefore);
	TestTrue(TEXT("nav cylinder positive"), RadiusBefore >= 10.0f && HalfHeightBefore >= 10.0f);

	// Activate (simulates BeginPlay auto-activation with zero command setup).
	Pawn->RobotMovement->Activate(false);
	TestTrue(TEXT("RobotMovement activates with zero commands on the configured ground trace channel"),
		Pawn->RobotMovement->IsActive());
	TestEqual(TEXT("Robot state is Active"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);
	TestEqual(TEXT("No error on startup"), Pawn->RobotMovement->GetLastError(), FString());
	TestEqual(TEXT("RobotMesh remains RootComponent (no DetachFromComponent)"),
		Pawn->GetRootComponent(), static_cast<USceneComponent*>(Pawn->RobotMesh.Get()));

	double MinBodyBoundsZ = TNumericLimits<double>::Max();
	for (const FBodyInstance* Body : Pawn->RobotMesh->Bodies)
	{
		if (Body && Body->IsValidBodyInstance())
		{
			MinBodyBoundsZ = FMath::Min(MinBodyBoundsZ, Body->GetBodyBounds().Min.Z);
		}
	}
	TestTrue(
		FString::Printf(TEXT("Upright RefSkeleton bodies clear floor Z=-25 at 18 cm clearance (MinBodyBoundsZ=%.2f)"), MinBodyBoundsZ),
		MinBodyBoundsZ > -25.0);

	// Attach C++ internal trace hook to capture closed-loop frames without public trace recorder.
	int32 TracedFrames = 0;
	TArray<float> LastTracedVelCmd;
	Pawn->RobotMovement->GetPolicyController().SetTraceStepCallback(
		[&TracedFrames, &LastTracedVelCmd](const FUERLPolicyStepTrace& Trace)
		{
			++TracedFrames;
			if (Trace.Commands)
			{
				if (const TArray<float>* Vel = Trace.Commands->Find(TEXT("velocity")))
				{
					LastTracedVelCmd = *Vel;
				}
			}
		});

	// Neutral standing: 20 frames (0.2s) with zero input -> stays upright & finite; feet & cylinder stay stable.
	for (int32 Frame = 0; Frame < 20; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestTrue(TEXT("closed-loop internal trace hook captured standing frames"), TracedFrames >= 5);
	TestTrue(TEXT("neutral standing velocity command is zero"),
		LastTracedVelCmd.Num() == 3
		&& FMath::IsNearlyZero(LastTracedVelCmd[0], 1e-4f)
		&& FMath::IsNearlyZero(LastTracedVelCmd[1], 1e-4f)
		&& FMath::IsNearlyZero(LastTracedVelCmd[2], 1e-4f));

	const FVector FeetLoc = Pawn->RobotMovement->GetActorFeetLocation();
	const FVector ActorLoc = Pawn->GetActorLocation();
	const FUERLRobotTelemetry StandingTelemetry = Pawn->RobotMovement->GetTelemetry();
	TestTrue(
		FString::Printf(
			TEXT("GetActorFeetLocation sits near floor Z=-25 (FeetLoc=%s ActorLoc=%s BodyClearanceCm=%.2f NavH=%.2f)"),
			*FeetLoc.ToString(), *ActorLoc.ToString(), StandingTelemetry.BodyClearanceCm, HalfHeightBefore * 2.0f),
		FMath::Abs(FeetLoc.Z - (-25.0)) < 15.0);
	TestTrue(TEXT("contact telemetry populates active foot contacts even when contact events are disabled"),
		StandingTelemetry.ActiveContactCount > 0);
	TestTrue(
		FString::Printf(TEXT("Standing robot stays upright (TiltAngleDegrees=%.2f)"), StandingTelemetry.TiltAngleDegrees),
		StandingTelemetry.TiltAngleDegrees < 20.0f);
	float RadiusAfter = 0.0f;
	float HalfHeightAfter = 0.0f;
	Pawn->RobotMovement->GetSimpleCollisionCylinder(RadiusAfter, HalfHeightAfter);
	TestEqual(TEXT("Nav cylinder radius stays constant across gait"), RadiusAfter, RadiusBefore);
	TestEqual(TEXT("Nav cylinder half-height stays constant across gait"), HalfHeightAfter, HalfHeightBefore);
	TestTrue(TEXT("CameraAnchor tracks near robot"),
		FVector::Dist(Pawn->CameraAnchor->GetComponentLocation(), Pawn->GetActorLocation() + Pawn->CameraAnchorOffset) < 50.0);
	TestTrue(TEXT("GetPawnViewLocation tracks CameraAnchor location"),
		Pawn->GetPawnViewLocation().Equals(Pawn->CameraAnchor->GetComponentLocation(), 1e-2));
	const FRotator AnchorRot = Pawn->CameraAnchor->GetComponentRotation();
	TestTrue(TEXT("CameraAnchor keeps zero pitch and roll"),
		FMath::IsNearlyZero(AnchorRot.Pitch, 1e-2f) && FMath::IsNearlyZero(AnchorRot.Roll, 1e-2f));

	// Standard APawn::AddMovementInput (+X) -> traced forward command becomes positive.
	Pawn->RobotMovement->CommandSmoothingRate = 0.0f;
	for (int32 Frame = 0; Frame < 6; ++Frame)
	{
		Pawn->AddMovementInput(FVector(1.0, 0.0, 0.0), 1.0f);
		TickWorld(World, 0.010f);
	}
	TestTrue(TEXT("AddMovementInput drives positive forward policy command"),
		LastTracedVelCmd.Num() == 3 && LastTracedVelCmd[0] > 0.2f);

	// AIController possession + RequestPathMove / RequestDirectMove bridge.
	AAIController* AI = World->SpawnActor<AAIController>(AAIController::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("AAIController spawned"), AI))
	{
		return false;
	}
	AI->Possess(Pawn);
	TestNotNull(TEXT("AIController has PathFollowingComponent"), AI->GetPathFollowingComponent());
	Pawn->RobotMovement->RequestPathMove(FVector(0.0, 1.0, 0.0));
	TickWorld(World, 0.010f);
	TestTrue(TEXT("RequestPathMove produces non-zero yaw rate toward +Y"),
		LastTracedVelCmd.Num() == 3 && LastTracedVelCmd[2] > 0.1f);

	Pawn->RobotMovement->RequestDirectMove(FVector(50.0, 0.0, 0.0), false);
	TickWorld(World, 0.010f);
	TestTrue(TEXT("RequestDirectMove drives forward command"),
		LastTracedVelCmd.Num() == 3 && LastTracedVelCmd[0] > 0.2f);

	Pawn->RobotMovement->StopActiveMovement();
	TickWorld(World, 0.010f);
	TestTrue(TEXT("StopActiveMovement clears command to zero"),
		LastTracedVelCmd.Num() == 3 && FMath::IsNearlyZero(LastTracedVelCmd[0], 1e-4f));

	// Verify Ragdoll / Recover / SwitchBehavior / ResetPose / WorldTimeDilation / Pause.
	Pawn->RobotMovement->EnterRagdoll(0.0f);
	TestEqual(TEXT("EnterRagdoll sets state to Ragdoll"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Ragdoll);
	Pawn->RobotMovement->RecoverFromRagdoll(0.0f);
	TestEqual(TEXT("RecoverFromRagdoll restores Active state"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);

	UUERLPolicyAsset* AssetB = LoadPhantomXPolicyAsset(*this);
	TestTrue(TEXT("SwitchBehavior crossfades cleanly"), Pawn->RobotMovement->SwitchBehavior(AssetB, 0.02f));
	for (int32 Frame = 0; Frame < 6; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestEqual(TEXT("SwitchBehavior promotes new active asset"), Pawn->RobotMovement->GetActiveBehavior(), AssetB);

	// Teleport away and verify ResetPose snaps Pawn's own Actor transform back onto the floor at current XY!
	Pawn->SetActorLocation(FVector(150.0, 80.0, 20.0), false, nullptr, ETeleportType::TeleportPhysics);
	TestTrue(TEXT("ResetPose succeeds on root-owned Pawn"), Pawn->RobotMovement->ResetPose());
	const FVector ResetLoc = Pawn->GetActorLocation();
	TestTrue(TEXT("ResetPose keeps current XY on Actor transform"),
		FMath::Abs(ResetLoc.X - 150.0) < 3.0 && FMath::Abs(ResetLoc.Y - 80.0) < 3.0);
	TestTrue(TEXT("ResetPose snaps Actor Z to ground + standing clearance (-7 cm)"),
		FMath::Abs(ResetLoc.Z - (-7.0)) < 3.0);

	AWorldSettings* WorldSettings = World->GetWorldSettings();
	WorldSettings->MinGlobalTimeDilation = 0.0f;
	const int32 FramesBeforeSlowMotion = TracedFrames;
	WorldSettings->SetTimeDilation(0.25f);
	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		TickWorld(World, 0.040f);
	}
	TestTrue(TEXT("Slow motion still completes control windows"), TracedFrames > FramesBeforeSlowMotion);
	const int32 FramesBeforePause = TracedFrames;
	WorldSettings->SetTimeDilation(0.0f);
	TestEqual(TEXT("Effective time dilation is zero"), WorldSettings->GetEffectiveTimeDilation(), 0.0f);
	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		TickWorld(World, 0.050f);
	}
	TestEqual(TEXT("Zero dilation completes no control windows"), TracedFrames, FramesBeforePause);
	WorldSettings->SetTimeDilation(1.0f);
	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestTrue(TEXT("Resuming time completes new control windows"), TracedFrames > FramesBeforePause);
	TestEqual(TEXT("Pawn stays Active with zero faults across dilation/pause"),
		Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);

	Pawn->RobotMovement->Deactivate();
	TestEqual(TEXT("Deactivate returns state to Idle"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Idle);

	// Verify early mesh mismatch activation fault updates state and LastError cleanly.
	Pawn->RobotMesh->SetSkeletalMesh(nullptr);
	AddExpectedError(TEXT("instead of policy TargetMesh"), EAutomationExpectedErrorFlags::Contains, 1);
	Pawn->RobotMovement->Activate(false);
	TestFalse(TEXT("mesh mismatch keeps RobotMovement inactive"), Pawn->RobotMovement->IsActive());
	TestEqual(TEXT("mesh mismatch sets Faulted state"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
	TestEqual(TEXT("mesh mismatch updates Telemetry.State"), Pawn->RobotMovement->GetTelemetry().State, EUERLRobotState::Faulted);
	TestTrue(TEXT("mesh mismatch populates LastError"),
		Pawn->RobotMovement->GetLastError().Contains(TEXT("instead of policy TargetMesh")));

	AddInfo(TEXT("[VERIFY] AUERLRobotPawn + UUERLRobotMovementComponent zero-code standing, contact telemetry, nav bounds, AddMovementInput, AIController, ragdoll, SwitchBehavior, ResetPose, and early fault verified"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLRobotMovementEventsAndFallTest,
	"UERL.Integration.Policy.RobotMovement.FallDetectionOverrunAndEvents",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotMovementEventsAndFallTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLRobotMovementTestsPrivate;
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	UUERLPolicyAsset* Asset = LoadPhantomXPolicyAsset(*this);
	if (!Asset)
	{
		return false;
	}

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World))
	{
		return false;
	}
	SpawnGroundBox(*World);

	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
		AUERLRobotPawn::StaticClass(), FVector(0.0, 0.0, -7.0), FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("AUERLRobotPawn spawned"), Pawn))
	{
		return false;
	}
	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);
	Pawn->RobotMovement->DefaultBehavior = Asset;
	Pawn->RobotMovement->bEnableFallDetection = true;
	Pawn->RobotMovement->FallTiltAngle = 5.0f;
	Pawn->RobotMovement->bRagdollOnFall = false;
	Pawn->RobotMovement->Activate(false);
	if (!TestTrue(TEXT("RobotMovement activates cleanly"), Pawn->RobotMovement->IsActive()))
	{
		return false;
	}

	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	Pawn->SetActorRotation(FRotator(30.0f, 0.0f, 0.0f), ETeleportType::TeleportPhysics);
	for (int32 Frame = 0; Frame < 6 && !Pawn->RobotMovement->GetTelemetry().bFallDetected; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestTrue(TEXT("fall detection flags bFallDetected when tilted"), Pawn->RobotMovement->GetTelemetry().bFallDetected);
	TestEqual(TEXT("fall detection without ragdoll enters Fallen state"),
		Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Fallen);

	// Enable bRagdollOnFall and reset pose upright before tilting again.
	Pawn->RobotMovement->bRagdollOnFall = true;
	TestTrue(TEXT("ResetPose clears previous fall state"), Pawn->RobotMovement->ResetPose());
	Pawn->SetActorRotation(FRotator::ZeroRotator, ETeleportType::TeleportPhysics);
	TestEqual(TEXT("ResetPose restores Active state"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);
	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	Pawn->SetActorRotation(FRotator(30.0f, 0.0f, 0.0f), ETeleportType::TeleportPhysics);
	for (int32 Frame = 0; Frame < 6 && !Pawn->RobotMovement->GetTelemetry().bFallDetected; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestTrue(TEXT("second tilt flags bFallDetected"), Pawn->RobotMovement->GetTelemetry().bFallDetected);
	TestTrue(TEXT("bRagdollOnFall zeroes ActuatorStrengthScale"),
		FMath::IsNearlyZero(Pawn->RobotMovement->ActuatorStrengthScale, 1e-4f));
	TestEqual(TEXT("bRagdollOnFall transitions to Ragdoll state"),
		Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Ragdoll);
	Pawn->RobotMovement->Deactivate();

	// Verify runtime host callbacks (OnFootContactChanged, OnOverrun, OnFallen) on a fresh Pawn.
	AUERLRobotPawn* HostPawn = World->SpawnActor<AUERLRobotPawn>(
		AUERLRobotPawn::StaticClass(), FVector(300.0, 0.0, -7.0), FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("callback host pawn spawned"), HostPawn))
	{
		return false;
	}
	HostPawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);

	FUERLPolicyRuntimeHost Host;
	FUERLPolicyRuntimeSettings HostSettings;
	HostSettings.bEnableFallDetection = true;
	HostSettings.FallTiltAngle = 5.0f;
	HostSettings.bEnableContactEvents = true;

	int32 ContactEvents = 0;
	int32 OverrunEvents = 0;
	int32 FallEvents = 0;
	FUERLPolicyRuntimeCallbacks HostCallbacks;
	HostCallbacks.OnFootContactChanged = [&ContactEvents](FName, bool, float) { ++ContactEvents; };
	HostCallbacks.OnOverrun = [&OverrunEvents](float, float, float) { ++OverrunEvents; };
	HostCallbacks.OnFallen = [&FallEvents](const FString&, float, float) { ++FallEvents; };

	FString StartError;
	if (!TestTrue(TEXT("runtime host starts for callback test"),
		Host.Start(*World, *HostPawn, *HostPawn->RobotMesh, *Asset, HostSettings, HostCallbacks, StartError)))
	{
		return false;
	}
	Host.Tick(*World, *HostPawn, 0.010f, true, HostSettings);
	for (int32 Frame = 0; Frame < 8; ++Frame)
	{
		TickWorld(World, 0.010f);
		Host.Tick(*World, *HostPawn, 0.010f, false, HostSettings);
	}
	TestTrue(TEXT("OnFootContactChanged fires while standing on ground"), ContactEvents > 0);

	TickWorld(World, 0.050f);
	Host.Tick(*World, *HostPawn, 0.050f, false, HostSettings);
	TestTrue(TEXT("OnOverrun fires when control step exceeds DtMax"), OverrunEvents > 0);

	HostPawn->SetActorRotation(FRotator(30.0f, 0.0f, 0.0f), ETeleportType::TeleportPhysics);
	for (int32 Frame = 0; Frame < 6 && FallEvents == 0; ++Frame)
	{
		TickWorld(World, 0.010f);
		Host.Tick(*World, *HostPawn, 0.010f, false, HostSettings);
	}
	TestEqual(TEXT("OnFallen callback fires once when tilted"), FallEvents, 1);
	Host.Stop();

	AddInfo(TEXT("[VERIFY] Fall detection, bRagdollOnFall, OnFootContactChanged, OnOverrun, and OnFallen verified"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLRobotMovementAsyncAndStrictGateTest,
	"UERL.Integration.Policy.RobotMovement.AsyncPhysicsAndStrictGate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotMovementAsyncAndStrictGateTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLRobotMovementTestsPrivate;
	UUERLPolicyAsset* Asset = LoadPhantomXPolicyAsset(*this);
	if (!Asset)
	{
		return false;
	}

	UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
	const bool OldAsync = Settings->bTickPhysicsAsync;
	const float OldAsyncDt = Settings->AsyncFixedTimeStepSize;
	const bool OldSubstepping = Settings->bSubstepping;
	ON_SCOPE_EXIT
	{
		Settings->bTickPhysicsAsync = OldAsync;
		Settings->AsyncFixedTimeStepSize = OldAsyncDt;
		Settings->bSubstepping = OldSubstepping;
	};
	Settings->bTickPhysicsAsync = true;
	Settings->AsyncFixedTimeStepSize = 1.0f / 30.0f;
	Settings->bSubstepping = false;

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	SpawnGroundBox(*World);

	AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(AUERLRobotPawn::StaticClass(), FVector(0.0, 0.0, -7.0), FRotator::ZeroRotator);
	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);
	Pawn->RobotMovement->DefaultBehavior = Asset;

	// Non-strict mode starts and ticks cleanly under default UE 5.8 Async 1/30s physics.
	Pawn->RobotMovement->bStrictPhysicsTimingCheck = false;
	Pawn->RobotMovement->Activate(false);
	TestTrue(TEXT("non-strict Async 1/30s activates cleanly"), Pawn->RobotMovement->IsActive());
	for (int32 Frame = 0; Frame < 6; ++Frame)
	{
		TickWorld(World, 0.016f);
	}
	TestEqual(TEXT("non-strict Async 1/30s stays Active"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);
	Pawn->RobotMovement->Deactivate();

	// Strict mode rejects 1/30s InstabilityRisk cleanly with Faulted state.
	Pawn->RobotMovement->bStrictPhysicsTimingCheck = true;
	AddExpectedError(TEXT("deployment physics gate failed"), EAutomationExpectedErrorFlags::Contains, 1);
	Pawn->RobotMovement->Activate(false);
	TestFalse(TEXT("strict Async 1/30s rejects activation"), Pawn->RobotMovement->IsActive());
	TestEqual(TEXT("strict failure sets Faulted state"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
	TestTrue(TEXT("strict failure names InstabilityRisk"),
		Pawn->RobotMovement->GetLastError().Contains(TEXT("InstabilityRisk")));

	AddInfo(TEXT("[VERIFY] UUERLRobotMovementComponent Option A non-strict Async 1/30s vs strict InstabilityRisk gate verified"));
	return true;
}

#if WITH_GAMEPLAY_DEBUGGER
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGameplayDebuggerCategoryTest,
	"UERL.Unit.Policy.GameplayDebugger.CategoryCollectsRobotState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGameplayDebuggerCategoryTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLRobotMovementTestsPrivate;
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	TestTrue(TEXT("GameplayDebugger module is loaded"), IGameplayDebugger::IsAvailable());

	UUERLPolicyAsset* Asset = LoadPhantomXPolicyAsset(*this);
	if (!Asset)
	{
		return false;
	}

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	SpawnGroundBox(*World);

	AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
		AUERLRobotPawn::StaticClass(), FVector(0.0, 0.0, -7.0), FRotator::ZeroRotator);
	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);
	Pawn->RobotMovement->DefaultBehavior = Asset;
	Pawn->RobotMovement->Activate(false);
	TickWorld(World, 0.010f);

	TSharedRef<FGameplayDebuggerCategory> Category = FGameplayDebuggerCategory_UERL::MakeInstance();
	Category->CollectData(nullptr, Pawn);
	const TArray<FString> Lines = Category->GetReplicatedLinesCopy();
	const TArray<FGameplayDebuggerShape> Shapes = Category->GetReplicatedShapesCopy();
	const FString Joined = FString::Join(Lines, TEXT("\n"));

	TestTrue(TEXT("GameplayDebugger collects multiple telemetry lines"), Lines.Num() >= 6);
	TestTrue(TEXT("GameplayDebugger reports UERLRobotMovementComponent"),
		Joined.Contains(TEXT("UERLRobotMovementComponent")));
	TestTrue(TEXT("GameplayDebugger reports target vs actual locomotion line"),
		Joined.Contains(TEXT("Target:")) && Joined.Contains(TEXT("Actual:")));
	TestTrue(TEXT("GameplayDebugger reports Active state"), Joined.Contains(TEXT("Active")));
	TestTrue(TEXT("GameplayDebugger reports policy TaskId"), Joined.Contains(TEXT("phantomx.pursuit")));
	TestTrue(TEXT("GameplayDebugger emits feet world marker shape"), Shapes.Num() >= 1);

	Pawn->RobotMovement->Deactivate();
	AddInfo(TEXT("[VERIFY] Runtime GameplayDebugger category 'UERL' collects robot telemetry and world markers"));
	return true;
}
#endif

#endif
