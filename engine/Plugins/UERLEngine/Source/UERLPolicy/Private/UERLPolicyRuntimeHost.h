#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyController.h"
#include "UERLRobotTypes.h"

class AActor;
class USkeletalMeshComponent;
class UWorld;

/** Runtime tuning snapshot passed from owning UActorComponent / UPawnMovementComponent into FUERLPolicyRuntimeHost. */
struct FUERLPolicyRuntimeSettings
{
	ECollisionChannel GroundTraceChannel = ECC_Visibility;
	float ActionBlendWeight = 1.0f;
	float ActuatorStrengthScale = 1.0f;
	float BlendInTime = 0.0f;
	float CommandTimeout = 0.0f;
	bool bStrictPhysicsTimingCheck = false;
	bool bEnableFallDetection = false;
	float FallTiltAngle = 70.0f;
	float MinBodyClearanceCm = 0.0f;
	bool bRagdollOnFall = false;
	bool bEnableContactEvents = false;
	float ContactImpactThreshold = 1.0f;
	TArray<FName> MonitoredBones;
};

/** Callbacks invoked by FUERLPolicyRuntimeHost back into the owning UActorComponent. */
struct FUERLPolicyRuntimeCallbacks
{
	TFunction<void(const FString&, float, float)> OnFallen;
	TFunction<void(FName, bool, float)> OnFootContactChanged;
	TFunction<void(UUERLPolicyAsset*)> OnBehaviorSwitched;
	TFunction<void(const FString&)> OnFault;
	TFunction<void(float, float, float)> OnOverrun;
	TFunction<void(FName, float)> OnCommandTimeout;
	TFunction<void(bool)> OnBootstrapTickEnableChanged;
	TFunction<void(bool)> OnPrimaryTickEnableChanged;
	TFunction<void(float)> OnPreControlStep;
};

/**
 * Shared non-UObject policy execution loop backing both UUERLRobotMovementComponent
 * and UUERLPhysicalControlComponent. Handles lifecycle, PT->GT solver clock accumulation,
 * pause/WorldTimeDilation, blending, hot-swap, UE<->SI custom channel conversion,
 * and optional fall/contact telemetry.
 */
class FUERLPolicyRuntimeHost final
{
public:
	bool Start(
		UWorld& World,
		AActor& Owner,
		USkeletalMeshComponent& TargetMesh,
		UUERLPolicyAsset& PolicyAsset,
		const FUERLPolicyRuntimeSettings& Settings,
		const FUERLPolicyRuntimeCallbacks& Callbacks,
		FString& OutError);

	void Stop();

	void FailActivation(const FString& Error, const FUERLPolicyRuntimeCallbacks& InCallbacks);

	bool SwitchBehavior(
		UWorld& World,
		AActor& Owner,
		UUERLPolicyAsset& NewAsset,
		float BlendDurationSeconds,
		const FUERLPolicyRuntimeSettings& Settings,
		FString& OutError);

	bool ResetPose(FString& OutError);
	bool SoftReset(FString& OutError);

	/** Tick either PrePhysics bootstrap (bIsBootstrapTick=true) or PostPhysics step loop. */
	void Tick(
		UWorld& World,
		AActor& Owner,
		float DeltaTime,
		bool bIsBootstrapTick,
		const FUERLPolicyRuntimeSettings& Settings);

	void SetActionBlendWeight(float Weight, float BlendDurationSeconds);
	void SetActuatorStrengthScale(float Scale, float BlendDurationSeconds);

	/** Set raw SI values for a command channel (used internally by locomotion bridge and tests). */
	bool SetChannelValuesSI(FName ChannelName, TConstArrayView<float> ValuesSI, FString& OutError);

	/** Set UE-unit values for a channel (converts cm->m, cm/s->m/s, deg->rad, deg/s->rad/s using artifact units). */
	bool SetChannelValuesUE(FName ChannelName, TConstArrayView<float> ValuesUE, FString& OutError);

	/** Reset all required command channels to the policy asset's declared default values (in SI). */
	void PopulateDefaultCommandsFromAsset(const UUERLPolicyAsset& Asset, const FUERLPolicyArtifact& Parsed);

	bool IsRunning() const { return bRunning; }
	bool IsFaulted() const { return bFaulted; }
	bool IsBootstrapPending() const { return bBootstrapPending; }
	EUERLRobotState GetState() const { return RuntimeState; }
	const FUERLRobotTelemetry& GetTelemetry() const { return LatestTelemetry; }
	const FString& GetLastError() const { return LastError; }
	UUERLPolicyAsset* GetActiveAsset() const { return ActiveAsset.Get(); }
	const FUERLControlInterface& GetControlInterface() const { return ActiveControlInterface; }
	double GetStandingClearanceCm() const { return MeasuredStandingClearanceCm; }
	float GetEffectiveActuatorStrength() const { return EffectiveStrengthScale; }
	float GetEffectiveActionWeight() const { return EffectiveActionWeight; }
	const FUERLControlTiming& GetLastControlTiming() const { return Controller.LastControlTiming(); }

	FUERLPolicyController& GetController() { return Controller; }
	const FUERLPolicyController& GetController() const { return Controller; }

	static float ConvertUEToSIValue(float ValueUE, FName SIUnit);
	static USkeletalMeshComponent* ResolveOwnerMesh(
		AActor& Owner,
		USkeletalMeshComponent* ExplicitMesh,
		const USkeletalMesh& RequiredMesh,
		FString& OutError);

private:
	struct FCachedContactEntry
	{
		FName BoneName;
		int32 ContactOffset = INDEX_NONE;
		int32 ForceOffset = INDEX_NONE;
		bool bUseForceThreshold = false;
		bool bPreviousInContact = false;
	};

	void Fault(const FString& Error);
	void RefreshSolverBaseline(UWorld& World);
	void RearmPolicyLoop(UWorld& World);
	void ResetCommandAges();
	void RebuildStateFieldCaches(const FUERLPolicyRuntimeSettings& Settings);
	void SyncLatchedChannelsToControlInterface(const FUERLControlInterface& Control);
	void UpdateTelemetry(bool bUpdateFallState);
	bool EvaluateDefaultFallCondition(const FUERLPolicyRuntimeSettings& Settings, FString& OutReason) const;
	void AdvanceBlendRamps(float DeltaSeconds, const FUERLPolicyRuntimeSettings& Settings);
	void SyncStrengthScaleToController();
	void RefreshRuntimeState();

	FUERLPolicyController Controller;
	FUERLPolicyRuntimeCallbacks Callbacks;
	TWeakObjectPtr<UUERLPolicyAsset> ActiveAsset;
	TWeakObjectPtr<UUERLPolicyAsset> PendingSwitchAsset;
	FUERLPolicyArtifactTiming CachedTiming;
	FUERLControlInterface ActiveControlInterface;
	TMap<FName, TArray<FName>> ChannelSIUnits;
	TMap<FName, TArray<float>> LatchedCommandsSI;
	TMap<FName, double> CommandAges;
	TSet<FName> TimedOutChannels;

	float EffectiveActionWeight = 1.0f;
	float StartActionWeight = 1.0f;
	float TargetActionWeight = 1.0f;
	float ActionWeightBlendElapsed = 0.0f;
	float ActionWeightBlendDuration = 0.0f;
	float LastSyncedActionWeightProp = 1.0f;

	float EffectiveStrengthScale = 1.0f;
	float StartStrengthScale = 1.0f;
	float TargetStrengthScale = 1.0f;
	float StrengthBlendElapsed = 0.0f;
	float StrengthBlendDuration = 0.0f;
	float LastSyncedStrengthProp = 1.0f;
	float AppliedStrengthScale = 1.0f;

	int32 RootBodyPoseOffset = INDEX_NONE;
	int32 RootLinVelOffset = INDEX_NONE;
	int32 RootGroundClearanceOffset = INDEX_NONE;
	TArray<FCachedContactEntry> CachedContactFields;

	EUERLRobotState RuntimeState = EUERLRobotState::Idle;
	FUERLRobotTelemetry LatestTelemetry;
	double MeasuredStandingClearanceCm = 0.0;
	bool bRunning = false;
	bool bBootstrapPending = false;
	bool bFaulted = false;
	bool bFallDetected = false;
	bool bWarnedOwnerTimeDilation = false;
	int32 LastSolverFrame = INDEX_NONE;
	double LastSolverTime = 0.0;
	double AccumulatedPhysicsSeconds = 0.0;
	double AccumulatedGameSeconds = 0.0;
	uint64 LifecycleGeneration = 0;
	FString LastError;
};
