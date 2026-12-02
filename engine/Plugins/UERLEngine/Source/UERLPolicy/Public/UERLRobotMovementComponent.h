#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/PawnMovementComponent.h"
#include "Templates/PimplPtr.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyController.h"
#include "UERLRobotTypes.h"
#include "UERLRobotMovementComponent.generated.h"

class FUERLPolicyRuntimeHost;
class USkeletalMeshComponent;

/** Inputs for the pure UE-unit locomotion bridge (exposed for deterministic unit testing). */
struct UERLPOLICY_API FUERLLocomotionBridgeInput
{
	FVector DesiredWorldMove = FVector::ZeroVector;
	bool bIsVelocityCmPerSec = false;
	float RobotYawDegrees = 0.0f;
	bool bHasControllerYaw = false;
	float ControllerYawDegrees = 0.0f;
	EUERLRobotRotationMode RotationMode = EUERLRobotRotationMode::OrientToMovement;
	bool bSupportsStrafe = true;
	float MaxForwardSpeedCmPerSec = 0.0f;
	float MaxStrafeSpeedCmPerSec = 0.0f;
	float MaxTurnRateDegPerSec = 0.0f;
	float ReverseAngleThresholdDeg = 135.0f;
	float ManualForwardCmPerSec = 0.0f;
	float ManualStrafeCmPerSec = 0.0f;
	float ManualYawRateDegPerSec = 0.0f;
};

/** Output of the locomotion bridge in UE-native units (cm/s, deg/s). */
struct UERLPOLICY_API FUERLLocomotionCommandUE
{
	float ForwardCmPerSec = 0.0f;
	float StrafeCmPerSec = 0.0f;
	float YawRateDegPerSec = 0.0f;
};

/**
 * Native UE 5.8 Pawn movement component that drives a physics-simulated SkeletalMesh root
 * with a trained UUERLPolicyAsset. Integrates directly with APawn::AddMovementInput,
 * Enhanced Input, AIController::MoveTo, UPathFollowingComponent, and Recast NavMesh.
 *
 * Designed for autonomous physical robot Pawns (AUERLRobotPawn). Do not add to ACharacter
 * (which owns a CapsuleComponent root and UCharacterMovementComponent); use
 * UUERLPhysicalControlComponent for attached/local mechanisms on existing characters.
 */
UCLASS(ClassGroup = (UERL), meta = (BlueprintSpawnableComponent, ToolTip = "Autonomous full-body physical Pawn movement (requires USkeletalMeshComponent root; use AUERLRobotPawn, or UUERLPhysicalControlComponent for local mechanisms on ACharacter)."))
class UERLPOLICY_API UUERLRobotMovementComponent : public UPawnMovementComponent
{
	GENERATED_BODY()

public:
	UUERLRobotMovementComponent();
	virtual ~UUERLRobotMovementComponent() override;

	// === Behavior ===

	/** Policy DataAsset loaded on Activate. With bAutoActivate=true, the robot stands and balances with zero BeginPlay code. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior")
	TObjectPtr<UUERLPolicyAsset> DefaultBehavior = nullptr;

	// === Locomotion ===

	/** How locomotion commands are sourced (StandardMovement consumes AddMovementInput/AI pathing; Manual uses explicit calls). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion")
	EUERLRobotInputMode InputMode = EUERLRobotInputMode::StandardMovement;

	/** How world-space movement requests map into robot heading and local velocity. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion")
	EUERLRobotRotationMode RotationMode = EUERLRobotRotationMode::OrientToMovement;

	/** When true, use MaxForwardSpeed / MaxStrafeSpeed / MaxTurnRate below instead of DefaultBehavior's asset defaults. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion")
	bool bOverrideSpeedLimits = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion", meta = (EditCondition = "bOverrideSpeedLimits", Units = "cm/s", ClampMin = "0.0"))
	float MaxForwardSpeed = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion", meta = (EditCondition = "bOverrideSpeedLimits", Units = "cm/s", ClampMin = "0.0"))
	float MaxStrafeSpeed = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion", meta = (EditCondition = "bOverrideSpeedLimits", Units = "deg/s", ClampMin = "0.0"))
	float MaxTurnRate = 0.0f;

	/** Exponential command smoothing rate (1/s). Zero disables smoothing for immediate response. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion", meta = (ClampMin = "0.0"))
	float CommandSmoothingRate = 10.0f;

	/** Heading error threshold above which OrientToMovement turns in place before translating forward. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Locomotion", meta = (Units = "deg", ClampMin = "45.0", ClampMax = "180.0"))
	float ReverseAngleThreshold = 135.0f;

	// === Physics & Ground ===

	/** Trace channel used for ground clearance, terrain scan, foot support, and pose reset queries. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics & Ground")
	TEnumAsByte<ETraceTypeQuery> GroundTraceChannel = TraceTypeQuery1;

	/** Actuator gain/effort scale in [0, 2]. 1.0 is trained strength; 0.0 releases joints into free ragdoll. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics & Ground", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float ActuatorStrengthScale = 1.0f;

	/** Default crossfade blend time when switching behaviors via SwitchBehavior with a negative BlendTime. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics & Ground", meta = (Units = "s", ClampMin = "0.0"))
	float BehaviorBlendTime = 0.25f;

	// === Events (Optional, off by default) ===

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (AdvancedDisplay))
	bool bEnableFallDetection = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (Units = "deg", ClampMin = "1.0", ClampMax = "179.0", EditCondition = "bEnableFallDetection", AdvancedDisplay))
	float FallTiltAngle = 70.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (Units = "cm", ClampMin = "0.0", EditCondition = "bEnableFallDetection", AdvancedDisplay))
	float MinBodyClearance = 0.0f;

	/** When true, automatically drops ActuatorStrengthScale to 0 (ragdoll) when a fall is detected. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (EditCondition = "bEnableFallDetection", AdvancedDisplay))
	bool bRagdollOnFall = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (AdvancedDisplay))
	bool bEnableContactEvents = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (ClampMin = "0.0", EditCondition = "bEnableContactEvents", AdvancedDisplay))
	float ContactImpactThreshold = 1.0f;

	/** Empty tracks all contact bones declared by the policy; otherwise filters to listed bone names. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (EditCondition = "bEnableContactEvents", AdvancedDisplay))
	TArray<FName> MonitoredBones;

	// === Advanced ===

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (ClampMin = "0.0", ClampMax = "1.0", AdvancedDisplay))
	float ActionBlendWeight = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (Units = "s", ClampMin = "0.0", AdvancedDisplay))
	float BlendInTime = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (Units = "s", ClampMin = "0.0", AdvancedDisplay))
	float CommandTimeout = 0.0f;

	/** When true, promote physics timing warnings/instability risks to hard activation failures. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (AdvancedDisplay))
	bool bStrictPhysicsTimingCheck = false;

	// === Delegates ===

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotFallenSignature OnRobotFallen;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotFootContactChangedSignature OnFootContactChanged;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotBehaviorSwitchedSignature OnBehaviorSwitched;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotPolicyFaultSignature OnPolicyFault;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotControlStepOverrunSignature OnControlStepOverrun;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotCommandTimeoutSignature OnCommandTimeout;

	// === Blueprint / Runtime API ===

	/** Hot-swap to another policy targeting the same SkeletalMesh topology. BlendTime < 0 uses BehaviorBlendTime. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Behavior")
	bool SwitchBehavior(UUERLPolicyAsset* NewBehavior, float BlendTime = -1.0f);

	/** Reset physical chassis and joints to neutral reference pose at current XY on the ground under GroundTraceChannel. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Behavior")
	bool ResetPose();

	/** Clear policy observation/action history without teleporting the physical robot. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Behavior")
	bool SoftReset();

	/** Ramp or set ActuatorStrengthScale in [0, 2]. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Physics")
	void SetActuatorStrengthScale(float NewScale, float BlendTime = 0.0f);

	/** Convenience helper dropping actuator strength to 0 (free physical ragdoll). */
	UFUNCTION(BlueprintCallable, Category = "Robot|Physics")
	void EnterRagdoll(float BlendTime = 0.0f);

	/** Convenience helper restoring actuator strength to 1.0 from ragdoll. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Physics")
	void RecoverFromRagdoll(float BlendTime = 0.25f);

	/** Ramp or set ActionBlendWeight in [0, 1]. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Physics")
	void SetActionBlendWeight(float NewWeight, float BlendTime = 0.0f);

	/** Set manual planar locomotion velocities in UE-native units (cm/s, deg/s) when InputMode == Manual or RotationMode == Manual. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Locomotion")
	void SetManualVelocityCommand(float ForwardCmPerSec, float StrafeCmPerSec, float YawRateDegPerSec);

	/** Set values for a declared custom command channel in UE-native units (cm, cm/s, deg, deg/s, scalar). */
	UFUNCTION(BlueprintCallable, Category = "Robot|Commands")
	bool SetCustomChannelValues(FName ChannelName, const TArray<float>& Values);

	/** Set a width-1 declared custom command channel in UE-native units. */
	UFUNCTION(BlueprintCallable, Category = "Robot|Commands")
	bool SetCustomChannelScalar(FName ChannelName, float Value);

	/** Estimate NavAgentProps.AgentRadius and AgentHeight from the neutral standing mesh/physics bounds. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Locomotion")
	bool EstimateNavPropsFromMesh();

	UFUNCTION(BlueprintPure, Category = "Robot|Status")
	EUERLRobotState GetRobotState() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Status")
	FUERLRobotTelemetry GetTelemetry() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Status")
	FString GetLastError() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Behavior")
	UUERLPolicyAsset* GetActiveBehavior() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Locomotion")
	float GetEffectiveMaxForwardSpeed() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Locomotion")
	float GetEffectiveMaxStrafeSpeed() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Locomotion")
	float GetEffectiveMaxTurnRate() const;

	/** Pure UE-unit locomotion bridge helper exposed for direct deterministic testing. */
	static FUERLLocomotionCommandUE ComputeLocomotionCommandUE(const FUERLLocomotionBridgeInput& Input);

	/** Latest smoothed target locomotion command in UE-native units (cm/s, deg/s). */
	FUERLLocomotionCommandUE GetCurrentLocomotionCommandUE() const { return SmoothedCommandUE; }

	/** Non-reflected C++ controller access for internal trace hooks and diagnostics. */
	FUERLPolicyController& GetPolicyController();
	const FUERLPolicyController& GetPolicyController() const;

	// === UPawnMovementComponent / UNavMovementComponent overrides ===

	virtual void RegisterComponentTickFunctions(bool bRegister) override;
	virtual void SetComponentTickEnabled(bool bEnabled) override;
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Activate(bool bReset = false) override;
	virtual void Deactivate() override;
	virtual void TickComponent(
		float DeltaTime,
		ELevelTick TickType,
		FActorComponentTickFunction* ThisTickFunction) override;
	virtual void SetUpdatedComponent(USceneComponent* NewUpdatedComponent) override;
	virtual FVector GetActorFeetLocation() const override;
	virtual void GetSimpleCollisionCylinder(float& CollisionRadius, float& CollisionHalfHeight) const override;
	virtual float GetMaxSpeed() const override;
	virtual bool IsMovingOnGround() const override;
	virtual void RequestPathMove(const FVector& MoveInput) override;
	virtual void RequestDirectMove(const FVector& MoveVelocity, bool bForceMaxSpeed) override;
	virtual void StopActiveMovement() override;

#if WITH_EDITOR
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif

private:
	struct FUERLPolicyRuntimeSettings BuildRuntimeSettings() const;
	struct FUERLPolicyRuntimeCallbacks BuildRuntimeCallbacks();
	USkeletalMeshComponent* ResolveControlledSkeletalMesh(FString& OutError) const;
	void UpdateLocomotionCommandForStep(float StepDeltaSeconds);

	FActorComponentTickFunction BootstrapTickFunction;
	TPimplPtr<FUERLPolicyRuntimeHost> Host;

	TWeakObjectPtr<USkeletalMeshComponent> ControlledMesh;
	FUERLLocomotionCommandUE SmoothedCommandUE;
	float ManualForwardCmPerSec = 0.0f;
	float ManualStrafeCmPerSec = 0.0f;
	float ManualYawRateDegPerSec = 0.0f;
	FVector PendingDirectMoveVelocity = FVector::ZeroVector;
	bool bHasPendingDirectMove = false;
	bool bWarnedCustomPolicyInStandardMode = false;
};
