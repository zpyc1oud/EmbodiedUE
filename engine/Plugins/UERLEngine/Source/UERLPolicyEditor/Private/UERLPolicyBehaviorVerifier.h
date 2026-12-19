#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLPolicyPhysicsGate.h"
#include "UERLRobotTypes.h"

class AActor;
class AStaticMeshActor;
class AUERLRobotPawn;
class FPreviewScene;
class UUERLPhysicalControlComponent;
class UUERLPolicyAsset;
class UWorld;

enum class EUERLBehaviorVerificationStatus : uint8
{
	NotVerified,
	Passed,
	Warning,
	Failed,
	Stale,
};

struct FUERLBehaviorPhaseSpec
{
	FName Name;
	float DurationSeconds = 1.0f;
	float TargetForwardCmPerSec = 0.0f;
	float TargetStrafeCmPerSec = 0.0f;
	float TargetYawRateDegPerSec = 0.0f;
};

struct FUERLBehaviorPhaseResult
{
	FName PhaseName;
	bool bPassed = false;
	FString Summary;
	float DurationSeconds = 0.0f;
	int32 ControlSteps = 0;
	float TargetForwardCmPerSec = 0.0f;
	float TargetYawRateDegPerSec = 0.0f;
	float ForwardDisplacementCm = 0.0f;
	float MeanForwardSpeedCmPerSec = 0.0f;
	float PeakHorizontalSpeedCmPerSec = 0.0f;
	float FinalHorizontalSpeedCmPerSec = 0.0f;
	float CumulativeYawDeltaDeg = 0.0f;
	float MaxTiltDeg = 0.0f;
	float MinBodyClearanceCm = 0.0f;
	float ContactStepRatio = 0.0f;
};

struct FUERLBehaviorVerificationFingerprint
{
	FString AssetPath;
	uint32 ArtifactBytesCrc = 0;
	FString TargetMeshPath;
	FString PhysicsAssetPath;
	FGuid PhysicsAssetStateGuid;
	FString PhysicsSettingsKey;

	bool operator==(const FUERLBehaviorVerificationFingerprint& Other) const;
	bool operator!=(const FUERLBehaviorVerificationFingerprint& Other) const
	{
		return !(*this == Other);
	}
};

struct FUERLBehaviorVerificationReport
{
	EUERLBehaviorVerificationStatus Status = EUERLBehaviorVerificationStatus::NotVerified;
	FUERLBehaviorVerificationFingerprint Fingerprint;
	EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
	FString PhysicsModeSummary;
	int32 TotalControlSteps = 0;
	float MeanInferenceMs = 0.0f;
	FString Headline;
	FString FaultError;
	TArray<FUERLBehaviorPhaseResult> Phases;

	FString FormatMultilineSummary(const FUERLBehaviorVerificationReport* PreviousReport = nullptr) const;
	static const TCHAR* StatusToString(EUERLBehaviorVerificationStatus InStatus);
};

class FUERLBehaviorVerificationSession final
{
public:
	FUERLBehaviorVerificationSession() = default;
	~FUERLBehaviorVerificationSession();

	FUERLBehaviorVerificationSession(const FUERLBehaviorVerificationSession&) = delete;
	FUERLBehaviorVerificationSession& operator=(const FUERLBehaviorVerificationSession&) = delete;

	bool Start(
		UUERLPolicyAsset& InAsset,
		UWorld* ExternalWorld,
		bool bStrictPhysics,
		int32 SinglePhaseIndex,
		FString& OutError);

	bool Restart(int32 SinglePhaseIndex, FString& OutError);
	void Shutdown();

	void Step(float DeltaSeconds);

	bool IsInitialized() const { return bInitialized; }
	bool IsFinished() const { return bFinished; }
	bool IsPlanarLocomotion() const { return bPlanarLocomotion; }
	int32 GetActivePhaseIndex() const { return CurrentPhaseIndex; }
	int32 GetNumPhases() const { return Phases.Num(); }
	FName GetCurrentPhaseName() const;
	float GetCurrentPhaseElapsed() const { return PhaseElapsedSeconds; }
	float GetCurrentPhaseDuration() const;
	FUERLBehaviorPhaseSpec GetCurrentPhaseSpec() const;
	FUERLRobotTelemetry GetLiveTelemetry() const;
	FString GetLiveLastError() const;
	AUERLRobotPawn* GetRobotPawn() const;
	AActor* GetPreviewActor() const;
	const TArray<FUERLBehaviorPhaseSpec>& GetPhases() const { return Phases; }

	FUERLBehaviorVerificationReport BuildReport() const;

private:
	struct FPhaseAccumulator
	{
		FVector StartLocation = FVector::ZeroVector;
		FVector StartForwardDir = FVector::ForwardVector;
		float PrevYawDeg = 0.0f;
		bool bHasStartPose = false;
		double ElapsedSeconds = 0.0;
		double SpeedSum = 0.0;
		int32 SpeedSamples = 0;
		float PeakHorizontalSpeedCmPerSec = 0.0f;
		float FinalHorizontalSpeedCmPerSec = 0.0f;
		float CumulativeYawDeltaDeg = 0.0f;
		float MaxTiltDeg = 0.0f;
		float MinBodyClearanceCm = 0.0f;
		bool bHasClearanceSample = false;
	};

	bool SpawnScenarioActors(FString& OutError);
	void DestroyScenarioActors();
	void BeginPhase(int32 PhaseIndex);
	void FinalizeCurrentPhase();
	void RecordTelemetrySample(float StepSeconds);

	TWeakObjectPtr<UUERLPolicyAsset> Asset;
	TUniquePtr<FPreviewScene> OwnedPreviewScene;
	TWeakObjectPtr<UWorld> TargetWorld;
	bool bOwnsWorld = false;
	bool bStrictPhysicsCheck = false;
	bool bInitialized = false;
	bool bFinished = false;
	bool bPlanarLocomotion = false;

	TWeakObjectPtr<AStaticMeshActor> GroundActor;
	TWeakObjectPtr<AUERLRobotPawn> RobotPawn;
	TWeakObjectPtr<AActor> MechanismActor;
	TWeakObjectPtr<UUERLPhysicalControlComponent> PhysicalControl;

	FUERLBehaviorVerificationFingerprint CapturedFingerprint;
	EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
	FString PhysicsModeSummary;
	TArray<FUERLBehaviorPhaseSpec> Phases;
	int32 SelectedSinglePhaseIndex = INDEX_NONE;
	int32 CurrentPhaseIndex = INDEX_NONE;
	float PhaseElapsedSeconds = 0.0f;
	float PeakMovePhaseSpeedCmPerSec = 0.0f;
	FPhaseAccumulator ActiveAccum;
	TArray<FUERLBehaviorPhaseResult> CompletedResults;

	int32 TotalControlSteps = 0;
	double TotalInferenceMs = 0.0;
	int32 InferenceSamples = 0;
	int32 PhaseStepCounter = 0;
	int32 PhaseContactStepCounter = 0;
	FString FaultError;
};

namespace UERLPolicyBehaviorVerifier
{
	double ComputeRecommendedSpawnHeightCm(const UUERLPolicyAsset& Asset);

	FUERLBehaviorVerificationFingerprint ComputeFingerprint(const UUERLPolicyAsset& Asset);

	TArray<FUERLBehaviorPhaseSpec> BuildStandardPhases(const UUERLPolicyAsset& Asset);

	bool RunSynchronous(
		UUERLPolicyAsset& Asset,
		FUERLBehaviorVerificationReport& OutReport,
		bool bStrictPhysics = false);
}
