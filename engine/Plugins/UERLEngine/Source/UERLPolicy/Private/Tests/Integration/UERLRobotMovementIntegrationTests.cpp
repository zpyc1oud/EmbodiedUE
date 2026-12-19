#include "Misc/AutomationTest.h"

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
#include "Modules/ModuleManager.h"
#include "NNEModelData.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PreviewScene.h"
#include "UERLInputProvider.h"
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

#include "AIController.h"
#include "Navigation/PathFollowingComponent.h"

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

	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);
	Pawn->RobotMovement->DefaultBehavior = Asset;
	Pawn->RobotMovement->GroundTraceChannel = UEngineTypes::ConvertToTraceType(ECC_Camera);
	TestTrue(TEXT("EstimateNavPropsFromMesh computes positive agent bounds"),
		Pawn->RobotMovement->EstimateNavPropsFromMesh());
	float RadiusBefore = 0.0f;
	float HalfHeightBefore = 0.0f;
	Pawn->RobotMovement->GetSimpleCollisionCylinder(RadiusBefore, HalfHeightBefore);
	TestTrue(TEXT("nav cylinder positive"), RadiusBefore >= 10.0f && HalfHeightBefore >= 10.0f);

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

	Pawn->RobotMovement->CommandSmoothingRate = 0.0f;
	for (int32 Frame = 0; Frame < 6; ++Frame)
	{
		Pawn->AddMovementInput(FVector(1.0, 0.0, 0.0), 1.0f);
		TickWorld(World, 0.010f);
	}
	TestTrue(TEXT("AddMovementInput drives positive forward policy command"),
		LastTracedVelCmd.Num() == 3 && LastTracedVelCmd[0] > 0.2f);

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

	Pawn->RobotMovement->EnterRagdoll(0.0f);
	TestEqual(TEXT("EnterRagdoll sets state to Ragdoll"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Ragdoll);
	Pawn->RobotMovement->RecoverFromRagdoll(0.0f);
	TestEqual(TEXT("RecoverFromRagdoll restores Active state"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);

	UUERLPolicyAsset* AssetB = LoadPhantomXPolicyAsset(*this);
	TestTrue(TEXT("SwitchBehavior swaps cleanly"), Pawn->RobotMovement->SwitchBehavior(AssetB));
	for (int32 Frame = 0; Frame < 6; ++Frame)
	{
		TickWorld(World, 0.010f);
	}
	TestEqual(TEXT("SwitchBehavior promotes new active asset"), Pawn->RobotMovement->GetActiveBehavior(), AssetB);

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
	FUERLRobotMovementSwitchInContactTest,
	"UERL.Integration.Policy.RobotMovement.SwitchDuringContact",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotMovementSwitchInContactTest::RunTest(const FString& Parameters)
{
	using namespace UERLRobotMovementTestsPrivate;
	FSyncPhysicsGuard PhysicsGuard;
	UUERLPolicyAsset* Asset = LoadPhantomXPolicyAsset(*this);
	UUERLPolicyAsset* Next = LoadPhantomXPolicyAsset(*this);
	if (!Asset || !Next)
	{
		return false;
	}

	FPreviewScene Scene(FPreviewScene::ConstructionValues()
		.SetCreateDefaultLighting(false).SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld* World = Scene.GetWorld();
	if (!World || !SpawnGroundBox(*World))
	{
		return false;
	}
	AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
		AUERLRobotPawn::StaticClass(), FVector(0.0, 0.0, -7.0), FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("spawned robot"), Pawn))
	{
		return false;
	}
	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);

	FUERLPolicyRuntimeHost Host;
	FUERLPolicyRuntimeSettings Settings;
	Settings.bEnableContactEvents = true;
	FUERLPolicyRuntimeCallbacks Callbacks;
	constexpr float TickSeconds = 0.010f;
	int32 Events = 0;
	float FirstNewObservationSeconds = 0.0f;
	FString Error;
	Callbacks.OnPreControlStep = [&](float ObservationSeconds)
	{
		if (Events > 0 && FirstNewObservationSeconds == 0.0f)
		{
			FirstNewObservationSeconds = ObservationSeconds;
		}
	};
	Callbacks.OnFootContactChanged = [&](FName Bone, bool, float)
	{
		if (++Events == 1)
		{
			FUERLPolicyRuntimeSettings NextSettings = Settings;
			NextSettings.MonitoredBones = { Bone };
			TestTrue(TEXT("switch during contact succeeds"),
				Host.SwitchBehavior(*World, *Pawn, *Next, NextSettings, Error));
		}
	};
	if (!TestTrue(TEXT("started contact host"),
		Host.Start(*World, *Pawn, *Pawn->RobotMesh, *Asset, Settings, Callbacks, Error)))
	{
		return false;
	}
	Host.Tick(*World, *Pawn, TickSeconds, true, Settings);
	for (int32 Frame = 0; Frame < 12 && !Events; ++Frame)
	{
		TickWorld(World, TickSeconds);
		Host.Tick(*World, *Pawn, TickSeconds, false, Settings);
	}
	TestEqual(TEXT("old contact dispatch stops when behavior switches"), Events, 1);
	TestEqual(TEXT("new asset active"), Host.GetActiveAsset(), Next);
	for (int32 Frame = 0; Frame < 5; ++Frame)
	{
		TickWorld(World, TickSeconds);
		Host.Tick(*World, *Pawn, TickSeconds, false, Settings);
	}
	TestTrue(TEXT("new behavior still receives contacts"), Events > 1);
	TestTrue(TEXT("first new observation excludes the old step"),
		FMath::IsNearlyEqual(FirstNewObservationSeconds, TickSeconds, 1.e-4f));
	Host.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLRobotMovementSwitchInOverrunTest,
	"UERL.Integration.Policy.RobotMovement.SwitchDuringOverrun",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotMovementSwitchInOverrunTest::RunTest(const FString& Parameters)
{
	using namespace UERLRobotMovementTestsPrivate;
	FSyncPhysicsGuard PhysicsGuard;
	UUERLPolicyAsset* Asset = LoadPhantomXPolicyAsset(*this);
	UUERLPolicyAsset* Next = LoadPhantomXPolicyAsset(*this);
	if (!Asset || !Next)
	{
		return false;
	}

	FPreviewScene Scene(FPreviewScene::ConstructionValues()
		.SetCreateDefaultLighting(false).SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld* World = Scene.GetWorld();
	if (!World || !SpawnGroundBox(*World))
	{
		return false;
	}
	AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
		AUERLRobotPawn::StaticClass(), FVector(0.0, 0.0, -7.0), FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("spawned robot"), Pawn))
	{
		return false;
	}
	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);

	FUERLPolicyRuntimeHost Host;
	FUERLPolicyRuntimeSettings Settings;
	FUERLPolicyRuntimeCallbacks Callbacks;
	constexpr float TickSeconds = 0.010f;
	constexpr float OverrunSeconds = 0.050f;
	int32 Overruns = 0;
	TArray<double> CompletedObservations;
	FString Error;
	Callbacks.OnOverrun = [&](float, float, float)
	{
		++Overruns;
		UUERLPolicyAsset& Replacement = Host.GetActiveAsset() == Asset ? *Next : *Asset;
		TestTrue(TEXT("overrun handler switches to a compatible policy"),
			Host.SwitchBehavior(*World, *Pawn, Replacement, Settings, Error));
	};
	if (!TestTrue(TEXT("started overrun host"),
		Host.Start(*World, *Pawn, *Pawn->RobotMesh, *Asset, Settings, Callbacks, Error)))
	{
		return false;
	}
	Host.GetController().SetTraceStepCallback([&](const FUERLPolicyStepTrace& Trace)
	{
		if (!Trace.bBootstrap)
		{
			CompletedObservations.Add(Trace.ObservationDtSeconds);
		}
	});
	Host.Tick(*World, *Pawn, TickSeconds, true, Settings);

	TickWorld(World, TickSeconds);
	Host.Tick(*World, *Pawn, TickSeconds, false, Settings);
	TestEqual(TEXT("control completes before the overrun"), CompletedObservations.Num(), 1);
	CompletedObservations.Reset();

	TickWorld(World, OverrunSeconds);
	Host.Tick(*World, *Pawn, OverrunSeconds, false, Settings);
	TestEqual(TEXT("one overrun switches behavior"), Overruns, 1);
	TestEqual(TEXT("replacement active after overrun"), Host.GetActiveAsset(), Next);
	TestTrue(TEXT("neither behavior consumes the interrupted observation"), CompletedObservations.IsEmpty());

	for (int32 Frame = 0; Frame < 3; ++Frame)
	{
		TickWorld(World, TickSeconds);
		Host.Tick(*World, *Pawn, TickSeconds, false, Settings);
	}
	TestEqual(TEXT("overrun is not repeated on normal ticks"), Overruns, 1);
	TestEqual(TEXT("replacement completes all three normal steps"), CompletedObservations.Num(), 3);
	for (double Seconds : CompletedObservations)
	{
		TestTrue(TEXT("replacement observes only the new solver window"),
			FMath::IsNearlyEqual(Seconds, static_cast<double>(TickSeconds), 1.e-4));
	}
	TestEqual(TEXT("replacement remains active"), Host.GetActiveAsset(), Next);
	Host.Stop();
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
	const float OldMaxPhysicsDt = Settings->MaxPhysicsDeltaTime;
	ON_SCOPE_EXIT
	{
		Settings->bTickPhysicsAsync = OldAsync;
		Settings->AsyncFixedTimeStepSize = OldAsyncDt;
		Settings->bSubstepping = OldSubstepping;
		Settings->MaxPhysicsDeltaTime = OldMaxPhysicsDt;
	};
	Settings->bTickPhysicsAsync = true;
	Settings->AsyncFixedTimeStepSize = 0.005f;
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

	Pawn->RobotMovement->bStrictPhysicsTimingCheck = false;
	AddExpectedError(TEXT("deployment physics gate failed"), EAutomationExpectedErrorFlags::Contains, 1);
	Pawn->RobotMovement->Activate(false);
	TestFalse(TEXT("non-strict Async physics rejects activation"), Pawn->RobotMovement->IsActive());
	TestEqual(TEXT("non-strict Async sets Faulted state"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
	TestTrue(TEXT("non-strict Async failure names Unsupported and bTickPhysicsAsync"),
		Pawn->RobotMovement->GetLastError().Contains(TEXT("Unsupported"))
			&& Pawn->RobotMovement->GetLastError().Contains(TEXT("bTickPhysicsAsync")));
	Pawn->RobotMovement->Deactivate();

	Settings->bTickPhysicsAsync = false;
	Settings->bSubstepping = false;
	Settings->MaxPhysicsDeltaTime = 1.0f / 30.0f;

	Pawn->RobotMovement->bStrictPhysicsTimingCheck = false;
	Pawn->RobotMovement->Activate(false);
	TestTrue(TEXT("non-strict Sync 1/30s activates cleanly"), Pawn->RobotMovement->IsActive());
	for (int32 Frame = 0; Frame < 6; ++Frame)
	{
		TickWorld(World, 0.016f);
	}
	TestEqual(TEXT("non-strict Sync 1/30s stays Active"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);
	Pawn->RobotMovement->Deactivate();

	Pawn->RobotMovement->bStrictPhysicsTimingCheck = true;
	AddExpectedError(TEXT("deployment physics gate failed"), EAutomationExpectedErrorFlags::Contains, 1);
	Pawn->RobotMovement->Activate(false);
	TestFalse(TEXT("strict Sync 1/30s rejects activation"), Pawn->RobotMovement->IsActive());
	TestEqual(TEXT("strict failure sets Faulted state"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
	TestTrue(TEXT("strict failure names InstabilityRisk"),
		Pawn->RobotMovement->GetLastError().Contains(TEXT("InstabilityRisk")));

	AddInfo(TEXT("[VERIFY] UUERLRobotMovementComponent rejects Async physics as Unsupported and preserves strict Sync InstabilityRisk gate"));
	return true;
}

#if WITH_GAMEPLAY_DEBUGGER
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGameplayDebuggerCategoryTest,
	"UERL.Integration.Policy.GameplayDebugger.CategoryCollectsRobotState",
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLRobotMovementSwitchBehaviorFaultPropagationTest,
	"UERL.Integration.Policy.RobotMovement.SwitchBehaviorRejectionVsRollbackShutdownFault",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotMovementSwitchBehaviorFaultPropagationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLRobotMovementTestsPrivate;
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	const FString InputArtifactPath = FPaths::ConvertRelativePathToFull(
		FPaths::Combine(FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("inputs"), TEXT("controller_inputs.uerlpol")));
	const FString NoCmdArtifactPath = FPaths::ConvertRelativePathToFull(
		FPaths::Combine(FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("controller"), TEXT("cartpole_no_commands.uerlpol")));
	TArray<uint8> InputBytes;
	TArray<uint8> NoCmdBytes;
	if (!TestTrue(TEXT("Loaded controller_inputs.uerlpol"), FFileHelper::LoadFileToArray(InputBytes, *InputArtifactPath))
		|| !TestTrue(TEXT("Loaded cartpole_no_commands.uerlpol"), FFileHelper::LoadFileToArray(NoCmdBytes, *NoCmdArtifactPath)))
	{
		return false;
	}
	USkeletalMesh* CartPoleMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole"));
	if (!TestNotNull(TEXT("CartPole mesh loaded"), CartPoleMesh)) { return false; }

	UUERLPolicyAsset* ActiveAsset = NewObject<UUERLPolicyAsset>(GetTransientPackage());
	UUERLPolicyAsset* BadOnnxAsset = NewObject<UUERLPolicyAsset>(GetTransientPackage());
	FString AssetErr;
	if (!TestTrue(TEXT("Import ActiveAsset"), ActiveAsset->SetImportedBytes(InputBytes, AssetErr))
		|| !TestTrue(TEXT("Import BadOnnxAsset"), BadOnnxAsset->SetImportedBytes(NoCmdBytes, AssetErr)))
	{
		AddError(AssetErr);
		return false;
	}
	ActiveAsset->TargetMesh = CartPoleMesh;
	BadOnnxAsset->TargetMesh = CartPoleMesh;
	BadOnnxAsset->CookedModelData = NewObject<UNNEModelData>(GetTransientPackage());

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World)) { return false; }
	SpawnGroundBox(*World, FVector(0.0, 0.0, -50.0), FVector(20.0, 20.0, 0.5));

	AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
		AUERLRobotPawn::StaticClass(), FVector(0.0, 0.0, 0.0), FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("AUERLRobotPawn spawned"), Pawn)) { return false; }
	Pawn->RobotMesh->SetSkeletalMesh(CartPoleMesh);
	Pawn->RobotMovement->InputMode = EUERLRobotInputMode::Manual;
	Pawn->RobotMovement->DefaultBehavior = ActiveAsset;
	Pawn->RobotMovement->Activate(false);
	if (!TestTrue(TEXT("RobotMovement activates with input-backed policy"), Pawn->RobotMovement->IsActive()))
	{
		return false;
	}
	TickWorld(World, 0.010f);
	TickWorld(World, 0.010f);

	AddExpectedError(TEXT("Cannot create"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("rollback also failed; controller shut down"), EAutomationExpectedErrorFlags::Contains, 0);
	TestFalse(TEXT("Pawn SwitchBehavior rejects bad candidate"),
		Pawn->RobotMovement->SwitchBehavior(BadOnnxAsset));
	TestEqual(TEXT("Normal Pawn SwitchBehavior rejection keeps state Active"),
		Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);
	TestEqual(TEXT("Normal Pawn SwitchBehavior rejection keeps ActiveBehavior"),
		Pawn->RobotMovement->GetActiveBehavior(), ActiveAsset);
	TestTrue(TEXT("Normal Pawn SwitchBehavior rejection keeps component active"),
		Pawn->RobotMovement->IsActive());
	TickWorld(World, 0.010f);
	TickWorld(World, 0.010f);
	TestEqual(TEXT("Old policy continues ticking cleanly on Pawn after normal rejection"),
		Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);

	FString ResolveErr;
	TSharedPtr<IUERLInputFactory> SavedFactory = FUERLInputRegistry::Get().Resolve(TEXT("uerl.ray_ground"), 1, ResolveErr);
	if (!TestTrue(TEXT("Resolved uerl.ray_ground v1"), SavedFactory.IsValid()))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		if (SavedFactory.IsValid())
		{
			FString RestoreErr;
			FUERLInputRegistry::Get().RegisterFactory(SavedFactory.ToSharedRef(), RestoreErr);
		}
	};
	FUERLInputRegistry::Get().UnregisterFactory(TEXT("uerl.ray_ground"), 1);

	TestFalse(TEXT("Pawn SwitchBehavior fails when rollback also fails"),
		Pawn->RobotMovement->SwitchBehavior(BadOnnxAsset));
	TestEqual(TEXT("Rollback-shutdown failure moves Pawn RobotMovement to Faulted"),
		Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
	TestFalse(TEXT("Rollback-shutdown failure deactivates Pawn RobotMovement"),
		Pawn->RobotMovement->IsActive());
	TestFalse(TEXT("Rollback-shutdown failure populates Pawn LastError"),
		Pawn->RobotMovement->GetLastError().IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLRobotMovementSwitchAfterForcedReinitTest,
	"UERL.Integration.Policy.RobotMovement.SwitchBehaviorAfterForcedReinitFaultsImmediately",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLRobotMovementSwitchAfterForcedReinitTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLRobotMovementTestsPrivate;
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	FSyncPhysicsGuard PhysicsGuard(0.005f, 10);

	UUERLPolicyAsset* ValidAssetA = LoadPhantomXPolicyAsset(*this);
	UUERLPolicyAsset* ValidAssetB = LoadPhantomXPolicyAsset(*this);
	if (!ValidAssetA || !ValidAssetB)
	{
		return false;
	}
	UUERLPolicyAsset* BadOnnxAsset = DuplicateObject(ValidAssetB, GetTransientPackage());
	BadOnnxAsset->CookedModelData = NewObject<UNNEModelData>(GetTransientPackage());

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World)) { return false; }
	SpawnGroundBox(*World, FVector(0.0, 0.0, -50.0), FVector(20.0, 20.0, 0.5));

	AddExpectedError(TEXT("Cannot create"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("Fault:"), EAutomationExpectedErrorFlags::Contains, 0);

	{
		FActorSpawnParameters SpawnParams;
		SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
			AUERLRobotPawn::StaticClass(),
			FVector::ZeroVector,
			FRotator::ZeroRotator,
			SpawnParams);
		if (!TestNotNull(TEXT("AUERLRobotPawn spawned"), Pawn)) { return false; }
		Pawn->RobotMesh->SetSkeletalMesh(ValidAssetA->TargetMesh);
		Pawn->RobotMovement->InputMode = EUERLRobotInputMode::Manual;
		Pawn->RobotMovement->DefaultBehavior = ValidAssetA;
		Pawn->RobotMovement->Activate(false);
		if (!TestTrue(TEXT("RobotMovement activates"), Pawn->RobotMovement->IsActive())) { return false; }
		TickWorld(World, 0.010f);
		TickWorld(World, 0.010f);

		TestFalse(TEXT("Normal bad candidate keeps Pawn Active"),
			Pawn->RobotMovement->SwitchBehavior(BadOnnxAsset));
		TestEqual(TEXT("Normal bad candidate keeps EUERLRobotState::Active"),
			Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Active);

		Pawn->RobotMesh->SetPhysicsAsset(Pawn->RobotMesh->GetPhysicsAsset(), true);
		TestFalse(TEXT("Pawn SwitchBehavior with valid candidate after forced reinit returns false"),
			Pawn->RobotMovement->SwitchBehavior(ValidAssetB));
		TestEqual(TEXT("Forced reinit switch moves Pawn RobotMovement immediately to Faulted"),
			Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
		TestFalse(TEXT("Forced reinit switch deactivates Pawn RobotMovement"),
			Pawn->RobotMovement->IsActive());
		TestFalse(TEXT("Forced reinit switch populates Pawn LastError"),
			Pawn->RobotMovement->GetLastError().IsEmpty());
		TickWorld(World, 0.010f);
		TestEqual(TEXT("Subsequent tick keeps Pawn Faulted"),
			Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
	}
	return true;
}

#endif
