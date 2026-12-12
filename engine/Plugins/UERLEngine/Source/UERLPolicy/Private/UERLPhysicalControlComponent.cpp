#include "UERLPhysicalControlComponent.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "UERLPolicyLog.h"
#include "UERLPolicyRuntimeHost.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

UUERLPhysicalControlComponent::UUERLPhysicalControlComponent()
	: Host(MakePimpl<FUERLPolicyRuntimeHost>())
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = false;
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
	PrimaryComponentTick.TickInterval = 0.0f;

	BootstrapTickFunction.bCanEverTick = true;
	BootstrapTickFunction.bStartWithTickEnabled = false;
	BootstrapTickFunction.TickGroup = TG_PrePhysics;

	bAutoActivate = true;
}

UUERLPhysicalControlComponent::~UUERLPhysicalControlComponent()
{
	if (Host.IsValid())
	{
		Host->ShutdownWithoutCallbacks();
	}
}

void UUERLPhysicalControlComponent::RegisterComponentTickFunctions(bool bRegister)
{
	Super::RegisterComponentTickFunctions(bRegister);
	if (bRegister)
	{
		if (SetupActorComponentTickFunction(&BootstrapTickFunction))
		{
			BootstrapTickFunction.Target = this;
		}
	}
	else if (BootstrapTickFunction.IsTickFunctionRegistered())
	{
		BootstrapTickFunction.UnRegisterTickFunction();
	}
}

void UUERLPhysicalControlComponent::SetComponentTickEnabled(bool bEnabled)
{
	Super::SetComponentTickEnabled(bEnabled);
	BootstrapTickFunction.SetTickFunctionEnable(bEnabled && Host.IsValid() && Host->IsBootstrapPending());
}

void UUERLPhysicalControlComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (Host.IsValid())
	{
		Host->Stop();
	}
	Super::EndPlay(EndPlayReason);
}

FUERLPolicyRuntimeSettings UUERLPhysicalControlComponent::BuildRuntimeSettings() const
{
	FUERLPolicyRuntimeSettings Settings;
	Settings.GroundTraceChannel = UEngineTypes::ConvertToCollisionChannel(GroundTraceChannel);
	Settings.ActionBlendWeight = ActionBlendWeight;
	Settings.ActuatorStrengthScale = ActuatorStrengthScale;
	Settings.BlendInTime = BlendInTime;
	Settings.CommandTimeout = CommandTimeout;
	Settings.bStrictPhysicsTimingCheck = bStrictPhysicsTimingCheck;
	Settings.bEnableFallDetection = bEnableFallDetection;
	Settings.FallTiltAngle = FallTiltAngle;
	Settings.MinBodyClearanceCm = MinBodyClearance;
	Settings.bRagdollOnFall = bRagdollOnFall;
	Settings.bEnableContactEvents = bEnableContactEvents;
	Settings.ContactImpactThreshold = ContactImpactThreshold;
	Settings.MonitoredBones = MonitoredBones;
	return Settings;
}

FUERLPolicyRuntimeCallbacks UUERLPhysicalControlComponent::BuildRuntimeCallbacks()
{
	FUERLPolicyRuntimeCallbacks Callbacks;
	Callbacks.OnFallen = [this](const FString& Reason, float TiltDeg, float ClearanceCm)
	{
		if (bRagdollOnFall)
		{
			ActuatorStrengthScale = 0.0f;
		}
		OnRobotFallen.Broadcast(Reason, TiltDeg, ClearanceCm);
	};
	Callbacks.OnFootContactChanged = [this](FName BoneName, bool bInContact, float ForceN)
	{
		OnFootContactChanged.Broadcast(BoneName, bInContact, ForceN);
	};
	Callbacks.OnBehaviorSwitched = [this](UUERLPolicyAsset* NewAsset)
	{
		PolicyAsset = NewAsset;
		OnBehaviorSwitched.Broadcast(NewAsset);
	};
	Callbacks.OnFault = [this](const FString& FaultError)
	{
		SetActiveFlag(false);
		OnPolicyFault.Broadcast(FaultError);
	};
	Callbacks.OnOverrun = [this](float GameSec, float PhysSec, float ObsSec)
	{
		OnControlStepOverrun.Broadcast(GameSec, PhysSec, ObsSec);
	};
	Callbacks.OnCommandTimeout = [this](FName Channel, float Elapsed)
	{
		OnCommandTimeout.Broadcast(Channel, Elapsed);
	};
	Callbacks.OnBootstrapTickEnableChanged = [this](bool bEnabled)
	{
		BootstrapTickFunction.SetTickFunctionEnable(bEnabled);
	};
	Callbacks.OnPrimaryTickEnableChanged = [this](bool bEnabled)
	{
		Super::SetComponentTickEnabled(bEnabled);
	};
	return Callbacks;
}

void UUERLPhysicalControlComponent::Activate(bool bReset)
{
	if (bReset && Host.IsValid() && Host->IsRunning())
	{
		Host->Stop();
	}
	if (Host.IsValid() && Host->IsRunning())
	{
		SetActiveFlag(true);
		return;
	}
	if (!PolicyAsset)
	{
		UE_LOG(LogUERLPolicy, Warning,
			TEXT("[UUERLPhysicalControlComponent] Activate skipped on '%s': PolicyAsset is not assigned."),
			*GetNameSafe(GetOwner()));
		SetActiveFlag(false);
		return;
	}

	UWorld* World = GetWorld();
	AActor* Owner = GetOwner();
	if (!World || !Owner)
	{
		SetActiveFlag(false);
		return;
	}

	const FUERLPolicyRuntimeCallbacks Callbacks = BuildRuntimeCallbacks();
	FString Error;
	if (!PolicyAsset->TargetMesh)
	{
		Error = TEXT("PolicyAsset has no TargetMesh assigned");
		Host->FailActivation(Error, Callbacks);
		return;
	}

	USkeletalMeshComponent* ResolvedMesh = FUERLPolicyRuntimeHost::ResolveOwnerMesh(
		*Owner, TargetMesh, *PolicyAsset->TargetMesh, Error);
	if (!ResolvedMesh)
	{
		Host->FailActivation(Error, Callbacks);
		return;
	}

	if (!Host->Start(*World, *Owner, *ResolvedMesh, *PolicyAsset, BuildRuntimeSettings(), Callbacks, Error))
	{
		SetActiveFlag(false);
		return;
	}

	Super::Activate(bReset);
	SetActiveFlag(true);
}

void UUERLPhysicalControlComponent::Deactivate()
{
	if (Host.IsValid())
	{
		Host->Stop();
	}
	Super::Deactivate();
}

void UUERLPhysicalControlComponent::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	if (ThisTickFunction == &BootstrapTickFunction
		&& ThisTickFunction->GetActualTickGroup() != TG_PrePhysics)
	{
		return;
	}
	if (!Host.IsValid() || !Host->IsRunning())
	{
		return;
	}
	UWorld* World = GetWorld();
	AActor* Owner = GetOwner();
	if (!World || !Owner)
	{
		return;
	}
	const bool bBootstrapTick = (ThisTickFunction == &BootstrapTickFunction)
		|| (ThisTickFunction == nullptr && Host->IsBootstrapPending());
	Host->Tick(*World, *Owner, DeltaTime, bBootstrapTick, BuildRuntimeSettings());

	if (Host->IsRunning())
	{
		ActuatorStrengthScale = Host->GetEffectiveActuatorStrength();
		ActionBlendWeight = Host->GetEffectiveActionWeight();
	}
}

bool UUERLPhysicalControlComponent::SwitchBehavior(UUERLPolicyAsset* NewBehavior, float BlendTime)
{
	if (!Host.IsValid() || !NewBehavior || !GetWorld() || !GetOwner())
	{
		return false;
	}
	const float EffectiveBlend = BlendTime < 0.0f ? BehaviorBlendTime : BlendTime;
	FString Error;
	return Host->SwitchBehavior(*GetWorld(), *GetOwner(), *NewBehavior, EffectiveBlend, BuildRuntimeSettings(), Error);
}

bool UUERLPhysicalControlComponent::ResetPose()
{
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->ResetPose(Error);
}

bool UUERLPhysicalControlComponent::SoftReset()
{
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->SoftReset(Error);
}

void UUERLPhysicalControlComponent::SetActuatorStrengthScale(float NewScale, float BlendTime)
{
	ActuatorStrengthScale = FMath::Clamp(NewScale, 0.0f, 2.0f);
	if (Host.IsValid())
	{
		Host->SetActuatorStrengthScale(ActuatorStrengthScale, BlendTime);
	}
}

void UUERLPhysicalControlComponent::SetActionBlendWeight(float NewWeight, float BlendTime)
{
	ActionBlendWeight = FMath::Clamp(NewWeight, 0.0f, 1.0f);
	if (Host.IsValid())
	{
		Host->SetActionBlendWeight(ActionBlendWeight, BlendTime);
	}
}

bool UUERLPhysicalControlComponent::SetChannelValues(FName ChannelName, const TArray<float>& Values)
{
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->SetChannelValuesUE(ChannelName, Values, Error);
}

bool UUERLPhysicalControlComponent::SetChannelScalar(FName ChannelName, float Value)
{
	const float Arr[1] = { Value };
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->SetChannelValuesUE(ChannelName, Arr, Error);
}

bool UUERLPhysicalControlComponent::SetChannelVector2D(FName ChannelName, FVector2D Value)
{
	const float Arr[2] = { static_cast<float>(Value.X), static_cast<float>(Value.Y) };
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->SetChannelValuesUE(ChannelName, Arr, Error);
}

bool UUERLPhysicalControlComponent::SetChannelVector(FName ChannelName, FVector Value)
{
	const float Arr[3] = { static_cast<float>(Value.X), static_cast<float>(Value.Y), static_cast<float>(Value.Z) };
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->SetChannelValuesUE(ChannelName, Arr, Error);
}

EUERLRobotState UUERLPhysicalControlComponent::GetRobotState() const
{
	return Host.IsValid() ? Host->GetState() : EUERLRobotState::Idle;
}

FUERLRobotTelemetry UUERLPhysicalControlComponent::GetTelemetry() const
{
	return Host.IsValid() ? Host->GetTelemetry() : FUERLRobotTelemetry();
}

FString UUERLPhysicalControlComponent::GetLastError() const
{
	return Host.IsValid() ? Host->GetLastError() : FString();
}

UUERLPolicyAsset* UUERLPhysicalControlComponent::GetActiveBehavior() const
{
	if (Host.IsValid() && Host->GetActiveAsset())
	{
		return Host->GetActiveAsset();
	}
	return PolicyAsset;
}

FUERLPolicyController& UUERLPhysicalControlComponent::GetPolicyController()
{
	return Host->GetController();
}

const FUERLPolicyController& UUERLPhysicalControlComponent::GetPolicyController() const
{
	return Host->GetController();
}

#if WITH_EDITOR
EDataValidationResult UUERLPhysicalControlComponent::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);
	if (!PolicyAsset)
	{
		Context.AddWarning(FText::FromString(TEXT("UUERLPhysicalControlComponent has no PolicyAsset assigned.")));
		return CombineDataValidationResults(Result, EDataValidationResult::Valid);
	}
	FString Error;
	if (!PolicyAsset->ValidateForDeployment(Error))
	{
		Context.AddError(FText::FromString(FString::Printf(
			TEXT("Assigned PolicyAsset '%s' failed validation: %s"),
			*PolicyAsset->GetPathName(),
			*Error)));
		Result = EDataValidationResult::Invalid;
		return Result;
	}
	if (TargetMesh && PolicyAsset->TargetMesh && TargetMesh->GetSkeletalMeshAsset() != PolicyAsset->TargetMesh)
	{
		Context.AddError(FText::FromString(FString::Printf(
			TEXT("TargetMesh '%s' uses SkeletalMesh '%s' instead of PolicyAsset TargetMesh '%s'."),
			*TargetMesh->GetName(),
			*GetPathNameSafe(TargetMesh->GetSkeletalMeshAsset()),
			*PolicyAsset->TargetMesh->GetPathName())));
		Result = EDataValidationResult::Invalid;
	}
	if (const ACharacter* CharOwner = Cast<ACharacter>(GetOwner()))
	{
		if (PolicyAsset->Overview.bFloatingBase && PolicyAsset->TargetMesh)
		{
			const USkeletalMeshComponent* CharMesh = CharOwner->GetMesh();
			const bool bTargetsPrimaryMesh = (TargetMesh == CharMesh)
				|| (!TargetMesh && CharMesh && CharMesh->GetSkeletalMeshAsset() == PolicyAsset->TargetMesh);
			if (bTargetsPrimaryMesh)
			{
				Context.AddWarning(FText::FromString(TEXT(
					"PolicyAsset is floating-base and targets ACharacter's primary Mesh, which can fight "
					"UCharacterMovementComponent. Target a dedicated attached mechanism mesh or use AUERLRobotPawn.")));
			}
		}
	}
	return CombineDataValidationResults(Result, EDataValidationResult::Valid);
}
#endif
