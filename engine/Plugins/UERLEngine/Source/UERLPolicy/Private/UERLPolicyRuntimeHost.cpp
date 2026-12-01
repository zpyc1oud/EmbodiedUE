#include "UERLPolicyRuntimeHost.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPolicyLog.h"
#include "UERLPolicyPhysicsGate.h"

namespace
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
}

float FUERLPolicyRuntimeHost::ConvertUEToSIValue(float ValueUE, FName SIUnit)
{
	static const FName UnitMetersPerSec(TEXT("m/s"));
	static const FName UnitRadPerSec(TEXT("rad/s"));
	static const FName UnitMeters(TEXT("m"));
	static const FName UnitRadians(TEXT("rad"));

	if (SIUnit == UnitMetersPerSec || SIUnit == UnitMeters)
	{
		return ValueUE / 100.0f;
	}
	if (SIUnit == UnitRadPerSec || SIUnit == UnitRadians)
	{
		return FMath::DegreesToRadians(ValueUE);
	}
	return ValueUE;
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
	PopulateChannelUnitsMap(Control, ChannelSIUnits);

	for (const FUERLControlChannelSpec& Spec : Control.Channels)
	{
		LatchedCommandsSI.Add(Spec.Name, ResolveChannelDefaultValuesSI(Asset, Spec));
		CommandAges.Add(Spec.Name, 0.0);
	}
	TimedOutChannels.Reset();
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
	CommandAges.Reset();
	TimedOutChannels.Reset();
	PopulateDefaultCommandsFromAsset(PolicyAsset, Controller.ActiveArtifact());
	RebuildStateFieldCaches(Settings);

	const float ClampedWeight = FMath::Clamp(Settings.ActionBlendWeight, 0.0f, 1.0f);
	LastSyncedActionWeightProp = ClampedWeight;
	if (Settings.BlendInTime > 0.0f)
	{
		StartActionWeight = 0.0f;
		TargetActionWeight = ClampedWeight;
		EffectiveActionWeight = 0.0f;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = Settings.BlendInTime;
	}
	else
	{
		StartActionWeight = ClampedWeight;
		TargetActionWeight = ClampedWeight;
		EffectiveActionWeight = ClampedWeight;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = 0.0f;
	}

	const float ClampedStrength = FMath::Clamp(Settings.ActuatorStrengthScale, 0.0f, 2.0f);
	LastSyncedStrengthProp = ClampedStrength;
	StartStrengthScale = ClampedStrength;
	TargetStrengthScale = ClampedStrength;
	EffectiveStrengthScale = ClampedStrength;
	StrengthBlendElapsed = 0.0f;
	StrengthBlendDuration = 0.0f;
	AppliedStrengthScale = 1.0f;
	if (EffectiveStrengthScale != 1.0f)
	{
		if (!Controller.SetTorqueScale(EffectiveStrengthScale, OutError))
		{
			Controller.Shutdown();
			Fault(OutError);
			return false;
		}
		AppliedStrengthScale = EffectiveStrengthScale;
	}

	RearmPolicyLoop(World);
	UpdateTelemetry(false);
	return true;
}

void FUERLPolicyRuntimeHost::Stop()
{
	if (!bRunning && !Controller.IsInitialized() && !bFaulted)
	{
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
	LastSolverFrame = INDEX_NONE;
	LastSolverTime = 0.0;
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
	ActiveAsset.Reset();
	PendingSwitchAsset.Reset();
	ActiveControlInterface.Reset();
	ChannelSIUnits.Reset();
	LatchedCommandsSI.Reset();
	CommandAges.Reset();
	TimedOutChannels.Reset();
	CachedContactFields.Reset();
	if (Callbacks.OnBootstrapTickEnableChanged)
	{
		Callbacks.OnBootstrapTickEnableChanged(false);
	}
	if (Callbacks.OnPrimaryTickEnableChanged)
	{
		Callbacks.OnPrimaryTickEnableChanged(false);
	}
	Controller.Shutdown();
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
	if (!ActiveAsset.IsValid() || !SameSkeletalMeshAsset(ActiveAsset->TargetMesh, NewAsset.TargetMesh))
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
			LatchedCommandsSI.Add(Spec.Name, ResolveChannelDefaultValuesSI(NewAsset, Spec));
			CommandAges.Add(Spec.Name, 0.0);
		}
	}

	FUERLPolicyControllerConfig NewConfig;
	NewConfig.AssetPath = NewAsset.TargetMesh->GetPathName();
	NewConfig.GroundOrigin = Owner.GetActorLocation();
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
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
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
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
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
	const float Clamped = FMath::Clamp(Weight, 0.0f, 1.0f);
	LastSyncedActionWeightProp = Clamped;
	if (!FMath::IsFinite(BlendDurationSeconds) || BlendDurationSeconds <= 0.0f)
	{
		EffectiveActionWeight = Clamped;
		StartActionWeight = Clamped;
		TargetActionWeight = Clamped;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = 0.0f;
	}
	else
	{
		StartActionWeight = EffectiveActionWeight;
		TargetActionWeight = Clamped;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = BlendDurationSeconds;
	}
}

void FUERLPolicyRuntimeHost::SetActuatorStrengthScale(float Scale, float BlendDurationSeconds)
{
	const float Clamped = FMath::Clamp(Scale, 0.0f, 2.0f);
	LastSyncedStrengthProp = Clamped;
	if (!FMath::IsFinite(BlendDurationSeconds) || BlendDurationSeconds <= 0.0f)
	{
		EffectiveStrengthScale = Clamped;
		StartStrengthScale = Clamped;
		TargetStrengthScale = Clamped;
		StrengthBlendElapsed = 0.0f;
		StrengthBlendDuration = 0.0f;
		SyncStrengthScaleToController();
	}
	else
	{
		StartStrengthScale = EffectiveStrengthScale;
		TargetStrengthScale = Clamped;
		StrengthBlendElapsed = 0.0f;
		StrengthBlendDuration = BlendDurationSeconds;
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
	CommandAges.Add(ChannelName, 0.0);
	TimedOutChannels.Remove(ChannelName);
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
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		return;
	}
	if ((bIsBootstrapTick && !bBootstrapPending) || (!bIsBootstrapTick && bBootstrapPending))
	{
		return;
	}

	if (USkeletalMeshComponent* Mesh = Controller.GetControlledMeshComponent())
	{
		Mesh->SyncComponentToRBPhysics();
	}

	if (!bIsBootstrapTick)
	{
		const AWorldSettings* WorldSettings = World.GetWorldSettings();
		if (World.IsPaused() || (WorldSettings && WorldSettings->GetEffectiveTimeDilation() <= 0.0f))
		{
			return;
		}
		if (!bWarnedOwnerTimeDilation && !FMath::IsNearlyEqual(Owner.CustomTimeDilation, 1.0f, 1.0e-5f))
		{
			bWarnedOwnerTimeDilation = true;
			UE_LOG(LogUERLPolicy, Warning,
				TEXT("[UERLPolicyRuntimeHost] Owner '%s' CustomTimeDilation=%.4f != 1.0; Chaos solver is unaffected by Actor CustomTimeDilation, so policy control remains anchored to SolverTime."),
				*Owner.GetName(), Owner.CustomTimeDilation);
		}
	}

	const double GameDeltaSeconds = bIsBootstrapTick
		? 0.0 : FMath::Max(0.0, static_cast<double>(DeltaTime));
	AdvanceBlendRamps(static_cast<float>(GameDeltaSeconds), Settings);
	SyncStrengthScaleToController();
	if (!bRunning || bFaulted || !Controller.IsInitialized())
	{
		return;
	}

	AccumulatedGameSeconds += GameDeltaSeconds;
	TArray<TPair<FName, double>> NewlyTimedOut;
	for (TPair<FName, double>& Age : CommandAges)
	{
		Age.Value += GameDeltaSeconds;
		if (Settings.CommandTimeout > 0.0f
			&& Age.Value >= static_cast<double>(Settings.CommandTimeout)
			&& !TimedOutChannels.Contains(Age.Key))
		{
			TimedOutChannels.Add(Age.Key);
			NewlyTimedOut.Emplace(Age.Key, Age.Value);
		}
	}
	for (const TPair<FName, double>& TimedOut : NewlyTimedOut)
	{
		const uint64 CallbackGen = LifecycleGeneration;
		if (Callbacks.OnCommandTimeout)
		{
			Callbacks.OnCommandTimeout(TimedOut.Key, static_cast<float>(TimedOut.Value));
		}
		if (CallbackGen != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
	}

	FString Error;
	FUERLSolverClockSnapshot Clock;
	if (!Controller.ReadCompletedSolverClock(Clock, Error))
	{
		Fault(Error);
		return;
	}
	if (!bIsBootstrapTick)
	{
		if (LastSolverFrame != INDEX_NONE && Clock.Frame <= LastSolverFrame)
		{
			return;
		}
		const int32 PreviousFrame = LastSolverFrame;
		const double PhysicsSeconds = PreviousFrame == INDEX_NONE
			? Clock.LastDt
			: Clock.SolverTime - LastSolverTime;
		LastSolverFrame = Clock.Frame;
		LastSolverTime = Clock.SolverTime;
		if (!FMath::IsFinite(PhysicsSeconds) || PhysicsSeconds <= 0.0)
		{
			return;
		}
		if (!FMath::IsFinite(Clock.LastDt) || Clock.LastDt <= 0.0)
		{
			Fault(TEXT("completed solver clock has a non-positive last solver-step dt"));
			return;
		}
		AccumulatedPhysicsSeconds += PhysicsSeconds;
	}

	const double MinimumWindow = CachedTiming.DtMin();
	const double MaximumWindow = CachedTiming.DtMax();
	const double TimingTolerance = FMath::Max(1.0e-7, MaximumWindow * 1.0e-5);
	if (!bBootstrapPending && AccumulatedPhysicsSeconds < MinimumWindow - TimingTolerance)
	{
		return;
	}

	const double ObservationSeconds = bBootstrapPending
		? MinimumWindow
		: FMath::Clamp(AccumulatedPhysicsSeconds, MinimumWindow, MaximumWindow);
	const bool bControlOverrun = !bBootstrapPending
		&& (AccumulatedPhysicsSeconds > MaximumWindow + TimingTolerance
			|| AccumulatedGameSeconds > MaximumWindow + TimingTolerance);
	if (bControlOverrun)
	{
		const uint64 CallbackGen = LifecycleGeneration;
		if (Callbacks.OnOverrun)
		{
			Callbacks.OnOverrun(
				static_cast<float>(AccumulatedGameSeconds),
				static_cast<float>(AccumulatedPhysicsSeconds),
				static_cast<float>(ObservationSeconds));
		}
		if (CallbackGen != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
	}

	if (Callbacks.OnPreControlStep)
	{
		const uint64 CallbackGen = LifecycleGeneration;
		Callbacks.OnPreControlStep(static_cast<float>(ObservationSeconds));
		if (CallbackGen != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
	}

	FUERLPolicyCommands Commands;
	for (const TPair<FName, TArray<float>>& Pair : LatchedCommandsSI)
	{
		Commands.Set(Pair.Key, Pair.Value);
	}
	FUERLControlTiming ControlTiming;
	ControlTiming.ObservationDtSeconds = ObservationSeconds;
	ControlTiming.LastSolverStepSeconds = bIsBootstrapTick ? 0.0 : Clock.LastDt;

	const uint64 StepGeneration = LifecycleGeneration;
	bool bStepOk = false;
	if (EffectiveActionWeight != 1.0f)
	{
		auto ModifierLambda = [this](TArray<float>& InOutTargets, FString& ModifierError) -> bool
		{
			(void)ModifierError;
			const TArray<float>& Baseline = Controller.BaselineActuatorTargets();
			const int32 Count = FMath::Min(InOutTargets.Num(), Baseline.Num());
			for (int32 Index = 0; Index < Count; ++Index)
			{
				InOutTargets[Index] = FMath::Lerp(Baseline[Index], InOutTargets[Index], EffectiveActionWeight);
			}
			return true;
		};
		const TFunctionRef<bool(TArray<float>&, FString&)> ModifierRef(ModifierLambda);
		bStepOk = Controller.Step(Commands, ControlTiming, Error, false, bIsBootstrapTick, &ModifierRef);
	}
	else
	{
		bStepOk = Controller.Step(Commands, ControlTiming, Error, false, bIsBootstrapTick, nullptr);
	}
	if (!bStepOk)
	{
		Fault(Error);
		return;
	}
	if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted)
	{
		return;
	}

	const bool bHotSwapFinished = Controller.ConsumeHotSwapCompleted();
	UUERLPolicyAsset* CompletedNewAsset = nullptr;
	if (bHotSwapFinished)
	{
		CompletedNewAsset = PendingSwitchAsset.Get();
		if (CompletedNewAsset)
		{
			ActiveAsset = CompletedNewAsset;
		}
		PendingSwitchAsset.Reset();
		CachedTiming = Controller.ActiveTiming();
		ActiveControlInterface = Controller.ActiveArtifact().ControlInterface();
		SyncLatchedChannelsToControlInterface(ActiveControlInterface);
		RebuildStateFieldCaches(Settings);
	}

	if (!bIsBootstrapTick && !CachedContactFields.IsEmpty())
	{
		const TArray<float>& RawState = Controller.LastRawState();
		for (FCachedContactEntry& Entry : CachedContactFields)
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
					if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
					{
						return;
					}
				}
			}
		}
	}

	const bool bCompletedBootstrap = bBootstrapPending;
	if (bHotSwapFinished && CompletedNewAsset && Callbacks.OnBehaviorSwitched)
	{
		Callbacks.OnBehaviorSwitched(CompletedNewAsset);
		if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
		{
			return;
		}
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
		const bool bWasFallen = bFallDetected;
		bFallDetected = bNowFallen;
		LatestTelemetry.bFallDetected = bNowFallen;
		if (!bWasFallen && bNowFallen)
		{
			if (Settings.bRagdollOnFall)
			{
				SetActuatorStrengthScale(0.0f, 0.0f);
			}
			RefreshRuntimeState();
			if (Callbacks.OnFallen)
			{
				Callbacks.OnFallen(
					FallReason,
					LatestTelemetry.TiltAngleDegrees,
					LatestTelemetry.BodyClearanceCm);
				if (StepGeneration != LifecycleGeneration || !bRunning || bFaulted || !Controller.IsInitialized())
				{
					return;
				}
			}
		}
	}

	RefreshRuntimeState();
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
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
	LastSolverFrame = INDEX_NONE;
	LastSolverTime = 0.0;
	FUERLSolverClockSnapshot Clock;
	FString Error;
	if (Controller.IsInitialized() && Controller.ReadCompletedSolverClock(Clock, Error))
	{
		LastSolverFrame = Clock.Frame;
		LastSolverTime = Clock.SolverTime;
		return;
	}
	if (ReadUERLSolverClock(World, Clock, Error))
	{
		LastSolverFrame = Clock.Frame;
		LastSolverTime = Clock.SolverTime;
	}
}

void FUERLPolicyRuntimeHost::RearmPolicyLoop(UWorld& World)
{
	++LifecycleGeneration;
	bRunning = true;
	bBootstrapPending = true;
	bFaulted = false;
	AccumulatedPhysicsSeconds = 0.0;
	AccumulatedGameSeconds = 0.0;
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
	for (const TPair<FName, TArray<float>>& Pair : LatchedCommandsSI)
	{
		CommandAges.Add(Pair.Key, 0.0);
	}
	TimedOutChannels.Reset();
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
	PopulateChannelUnitsMap(Control, ChannelSIUnits);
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
		CommandAges.Remove(ChannelName);
		TimedOutChannels.Remove(ChannelName);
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
	if (RootBodyPoseOffset != INDEX_NONE && LatestTelemetry.TiltAngleDegrees > Settings.FallTiltAngle)
	{
		OutReason = FString::Printf(
			TEXT("Tilt angle %.1f deg exceeded %.1f deg"),
			LatestTelemetry.TiltAngleDegrees,
			Settings.FallTiltAngle);
		return true;
	}
	if (Settings.MinBodyClearanceCm > 0.0f
		&& RootGroundClearanceOffset != INDEX_NONE
		&& LatestTelemetry.BodyClearanceCm < Settings.MinBodyClearanceCm)
	{
		OutReason = FString::Printf(
			TEXT("Body clearance %.1f cm dropped below %.1f cm"),
			LatestTelemetry.BodyClearanceCm,
			Settings.MinBodyClearanceCm);
		return true;
	}
	return false;
}

void FUERLPolicyRuntimeHost::AdvanceBlendRamps(float DeltaSeconds, const FUERLPolicyRuntimeSettings& Settings)
{
	const float ClampedActionProp = FMath::Clamp(Settings.ActionBlendWeight, 0.0f, 1.0f);
	if (ClampedActionProp != LastSyncedActionWeightProp)
	{
		LastSyncedActionWeightProp = ClampedActionProp;
		StartActionWeight = ClampedActionProp;
		TargetActionWeight = ClampedActionProp;
		EffectiveActionWeight = ClampedActionProp;
		ActionWeightBlendElapsed = 0.0f;
		ActionWeightBlendDuration = 0.0f;
	}
	if (ActionWeightBlendDuration > 0.0f)
	{
		ActionWeightBlendElapsed += FMath::Max(0.0f, DeltaSeconds);
		const float Alpha = FMath::Clamp(ActionWeightBlendElapsed / ActionWeightBlendDuration, 0.0f, 1.0f);
		EffectiveActionWeight = FMath::Lerp(StartActionWeight, TargetActionWeight, FMath::SmoothStep(0.0f, 1.0f, Alpha));
		if (Alpha >= 1.0f)
		{
			EffectiveActionWeight = TargetActionWeight;
			ActionWeightBlendDuration = 0.0f;
			ActionWeightBlendElapsed = 0.0f;
		}
		LastSyncedActionWeightProp = EffectiveActionWeight;
	}

	const float ClampedStrengthProp = FMath::Clamp(Settings.ActuatorStrengthScale, 0.0f, 2.0f);
	if (ClampedStrengthProp != LastSyncedStrengthProp)
	{
		LastSyncedStrengthProp = ClampedStrengthProp;
		StartStrengthScale = ClampedStrengthProp;
		TargetStrengthScale = ClampedStrengthProp;
		EffectiveStrengthScale = ClampedStrengthProp;
		StrengthBlendElapsed = 0.0f;
		StrengthBlendDuration = 0.0f;
	}
	if (StrengthBlendDuration > 0.0f)
	{
		StrengthBlendElapsed += FMath::Max(0.0f, DeltaSeconds);
		const float Alpha = FMath::Clamp(StrengthBlendElapsed / StrengthBlendDuration, 0.0f, 1.0f);
		EffectiveStrengthScale = FMath::Lerp(StartStrengthScale, TargetStrengthScale, FMath::SmoothStep(0.0f, 1.0f, Alpha));
		if (Alpha >= 1.0f)
		{
			EffectiveStrengthScale = TargetStrengthScale;
			StrengthBlendDuration = 0.0f;
			StrengthBlendElapsed = 0.0f;
		}
		LastSyncedStrengthProp = EffectiveStrengthScale;
	}
}

void FUERLPolicyRuntimeHost::SyncStrengthScaleToController()
{
	if (!Controller.IsInitialized())
	{
		return;
	}
	const float Desired = FMath::Clamp(EffectiveStrengthScale, 0.0f, 2.0f);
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
	else if (EffectiveStrengthScale <= KINDA_SMALL_NUMBER)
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
