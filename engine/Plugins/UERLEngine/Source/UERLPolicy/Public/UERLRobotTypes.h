#pragma once

#include "CoreMinimal.h"
#include "UERLRobotTypes.generated.h"

class UUERLPolicyAsset;

/** Game-facing lifecycle state of a policy-driven physical robot or mechanism. */
UENUM(BlueprintType)
enum class EUERLRobotState : uint8
{
	Idle,
	Active,
	Fallen,
	Ragdoll,
	Faulted,
};

/** Input source for UUERLRobotMovementComponent locomotion commands. */
UENUM(BlueprintType)
enum class EUERLRobotInputMode : uint8
{
	/** Consumes standard APawn::AddMovementInput, AIController RequestPathMove, and RequestDirectMove. */
	StandardMovement,
	/** Accepts direct manual Blueprint/C++ velocity and custom channel commands. */
	Manual,
};

/** How world-space movement requests map into heading (yaw rate) and local velocity. */
UENUM(BlueprintType)
enum class EUERLRobotRotationMode : uint8
{
	/** Turns toward the desired world movement direction and prioritizes in-place turning beyond ReverseAngleThreshold. */
	OrientToMovement,
	/** Aligns robot heading toward Controller->GetControlRotation() while strafing/moving in body frame. */
	FaceControllerYaw,
	/** Leaves yaw rate under direct manual control. */
	Manual,
};

/** Game-facing telemetry summary using Unreal Engine native units (cm, cm/s, deg). */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLRobotTelemetry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Robot")
	EUERLRobotState State = EUERLRobotState::Idle;

	UPROPERTY(BlueprintReadOnly, Category = "Robot", meta = (Units = "cm/s"))
	float SpeedCmPerSec = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Robot", meta = (Units = "deg"))
	float TiltAngleDegrees = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Robot", meta = (Units = "cm"))
	float BodyClearanceCm = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Robot")
	int32 ActiveContactCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Robot")
	bool bFallDetected = false;

	UPROPERTY(BlueprintReadOnly, Category = "Robot", meta = (Units = "ms"))
	float InferenceTimeMs = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Robot")
	FName ActiveTaskId;

	UPROPERTY(BlueprintReadOnly, Category = "Robot")
	FName ActiveRobotId;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FUERLRobotFallenSignature,
	FString,
	Reason,
	float,
	TiltDegrees,
	float,
	ClearanceCm);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FUERLRobotFootContactChangedSignature,
	FName,
	BoneName,
	bool,
	bInContact,
	float,
	ImpactForceNewtons);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(
	FUERLRobotBehaviorSwitchedSignature,
	UUERLPolicyAsset*,
	NewBehavior);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(
	FUERLRobotPolicyFaultSignature,
	FString,
	ErrorMessage);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FUERLRobotControlStepOverrunSignature,
	float,
	GameSeconds,
	float,
	PhysicsSeconds,
	float,
	ObservationSeconds);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
	FUERLRobotCommandTimeoutSignature,
	FName,
	ChannelName,
	float,
	ElapsedSeconds);
