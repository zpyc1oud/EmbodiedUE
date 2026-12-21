#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyCore.h"
#include "UERLPolicyNetwork.h"
#include "UERLPolicyPlanRuntime.h"
#include "UERLSkeletalMeshRobotRuntime.h"

struct UERLPOLICY_API FUERLPolicyControllerConfig
{
	FString ArtifactPath;
	FString AssetPath;
	FVector GroundOrigin = FVector::ZeroVector;
	FVector GroundNormal = FVector::UpVector;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	TWeakObjectPtr<AActor> GroundQueryIgnoreActor;
	double InitialRootHeightMeters = 0.0;
	bool bClaimAuthoredActor = false;
	USkeletalMeshComponent* ClaimedMesh = nullptr;
	FTransform PlacementTransform = FTransform::Identity;
	bool bHasPlacementTransform = false;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bPreserveAuthoredCollisionProfile = true;
};

struct UERLPOLICY_API FUERLControlTiming
{
	double ObservationDtSeconds = 0.0;
	double LastSolverStepSeconds = 0.0;

	bool IsValid(bool bBootstrap = false) const
	{
		return FMath::IsFinite(ObservationDtSeconds) && ObservationDtSeconds > 0.0
			&& FMath::IsFinite(LastSolverStepSeconds)
			&& (bBootstrap ? LastSolverStepSeconds == 0.0 : LastSolverStepSeconds > 0.0);
	}
};

#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
struct UERLPOLICY_API FUERLPolicyStepTrace
{
	double ObservationDtSeconds = 0.0;
	double LastSolverStepSeconds = 0.0;
	double EpisodeElapsedSeconds = 0.0;
	double InferenceTimeMs = 0.0;
	bool bBootstrap = false;
	TConstArrayView<float> RawState;
	TConstArrayView<float> Observation;
	TConstArrayView<float> PreviousAction;
	TConstArrayView<float> Action;
	TConstArrayView<float> ActuatorTargets;
	const TMap<FName, TArray<float>>* Commands = nullptr;
};
#endif

class UERLPOLICY_API FUERLPolicyController
{
public:
	FUERLPolicyController();
	~FUERLPolicyController();

	FUERLPolicyController(const FUERLPolicyController&) = delete;
	FUERLPolicyController& operator=(const FUERLPolicyController&) = delete;

	bool Initialize(UWorld& World, const FUERLPolicyControllerConfig& Config, FString& OutError);
	bool InitializeFromBytes(
		UWorld& World,
		TConstArrayView<uint8> ArtifactBytes,
		const FUERLPolicyControllerConfig& Config,
		FString& OutError,
		UNNEModelData* CookedModelData = nullptr);

	bool HotSwap(
		UWorld& World,
		TConstArrayView<uint8> NewArtifactBytes,
		const FUERLPolicyControllerConfig& NewConfig,
		FString& OutError,
		UNNEModelData* CookedModelData = nullptr);

	bool Step(
		const FUERLPolicyCommands& Commands,
		const FUERLControlTiming& Timing,
		FString& OutError,
		bool bCaptureDiagnostics = false,
		bool bBootstrap = false,
		const TFunctionRef<bool(TArray<float>&, FString&)>* TargetModifier = nullptr);

	bool SetTorqueScale(float Scale, FString& OutError);
	float GetTorqueScale() const { return CurrentTorqueScale; }

	void Reset();
	void Shutdown();
	bool ResetToReferencePose(FString& OutError);

	bool CollectState(TArray<float>& OutState, FString& OutError) const;
	bool GetRobotTransform(FTransform& OutTransform, FString& OutError) const;
	USkeletalMeshComponent* GetControlledMeshComponent() const
	{
		return Robot.GetControlledMeshComponent();
	}
	bool ReadCompletedSolverClock(FUERLSolverClockSnapshot& OutClock, FString& OutError) const
	{
		return Robot.ReadCompletedSolverClock(OutClock, OutError);
	}

	const TArray<FUERLPolicyCommandChannel>& RequiredCommands() const;
	const FUERLControlTiming& LastControlTiming() const { return LastTiming; }
	const FUERLPolicyArtifactTiming& ActiveTiming() const;
	const FUERLPolicyArtifact& ActiveArtifact() const;
	const TArray<float>& BaselineActuatorTargets() const;
	FName GetRootBodyName() const { return Robot.GetRootBodyName(); }
	bool IsFixedBase() const { return Robot.IsFixedBase(); }
	double LastInferenceTimeMs() const { return LastInferenceMilliseconds; }
	double LastEpisodeElapsedSeconds() const { return EpisodeElapsedSeconds; }

	const TArray<FUERLFieldDescriptor>& GetSelectedStateFields() const;
	const TArray<float>& LastRawState() const;
	const TArray<float>& LastObservation() const;
	const TArray<float>& LastPreviousAction() const { return LastPreviousActionInput; }
	const TArray<float>& LastAction() const;
	const TArray<float>& LastActuatorTargets() const;
	const TMap<FName, TArray<float>>& LastCommands() const { return LastStepCommands; }

#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	using FTraceStepCallback = TFunction<void(const FUERLPolicyStepTrace&)>;
	void SetTraceStepCallback(FTraceStepCallback InCallback);
	bool HasTraceStepCallback() const { return static_cast<bool>(TraceStepCallback); }
#endif

	bool IsInitialized() const { return bInitialized; }

private:
#if WITH_DEV_AUTOMATION_TESTS
	friend class FUERLPolicyControllerResetBuffersTest;
#endif

	bool BuildRuntimeConfigFromArtifact(
		const FUERLPolicyArtifact& InArtifact,
		const FUERLPolicyControllerConfig& Config,
		FUERLSkeletalMeshRobotRuntimeConfig& OutRuntimeConfig,
		FString& OutError) const;

	bool bInitialized = false;
	float CurrentTorqueScale = 1.0f;
	double LastInferenceMilliseconds = 0.0;
	double EpisodeElapsedSeconds = 0.0;
	FUERLControlTiming LastTiming;

	FUERLSkeletalMeshRobotRuntime Robot;
	FUERLPolicyCore ActivePipeline;
	TArray<float> AppliedTargets;
	bool bUseAppliedTargets = false;
	TArray<float> LastPreviousActionInput;
	TMap<FName, TArray<float>> LastStepCommands;
#if WITH_DEV_AUTOMATION_TESTS || !UE_BUILD_SHIPPING
	FTraceStepCallback TraceStepCallback;
#endif
};
