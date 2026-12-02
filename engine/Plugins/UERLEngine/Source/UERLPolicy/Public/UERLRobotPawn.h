#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Pawn.h"
#include "UERLRobotPawn.generated.h"

class USceneComponent;
class USkeletalMeshComponent;
class UUERLRobotMovementComponent;

/**
 * Ready-to-use physical robot Pawn following UE's AWheeledVehiclePawn root pattern:
 * RootComponent = USkeletalMeshComponent, movement = UUERLRobotMovementComponent,
 * plus a low-pass filtered CameraAnchor for jitter-free SpringArm attachment.
 */
UCLASS(Blueprintable)
class UERLPOLICY_API AUERLRobotPawn : public APawn
{
	GENERATED_BODY()

public:
	AUERLRobotPawn();

	/** Physics-simulated skeletal mesh serving as the Pawn's RootComponent (no DetachFromComponent). */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Robot")
	TObjectPtr<USkeletalMeshComponent> RobotMesh = nullptr;

	/** Policy-driven UPawnMovementComponent handling AddMovementInput, AIController navigation, and Chaos actuation. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Robot")
	TObjectPtr<UUERLRobotMovementComponent> RobotMovement = nullptr;

	/** Low-pass filtered anchor for attaching SpringArm / Camera components without gait vibration. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Camera")
	TObjectPtr<USceneComponent> CameraAnchor = nullptr;

	/** Offset from the physical robot root to the CameraAnchor target in world Z-up space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera", meta = (Units = "cm"))
	FVector CameraAnchorOffset = FVector(0.0, 0.0, 20.0);

	/** Exponential smoothing speed for CameraAnchor location (1/s; <= 0 snaps immediately). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera", meta = (ClampMin = "0.0"))
	float CameraAnchorLocationLagSpeed = 12.0f;

	/** Exponential smoothing speed for CameraAnchor yaw (1/s; <= 0 snaps immediately). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera", meta = (ClampMin = "0.0"))
	float CameraAnchorYawLagSpeed = 10.0f;

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual UPawnMovementComponent* GetMovementComponent() const override;
	virtual FVector GetPawnViewLocation() const override;

	/** Synchronize CameraAnchor immediately to the current robot pose (useful after teleports/resets). */
	UFUNCTION(BlueprintCallable, Category = "Camera")
	void SnapCameraAnchorToRobot();

private:
	void UpdateCameraAnchor(float DeltaSeconds);
	bool bCameraAnchorInitialized = false;
};
