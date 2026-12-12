#include "UERLPolicyRuntimeHost.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "UERLPolicyLog.h"
#include "UERLPolicyPhysicsGate.h"

namespace UERLPolicyRuntimeHostDetail
{
	bool SameSkeletalMeshAsset(const USkeletalMesh* Left, const USkeletalMesh* Right)
	{
		return Left != nullptr && Right != nullptr && Left == Right;
	}

	void PopulateChannelUnitsMap(
		const FUERLControlInterface& Control,
		TMap<FName, TArray<FName>>& OutUnits)
	{
		OutUnits.Reset();
		for (const FUERLControlChannelSpec& Spec : Control.Channels)
		{
			OutUnits.Add(Spec.Name, Spec.Units);
		}
	}

	TArray<float> ResolveChannelDefaultValuesSI(
		const UUERLPolicyAsset& Asset,
		const FUERLControlChannelSpec& Spec)
	{
		TArray<float> ValuesSI;
		ValuesSI.SetNumZeroed(Spec.Width);
		for (int32 Index = 0; Index < FMath::Min(Spec.Width, Spec.DefaultValues.Num()); ++Index)
		{
			ValuesSI[Index] = Spec.DefaultValues[Index];
		}

		// Override with user-edited UE-unit asset defaults for non-locomotion channels.
		if (const FUERLPolicyChannelDefault* CustomDefault = Asset.CustomChannelDefaults.FindByPredicate(
			[&Spec](const FUERLPolicyChannelDefault& Entry) { return Entry.Name == Spec.Name; }))
		{
			if (CustomDefault->DefaultValues.Num() == Spec.Width)
			{
				for (int32 Index = 0; Index < Spec.Width; ++Index)
				{
					const FName SIUnit = Spec.Units.IsValidIndex(Index) ? Spec.Units[Index] : FName(TEXT("scalar"));
					ValuesSI[Index] = FUERLPolicyRuntimeHost::ConvertUEToSIValue(CustomDefault->DefaultValues[Index], SIUnit);
				}
			}
		}

		return ValuesSI;
	}

	enum class EClockAdvanceOutcome : uint8
	{
		Ready,
		SkipTick,
		Faulted,
	};

	struct FLifecycleGuard
	{
		const uint64& Generation;
		const bool& bRunning;
		const bool& bFaulted;
		const FUERLPolicyController& Controller;

		bool IsActive() const
		{
			return bRunning && !bFaulted && Controller.IsInitialized();
		}

		bool IsUnchangedAndActive(uint64 ExpectedGeneration) const
		{
			return ExpectedGeneration == Generation && IsActive();
		}

		bool IsUnchangedAndRunning(uint64 ExpectedGeneration) const
		{
			return ExpectedGeneration == Generation && bRunning && !bFaulted;
		}
	};

	bool CheckWorldPauseAndTimeDilation(
		UWorld& World,
		AActor& Owner,
		bool bIsBootstrapTick,
		bool& bInOutWarnedOwnerTimeDilation)
	{
		if (bIsBootstrapTick)
		{
			return true;
		}
		const AWorldSettings* WorldSettings = World.GetWorldSettings();
		if (World.IsPaused() || (WorldSettings && WorldSettings->GetEffectiveTimeDilation() <= 0.0f))
		{
			return false;
		}
		if (!bInOutWarnedOwnerTimeDilation && !FMath::IsNearlyEqual(Owner.CustomTimeDilation, 1.0f, 1.0e-5f))
		{
			bInOutWarnedOwnerTimeDilation = true;
			UE_LOG(LogUERLPolicy, Warning,
				TEXT("[UERLPolicyRuntimeHost] Owner '%s' CustomTimeDilation=%.4f != 1.0; Chaos solver is unaffected by Actor CustomTimeDilation, so policy control remains anchored to SolverTime."),
				*Owner.GetName(), Owner.CustomTimeDilation);
		}
		return true;
	}

	bool DispatchCommandTimeouts(
		FUERLCommandTimeoutTracker& CommandTimeouts,
		double GameDeltaSeconds,
		float CommandTimeoutSeconds,
		const FUERLPolicyRuntimeCallbacks& Callbacks,
		const FLifecycleGuard& Guard)
	{
		const TArray<TPair<FName, double>> NewlyTimedOut =
			CommandTimeouts.Advance(GameDeltaSeconds, CommandTimeoutSeconds);
		for (const TPair<FName, double>& TimedOut : NewlyTimedOut)
		{
			const uint64 CallbackGen = Guard.Generation;
			if (Callbacks.OnCommandTimeout)
			{
				Callbacks.OnCommandTimeout(TimedOut.Key, static_cast<float>(TimedOut.Value));
			}
			if (!Guard.IsUnchangedAndActive(CallbackGen))
			{
				return false;
			}
		}
		return true;
	}

	EClockAdvanceOutcome AdvanceAndEvaluateSolverClock(
		const FUERLPolicyController& Controller,
		FUERLControlStepAccumulator& StepAccumulator,
		bool bIsBootstrapTick,
		bool bBootstrapPending,
		const FUERLPolicyArtifactTiming& CachedTiming,
		FUERLSolverClockSnapshot& OutClock,
		FUERLControlStepAccumulator::FStepDecision& OutDecision,
		FString& OutError)
	{
		if (!Controller.ReadCompletedSolverClock(OutClock, OutError))
		{
			return EClockAdvanceOutcome::Faulted;
		}
		if (!bIsBootstrapTick)
		{
			const FUERLControlStepAccumulator::EClockAdvanceStatus ClockStatus =
				StepAccumulator.AdvanceSolverClock(OutClock.Frame, OutClock.SolverTime, OutClock.LastDt);
			if (ClockStatus == FUERLControlStepAccumulator::EClockAdvanceStatus::IgnoredStaleOrNonPositive)
			{
				return EClockAdvanceOutcome::SkipTick;
			}
			if (ClockStatus == FUERLControlStepAccumulator::EClockAdvanceStatus::InvalidLastDt)
			{
				OutError = TEXT("completed solver clock has a non-positive last solver-step dt");
				return EClockAdvanceOutcome::Faulted;
			}
		}

		OutDecision = StepAccumulator.EvaluateStep(
			bBootstrapPending,
			CachedTiming.DtMin(),
			CachedTiming.DtMax());
		return OutDecision.bShouldStep ? EClockAdvanceOutcome::Ready : EClockAdvanceOutcome::SkipTick;
	}

	bool DispatchPreStepCallbacks(
		const FUERLControlStepAccumulator::FStepDecision& StepDecision,
		const FUERLPolicyRuntimeCallbacks& Callbacks,
		const FLifecycleGuard& Guard)
	{
		if (StepDecision.bOverrun)
		{
			const uint64 CallbackGen = Guard.Generation;
			if (Callbacks.OnOverrun)
			{
				Callbacks.OnOverrun(
					static_cast<float>(StepDecision.GameSeconds),
					static_cast<float>(StepDecision.PhysicsSeconds),
					static_cast<float>(StepDecision.ObservationSeconds));
			}
			if (!Guard.IsUnchangedAndActive(CallbackGen))
			{
				return false;
			}
		}

		if (Callbacks.OnPreControlStep)
		{
			const uint64 CallbackGen = Guard.Generation;
			Callbacks.OnPreControlStep(static_cast<float>(StepDecision.ObservationSeconds));
			if (!Guard.IsUnchangedAndActive(CallbackGen))
			{
				return false;
			}
		}
		return true;
	}

	bool ExecuteControllerStep(
		FUERLPolicyController& Controller,
		const TMap<FName, TArray<float>>& LatchedCommandsSI,
		double ObservationSeconds,
		double LastSolverStepSeconds,
		bool bIsBootstrapTick,
		float ActionBlendWeight,
		FString& OutError)
	{
		FUERLPolicyCommands Commands;
		for (const TPair<FName, TArray<float>>& Pair : LatchedCommandsSI)
		{
			Commands.Set(Pair.Key, Pair.Value);
		}
		FUERLControlTiming ControlTiming;
		ControlTiming.ObservationDtSeconds = ObservationSeconds;
		ControlTiming.LastSolverStepSeconds = bIsBootstrapTick ? 0.0 : LastSolverStepSeconds;

		if (ActionBlendWeight != 1.0f)
		{
			auto ModifierLambda = [&Controller, ActionBlendWeight](TArray<float>& InOutTargets, FString& ModifierError) -> bool
			{
				(void)ModifierError;
				BlendUERLTargetsWithBaseline(Controller.BaselineActuatorTargets(), InOutTargets, ActionBlendWeight);
				return true;
			};
			const TFunctionRef<bool(TArray<float>&, FString&)> ModifierRef(ModifierLambda);
			return Controller.Step(Commands, ControlTiming, OutError, false, bIsBootstrapTick, &ModifierRef);
		}
		return Controller.Step(Commands, ControlTiming, OutError, false, bIsBootstrapTick, nullptr);
	}

	UUERLPolicyAsset* CommitCompletedHotSwap(
		FUERLPolicyController& Controller,
		TWeakObjectPtr<UUERLPolicyAsset>& ActiveAsset,
		TWeakObjectPtr<UUERLPolicyAsset>& PendingSwitchAsset,
		FUERLPolicyArtifactTiming& CachedTiming,
		FUERLControlInterface& ActiveControlInterface,
		const TFunctionRef<void()> OnSyncAndRebuildCaches)
	{
		if (!Controller.ConsumeHotSwapCompleted())
		{
			return nullptr;
		}
		UUERLPolicyAsset* CompletedNewAsset = PendingSwitchAsset.Get();
		if (CompletedNewAsset)
		{
			ActiveAsset = CompletedNewAsset;
		}
		PendingSwitchAsset.Reset();
		CachedTiming = Controller.ActiveTiming();
		ActiveControlInterface = Controller.ActiveArtifact().ControlInterface();
		OnSyncAndRebuildCaches();
		return CompletedNewAsset;
	}

	bool NotifyBehaviorSwitched(
		UUERLPolicyAsset* CompletedNewAsset,
		const FUERLPolicyRuntimeCallbacks& Callbacks,
		uint64 StepGeneration,
		const FLifecycleGuard& Guard)
	{
		if (CompletedNewAsset && Callbacks.OnBehaviorSwitched)
		{
			Callbacks.OnBehaviorSwitched(CompletedNewAsset);
			if (!Guard.IsUnchangedAndActive(StepGeneration))
			{
				return false;
			}
		}
		return true;
	}

	template <typename TContactEntry>
	bool DispatchContactTelemetry(
		bool bIsBootstrapTick,
		const TArray<float>& RawState,
		TArray<TContactEntry>& CachedContactFields,
		const FUERLPolicyRuntimeSettings& Settings,
		const FUERLPolicyRuntimeCallbacks& Callbacks,
		uint64 StepGeneration,
		const FLifecycleGuard& Guard)
	{
		if (bIsBootstrapTick || CachedContactFields.IsEmpty())
		{
			return true;
		}
		for (TContactEntry& Entry : CachedContactFields)
		{
			bool bNowInContact = false;
			float ForceNewtons = 0.0f;
			if (Entry.ForceOffset != INDEX_NONE && Entry.ForceOffset < RawState.Num())
			{
				ForceNewtons = RawState[Entry.ForceOffset];
			}
			if (!Entry.bUseForceThreshold && Entry.ContactOffset != INDEX_NONE && Entry.ContactOffset < RawState.Num())
			{
				bNowInContact = RawState[Entry.ContactOffset] >= 0.5f;
			}
			else if (Entry.bUseForceThreshold && Entry.ForceOffset != INDEX_NONE && Entry.ForceOffset < RawState.Num())
			{
				bNowInContact = ForceNewtons > Settings.ContactImpactThreshold;
			}
			if (bNowInContact != Entry.bPreviousInContact)
			{
				Entry.bPreviousInContact = bNowInContact;
				if (Settings.bEnableContactEvents && Callbacks.OnFootContactChanged)
				{
					Callbacks.OnFootContactChanged(Entry.BoneName, bNowInContact, ForceNewtons);
					if (!Guard.IsUnchangedAndActive(StepGeneration))
					{
						return false;
					}
				}
			}
		}
		return true;
	}

	bool HandleFallTransition(
		bool bNowFallen,
		bool bRagdollOnFall,
		bool& bInOutFallDetected,
		FUERLRobotTelemetry& InOutTelemetry,
		const FString& FallReason,
		const FUERLPolicyRuntimeCallbacks& Callbacks,
		const TFunctionRef<void()> OnRagdoll,
		const TFunctionRef<void()> OnRefreshState,
		uint64 StepGeneration,
		const FLifecycleGuard& Guard)
	{
		const bool bWasFallen = bInOutFallDetected;
		bInOutFallDetected = bNowFallen;
		InOutTelemetry.bFallDetected = bNowFallen;
		if (!bWasFallen && bNowFallen)
		{
			if (bRagdollOnFall)
			{
				OnRagdoll();
			}
			OnRefreshState();
			if (Callbacks.OnFallen)
			{
				Callbacks.OnFallen(
					FallReason,
					InOutTelemetry.TiltAngleDegrees,
					InOutTelemetry.BodyClearanceCm);
				if (!Guard.IsUnchangedAndActive(StepGeneration))
				{
					return false;
				}
			}
		}
		return true;
	}
}

float FUERLPolicyRuntimeHost::ConvertUEToSIValue(float ValueUE, FName SIUnit)
{
	return ConvertUERLValueUEToSI(ValueUE, SIUnit);
}

USkeletalMeshComponent* FUERLPolicyRuntimeHost::ResolveOwnerMesh(
	AActor& Owner,
	USkeletalMeshComponent* ExplicitMesh,
	const USkeletalMesh& RequiredMesh,
	FString& OutError)
{
	OutError.Reset();
	if (ExplicitMesh)
	{
		if (ExplicitMesh->GetOwner() != &Owner)
		{
			OutError = FString::Printf(
				TEXT("explicit SkeletalMeshComponent '%s' does not belong to owner '%s'"),
				*ExplicitMesh->GetName(),
				*Owner.GetName());
			return nullptr;
		}
		if (ExplicitMesh->GetSkeletalMeshAsset() != &RequiredMesh)
		{
			OutError = FString::Printf(
				TEXT("SkeletalMeshComponent '%s' uses mesh '%s' instead of policy TargetMesh '%s'"),
				*ExplicitMesh->GetName(),
				*GetPathNameSafe(ExplicitMesh->GetSkeletalMeshAsset()),
				*RequiredMesh.GetPathName());
			return nullptr;
		}
		return ExplicitMesh;
	}

	if (USkeletalMeshComponent* RootMesh = Cast<USkeletalMeshComponent>(Owner.GetRootComponent()))
	{
		if (RootMesh->GetSkeletalMeshAsset() == &RequiredMesh)
		{
			return RootMesh;
		}
	}

	USkeletalMeshComponent* Found = nullptr;
	TInlineComponentArray<USkeletalMeshComponent*> Candidates(&Owner);
	for (USkeletalMeshComponent* Candidate : Candidates)
	{
		if (Candidate && Candidate->GetSkeletalMeshAsset() == &RequiredMesh)
		{
			if (Found)
			{
				OutError = TEXT("owner has multiple matching SkeletalMeshComponents; assign TargetMesh explicitly");
				return nullptr;
			}
			Found = Candidate;
		}
	}
	if (!Found)
	{
		OutError = FString::Printf(
			TEXT("owner '%s' has no SkeletalMeshComponent matching policy TargetMesh '%s'"),
			*Owner.GetName(),
			*RequiredMesh.GetPathName());
		return nullptr;
	}
	return Found;
}

void FUERLPolicyRuntimeHost::PopulateDefaultCommandsFromAsset(
	const UUERLPolicyAsset& Asset,
	const FUERLPolicyArtifact& Parsed)
{
	const FUERLControlInterface& Control = Parsed.ControlInterface();
	UERLPolicyRuntimeHostDetail::PopulateChannelUnitsMap(Control, ChannelSIUnits);

	for (const FUERLControlChannelSpec& Spec : Control.Channels)
	{
		LatchedCommandsSI.Add(Spec.Name, UERLPolicyRuntimeHostDetail::ResolveChannelDefaultValuesSI(Asset, Spec));
		CommandTimeouts.TouchChannel(Spec.Name);
	}
}

bool FUERLPolicyRuntimeHost::Start(
	UWorld& World,
	AActor& Owner,
	USkeletalMeshComponent& TargetMesh,
	UUERLPolicyAsset& PolicyAsset,
	const FUERLPolicyRuntimeSettings& Settings,
	const FUERLPolicyRuntimeCallbacks& InCallbacks,
	FString& OutError)
{
	OutError.Reset();
	if (bRunning || Controller.IsInitialized())
	{
		Stop();
	}
	Callbacks = InCallbacks;
	bFaulted = false;
	bFallDetected = false;
	bWarnedOwnerTimeDilation = false;
	LastError.Reset();

	FUERLPolicyArtifact Parsed;
	if (!PolicyAsset.LoadArtifact(Parsed, OutError))
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("policy asset is invalid");
		}
		Fault(OutError);
		return false;
	}
	if (!PolicyAsset.ValidateTargetMesh(OutError))
	{
		Fault(OutError);
		return false;
	}
	if (TargetMesh.GetSkeletalMeshAsset() != PolicyAsset.TargetMesh)
	{
		OutError = FString::Printf(
			TEXT("TargetMesh component '%s' does not match policy TargetMesh '%s'"),
			*TargetMesh.GetName(),
			*GetPathNameSafe(PolicyAsset.TargetMesh));
		Fault(OutError);
		return false;
	}

	FUERLPhysicsSnapshot Snapshot;
	if (!ReadUERLPhysicsSnapshot(World, &Owner, Snapshot, OutError))
	{
		Fault(OutError);
		return false;
	}
	const FUERLPhysicsGateReport Gate = CheckDeployPhysicsRequirements(
		Snapshot, Parsed.Timing(), Settings.bStrictPhysicsTimingCheck);
	if (!Gate.bPassed)
	{
		OutError = Gate.ToString();
		Fault(OutError);
		return false;
	}
	if (!Gate.Warnings.IsEmpty())
	{
		UE_LOG(LogUERLPolicy, Warning, TEXT("[UERLPolicyRuntimeHost] %s"), *Gate.ToString());
		if (Gate.FindWarning(TEXT("owner_time_dilation")) != nullptr)
		{
			bWarnedOwnerTimeDilation = true;
		}
	}

	FUERLPolicyControllerConfig Config;
	Config.AssetPath = PolicyAsset.TargetMesh->GetPathName();
	Config.GroundOrigin = TargetMesh.GetComponentLocation();
	Config.GroundNormal = FVector::UpVector;
	Config.GroundQueryIgnoreActor = &Owner;
	Config.bClaimAuthoredActor = true;
	Config.ClaimedMesh = &TargetMesh;
	Config.bHasPlacementTransform = false;
	Config.GroundTraceChannel = Settings.GroundTraceChannel;
	Config.bPreserveAuthoredCollisionProfile = true;

	// Measure standing clearance only for floating-base robots; fixed-base assemblies stay mounted in place.
	MeasuredStandingClearanceCm = 0.0;
	MeasuredInitialRootHeightMeters = 0.0;
	MeasuredGroundOrigin = Config.GroundOrigin;
	bHasMeasuredGroundOrigin = false;
	if (PolicyAsset.Overview.bFloatingBase)
	{
		double ClearanceMeters = 0.0;
		if (!MeasureUERLWorldStaticClearanceMeters(
			World,
			TargetMesh.GetComponentLocation(),
			Config.GroundNormal,
			ClearanceMeters,
			OutError,
			&Owner,
			Settings.GroundTraceChannel))
		{
			Fault(OutError);
			return false;
		}
		Config.InitialRootHeightMeters = ClearanceMeters;
		Config.GroundOrigin = TargetMesh.GetComponentLocation() - Config.GroundNormal * (ClearanceMeters * 100.0);
		MeasuredStandingClearanceCm = ClearanceMeters * 100.0;
		MeasuredInitialRootHeightMeters = ClearanceMeters;
		MeasuredGroundOrigin = Config.GroundOrigin;
		bHasMeasuredGroundOrigin = true;
	}

	if (!Controller.InitializeFromBytes(World, PolicyAsset.ArtifactBytes, Config, OutError))
	{
		Fault(OutError);
		return false;
	}

	ActiveAsset = &PolicyAsset;
	PendingSwitchAsset.Reset();
	CachedTiming = Controller.ActiveTiming();
	ActiveControlInterface = Controller.ActiveArtifact().ControlInterface();
	LatchedCommandsSI.Reset();
	CommandTimeouts.Reset();
	PopulateDefaultCommandsFromAsset(PolicyAsset, Controller.ActiveArtifact());
	RebuildStateFieldCaches(Settings);

	const float ClampedWeight = FMath::Clamp(Settings.ActionBlendWeight, 0.0f, 1.0f);
	ActionWeightRamp.BeginBlendIn(ClampedWeight, Settings.BlendInTime);

	const float ClampedStrength = FMath::Clamp(Settings.ActuatorStrengthScale, 0.0f, 2.0f);
	StrengthScaleRamp.Reset(ClampedStrength);
	AppliedStrengthScale = 1.0f;
	if (StrengthScaleRamp.Value() != 1.0f)
	{
		if (!Controller.SetTorqueScale(StrengthScaleRamp.Value(), OutError))
		{
			Controller.Shutdown();
			Fault(OutError);
			return false;
		}
		AppliedStrengthScale = StrengthScaleRamp.Value();
	}
	RearmPolicyLoop(World);
	UpdateTelemetry(false);
	return true;
}

void FUERLPolicyRuntimeHost::Stop()
{
	if (!bRunning && !Controller.IsInitialized() && !bFaulted)
	{
		Callbacks = FUERLPolicyRuntimeCallbacks();
		return;
	}
	++LifecycleGeneration;
	bRunning = false;
	bBootstrapPending = false;
	bFaulted = false;
	bFallDetected = false;
	bWarnedOwnerTimeDilation = false;
	RuntimeState = EUERLRobotState::Idle;
	LatestTelemetry = FUERLRobotTelemetry();
	LatestTelemetry.State = RuntimeState;
	StepAccumulator.SetBaseline(INDEX_NONE, 0.0);
	ActiveAsset.Reset();
	PendingSwitchAsset.Reset();
	ActiveControlInterface.Reset();
	ChannelSIUnits.Reset();
	LatchedCommandsSI.Reset();
	CommandTimeouts.Reset();
	CachedContactFields.Reset();
	MeasuredStandingClearanceCm = 0.0;
	MeasuredInitialRootHeightMeters = 0.0;
	MeasuredGroundOrigin = FVector::ZeroVector;
	bHasMeasuredGroundOrigin = false;
	if (Callbacks.OnBootstrapTickEnableChanged)
	{
		Callbacks.OnBootstrapTickEnableChanged(false);
	}
	if (Callbacks.OnPrimaryTickEnableChanged)
	{
		Callbacks.OnPrimaryTickEnableChanged(false);
	}
	Callbacks = FUERLPolicyRuntimeCallbacks();
	Controller.Shutdown();
}

void FUERLPolicyRuntimeHost::ShutdownWithoutCallbacks()
{
	Callbacks = FUERLPolicyRuntimeCallbacks();
	Stop();
}

void FUERLPolicyRuntimeHost::FailActivation(
	const FString& Error,
	const FUERLPolicyRuntimeCallbacks& InCallbacks)
{
	if (bRunning || Controller.IsInitialized())
	{
		Stop();
	}
	Callbacks = InCallbacks;
	bFaulted = false;
	bFallDetected = false;
	LastError.Reset();
	Fault(Error);
}

bool FUERLPolicyRuntimeHost::SwitchBehavior(
	UWorld& World,
	AActor& Owner,
	UUERLPolicyAsset& NewAsset,
	float BlendDurationSeconds,
	const FUERLPolicyRuntimeSettings& Settings,
	FString& OutError)
{
	OutError.Reset();
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		OutError = TEXT("SwitchBehavior requires an active policy");
		LastError = OutError;
		return false;
	}
	if (Controller.IsCrossfading())
	{
		OutError = TEXT("SwitchBehavior is already crossfading");
		LastError = OutError;
		return false;
	}
	FUERLPolicyArtifact NewParsed;
	if (!NewAsset.LoadArtifact(NewParsed, OutError) || !NewAsset.ValidateTargetMesh(OutError))
	{
		LastError = OutError;
		return false;
	}
	if (!ActiveAsset.IsValid() || !UERLPolicyRuntimeHostDetail::SameSkeletalMeshAsset(ActiveAsset->TargetMesh, NewAsset.TargetMesh))
	{
		OutError = TEXT("SwitchBehavior requires NewAsset to target the same SkeletalMesh as the active policy");
		LastError = OutError;
		return false;
	}

	FUERLPhysicsSnapshot Snapshot;
	if (!ReadUERLPhysicsSnapshot(World, &Owner, Snapshot, OutError))
	{
		LastError = OutError;
		return false;
	}
	const FUERLPhysicsGateReport Gate = CheckDeployPhysicsRequirements(
		Snapshot, NewParsed.Timing(), Settings.bStrictPhysicsTimingCheck);
	if (!Gate.bPassed)
	{
		OutError = Gate.ToString();
		LastError = OutError;
		return false;
	}
	if (!Gate.Warnings.IsEmpty())
	{
		UE_LOG(LogUERLPolicy, Warning, TEXT("[UERLPolicyRuntimeHost] SwitchBehavior %s"), *Gate.ToString());
	}

	// Ensure any newly introduced channels have their asset/declared defaults latched before swapping.
	for (const FUERLControlChannelSpec& Spec : NewParsed.ControlInterface().Channels)
	{
		ChannelSIUnits.Add(Spec.Name, Spec.Units);
		const TArray<float>* Existing = LatchedCommandsSI.Find(Spec.Name);
		if (!Existing || Existing->Num() != Spec.Width)
		{
			LatchedCommandsSI.Add(Spec.Name, UERLPolicyRuntimeHostDetail::ResolveChannelDefaultValuesSI(NewAsset, Spec));
			CommandTimeouts.TouchChannel(Spec.Name);
		}
	}

	FUERLPolicyControllerConfig NewConfig;
	NewConfig.AssetPath = NewAsset.TargetMesh->GetPathName();
	NewConfig.GroundOrigin = bHasMeasuredGroundOrigin ? MeasuredGroundOrigin : Owner.GetActorLocation();
	NewConfig.InitialRootHeightMeters = bHasMeasuredGroundOrigin ? MeasuredInitialRootHeightMeters : 0.0;
	NewConfig.GroundNormal = FVector::UpVector;
	NewConfig.GroundQueryIgnoreActor = &Owner;
	NewConfig.bClaimAuthoredActor = true;
	NewConfig.ClaimedMesh = Controller.GetControlledMeshComponent();
	NewConfig.GroundTraceChannel = Settings.GroundTraceChannel;
	NewConfig.bPreserveAuthoredCollisionProfile = true;

	bool bCompletedImmediately = false;
	if (!Controller.BeginHotSwap(
		World,
		NewAsset.ArtifactBytes,
		NewConfig,
		BlendDurationSeconds,
		bCompletedImmediately,
		OutError))
	{
		LastError = OutError;
		return false;
	}

	if (bCompletedImmediately)
	{
		ActiveAsset = &NewAsset;
		PendingSwitchAsset.Reset();
		CachedTiming = Controller.ActiveTiming();
		ActiveControlInterface = Controller.ActiveArtifact().ControlInterface();
		SyncLatchedChannelsToControlInterface(ActiveControlInterface);
		RebuildStateFieldCaches(Settings);
		RefreshRuntimeState();
		if (Callbacks.OnBehaviorSwitched)
		{
			Callbacks.OnBehaviorSwitched(&NewAsset);
		}
	}
	else
	{
		PendingSwitchAsset = &NewAsset;
		RefreshRuntimeState();
	}
	return true;
}

bool FUERLPolicyRuntimeHost::ResetPose(FString& OutError)
{
	OutError.Reset();
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		OutError = TEXT("ResetPose requires an active policy");
		LastError = OutError;
		return false;
	}
	if (!Controller.ResetToReferencePose(OutError))
	{
		LastError = OutError;
		return false;
	}
	bFallDetected = false;
	++LifecycleGeneration;
	StepAccumulator.ResetAccumulators();
	bBootstrapPending = true;
	ResetCommandAges();
	if (Callbacks.OnBootstrapTickEnableChanged)
	{
		Callbacks.OnBootstrapTickEnableChanged(true);
	}
	RefreshRuntimeState();
	return true;
}

bool FUERLPolicyRuntimeHost::SoftReset(FString& OutError)
{
	OutError.Reset();
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		OutError = TEXT("SoftReset requires an active policy");
		LastError = OutError;
		return false;
	}
	Controller.Reset();
	bFallDetected = false;
	++LifecycleGeneration;
	StepAccumulator.ResetAccumulators();
	bBootstrapPending = true;
	ResetCommandAges();
	if (Callbacks.OnBootstrapTickEnableChanged)
	{
		Callbacks.OnBootstrapTickEnableChanged(true);
	}
	RefreshRuntimeState();
	return true;
}

void FUERLPolicyRuntimeHost::SetActionBlendWeight(float Weight, float BlendDurationSeconds)
{
	ActionWeightRamp.SetTarget(Weight, BlendDurationSeconds, 0.0f, 1.0f);
}

void FUERLPolicyRuntimeHost::SetActuatorStrengthScale(float Scale, float BlendDurationSeconds)
{
	StrengthScaleRamp.SetTarget(Scale, BlendDurationSeconds, 0.0f, 2.0f);
	if (!StrengthScaleRamp.IsBlending())
	{
		SyncStrengthScaleToController();
	}
	RefreshRuntimeState();
}

bool FUERLPolicyRuntimeHost::SetChannelValuesSI(
	FName ChannelName,
	TConstArrayView<float> ValuesSI,
	FString& OutError)
{
	OutError.Reset();
	if (ChannelName.IsNone() || ValuesSI.IsEmpty())
	{
		OutError = TEXT("command channel name and values must be non-empty");
		return false;
	}
	for (float Value : ValuesSI)
	{
		if (!FMath::IsFinite(Value))
		{
			OutError = FString::Printf(TEXT("command channel '%s' contains non-finite value"), *ChannelName.ToString());
			return false;
		}
	}
	if (Controller.IsInitialized())
	{
		const TArray<FUERLPolicyCommandChannel> Required = Controller.EffectiveRequiredCommands();
		const FUERLPolicyCommandChannel* Found = Required.FindByPredicate(
			[ChannelName](const FUERLPolicyCommandChannel& Entry) { return Entry.Name == ChannelName; });
		if (!Found)
		{
			OutError = FString::Printf(TEXT("command channel '%s' is not declared by the active policy"), *ChannelName.ToString());
			return false;
		}
		if (Found->Width != ValuesSI.Num())
		{
			OutError = FString::Printf(
				TEXT("command channel '%s' width %d does not match required width %d"),
				*ChannelName.ToString(),
				ValuesSI.Num(),
				Found->Width);
			return false;
		}
	}
	TArray<float>& Stored = LatchedCommandsSI.FindOrAdd(ChannelName);
	Stored.Reset(ValuesSI.Num());
	Stored.Append(ValuesSI.GetData(), ValuesSI.Num());
	CommandTimeouts.TouchChannel(ChannelName);
	return true;
}

bool FUERLPolicyRuntimeHost::SetChannelValuesUE(
	FName ChannelName,
	TConstArrayView<float> ValuesUE,
	FString& OutError)
{
	const TArray<FName>* Units = ChannelSIUnits.Find(ChannelName);
	TArray<float> ValuesSI;
	ValuesSI.SetNumUninitialized(ValuesUE.Num());
	for (int32 Index = 0; Index < ValuesUE.Num(); ++Index)
	{
		const FName SIUnit = (Units && Units->IsValidIndex(Index))
			? (*Units)[Index]
			: FName(TEXT("scalar"));
		ValuesSI[Index] = ConvertUEToSIValue(ValuesUE[Index], SIUnit);
	}
	return SetChannelValuesSI(ChannelName, ValuesSI, OutError);
}

void FUERLPolicyRuntimeHost::Tick(
	UWorld& World,
	AActor& Owner,
	float DeltaTime,
	bool bIsBootstrapTick,
	const FUERLPolicyRuntimeSettings& Settings)
{
	using namespace UERLPolicyRuntimeHostDetail;

	const FLifecycleGuard Guard{ LifecycleGeneration, bRunning, bFaulted, Controller };
	if (!Guard.IsActive() || bIsBootstrapTick != bBootstrapPending)
	{
		return;
	}

	if (USkeletalMeshComponent* Mesh = Controller.GetControlledMeshComponent())
	{
		Mesh->SyncComponentToRBPhysics();
	}

	if (!CheckWorldPauseAndTimeDilation(World, Owner, bIsBootstrapTick, bWarnedOwnerTimeDilation))
	{
		return;
	}

	const double GameDeltaSeconds = bIsBootstrapTick
		? 0.0 : FMath::Max(0.0, static_cast<double>(DeltaTime));
	AdvanceBlendRamps(static_cast<float>(GameDeltaSeconds), Settings);
	SyncStrengthScaleToController();
	if (!Guard.IsActive())
	{
		return;
	}

	StepAccumulator.AddGameDelta(GameDeltaSeconds);
	if (!DispatchCommandTimeouts(CommandTimeouts, GameDeltaSeconds, Settings.CommandTimeout, Callbacks, Guard))
	{
		return;
	}

	FString Error;
	FUERLSolverClockSnapshot Clock;
	FUERLControlStepAccumulator::FStepDecision StepDecision;
	const EClockAdvanceOutcome ClockOutcome = AdvanceAndEvaluateSolverClock(
		Controller,
		StepAccumulator,
		bIsBootstrapTick,
		bBootstrapPending,
		CachedTiming,
		Clock,
		StepDecision,
		Error);
	if (ClockOutcome == EClockAdvanceOutcome::Faulted)
	{
		Fault(Error);
		return;
	}
	if (ClockOutcome == EClockAdvanceOutcome::SkipTick)
	{
		return;
	}

	if (!DispatchPreStepCallbacks(StepDecision, Callbacks, Guard))
	{
		return;
	}

	const uint64 StepGeneration = LifecycleGeneration;
	const bool bStepOk = ExecuteControllerStep(
		Controller,
		LatchedCommandsSI,
		StepDecision.ObservationSeconds,
		Clock.LastDt,
		bIsBootstrapTick,
		ActionWeightRamp.Value(),
		Error);
	if (!bStepOk)
	{
		Fault(Error);
		return;
	}
	if (!Guard.IsUnchangedAndRunning(StepGeneration))
	{
		return;
	}

	UUERLPolicyAsset* CompletedNewAsset = CommitCompletedHotSwap(
		Controller,
		ActiveAsset,
		PendingSwitchAsset,
		CachedTiming,
		ActiveControlInterface,
		[this, &Settings]()
		{
			SyncLatchedChannelsToControlInterface(ActiveControlInterface);
			RebuildStateFieldCaches(Settings);
		});

	if (!DispatchContactTelemetry(
		bIsBootstrapTick,
		Controller.LastRawState(),
		CachedContactFields,
		Settings,
		Callbacks,
		StepGeneration,
		Guard))
	{
		return;
	}

	const bool bCompletedBootstrap = bBootstrapPending;
	if (!NotifyBehaviorSwitched(CompletedNewAsset, Callbacks, StepGeneration, Guard))
	{
		return;
	}

	bBootstrapPending = false;
	if (Callbacks.OnBootstrapTickEnableChanged)
	{
		Callbacks.OnBootstrapTickEnableChanged(false);
	}
	UpdateTelemetry(true);

	if (Settings.bEnableFallDetection && !bCompletedBootstrap)
	{
		FString FallReason;
		const bool bNowFallen = EvaluateDefaultFallCondition(Settings, FallReason);
		if (!HandleFallTransition(
			bNowFallen,
			Settings.bRagdollOnFall,
			bFallDetected,
			LatestTelemetry,
			FallReason,
			Callbacks,
			[this]() { SetActuatorStrengthScale(0.0f, 0.0f); },
			[this]() { RefreshRuntimeState(); },
			StepGeneration,
			Guard))
		{
			return;
		}
	}

	RefreshRuntimeState();
	StepAccumulator.ResetAccumulators();
}

void FUERLPolicyRuntimeHost::Fault(const FString& Error)
{
	if (bFaulted)
	{
		return;
	}
	bFaulted = true;
	bRunning = false;
	bBootstrapPending = false;
	RuntimeState = EUERLRobotState::Faulted;
	LatestTelemetry.State = RuntimeState;
	LastError = Error;
	UE_LOG(LogUERLPolicy, Error, TEXT("[UERLPolicyRuntimeHost] Fault: %s"), *Error);
	if (Callbacks.OnBootstrapTickEnableChanged)
	{
		Callbacks.OnBootstrapTickEnableChanged(false);
	}
	if (Callbacks.OnPrimaryTickEnableChanged)
	{
		Callbacks.OnPrimaryTickEnableChanged(false);
	}
	if (Callbacks.OnFault)
	{
		Callbacks.OnFault(Error);
	}
}

void FUERLPolicyRuntimeHost::RefreshSolverBaseline(UWorld& World)
{
	StepAccumulator.SetBaseline(INDEX_NONE, 0.0);
	FUERLSolverClockSnapshot Clock;
	FString Error;
	if (Controller.IsInitialized() && Controller.ReadCompletedSolverClock(Clock, Error))
	{
		StepAccumulator.SetBaseline(Clock.Frame, Clock.SolverTime);
		return;
	}
	if (ReadUERLSolverClock(World, Clock, Error))
	{
		StepAccumulator.SetBaseline(Clock.Frame, Clock.SolverTime);
	}
}

void FUERLPolicyRuntimeHost::RearmPolicyLoop(UWorld& World)
{
	++LifecycleGeneration;
	bRunning = true;
	bBootstrapPending = true;
	bFaulted = false;
	StepAccumulator.ResetAccumulators();
	RefreshSolverBaseline(World);
	ResetCommandAges();
	if (Callbacks.OnPrimaryTickEnableChanged)
	{
		Callbacks.OnPrimaryTickEnableChanged(true);
	}
	if (Callbacks.OnBootstrapTickEnableChanged)
	{
		Callbacks.OnBootstrapTickEnableChanged(true);
	}
	RefreshRuntimeState();
}

void FUERLPolicyRuntimeHost::ResetCommandAges()
{
	CommandTimeouts.Reset();
	for (const TPair<FName, TArray<float>>& Pair : LatchedCommandsSI)
	{
		CommandTimeouts.TouchChannel(Pair.Key);
	}
}

void FUERLPolicyRuntimeHost::RebuildStateFieldCaches(const FUERLPolicyRuntimeSettings& Settings)
{
	RootBodyPoseOffset = INDEX_NONE;
	RootLinVelOffset = INDEX_NONE;
	RootGroundClearanceOffset = INDEX_NONE;
	CachedContactFields.Reset();
	if (!Controller.IsInitialized())
	{
		return;
	}
	const FName RootBodyName = Controller.GetRootBodyName();
	const TArray<FUERLFieldDescriptor>& Fields = Controller.GetSelectedStateFields();
	TMap<FName, int32> ContactIndexByBody;
	int32 Offset = 0;
	for (const FUERLFieldDescriptor& Field : Fields)
	{
		if (Field.Observation.BodyName == RootBodyName)
		{
			if (Field.Observation.Type == EUERLObservationType::BodyPose && Field.Width >= 7)
			{
				RootBodyPoseOffset = Offset;
			}
			else if (Field.Observation.Type == EUERLObservationType::BodyLinearVelocity && Field.Width >= 3)
			{
				RootLinVelOffset = Offset;
			}
			else if (Field.Observation.Type == EUERLObservationType::GroundClearance && Field.Width >= 1)
			{
				RootGroundClearanceOffset = Offset;
			}
		}
		if (Field.Observation.Type == EUERLObservationType::Contact
			|| Field.Observation.Type == EUERLObservationType::ContactForce)
		{
			const FName BodyName = Field.Observation.BodyName;
			const bool bAllowed = Settings.MonitoredBones.IsEmpty() || Settings.MonitoredBones.Contains(BodyName);
			if (bAllowed && !BodyName.IsNone())
			{
				int32* ExistingIdx = ContactIndexByBody.Find(BodyName);
				FCachedContactEntry& Entry = ExistingIdx
					? CachedContactFields[*ExistingIdx]
					: CachedContactFields.AddDefaulted_GetRef();
				if (!ExistingIdx)
				{
					Entry.BoneName = BodyName;
					ContactIndexByBody.Add(BodyName, CachedContactFields.Num() - 1);
				}
				if (Field.Observation.Type == EUERLObservationType::Contact)
				{
					Entry.ContactOffset = Offset;
				}
				else
				{
					Entry.ForceOffset = Offset;
				}
			}
		}
		Offset += Field.Width;
	}
	for (FCachedContactEntry& Entry : CachedContactFields)
	{
		Entry.bUseForceThreshold = (Entry.ContactOffset == INDEX_NONE && Entry.ForceOffset != INDEX_NONE);
		Entry.bPreviousInContact = false;
	}
}

void FUERLPolicyRuntimeHost::SyncLatchedChannelsToControlInterface(const FUERLControlInterface& Control)
{
	UERLPolicyRuntimeHostDetail::PopulateChannelUnitsMap(Control, ChannelSIUnits);
	TArray<FName> StaleChannels;
	for (const TPair<FName, TArray<float>>& Pair : LatchedCommandsSI)
	{
		if (!Control.FindChannel(Pair.Key))
		{
			StaleChannels.Add(Pair.Key);
		}
	}
	for (const FName& ChannelName : StaleChannels)
	{
		LatchedCommandsSI.Remove(ChannelName);
		CommandTimeouts.RemoveChannel(ChannelName);
	}
}

void FUERLPolicyRuntimeHost::UpdateTelemetry(bool bUpdateFallState)
{
	LatestTelemetry.State = RuntimeState;
	LatestTelemetry.InferenceTimeMs = static_cast<float>(Controller.LastInferenceTimeMs());
	if (Controller.IsInitialized())
	{
		LatestTelemetry.ActiveTaskId = Controller.ActiveArtifact().TaskId();
		LatestTelemetry.ActiveRobotId = Controller.ActiveArtifact().RobotId();
	}
	const TArray<float>& RawState = Controller.LastRawState();
	if (RootBodyPoseOffset != INDEX_NONE && RootBodyPoseOffset + 7 <= RawState.Num())
	{
		const FQuat RootRot(
			RawState[RootBodyPoseOffset + 3],
			RawState[RootBodyPoseOffset + 4],
			RawState[RootBodyPoseOffset + 5],
			RawState[RootBodyPoseOffset + 6]);
		const FVector LocalUp = RootRot.GetNormalized().RotateVector(FVector::UpVector);
		const double CosTilt = FMath::Clamp(static_cast<double>(LocalUp.Z), -1.0, 1.0);
		LatestTelemetry.TiltAngleDegrees = static_cast<float>(FMath::RadiansToDegrees(FMath::Acos(CosTilt)));
	}
	if (RootLinVelOffset != INDEX_NONE && RootLinVelOffset + 3 <= RawState.Num())
	{
		const FVector VelMps(
			RawState[RootLinVelOffset + 0],
			RawState[RootLinVelOffset + 1],
			RawState[RootLinVelOffset + 2]);
		LatestTelemetry.SpeedCmPerSec = static_cast<float>(VelMps.Size() * 100.0);
	}
	if (RootGroundClearanceOffset != INDEX_NONE && RootGroundClearanceOffset < RawState.Num())
	{
		LatestTelemetry.BodyClearanceCm = RawState[RootGroundClearanceOffset] * 100.0f;
	}
	int32 ContactCount = 0;
	for (const FCachedContactEntry& Entry : CachedContactFields)
	{
		if (Entry.bPreviousInContact)
		{
			++ContactCount;
		}
	}
	LatestTelemetry.ActiveContactCount = ContactCount;
	if (bUpdateFallState)
	{
		LatestTelemetry.bFallDetected = bFallDetected;
	}
}

bool FUERLPolicyRuntimeHost::EvaluateDefaultFallCondition(
	const FUERLPolicyRuntimeSettings& Settings,
	FString& OutReason) const
{
	return EvaluateUERLDefaultFallCondition(
		RootBodyPoseOffset != INDEX_NONE,
		RootGroundClearanceOffset != INDEX_NONE,
		LatestTelemetry.TiltAngleDegrees,
		LatestTelemetry.BodyClearanceCm,
		Settings.FallTiltAngle,
		Settings.MinBodyClearanceCm,
		OutReason);
}

void FUERLPolicyRuntimeHost::AdvanceBlendRamps(float DeltaSeconds, const FUERLPolicyRuntimeSettings& Settings)
{
	ActionWeightRamp.SyncExternalProperty(Settings.ActionBlendWeight, 0.0f, 1.0f);
	ActionWeightRamp.Advance(DeltaSeconds);

	StrengthScaleRamp.SyncExternalProperty(Settings.ActuatorStrengthScale, 0.0f, 2.0f);
	StrengthScaleRamp.Advance(DeltaSeconds);
}

void FUERLPolicyRuntimeHost::SyncStrengthScaleToController()
{
	if (!Controller.IsInitialized())
	{
		return;
	}
	const float Desired = FMath::Clamp(StrengthScaleRamp.Value(), 0.0f, 2.0f);
	const bool bExactBoundarySnap = (Desired == 1.0f && AppliedStrengthScale != 1.0f)
		|| (Desired == 0.0f && AppliedStrengthScale != 0.0f);
	if (!bExactBoundarySnap && FMath::Abs(Desired - AppliedStrengthScale) <= 1.0e-4f)
	{
		return;
	}
	FString Error;
	if (!Controller.SetTorqueScale(Desired, Error))
	{
		Fault(Error);
		return;
	}
	AppliedStrengthScale = Desired;
}

void FUERLPolicyRuntimeHost::RefreshRuntimeState()
{
	if (bFaulted)
	{
		RuntimeState = EUERLRobotState::Faulted;
	}
	else if (!bRunning)
	{
		RuntimeState = EUERLRobotState::Idle;
	}
	else if (StrengthScaleRamp.Value() <= KINDA_SMALL_NUMBER)
	{
		RuntimeState = EUERLRobotState::Ragdoll;
	}
	else if (bFallDetected)
	{
		RuntimeState = EUERLRobotState::Fallen;
	}
	else
	{
		RuntimeState = EUERLRobotState::Active;
	}
	LatestTelemetry.State = RuntimeState;
}
