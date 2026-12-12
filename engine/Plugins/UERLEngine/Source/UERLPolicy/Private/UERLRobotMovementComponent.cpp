#include "UERLRobotMovementComponent.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "UERLPolicyLog.h"
#include "UERLPolicyRuntimeHost.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

namespace
{
	constexpr float DefaultHeadingGainPerSec = 2.0f;
}

UUERLRobotMovementComponent::UUERLRobotMovementComponent()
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
	NavMovementProperties.bUseAccelerationForPaths = true;
	NavMovementProperties.bUpdateNavAgentWithOwnersCollision = false;
	NavAgentProps.bCanWalk = true;
	NavAgentProps.AgentRadius = 35.0f;
	NavAgentProps.AgentHeight = 50.0f;
}

UUERLRobotMovementComponent::~UUERLRobotMovementComponent()
{
	if (Host.IsValid())
	{
		Host->ShutdownWithoutCallbacks();
	}
}

void UUERLRobotMovementComponent::RegisterComponentTickFunctions(bool bRegister)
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

void UUERLRobotMovementComponent::SetComponentTickEnabled(bool bEnabled)
{
	Super::SetComponentTickEnabled(bEnabled);
	BootstrapTickFunction.SetTickFunctionEnable(bEnabled && Host.IsValid() && Host->IsBootstrapPending());
}

void UUERLRobotMovementComponent::BeginPlay()
{
	Super::BeginPlay();
	if (!UpdatedComponent && GetOwner())
	{
		if (USkeletalMeshComponent* RootMesh = Cast<USkeletalMeshComponent>(GetOwner()->GetRootComponent()))
		{
			SetUpdatedComponent(RootMesh);
		}
	}
}

void UUERLRobotMovementComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (Host.IsValid())
	{
		Host->Stop();
	}
	Super::EndPlay(EndPlayReason);
}

void UUERLRobotMovementComponent::SetUpdatedComponent(USceneComponent* NewUpdatedComponent)
{
	Super::SetUpdatedComponent(NewUpdatedComponent);
	ControlledMesh = Cast<USkeletalMeshComponent>(UpdatedComponent);
}

FUERLPolicyRuntimeSettings UUERLRobotMovementComponent::BuildRuntimeSettings() const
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

FUERLPolicyRuntimeCallbacks UUERLRobotMovementComponent::BuildRuntimeCallbacks()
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
		DefaultBehavior = NewAsset;
		bWarnedCustomPolicyInStandardMode = false;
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
	Callbacks.OnPreControlStep = [this](float StepDt)
	{
		UpdateLocomotionCommandForStep(StepDt);
	};
	return Callbacks;
}

USkeletalMeshComponent* UUERLRobotMovementComponent::ResolveControlledSkeletalMesh(FString& OutError) const
{
	OutError.Reset();
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		OutError = TEXT("UUERLRobotMovementComponent has no owning Actor");
		return nullptr;
	}
	if (Owner->IsA<ACharacter>() || Owner->FindComponentByClass<UCharacterMovementComponent>() != nullptr)
	{
		OutError = FString::Printf(
			TEXT("Host conflict on '%s': UUERLRobotMovementComponent cannot coexist with ACharacter / UCharacterMovementComponent "
				"(Capsule root owns character locomotion). Choose one path: "
				"(1) subclass AUERLRobotPawn for an autonomous physical robot Pawn, or "
				"(2) use UUERLPhysicalControlComponent with TargetMesh to drive a local mechanism while the Character keeps its movement."),
			*Owner->GetName());
		return nullptr;
	}
	if (!DefaultBehavior || !DefaultBehavior->TargetMesh)
	{
		OutError = TEXT("UUERLRobotMovementComponent requires DefaultBehavior with a valid TargetMesh");
		return nullptr;
	}
	USkeletalMeshComponent* RootMesh = Cast<USkeletalMeshComponent>(Owner->GetRootComponent());
	if (!RootMesh)
	{
		const FString RootClassName = Owner->GetRootComponent()
			? Owner->GetRootComponent()->GetClass()->GetName()
			: TEXT("none");
		OutError = FString::Printf(
			TEXT("Owner '%s' RootComponent is '%s' instead of USkeletalMeshComponent. "
				"Use AUERLRobotPawn for an autonomous physical robot Pawn, or UUERLPhysicalControlComponent for a local/attached mechanism."),
			*Owner->GetName(),
			*RootClassName);
		return nullptr;
	}
	return FUERLPolicyRuntimeHost::ResolveOwnerMesh(*Owner, RootMesh, *DefaultBehavior->TargetMesh, OutError);
}

void UUERLRobotMovementComponent::Activate(bool bReset)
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

	if (!DefaultBehavior)
	{
		UE_LOG(LogUERLPolicy, Warning,
			TEXT("[UUERLRobotMovementComponent] Activate skipped on '%s': DefaultBehavior is not assigned."),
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
	USkeletalMeshComponent* TargetMesh = ResolveControlledSkeletalMesh(Error);
	if (!TargetMesh)
	{
		Host->FailActivation(Error, Callbacks);
		return;
	}
	if (UpdatedComponent != TargetMesh)
	{
		SetUpdatedComponent(TargetMesh);
	}
	ControlledMesh = TargetMesh;
	SmoothedCommandUE = FUERLLocomotionCommandUE();
	PendingDirectMoveVelocity = FVector::ZeroVector;
	bHasPendingDirectMove = false;
	bWarnedCustomPolicyInStandardMode = false;

	const FUERLPolicyRuntimeSettings Settings = BuildRuntimeSettings();
	if (!Host->Start(*World, *Owner, *TargetMesh, *DefaultBehavior, Settings, Callbacks, Error))
	{
		SetActiveFlag(false);
		return;
	}

	if (!Host->GetControlInterface().IsPlanarLocomotion()
		&& InputMode == EUERLRobotInputMode::StandardMovement)
	{
		bWarnedCustomPolicyInStandardMode = true;
		UE_LOG(LogUERLPolicy, Warning,
			TEXT("[UUERLRobotMovementComponent] Policy '%s' has control_interface kind 'custom'; switch InputMode to Manual or use UUERLPhysicalControlComponent."),
			*DefaultBehavior->GetName());
	}

	Super::Activate(bReset);
	SetActiveFlag(true);
}

void UUERLRobotMovementComponent::Deactivate()
{
	if (Host.IsValid())
	{
		Host->Stop();
	}
	SmoothedCommandUE = FUERLLocomotionCommandUE();
	PendingDirectMoveVelocity = FVector::ZeroVector;
	bHasPendingDirectMove = false;
	Velocity = FVector::ZeroVector;
	Super::Deactivate();
}

void UUERLRobotMovementComponent::TickComponent(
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

	if (USkeletalMeshComponent* Mesh = ControlledMesh.Get())
	{
		Velocity = Mesh->GetPhysicsLinearVelocity();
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

FUERLLocomotionCommandUE UUERLRobotMovementComponent::ComputeLocomotionCommandUE(
	const FUERLLocomotionBridgeInput& Input)
{
	FUERLLocomotionCommandUE Out;
	const float MaxFwd = FMath::Max(0.0f, Input.MaxForwardSpeedCmPerSec);
	const float MaxStrafe = Input.bSupportsStrafe ? FMath::Max(0.0f, Input.MaxStrafeSpeedCmPerSec) : 0.0f;
	const float MaxTurn = FMath::Max(0.0f, Input.MaxTurnRateDegPerSec);

	if (Input.RotationMode == EUERLRobotRotationMode::Manual)
	{
		Out.ForwardCmPerSec = FMath::Clamp(Input.ManualForwardCmPerSec, -MaxFwd, MaxFwd);
		Out.StrafeCmPerSec = Input.bSupportsStrafe
			? FMath::Clamp(Input.ManualStrafeCmPerSec, -MaxStrafe, MaxStrafe)
			: 0.0f;
		Out.YawRateDegPerSec = FMath::Clamp(Input.ManualYawRateDegPerSec, -MaxTurn, MaxTurn);
		return Out;
	}

	const FVector2D WorldMove2D(Input.DesiredWorldMove.X, Input.DesiredWorldMove.Y);
	const float MoveMag = WorldMove2D.Size();
	const float YawRad = FMath::DegreesToRadians(Input.RobotYawDegrees);
	const FVector2D RobotForward2D(FMath::Cos(YawRad), FMath::Sin(YawRad));
	const FVector2D RobotRight2D(-RobotForward2D.Y, RobotForward2D.X);

	FVector2D DesiredVel2D = FVector2D::ZeroVector;
	if (MoveMag > KINDA_SMALL_NUMBER)
	{
		if (Input.bIsVelocityCmPerSec)
		{
			DesiredVel2D = WorldMove2D;
			if (MaxFwd > KINDA_SMALL_NUMBER && DesiredVel2D.Size() > MaxFwd)
			{
				DesiredVel2D = DesiredVel2D.GetSafeNormal() * MaxFwd;
			}
		}
		else
		{
			const float ClampedScale = FMath::Min(MoveMag, 1.0f);
			DesiredVel2D = (WorldMove2D / MoveMag) * (ClampedScale * MaxFwd);
		}
	}

	if (Input.RotationMode == EUERLRobotRotationMode::FaceControllerYaw)
	{
		if (Input.bHasControllerYaw && MaxTurn > KINDA_SMALL_NUMBER)
		{
			const float DeltaYawDeg = FMath::FindDeltaAngleDegrees(Input.RobotYawDegrees, Input.ControllerYawDegrees);
			Out.YawRateDegPerSec = FMath::Clamp(DeltaYawDeg * DefaultHeadingGainPerSec, -MaxTurn, MaxTurn);
		}
		Out.ForwardCmPerSec = FMath::Clamp(FVector2D::DotProduct(DesiredVel2D, RobotForward2D), -MaxFwd, MaxFwd);
		Out.StrafeCmPerSec = Input.bSupportsStrafe
			? FMath::Clamp(FVector2D::DotProduct(DesiredVel2D, RobotRight2D), -MaxStrafe, MaxStrafe)
			: 0.0f;
		return Out;
	}

	// OrientToMovement (default): align heading to desired movement direction; turn in place past ReverseAngleThreshold.
	if (DesiredVel2D.SizeSquared() <= KINDA_SMALL_NUMBER)
	{
		return Out;
	}

	const float DesiredYawDeg = FMath::RadiansToDegrees(FMath::Atan2(DesiredVel2D.Y, DesiredVel2D.X));
	const float DeltaYawDeg = FMath::FindDeltaAngleDegrees(Input.RobotYawDegrees, DesiredYawDeg);
	if (MaxTurn > KINDA_SMALL_NUMBER)
	{
		Out.YawRateDegPerSec = FMath::Clamp(DeltaYawDeg * DefaultHeadingGainPerSec, -MaxTurn, MaxTurn);
	}

	const float AbsDeltaYaw = FMath::Abs(DeltaYawDeg);
	if (AbsDeltaYaw >= Input.ReverseAngleThresholdDeg)
	{
		Out.ForwardCmPerSec = 0.0f;
		Out.StrafeCmPerSec = 0.0f;
		return Out;
	}

	Out.ForwardCmPerSec = FMath::Clamp(FVector2D::DotProduct(DesiredVel2D, RobotForward2D), -MaxFwd, MaxFwd);
	Out.StrafeCmPerSec = Input.bSupportsStrafe
		? FMath::Clamp(FVector2D::DotProduct(DesiredVel2D, RobotRight2D), -MaxStrafe, MaxStrafe)
		: 0.0f;
	return Out;
}

void UUERLRobotMovementComponent::UpdateLocomotionCommandForStep(float StepDeltaSeconds)
{
	if (!Host.IsValid() || !Host->IsRunning())
	{
		return;
	}
	const FUERLControlInterface& Control = Host->GetControlInterface();
	if (!Control.IsPlanarLocomotion())
	{
		return;
	}
	const FUERLControlChannelSpec* LocoSpec = Control.FindChannel(Control.Locomotion.Channel);
	if (!LocoSpec)
	{
		return;
	}

	FUERLLocomotionBridgeInput BridgeInput;
	BridgeInput.bSupportsStrafe = Control.Locomotion.bHasLateral;
	BridgeInput.MaxForwardSpeedCmPerSec = GetEffectiveMaxForwardSpeed();
	BridgeInput.MaxStrafeSpeedCmPerSec = GetEffectiveMaxStrafeSpeed();
	BridgeInput.MaxTurnRateDegPerSec = GetEffectiveMaxTurnRate();
	BridgeInput.ReverseAngleThresholdDeg = ReverseAngleThreshold;
	BridgeInput.ManualForwardCmPerSec = ManualForwardCmPerSec;
	BridgeInput.ManualStrafeCmPerSec = ManualStrafeCmPerSec;
	BridgeInput.ManualYawRateDegPerSec = ManualYawRateDegPerSec;

	if (InputMode == EUERLRobotInputMode::Manual)
	{
		BridgeInput.RotationMode = EUERLRobotRotationMode::Manual;
	}
	else
	{
		BridgeInput.RotationMode = RotationMode;
		const FVector ConsumedInput = ConsumeInputVector();
		if (bHasPendingDirectMove)
		{
			BridgeInput.DesiredWorldMove = PendingDirectMoveVelocity;
			BridgeInput.bIsVelocityCmPerSec = true;
			bHasPendingDirectMove = false;
			PendingDirectMoveVelocity = FVector::ZeroVector;
		}
		else
		{
			BridgeInput.DesiredWorldMove = ConsumedInput;
			BridgeInput.bIsVelocityCmPerSec = false;
		}
		if (const USceneComponent* Updated = UpdatedComponent)
		{
			BridgeInput.RobotYawDegrees = Updated->GetComponentRotation().Yaw;
		}
		else if (const AActor* Owner = GetOwner())
		{
			BridgeInput.RobotYawDegrees = Owner->GetActorRotation().Yaw;
		}
		if (const AController* ControllerPtr = GetController())
		{
			BridgeInput.bHasControllerYaw = true;
			BridgeInput.ControllerYawDegrees = ControllerPtr->GetControlRotation().Yaw;
		}
	}

	const FUERLLocomotionCommandUE TargetUE = ComputeLocomotionCommandUE(BridgeInput);
	if (CommandSmoothingRate > 0.0f && StepDeltaSeconds > 0.0f)
	{
		SmoothedCommandUE.ForwardCmPerSec = FMath::FInterpTo(
			SmoothedCommandUE.ForwardCmPerSec, TargetUE.ForwardCmPerSec, StepDeltaSeconds, CommandSmoothingRate);
		SmoothedCommandUE.StrafeCmPerSec = FMath::FInterpTo(
			SmoothedCommandUE.StrafeCmPerSec, TargetUE.StrafeCmPerSec, StepDeltaSeconds, CommandSmoothingRate);
		SmoothedCommandUE.YawRateDegPerSec = FMath::FInterpTo(
			SmoothedCommandUE.YawRateDegPerSec, TargetUE.YawRateDegPerSec, StepDeltaSeconds, CommandSmoothingRate);
	}
	else
	{
		SmoothedCommandUE = TargetUE;
	}

	TArray<float> ValuesSI;
	ValuesSI.SetNumZeroed(LocoSpec->Width);
	for (int32 Index = 0; Index < FMath::Min(LocoSpec->Width, LocoSpec->DefaultValues.Num()); ++Index)
	{
		ValuesSI[Index] = LocoSpec->DefaultValues[Index];
	}
	if (ValuesSI.IsValidIndex(Control.Locomotion.ForwardIndex))
	{
		ValuesSI[Control.Locomotion.ForwardIndex] = SmoothedCommandUE.ForwardCmPerSec / 100.0f;
	}
	if (Control.Locomotion.bHasLateral && ValuesSI.IsValidIndex(Control.Locomotion.LateralIndex))
	{
		ValuesSI[Control.Locomotion.LateralIndex] = SmoothedCommandUE.StrafeCmPerSec / 100.0f;
	}
	if (ValuesSI.IsValidIndex(Control.Locomotion.YawRateIndex))
	{
		ValuesSI[Control.Locomotion.YawRateIndex] = FMath::DegreesToRadians(SmoothedCommandUE.YawRateDegPerSec);
	}

	FString Error;
	Host->SetChannelValuesSI(Control.Locomotion.Channel, ValuesSI, Error);
}

FVector UUERLRobotMovementComponent::GetActorFeetLocation() const
{
	if (!UpdatedComponent)
	{
		return FNavigationSystem::InvalidLocation;
	}
	const double ClearanceCm = (Host.IsValid() && Host->GetStandingClearanceCm() > 0.0)
		? Host->GetStandingClearanceCm()
		: static_cast<double>(NavAgentProps.AgentHeight * 0.5f);
	return UpdatedComponent->GetComponentLocation() - FVector(0.0, 0.0, ClearanceCm);
}

void UUERLRobotMovementComponent::GetSimpleCollisionCylinder(
	float& CollisionRadius,
	float& CollisionHalfHeight) const
{
	CollisionRadius = FMath::Max(1.0f, NavAgentProps.AgentRadius);
	CollisionHalfHeight = FMath::Max(1.0f, NavAgentProps.AgentHeight * 0.5f);
}

float UUERLRobotMovementComponent::GetMaxSpeed() const
{
	const float Forward = GetEffectiveMaxForwardSpeed();
	return Forward > 0.0f ? Forward : 100.0f;
}

bool UUERLRobotMovementComponent::IsMovingOnGround() const
{
	return Host.IsValid() && Host->IsRunning() && Host->GetState() == EUERLRobotState::Active;
}

void UUERLRobotMovementComponent::RequestPathMove(const FVector& MoveInput)
{
	FVector PlanarInput = MoveInput;
	PlanarInput.Z = 0.0;
	AddInputVector(PlanarInput);
}

void UUERLRobotMovementComponent::RequestDirectMove(const FVector& MoveVelocity, bool bForceMaxSpeed)
{
	FVector PlanarVel = MoveVelocity;
	PlanarVel.Z = 0.0;
	const float MaxSpeed = GetMaxSpeed();
	if (bForceMaxSpeed && !PlanarVel.IsNearlyZero())
	{
		PlanarVel = PlanarVel.GetSafeNormal() * MaxSpeed;
	}
	else if (PlanarVel.Size() > MaxSpeed && MaxSpeed > KINDA_SMALL_NUMBER)
	{
		PlanarVel = PlanarVel.GetSafeNormal() * MaxSpeed;
	}
	PendingDirectMoveVelocity = PlanarVel;
	bHasPendingDirectMove = true;
}

void UUERLRobotMovementComponent::StopActiveMovement()
{
	Super::StopActiveMovement();
	ConsumeInputVector();
	PendingDirectMoveVelocity = FVector::ZeroVector;
	bHasPendingDirectMove = false;
	ManualForwardCmPerSec = 0.0f;
	ManualStrafeCmPerSec = 0.0f;
	ManualYawRateDegPerSec = 0.0f;
	SmoothedCommandUE = FUERLLocomotionCommandUE();
}

bool UUERLRobotMovementComponent::EstimateNavPropsFromMesh()
{
	const USkeletalMesh* MeshAsset = nullptr;
	if (const USkeletalMeshComponent* MeshComp = ControlledMesh.Get())
	{
		MeshAsset = MeshComp->GetSkeletalMeshAsset();
	}
	if (!MeshAsset && GetOwner())
	{
		if (const USkeletalMeshComponent* RootMesh = Cast<USkeletalMeshComponent>(GetOwner()->GetRootComponent()))
		{
			MeshAsset = RootMesh->GetSkeletalMeshAsset();
		}
	}
	if (!MeshAsset && DefaultBehavior)
	{
		MeshAsset = DefaultBehavior->TargetMesh;
	}
	if (!MeshAsset)
	{
		return false;
	}
	const FBoxSphereBounds LocalBounds = MeshAsset->GetBounds();
	const float EstimatedRadius = FMath::Max(10.0f, static_cast<float>(FMath::Max(LocalBounds.BoxExtent.X, LocalBounds.BoxExtent.Y)));
	const float EstimatedHeight = FMath::Max(20.0f, static_cast<float>(LocalBounds.BoxExtent.Z * 2.0));
	NavAgentProps.AgentRadius = EstimatedRadius;
	NavAgentProps.AgentHeight = EstimatedHeight;
	return true;
}

bool UUERLRobotMovementComponent::SwitchBehavior(UUERLPolicyAsset* NewBehavior, float BlendTime)
{
	if (!Host.IsValid() || !NewBehavior || !GetWorld() || !GetOwner())
	{
		return false;
	}
	const float EffectiveBlend = BlendTime < 0.0f ? BehaviorBlendTime : BlendTime;
	FString Error;
	return Host->SwitchBehavior(*GetWorld(), *GetOwner(), *NewBehavior, EffectiveBlend, BuildRuntimeSettings(), Error);
}

bool UUERLRobotMovementComponent::ResetPose()
{
	if (!Host.IsValid())
	{
		return false;
	}
	SmoothedCommandUE = FUERLLocomotionCommandUE();
	PendingDirectMoveVelocity = FVector::ZeroVector;
	bHasPendingDirectMove = false;
	FString Error;
	return Host->ResetPose(Error);
}

bool UUERLRobotMovementComponent::SoftReset()
{
	if (!Host.IsValid())
	{
		return false;
	}
	SmoothedCommandUE = FUERLLocomotionCommandUE();
	FString Error;
	return Host->SoftReset(Error);
}

void UUERLRobotMovementComponent::SetActuatorStrengthScale(float NewScale, float BlendTime)
{
	ActuatorStrengthScale = FMath::Clamp(NewScale, 0.0f, 2.0f);
	if (Host.IsValid())
	{
		Host->SetActuatorStrengthScale(ActuatorStrengthScale, BlendTime);
	}
}

void UUERLRobotMovementComponent::EnterRagdoll(float BlendTime)
{
	SetActuatorStrengthScale(0.0f, BlendTime);
}

void UUERLRobotMovementComponent::RecoverFromRagdoll(float BlendTime)
{
	SetActuatorStrengthScale(1.0f, BlendTime);
}

void UUERLRobotMovementComponent::SetActionBlendWeight(float NewWeight, float BlendTime)
{
	ActionBlendWeight = FMath::Clamp(NewWeight, 0.0f, 1.0f);
	if (Host.IsValid())
	{
		Host->SetActionBlendWeight(ActionBlendWeight, BlendTime);
	}
}

void UUERLRobotMovementComponent::SetManualVelocityCommand(
	float ForwardCmPerSec,
	float StrafeCmPerSec,
	float YawRateDegPerSec)
{
	ManualForwardCmPerSec = ForwardCmPerSec;
	ManualStrafeCmPerSec = StrafeCmPerSec;
	ManualYawRateDegPerSec = YawRateDegPerSec;
}

bool UUERLRobotMovementComponent::SetCustomChannelValues(FName ChannelName, const TArray<float>& Values)
{
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->SetChannelValuesUE(ChannelName, Values, Error);
}

bool UUERLRobotMovementComponent::SetCustomChannelScalar(FName ChannelName, float Value)
{
	const float Arr[1] = { Value };
	if (!Host.IsValid())
	{
		return false;
	}
	FString Error;
	return Host->SetChannelValuesUE(ChannelName, Arr, Error);
}

EUERLRobotState UUERLRobotMovementComponent::GetRobotState() const
{
	return Host.IsValid() ? Host->GetState() : EUERLRobotState::Idle;
}

FUERLRobotTelemetry UUERLRobotMovementComponent::GetTelemetry() const
{
	return Host.IsValid() ? Host->GetTelemetry() : FUERLRobotTelemetry();
}

FString UUERLRobotMovementComponent::GetLastError() const
{
	return Host.IsValid() ? Host->GetLastError() : FString();
}

UUERLPolicyAsset* UUERLRobotMovementComponent::GetActiveBehavior() const
{
	if (Host.IsValid() && Host->GetActiveAsset())
	{
		return Host->GetActiveAsset();
	}
	return DefaultBehavior;
}

float UUERLRobotMovementComponent::GetEffectiveMaxForwardSpeed() const
{
	if (bOverrideSpeedLimits && MaxForwardSpeed > 0.0f)
	{
		return MaxForwardSpeed;
	}
	if (const UUERLPolicyAsset* Active = GetActiveBehavior())
	{
		return Active->DefaultMaxForwardSpeed > 0.0f
			? Active->DefaultMaxForwardSpeed
			: Active->Overview.RecommendedMaxForwardSpeedCmPerSec;
	}
	return 0.0f;
}

float UUERLRobotMovementComponent::GetEffectiveMaxStrafeSpeed() const
{
	if (const UUERLPolicyAsset* Active = GetActiveBehavior())
	{
		if (!Active->Overview.bSupportsStrafe)
		{
			return 0.0f;
		}
		if (bOverrideSpeedLimits && MaxStrafeSpeed > 0.0f)
		{
			return MaxStrafeSpeed;
		}
		return Active->DefaultMaxStrafeSpeed > 0.0f
			? Active->DefaultMaxStrafeSpeed
			: Active->Overview.RecommendedMaxStrafeSpeedCmPerSec;
	}
	return bOverrideSpeedLimits ? MaxStrafeSpeed : 0.0f;
}

float UUERLRobotMovementComponent::GetEffectiveMaxTurnRate() const
{
	if (bOverrideSpeedLimits && MaxTurnRate > 0.0f)
	{
		return MaxTurnRate;
	}
	if (const UUERLPolicyAsset* Active = GetActiveBehavior())
	{
		return Active->DefaultMaxTurnRate > 0.0f
			? Active->DefaultMaxTurnRate
			: Active->Overview.RecommendedMaxTurnRateDegPerSec;
	}
	return 0.0f;
}

FUERLPolicyController& UUERLRobotMovementComponent::GetPolicyController()
{
	return Host->GetController();
}

const FUERLPolicyController& UUERLRobotMovementComponent::GetPolicyController() const
{
	return Host->GetController();
}

#if WITH_EDITOR
EDataValidationResult UUERLRobotMovementComponent::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);

	const AActor* HostActor = GetOwner();
	if (!HostActor)
	{
		HostActor = Cast<AActor>(GetOuter());
	}
	const UClass* HostClass = HostActor ? HostActor->GetClass() : Cast<UClass>(GetOuter());
	if (!HostActor && HostClass)
	{
		HostActor = Cast<AActor>(HostClass->GetDefaultObject(false));
	}

	if ((HostClass && HostClass->IsChildOf(ACharacter::StaticClass()))
		|| (HostActor && HostActor->FindComponentByClass<UCharacterMovementComponent>() != nullptr))
	{
		Context.AddError(FText::FromString(TEXT(
			"UUERLRobotMovementComponent conflicts with ACharacter / UCharacterMovementComponent "
			"(Capsule root owns character locomotion). Subclass AUERLRobotPawn for an autonomous physical robot Pawn, "
			"or use UUERLPhysicalControlComponent to drive a local mechanism while keeping Character movement.")));
		Result = EDataValidationResult::Invalid;
	}
	else if (HostClass && !HostClass->IsChildOf(APawn::StaticClass()))
	{
		Context.AddError(FText::FromString(FString::Printf(
			TEXT("UUERLRobotMovementComponent requires an APawn host with a USkeletalMeshComponent root (got %s). "
				"Use AUERLRobotPawn or switch to UUERLPhysicalControlComponent."),
			*HostClass->GetName())));
		Result = EDataValidationResult::Invalid;
	}
	else if (HostActor)
	{
		const USceneComponent* RootComp = HostActor->GetRootComponent();
		const bool bIsCdo = HostActor->HasAnyFlags(RF_ClassDefaultObject);
		if ((!bIsCdo && !Cast<USkeletalMeshComponent>(RootComp))
			|| (RootComp && !Cast<USkeletalMeshComponent>(RootComp)))
		{
			Context.AddError(FText::FromString(FString::Printf(
				TEXT("Owner RootComponent is '%s'; UUERLRobotMovementComponent requires a USkeletalMeshComponent root "
					"(inherit AUERLRobotPawn or use UUERLPhysicalControlComponent)."),
				RootComp ? *RootComp->GetClass()->GetName() : TEXT("none"))));
			Result = EDataValidationResult::Invalid;
		}
		if (GetOwner())
		{
			TInlineComponentArray<UPawnMovementComponent*> MoveComponents(GetOwner());
			for (const UPawnMovementComponent* Other : MoveComponents)
			{
				if (Other && Other != this)
				{
					Context.AddError(FText::FromString(FString::Printf(
						TEXT("Owner already has UPawnMovementComponent '%s'; remove the competing movement component."),
						*Other->GetName())));
					Result = EDataValidationResult::Invalid;
					break;
				}
			}
		}
	}

	if (!DefaultBehavior)
	{
		Context.AddWarning(FText::FromString(TEXT("UUERLRobotMovementComponent has no DefaultBehavior assigned.")));
		return CombineDataValidationResults(Result, EDataValidationResult::Valid);
	}
	FString Error;
	if (!DefaultBehavior->ValidateForDeployment(Error))
	{
		Context.AddError(FText::FromString(FString::Printf(
			TEXT("Assigned DefaultBehavior '%s' failed validation: %s"),
			*DefaultBehavior->GetPathName(),
			*Error)));
		Result = EDataValidationResult::Invalid;
	}
	else if (GetOwner() && DefaultBehavior->TargetMesh)
	{
		if (const USkeletalMeshComponent* RootMesh = Cast<USkeletalMeshComponent>(GetOwner()->GetRootComponent()))
		{
			if (RootMesh->GetSkeletalMeshAsset() != DefaultBehavior->TargetMesh)
			{
				Context.AddError(FText::FromString(FString::Printf(
					TEXT("Root SkeletalMeshComponent '%s' uses mesh '%s' instead of DefaultBehavior TargetMesh '%s'."),
					*RootMesh->GetName(),
					*GetPathNameSafe(RootMesh->GetSkeletalMeshAsset()),
					*DefaultBehavior->TargetMesh->GetPathName())));
				Result = EDataValidationResult::Invalid;
			}
		}
	}
	if (!DefaultBehavior->HasPlanarLocomotion() && InputMode == EUERLRobotInputMode::StandardMovement)
	{
		Context.AddWarning(FText::FromString(TEXT(
			"Assigned policy uses 'custom' control interface; set InputMode to Manual or use UUERLPhysicalControlComponent.")));
	}
	return CombineDataValidationResults(Result, EDataValidationResult::Valid);
}
#endif
