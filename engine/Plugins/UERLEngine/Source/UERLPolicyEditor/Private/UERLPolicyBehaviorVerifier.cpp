#include "UERLPolicyBehaviorVerifier.h"

#include "Animation/SkeletalMeshActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Misc/Crc.h"
#include "Misc/SecureHash.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PreviewScene.h"
#include "StaticMeshCompiler.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyController.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLRobotMovementComponent.h"
#include "UERLRobotPawn.h"

DEFINE_LOG_CATEGORY_STATIC(LogUERLPolicyBehaviorVerifier, Log, All);

namespace
{
	constexpr float MaxTiltPassDegrees = 60.0f;

	template <typename T>
	void HashValue(FSHA1& Sha, const T& Value)
	{
		Sha.Update(reinterpret_cast<const uint8*>(&Value), sizeof(T));
	}

	void HashFName(FSHA1& Sha, const FName Name)
	{
		const FString Text = Name.ToString();
		Sha.Update(reinterpret_cast<const uint8*>(*Text), Text.Len() * sizeof(TCHAR));
	}

	FGuid ComputePhysicsAssetGuid(const UPhysicsAsset* PhysicsAsset)
	{
		if (!PhysicsAsset)
		{
			return FGuid();
		}
		FSHA1 Sha;
		const int32 BodyCount = PhysicsAsset->SkeletalBodySetups.Num();
		HashValue(Sha, BodyCount);
		for (const USkeletalBodySetup* Body : PhysicsAsset->SkeletalBodySetups)
		{
			if (!Body)
			{
				continue;
			}
			HashFName(Sha, Body->BoneName);
			HashValue(Sha, Body->DefaultInstance.MassScale);
			const uint8 bOverrideMass = Body->DefaultInstance.bOverrideMass ? 1 : 0;
			HashValue(Sha, bOverrideMass);
			HashValue(Sha, Body->DefaultInstance.GetMassOverride());
			HashValue(Sha, Body->CalculateMass());
			HashValue(Sha, Body->AggGeom.SphereElems.Num());
			HashValue(Sha, Body->AggGeom.BoxElems.Num());
			HashValue(Sha, Body->AggGeom.SphylElems.Num());
			HashValue(Sha, Body->AggGeom.ConvexElems.Num());
			HashValue(Sha, Body->AggGeom.TaperedCapsuleElems.Num());
			for (const FKSphylElem& Elem : Body->AggGeom.SphylElems)
			{
				HashValue(Sha, Elem.Radius);
				HashValue(Sha, Elem.Length);
			}
			for (const FKBoxElem& Elem : Body->AggGeom.BoxElems)
			{
				HashValue(Sha, Elem.X);
				HashValue(Sha, Elem.Y);
				HashValue(Sha, Elem.Z);
			}
			for (const FKSphereElem& Elem : Body->AggGeom.SphereElems)
			{
				HashValue(Sha, Elem.Radius);
			}
		}

		const int32 ConstraintCount = PhysicsAsset->ConstraintSetup.Num();
		HashValue(Sha, ConstraintCount);
		for (const UPhysicsConstraintTemplate* Constraint : PhysicsAsset->ConstraintSetup)
		{
			if (!Constraint)
			{
				continue;
			}
			const FConstraintInstance& CI = Constraint->DefaultInstance;
			HashFName(Sha, CI.JointName);
			const FConstraintProfileProperties& Props = CI.ProfileInstance;
			HashValue(Sha, Props.ConeLimit.Swing1Motion);
			HashValue(Sha, Props.ConeLimit.Swing2Motion);
			HashValue(Sha, Props.ConeLimit.Swing1LimitDegrees);
			HashValue(Sha, Props.ConeLimit.Swing2LimitDegrees);
			HashValue(Sha, Props.TwistLimit.TwistMotion);
			HashValue(Sha, Props.TwistLimit.TwistLimitDegrees);
			HashValue(Sha, Props.AngularDrive.SlerpDrive.Stiffness);
			HashValue(Sha, Props.AngularDrive.SlerpDrive.Damping);
			HashValue(Sha, Props.AngularDrive.SwingDrive.Stiffness);
			HashValue(Sha, Props.AngularDrive.SwingDrive.Damping);
			HashValue(Sha, Props.AngularDrive.TwistDrive.Stiffness);
			HashValue(Sha, Props.AngularDrive.TwistDrive.Damping);
		}

		Sha.Final();
		uint8 Digest[FSHA1::DigestSize];
		Sha.GetHash(Digest);
		uint32 A = 0, B = 0, C = 0, D = 0;
		FMemory::Memcpy(&A, Digest + 0, sizeof(uint32));
		FMemory::Memcpy(&B, Digest + 4, sizeof(uint32));
		FMemory::Memcpy(&C, Digest + 8, sizeof(uint32));
		FMemory::Memcpy(&D, Digest + 12, sizeof(uint32));
		return FGuid(A, B, C, D);
	}

	FString BuildPhysicsSettingsFingerprintKey()
	{
		const UPhysicsSettings* Settings = UPhysicsSettings::Get();
		if (!Settings)
		{
			return TEXT("missing");
		}
		return FString::Printf(
			TEXT("async=%d;async_dt=%.6f;substep=%d;substep_async=%d;sub_dt=%.6f;sub_n=%d;min_dt=%.6f;max_dt=%.6f"),
			Settings->bTickPhysicsAsync ? 1 : 0,
			Settings->AsyncFixedTimeStepSize,
			Settings->bSubstepping ? 1 : 0,
			Settings->bSubsteppingAsync ? 1 : 0,
			Settings->MaxSubstepDeltaTime,
			Settings->MaxSubsteps,
			Settings->MinPhysicsDeltaTime,
			Settings->MaxPhysicsDeltaTime);
	}

	FString DescribeActivePhysicsMode(EUERLPhysicsCompatibilityTier Tier)
	{
		const UPhysicsSettings* Settings = UPhysicsSettings::Get();
		if (!Settings)
		{
			return TEXT("Unavailable");
		}
		FString Mode;
		if (Settings->bTickPhysicsAsync)
		{
			Mode = FString::Printf(TEXT("Async %.2f ms"), Settings->AsyncFixedTimeStepSize * 1000.0f);
		}
		else if (Settings->bSubstepping)
		{
			Mode = FString::Printf(
				TEXT("SyncSubstep %.2f ms x %d"),
				Settings->MaxSubstepDeltaTime * 1000.0f,
				Settings->MaxSubsteps);
		}
		else
		{
			Mode = FString::Printf(TEXT("SyncFrame %.2f ms"), Settings->MaxPhysicsDeltaTime * 1000.0f);
		}
		return FString::Printf(TEXT("%s (%s)"), *Mode, FUERLPhysicsGateReport::TierToString(Tier));
	}

	AStaticMeshActor* SpawnVerificationGround(UWorld& World)
	{
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!Cube)
		{
			return nullptr;
		}
		if (Cube->IsCompiling())
		{
			FStaticMeshCompilingManager::Get().FinishCompilation({ Cube });
		}
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		// BasicShapes/Cube has half-height 50 cm: Z = -25 cm with Z scale 0.5 places the floor top cleanly at Z = 0.0 cm.
		AStaticMeshActor* Ground = World.SpawnActor<AStaticMeshActor>(
			AStaticMeshActor::StaticClass(),
			FVector(0.0, 0.0, -25.0),
			FRotator::ZeroRotator,
			Params);
		if (!Ground)
		{
			return nullptr;
		}
		UStaticMeshComponent* Comp = Ground->GetStaticMeshComponent();
		Comp->SetStaticMesh(Cube);
		Comp->SetMobility(EComponentMobility::Static);
		Comp->SetCollisionObjectType(ECC_WorldStatic);
		Comp->SetCollisionResponseToAllChannels(ECR_Block);
		Comp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Comp->SetWorldScale3D(FVector(40.0, 40.0, 0.5));
		return Ground;
	}

	double ComputeSafeSpawnHeightAboveFloor(const UUERLPolicyAsset& Asset)
	{
		if (!Asset.Overview.bFloatingBase || !Asset.TargetMesh)
		{
			return 100.0;
		}
		const FBoxSphereBounds Bounds = Asset.TargetMesh->GetBounds();
		const double LowestLocalZ = Bounds.Origin.Z - Bounds.BoxExtent.Z;
		const double LowestPointBelowOrigin = FMath::Max(0.0, -LowestLocalZ);
		// Give slight margin below reference origin so initial drop and ground_clearance match training scale.
		return FMath::Max(12.0, LowestPointBelowOrigin + 2.0);
	}
}

bool FUERLBehaviorVerificationFingerprint::operator==(const FUERLBehaviorVerificationFingerprint& Other) const
{
	return AssetPath == Other.AssetPath
		&& ArtifactBytesCrc == Other.ArtifactBytesCrc
		&& TargetMeshPath == Other.TargetMeshPath
		&& PhysicsAssetPath == Other.PhysicsAssetPath
		&& PhysicsAssetStateGuid == Other.PhysicsAssetStateGuid
		&& PhysicsSettingsKey == Other.PhysicsSettingsKey;
}

const TCHAR* FUERLBehaviorVerificationReport::StatusToString(EUERLBehaviorVerificationStatus InStatus)
{
	switch (InStatus)
	{
	case EUERLBehaviorVerificationStatus::NotVerified: return TEXT("Not Verified");
	case EUERLBehaviorVerificationStatus::Passed: return TEXT("Verified (Pass)");
	case EUERLBehaviorVerificationStatus::Warning: return TEXT("Verified (Warning)");
	case EUERLBehaviorVerificationStatus::Failed: return TEXT("Verification Failed");
	case EUERLBehaviorVerificationStatus::Stale: return TEXT("Stale");
	default: return TEXT("Unknown");
	}
}

FString FUERLBehaviorVerificationReport::FormatMultilineSummary(
	const FUERLBehaviorVerificationReport* PreviousReport) const
{
	TArray<FString> Lines;
	Lines.Add(FString::Printf(
		TEXT("%s | Steps: %d | Mean Inference: %.2f ms | Physics: %s"),
		*Headline,
		TotalControlSteps,
		MeanInferenceMs,
		*PhysicsModeSummary));

	if (!FaultError.IsEmpty())
	{
		Lines.Add(FString::Printf(TEXT("Fault: %s"), *FaultError));
	}

	for (const FUERLBehaviorPhaseResult& Phase : Phases)
	{
		const FUERLBehaviorPhaseResult* PrevPhase = nullptr;
		if (PreviousReport)
		{
			PrevPhase = PreviousReport->Phases.FindByPredicate([&Phase](const FUERLBehaviorPhaseResult& Candidate)
			{
				return Candidate.PhaseName == Phase.PhaseName;
			});
		}
		FString DeltaText;
		if (PrevPhase)
		{
			if (Phase.PhaseName == TEXT("Forward"))
			{
				DeltaText = FString::Printf(
					TEXT(" (delta vs prev: %+.1f cm, tilt %+.1f deg)"),
					Phase.ForwardDisplacementCm - PrevPhase->ForwardDisplacementCm,
					Phase.MaxTiltDeg - PrevPhase->MaxTiltDeg);
			}
			else if (Phase.PhaseName == TEXT("Turn"))
			{
				DeltaText = FString::Printf(
					TEXT(" (delta vs prev: %+.1f deg yaw, tilt %+.1f deg)"),
					Phase.CumulativeYawDeltaDeg - PrevPhase->CumulativeYawDeltaDeg,
					Phase.MaxTiltDeg - PrevPhase->MaxTiltDeg);
			}
			else
			{
				DeltaText = FString::Printf(
					TEXT(" (delta vs prev: tilt %+.1f deg)"),
					Phase.MaxTiltDeg - PrevPhase->MaxTiltDeg);
			}
		}

		Lines.Add(FString::Printf(
			TEXT("  [%s] %s%s"),
			Phase.bPassed ? TEXT("PASS") : TEXT("FAIL"),
			*Phase.Summary,
			*DeltaText));
	}

	return FString::Join(Lines, TEXT("\n"));
}

FUERLBehaviorVerificationSession::~FUERLBehaviorVerificationSession()
{
	Shutdown();
}

bool FUERLBehaviorVerificationSession::Start(
	UUERLPolicyAsset& InAsset,
	UWorld* ExternalWorld,
	bool bStrictPhysics,
	int32 SinglePhaseIndex,
	FString& OutError)
{
	Shutdown();
	OutError.Reset();

	if (!InAsset.ValidateForDeployment(OutError))
	{
		return false;
	}

	Asset = &InAsset;
	bStrictPhysicsCheck = bStrictPhysics;
	SelectedSinglePhaseIndex = SinglePhaseIndex;
	CapturedFingerprint = UERLPolicyBehaviorVerifier::ComputeFingerprint(InAsset);
	Phases = UERLPolicyBehaviorVerifier::BuildStandardPhases(InAsset);
	bPlanarLocomotion = InAsset.HasPlanarLocomotion();

	if (ExternalWorld)
	{
		TargetWorld = ExternalWorld;
		bOwnsWorld = false;
	}
	else
	{
		OwnedPreviewScene = MakeUnique<FPreviewScene>(
			FPreviewScene::ConstructionValues()
				.SetCreateDefaultLighting(false)
				.SetCreatePhysicsScene(true)
				.ShouldSimulatePhysics(true));
		TargetWorld = OwnedPreviewScene->GetWorld();
		bOwnsWorld = true;
	}

	if (!TargetWorld.IsValid())
	{
		OutError = TEXT("Verification preview world is unavailable.");
		Shutdown();
		return false;
	}

	FString PhysicsDetail;
	PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*TargetWorld, InAsset, PhysicsDetail);
	PhysicsModeSummary = DescribeActivePhysicsMode(PhysicsTier);

	return Restart(SinglePhaseIndex, OutError);
}

bool FUERLBehaviorVerificationSession::Restart(int32 SinglePhaseIndex, FString& OutError)
{
	OutError.Reset();
	if (!Asset.IsValid() || !TargetWorld.IsValid())
	{
		OutError = TEXT("Verification session has no valid asset or world.");
		return false;
	}

	DestroyScenarioActors();
	SelectedSinglePhaseIndex = SinglePhaseIndex;
	CompletedResults.Reset();
	TotalControlSteps = 0;
	TotalInferenceMs = 0.0;
	InferenceSamples = 0;
	PhaseStepCounter = 0;
	PhaseContactStepCounter = 0;
	PeakMovePhaseSpeedCmPerSec = 0.0f;
	FaultError.Reset();
	bFinished = false;
	CurrentPhaseIndex = INDEX_NONE;
	PhaseElapsedSeconds = 0.0f;

	CapturedFingerprint = UERLPolicyBehaviorVerifier::ComputeFingerprint(*Asset);
	Phases = UERLPolicyBehaviorVerifier::BuildStandardPhases(*Asset);
	FString PhysicsDetail;
	PhysicsTier = UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(*TargetWorld, *Asset, PhysicsDetail);
	PhysicsModeSummary = DescribeActivePhysicsMode(PhysicsTier);

	if (!SpawnScenarioActors(OutError))
	{
		FaultError = OutError;
		bInitialized = false;
		bFinished = true;
		return false;
	}

	const int32 StartPhase = (SelectedSinglePhaseIndex != INDEX_NONE && Phases.IsValidIndex(SelectedSinglePhaseIndex))
		? SelectedSinglePhaseIndex
		: 0;
	bInitialized = true;
	BeginPhase(StartPhase);
	return true;
}

void FUERLBehaviorVerificationSession::Shutdown()
{
	DestroyScenarioActors();
	if (bOwnsWorld)
	{
		OwnedPreviewScene.Reset();
	}
	TargetWorld.Reset();
	Asset.Reset();
	bInitialized = false;
	bFinished = false;
	CurrentPhaseIndex = INDEX_NONE;
	Phases.Reset();
	CompletedResults.Reset();
}

bool FUERLBehaviorVerificationSession::SpawnScenarioActors(FString& OutError)
{
	UWorld* World = TargetWorld.Get();
	UUERLPolicyAsset* PolicyAsset = Asset.Get();
	if (!World || !PolicyAsset || !PolicyAsset->TargetMesh)
	{
		OutError = TEXT("Verification requires a valid UWorld, policy asset, and TargetMesh.");
		return false;
	}

	AStaticMeshActor* Ground = SpawnVerificationGround(*World);
	if (!Ground)
	{
		OutError = TEXT("Failed to spawn verification ground surface.");
		return false;
	}
	GroundActor = Ground;

	const double SpawnZ = ComputeSafeSpawnHeightAboveFloor(*PolicyAsset);
	UE_LOG(
		LogUERLPolicyBehaviorVerifier,
		Verbose,
		TEXT("Spawning policy '%s' at Z=%.2f cm"),
		*PolicyAsset->GetName(),
		SpawnZ);
	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	if (bPlanarLocomotion)
	{
		AUERLRobotPawn* Pawn = World->SpawnActor<AUERLRobotPawn>(
			AUERLRobotPawn::StaticClass(),
			FVector(0.0, 0.0, SpawnZ),
			FRotator::ZeroRotator,
			SpawnParams);
		if (!Pawn || !Pawn->RobotMesh || !Pawn->RobotMovement)
		{
			OutError = TEXT("Failed to spawn AUERLRobotPawn for behavior verification.");
			return false;
		}
		RobotPawn = Pawn;
		Pawn->RobotMesh->SetSkeletalMesh(PolicyAsset->TargetMesh);
		Pawn->RobotMovement->DefaultBehavior = PolicyAsset;
		Pawn->RobotMovement->InputMode = EUERLRobotInputMode::Manual;
		Pawn->RobotMovement->RotationMode = EUERLRobotRotationMode::Manual;
		Pawn->RobotMovement->CommandSmoothingRate = 0.0f;
		Pawn->RobotMovement->bStrictPhysicsTimingCheck = bStrictPhysicsCheck;
		Pawn->RobotMovement->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
		Pawn->RobotMovement->Activate(false);
		if (!Pawn->RobotMovement->IsActive() || Pawn->RobotMovement->GetRobotState() == EUERLRobotState::Faulted)
		{
			OutError = Pawn->RobotMovement->GetLastError();
			if (OutError.IsEmpty())
			{
				OutError = TEXT("RobotMovement failed to activate during behavior verification.");
			}
			return false;
		}

#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
		Pawn->RobotMovement->GetPolicyController().SetTraceStepCallback(
			[this](const FUERLPolicyStepTrace& Trace)
			{
				++TotalControlSteps;
				++PhaseStepCounter;
				TotalInferenceMs += Trace.InferenceTimeMs;
				++InferenceSamples;
			});
#endif
		return true;
	}

	ASkeletalMeshActor* SkelActor = World->SpawnActor<ASkeletalMeshActor>(
		ASkeletalMeshActor::StaticClass(),
		FVector(0.0, 0.0, SpawnZ),
		FRotator::ZeroRotator,
		SpawnParams);
	if (!SkelActor || !SkelActor->GetSkeletalMeshComponent())
	{
		OutError = TEXT("Failed to spawn ASkeletalMeshActor for physical control verification.");
		return false;
	}
	MechanismActor = SkelActor;
	USkeletalMeshComponent* MeshComp = SkelActor->GetSkeletalMeshComponent();
	MeshComp->SetSkeletalMesh(PolicyAsset->TargetMesh);
	MeshComp->SetSimulatePhysics(true);

	UUERLPhysicalControlComponent* Control = NewObject<UUERLPhysicalControlComponent>(SkelActor);
	Control->SetAutoActivate(false);
	Control->PolicyAsset = PolicyAsset;
	Control->TargetMesh = MeshComp;
	Control->bStrictPhysicsTimingCheck = bStrictPhysicsCheck;
	Control->RegisterComponent();
	Control->Activate(false);
	PhysicalControl = Control;

	if (!Control->IsActive() || Control->GetRobotState() == EUERLRobotState::Faulted)
	{
		OutError = Control->GetLastError();
		if (OutError.IsEmpty())
		{
			OutError = TEXT("PhysicalControlComponent failed to activate during behavior verification.");
		}
		return false;
	}

#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	Control->GetPolicyController().SetTraceStepCallback(
		[this](const FUERLPolicyStepTrace& Trace)
		{
			++TotalControlSteps;
			++PhaseStepCounter;
			TotalInferenceMs += Trace.InferenceTimeMs;
			++InferenceSamples;
		});
#endif
	return true;
}

void FUERLBehaviorVerificationSession::DestroyScenarioActors()
{
	if (RobotPawn.IsValid())
	{
		if (RobotPawn->RobotMovement)
		{
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
			RobotPawn->RobotMovement->GetPolicyController().SetTraceStepCallback({});
#endif
			RobotPawn->RobotMovement->Deactivate();
		}
		RobotPawn->Destroy();
	}
	if (PhysicalControl.IsValid())
	{
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
		PhysicalControl->GetPolicyController().SetTraceStepCallback({});
#endif
		PhysicalControl->Deactivate();
	}
	if (MechanismActor.IsValid())
	{
		MechanismActor->Destroy();
	}
	if (GroundActor.IsValid())
	{
		GroundActor->Destroy();
	}
	RobotPawn.Reset();
	PhysicalControl.Reset();
	MechanismActor.Reset();
	GroundActor.Reset();
}

void FUERLBehaviorVerificationSession::BeginPhase(int32 PhaseIndex)
{
	if (!Phases.IsValidIndex(PhaseIndex))
	{
		bFinished = true;
		return;
	}
	CurrentPhaseIndex = PhaseIndex;
	PhaseElapsedSeconds = 0.0f;
	PhaseStepCounter = 0;
	PhaseContactStepCounter = 0;
	ActiveAccum = FPhaseAccumulator();

	if (const AUERLRobotPawn* Pawn = RobotPawn.Get())
	{
		ActiveAccum.StartLocation = Pawn->GetActorLocation();
		const float YawRad = FMath::DegreesToRadians(Pawn->GetActorRotation().Yaw);
		ActiveAccum.StartForwardDir = FVector(FMath::Cos(YawRad), FMath::Sin(YawRad), 0.0).GetSafeNormal();
		ActiveAccum.PrevYawDeg = Pawn->GetActorRotation().Yaw;
		ActiveAccum.bHasStartPose = true;

		const FUERLBehaviorPhaseSpec& Spec = Phases[CurrentPhaseIndex];
		Pawn->RobotMovement->SetManualVelocityCommand(
			Spec.TargetForwardCmPerSec,
			Spec.TargetStrafeCmPerSec,
			Spec.TargetYawRateDegPerSec);
	}
}

void FUERLBehaviorVerificationSession::RecordTelemetrySample(float StepSeconds)
{
	ActiveAccum.ElapsedSeconds += StepSeconds;
	const FUERLRobotTelemetry Telemetry = GetLiveTelemetry();
	if (Telemetry.State == EUERLRobotState::Faulted && FaultError.IsEmpty())
	{
		FaultError = GetLiveLastError();
	}
	if (Telemetry.ActiveContactCount > 0)
	{
		++PhaseContactStepCounter;
	}
	ActiveAccum.MaxTiltDeg = FMath::Max(ActiveAccum.MaxTiltDeg, Telemetry.TiltAngleDegrees);
	if (TotalControlSteps > 0)
	{
		if (!ActiveAccum.bHasClearanceSample)
		{
			ActiveAccum.MinBodyClearanceCm = Telemetry.BodyClearanceCm;
			ActiveAccum.bHasClearanceSample = true;
		}
		else
		{
			ActiveAccum.MinBodyClearanceCm = FMath::Min(ActiveAccum.MinBodyClearanceCm, Telemetry.BodyClearanceCm);
		}
	}

	if (const AUERLRobotPawn* Pawn = RobotPawn.Get())
	{
		const float CurrentYaw = Pawn->GetActorRotation().Yaw;
		if (!ActiveAccum.bHasStartPose)
		{
			ActiveAccum.StartLocation = Pawn->GetActorLocation();
			const float YawRad = FMath::DegreesToRadians(CurrentYaw);
			ActiveAccum.StartForwardDir = FVector(FMath::Cos(YawRad), FMath::Sin(YawRad), 0.0).GetSafeNormal();
			ActiveAccum.PrevYawDeg = CurrentYaw;
			ActiveAccum.bHasStartPose = true;
		}
		else
		{
			ActiveAccum.CumulativeYawDeltaDeg += FMath::FindDeltaAngleDegrees(ActiveAccum.PrevYawDeg, CurrentYaw);
			ActiveAccum.PrevYawDeg = CurrentYaw;
		}

		const FVector Vel = Pawn->RobotMovement ? Pawn->RobotMovement->Velocity : FVector::ZeroVector;
		const float HorizSpeed = static_cast<float>(FVector2D(Vel.X, Vel.Y).Size());
		ActiveAccum.SpeedSum += HorizSpeed;
		++ActiveAccum.SpeedSamples;
		ActiveAccum.PeakHorizontalSpeedCmPerSec = FMath::Max(ActiveAccum.PeakHorizontalSpeedCmPerSec, HorizSpeed);
		ActiveAccum.FinalHorizontalSpeedCmPerSec = HorizSpeed;
		PeakMovePhaseSpeedCmPerSec = FMath::Max(PeakMovePhaseSpeedCmPerSec, HorizSpeed);
	}
}

void FUERLBehaviorVerificationSession::FinalizeCurrentPhase()
{
	if (!Phases.IsValidIndex(CurrentPhaseIndex))
	{
		return;
	}
	const FUERLBehaviorPhaseSpec& Spec = Phases[CurrentPhaseIndex];
	FUERLBehaviorPhaseResult Result;
	Result.PhaseName = Spec.Name;
	Result.DurationSeconds = static_cast<float>(ActiveAccum.ElapsedSeconds);
	Result.ControlSteps = PhaseStepCounter;
	Result.TargetForwardCmPerSec = Spec.TargetForwardCmPerSec;
	Result.TargetYawRateDegPerSec = Spec.TargetYawRateDegPerSec;
	Result.PeakHorizontalSpeedCmPerSec = ActiveAccum.PeakHorizontalSpeedCmPerSec;
	Result.FinalHorizontalSpeedCmPerSec = ActiveAccum.FinalHorizontalSpeedCmPerSec;
	Result.CumulativeYawDeltaDeg = ActiveAccum.CumulativeYawDeltaDeg;
	Result.MaxTiltDeg = ActiveAccum.MaxTiltDeg;
	Result.MinBodyClearanceCm = ActiveAccum.MinBodyClearanceCm;

	const int32 SampleCount = FMath::Max(1, ActiveAccum.SpeedSamples);
	Result.ContactStepRatio = static_cast<float>(PhaseContactStepCounter) / static_cast<float>(SampleCount);

	if (const AUERLRobotPawn* Pawn = RobotPawn.Get())
	{
		const FVector DeltaLoc = Pawn->GetActorLocation() - ActiveAccum.StartLocation;
		Result.ForwardDisplacementCm = static_cast<float>(
			FVector::DotProduct(FVector(DeltaLoc.X, DeltaLoc.Y, 0.0), ActiveAccum.StartForwardDir));
		Result.MeanForwardSpeedCmPerSec = Result.DurationSeconds > 1e-4f
			? (Result.ForwardDisplacementCm / Result.DurationSeconds)
			: 0.0f;
	}

	const bool bNoFault = FaultError.IsEmpty() && GetLiveTelemetry().State != EUERLRobotState::Faulted;
	const bool bStepsOk = Result.ControlSteps >= 5;

	if (!bPlanarLocomotion)
	{
		Result.bPassed = bNoFault && bStepsOk;
		Result.Summary = FString::Printf(
			TEXT("%s (%.1fs): %d steps, state=%s"),
			*Spec.Name.ToString(),
			Result.DurationSeconds,
			Result.ControlSteps,
			bNoFault ? TEXT("Active") : TEXT("Faulted"));
	}
	else if (Spec.Name == TEXT("Stand"))
	{
		const bool bTiltOk = Result.MaxTiltDeg < MaxTiltPassDegrees;
		Result.bPassed = bNoFault && bStepsOk && bTiltOk;
		Result.Summary = FString::Printf(
			TEXT("Stand (%.1fs): MaxTilt %.1f deg | MinClearance %.1f cm | Contacts %.0f%%"),
			Result.DurationSeconds,
			Result.MaxTiltDeg,
			Result.MinBodyClearanceCm,
			Result.ContactStepRatio * 100.0f);
	}
	else if (Spec.Name == TEXT("Forward"))
	{
		const float MinExpectedDisp = Spec.TargetForwardCmPerSec > 1.0f
			? FMath::Max(5.0f, 0.15f * Spec.TargetForwardCmPerSec * Spec.DurationSeconds)
			: -1000.0f;
		const bool bDispOk = Spec.TargetForwardCmPerSec <= 1.0f || Result.ForwardDisplacementCm >= MinExpectedDisp;
		const bool bTiltOk = Result.MaxTiltDeg < MaxTiltPassDegrees;
		Result.bPassed = bNoFault && bStepsOk && bTiltOk && bDispOk;
		Result.Summary = FString::Printf(
			TEXT("Forward (%.1fs @ %.0f cm/s): Disp %.1f cm (mean %.1f cm/s) | MaxTilt %.1f deg"),
			Result.DurationSeconds,
			Spec.TargetForwardCmPerSec,
			Result.ForwardDisplacementCm,
			Result.MeanForwardSpeedCmPerSec,
			Result.MaxTiltDeg);
	}
	else if (Spec.Name == TEXT("Turn"))
	{
		const float MinExpectedYaw = Spec.TargetYawRateDegPerSec > 1.0f
			? FMath::Max(8.0f, 0.15f * Spec.TargetYawRateDegPerSec * Spec.DurationSeconds)
			: 0.0f;
		const bool bYawOk = Spec.TargetYawRateDegPerSec <= 1.0f || Result.CumulativeYawDeltaDeg >= MinExpectedYaw;
		const bool bTiltOk = Result.MaxTiltDeg < MaxTiltPassDegrees;
		Result.bPassed = bNoFault && bStepsOk && bTiltOk && bYawOk;
		if (Spec.TargetForwardCmPerSec > 1.0f)
		{
			Result.Summary = FString::Printf(
				TEXT("Turn (%.1fs @ %.0f cm/s, %.0f deg/s): Yaw %.1f deg | MaxTilt %.1f deg"),
				Result.DurationSeconds,
				Spec.TargetForwardCmPerSec,
				Spec.TargetYawRateDegPerSec,
				Result.CumulativeYawDeltaDeg,
				Result.MaxTiltDeg);
		}
		else
		{
			Result.Summary = FString::Printf(
				TEXT("Turn (%.1fs @ %.0f deg/s): Yaw %.1f deg | MaxTilt %.1f deg"),
				Result.DurationSeconds,
				Spec.TargetYawRateDegPerSec,
				Result.CumulativeYawDeltaDeg,
				Result.MaxTiltDeg);
		}
	}
	else // Stop
	{
		const float StopThreshold = FMath::Max(15.0f, 0.5f * PeakMovePhaseSpeedCmPerSec);
		const bool bStoppedOk = Result.FinalHorizontalSpeedCmPerSec <= StopThreshold;
		const bool bTiltOk = Result.MaxTiltDeg < MaxTiltPassDegrees;
		Result.bPassed = bNoFault && bStepsOk && bTiltOk && bStoppedOk;
		Result.Summary = FString::Printf(
			TEXT("Stop (%.1fs): FinalSpeed %.1f cm/s (limit <= %.1f) | MaxTilt %.1f deg"),
			Result.DurationSeconds,
			Result.FinalHorizontalSpeedCmPerSec,
			StopThreshold,
			Result.MaxTiltDeg);
	}

	if (!Result.bPassed)
	{
		UE_LOG(
			LogUERLPolicyBehaviorVerifier,
			Warning,
			TEXT("Verification phase '%s' failed: %s"),
			*Spec.Name.ToString(),
			*Result.Summary);
	}
	CompletedResults.Add(MoveTemp(Result));
}

void FUERLBehaviorVerificationSession::Step(float DeltaSeconds)
{
	if (!bInitialized || bFinished || !TargetWorld.IsValid())
	{
		return;
	}
	const float StepDt = FMath::Clamp(DeltaSeconds, 0.001f, 0.033f);
	if (const AUERLRobotPawn* Pawn = RobotPawn.Get())
	{
		if (Phases.IsValidIndex(CurrentPhaseIndex) && Pawn->RobotMovement)
		{
			const FUERLBehaviorPhaseSpec& Spec = Phases[CurrentPhaseIndex];
			Pawn->RobotMovement->SetManualVelocityCommand(
				Spec.TargetForwardCmPerSec,
				Spec.TargetStrafeCmPerSec,
				Spec.TargetYawRateDegPerSec);
		}
	}

	TargetWorld->Tick(ELevelTick::LEVELTICK_All, StepDt);
	if (bOwnsWorld)
	{
		++GFrameCounter;
	}

	PhaseElapsedSeconds += StepDt;
	RecordTelemetrySample(StepDt);

	if (!FaultError.IsEmpty())
	{
		FinalizeCurrentPhase();
		bFinished = true;
		return;
	}

	if (Phases.IsValidIndex(CurrentPhaseIndex)
		&& PhaseElapsedSeconds >= Phases[CurrentPhaseIndex].DurationSeconds - 1e-4f)
	{
		FinalizeCurrentPhase();
		if (SelectedSinglePhaseIndex != INDEX_NONE || CurrentPhaseIndex + 1 >= Phases.Num())
		{
			bFinished = true;
		}
		else
		{
			BeginPhase(CurrentPhaseIndex + 1);
		}
	}
}

FName FUERLBehaviorVerificationSession::GetCurrentPhaseName() const
{
	return Phases.IsValidIndex(CurrentPhaseIndex) ? Phases[CurrentPhaseIndex].Name : NAME_None;
}

float FUERLBehaviorVerificationSession::GetCurrentPhaseDuration() const
{
	return Phases.IsValidIndex(CurrentPhaseIndex) ? Phases[CurrentPhaseIndex].DurationSeconds : 0.0f;
}

FUERLBehaviorPhaseSpec FUERLBehaviorVerificationSession::GetCurrentPhaseSpec() const
{
	return Phases.IsValidIndex(CurrentPhaseIndex) ? Phases[CurrentPhaseIndex] : FUERLBehaviorPhaseSpec();
}

FUERLRobotTelemetry FUERLBehaviorVerificationSession::GetLiveTelemetry() const
{
	if (const AUERLRobotPawn* Pawn = RobotPawn.Get())
	{
		if (Pawn->RobotMovement)
		{
			return Pawn->RobotMovement->GetTelemetry();
		}
	}
	if (const UUERLPhysicalControlComponent* Control = PhysicalControl.Get())
	{
		return Control->GetTelemetry();
	}
	return FUERLRobotTelemetry();
}

FString FUERLBehaviorVerificationSession::GetLiveLastError() const
{
	if (const AUERLRobotPawn* Pawn = RobotPawn.Get())
	{
		if (Pawn->RobotMovement)
		{
			return Pawn->RobotMovement->GetLastError();
		}
	}
	if (const UUERLPhysicalControlComponent* Control = PhysicalControl.Get())
	{
		return Control->GetLastError();
	}
	return FString();
}

AUERLRobotPawn* FUERLBehaviorVerificationSession::GetRobotPawn() const
{
	return RobotPawn.Get();
}

AActor* FUERLBehaviorVerificationSession::GetPreviewActor() const
{
	if (AUERLRobotPawn* Pawn = RobotPawn.Get())
	{
		return Pawn;
	}
	return MechanismActor.Get();
}

FUERLBehaviorVerificationReport FUERLBehaviorVerificationSession::BuildReport() const
{
	FUERLBehaviorVerificationReport Report;
	Report.Fingerprint = CapturedFingerprint;
	Report.PhysicsTier = PhysicsTier;
	Report.PhysicsModeSummary = PhysicsModeSummary;
	Report.TotalControlSteps = TotalControlSteps;
	Report.MeanInferenceMs = InferenceSamples > 0
		? static_cast<float>(TotalInferenceMs / static_cast<double>(InferenceSamples))
		: 0.0f;
	Report.FaultError = FaultError;
	Report.Phases = CompletedResults;

	if (!FaultError.IsEmpty() || Report.Phases.IsEmpty())
	{
		Report.Status = EUERLBehaviorVerificationStatus::Failed;
		Report.Headline = FaultError.IsEmpty()
			? TEXT("Verification did not complete any phases.")
			: FString::Printf(TEXT("Verification faulted: %s"), *FaultError);
		return Report;
	}

	int32 PassedCount = 0;
	for (const FUERLBehaviorPhaseResult& Phase : Report.Phases)
	{
		if (Phase.bPassed)
		{
			++PassedCount;
		}
	}

	if (PassedCount == Report.Phases.Num())
	{
		Report.Status = EUERLBehaviorVerificationStatus::Passed;
		Report.Headline = FString::Printf(
			TEXT("Passed %d/%d verification phase(s)"),
			PassedCount,
			Report.Phases.Num());
	}
	else
	{
		Report.Status = EUERLBehaviorVerificationStatus::Failed;
		Report.Headline = FString::Printf(
			TEXT("Failed (%d/%d verification phase(s) passed)"),
			PassedCount,
			Report.Phases.Num());
	}
	return Report;
}

double UERLPolicyBehaviorVerifier::ComputeRecommendedSpawnHeightCm(const UUERLPolicyAsset& Asset)
{
	return ComputeSafeSpawnHeightAboveFloor(Asset);
}

FUERLBehaviorVerificationFingerprint UERLPolicyBehaviorVerifier::ComputeFingerprint(const UUERLPolicyAsset& Asset)
{
	FUERLBehaviorVerificationFingerprint FP;
	FP.AssetPath = Asset.GetPathName();
	FP.ArtifactBytesCrc = Asset.ArtifactBytes.IsEmpty()
		? 0u
		: FCrc::MemCrc32(Asset.ArtifactBytes.GetData(), Asset.ArtifactBytes.Num());
	FP.TargetMeshPath = Asset.TargetMesh ? Asset.TargetMesh->GetPathName() : FString();
	const UPhysicsAsset* PhysicsAsset = Asset.TargetMesh ? Asset.TargetMesh->GetPhysicsAsset() : nullptr;
	FP.PhysicsAssetPath = PhysicsAsset ? PhysicsAsset->GetPathName() : FString();
	FP.PhysicsAssetStateGuid = ComputePhysicsAssetGuid(PhysicsAsset);
	FP.PhysicsSettingsKey = BuildPhysicsSettingsFingerprintKey();
	return FP;
}

TArray<FUERLBehaviorPhaseSpec> UERLPolicyBehaviorVerifier::BuildStandardPhases(const UUERLPolicyAsset& Asset)
{
	TArray<FUERLBehaviorPhaseSpec> Specs;
	if (!Asset.HasPlanarLocomotion())
	{
		Specs.Add({ TEXT("HoldDefaults"), 1.5f, 0.0f, 0.0f, 0.0f });
		return Specs;
	}

	const float MaxFwd = Asset.DefaultMaxForwardSpeed > 0.0f
		? Asset.DefaultMaxForwardSpeed
		: Asset.Overview.RecommendedMaxForwardSpeedCmPerSec;
	const float MaxTurn = Asset.DefaultMaxTurnRate > 0.0f
		? Asset.DefaultMaxTurnRate
		: Asset.Overview.RecommendedMaxTurnRateDegPerSec;

	Specs.Add({ TEXT("Stand"), 1.0f, 0.0f, 0.0f, 0.0f });
	Specs.Add({ TEXT("Forward"), 1.5f, 0.6f * MaxFwd, 0.0f, 0.0f });
	Specs.Add({ TEXT("Turn"), 1.5f, 0.5f * MaxFwd, 0.0f, 0.6f * MaxTurn });
	Specs.Add({ TEXT("Stop"), 1.0f, 0.0f, 0.0f, 0.0f });
	return Specs;
}

bool UERLPolicyBehaviorVerifier::RunSynchronous(
	UUERLPolicyAsset& Asset,
	FUERLBehaviorVerificationReport& OutReport,
	bool bStrictPhysics)
{
	FUERLBehaviorVerificationSession Session;
	FString StartError;
	if (!Session.Start(Asset, nullptr, bStrictPhysics, INDEX_NONE, StartError))
	{
		OutReport = FUERLBehaviorVerificationReport();
		OutReport.Status = EUERLBehaviorVerificationStatus::Failed;
		OutReport.Fingerprint = ComputeFingerprint(Asset);
		OutReport.FaultError = StartError;
		OutReport.Headline = FString::Printf(TEXT("Startup failed: %s"), *StartError);
		return false;
	}

	const float DtMinSec = Asset.Overview.ControlWindowMinMs > 0.0f
		? Asset.Overview.ControlWindowMinMs / 1000.0f
		: 0.010f;
	const float DtMaxSec = Asset.Overview.ControlWindowMaxMs > 0.0f
		? Asset.Overview.ControlWindowMaxMs / 1000.0f
		: 0.025f;
	const float VerifyStepSec = FMath::Clamp(0.5f * (DtMinSec + DtMaxSec), 0.005f, 0.033f);

	constexpr int32 MaxSafetySteps = 2000;
	for (int32 StepIdx = 0; StepIdx < MaxSafetySteps && !Session.IsFinished(); ++StepIdx)
	{
		Session.Step(VerifyStepSec);
	}
	OutReport = Session.BuildReport();
	Session.Shutdown();
	return OutReport.Status == EUERLBehaviorVerificationStatus::Passed;
}
