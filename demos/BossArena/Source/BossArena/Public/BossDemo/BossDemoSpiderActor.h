#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Pawn.h"
#include "BossDemo/BossDemoProjectile.h"
#include "UERLRobotMovementComponent.h"
#include "BossDemoSpiderActor.generated.h"

class USkeletalMeshComponent;
class UStaticMeshComponent;

UENUM(BlueprintType)
enum class EBossDemoAIState : uint8
{
	Hunting,
	Flanking,
	TelegraphCharge,
	Charging,
	Staggered,
	HoldFireTest,
	Fallen,
	Disabled
};

UENUM(BlueprintType)
enum class EBossDemoHitZone : uint8
{
	None,
	Armor,
	Leg,
	CoreCritical
};

struct FBossDemoHitRecord
{
	EBossDemoHitZone Zone = EBossDemoHitZone::None;
	FName BoneName = NAME_None;
	float ImpulseNs = 0.0f;
	float Damage = 0.0f;
	double TimestampSeconds = -10.0;
};

/** 3.0x Giant PhantomX Boss driven by UERLRobotMovementComponent with physical hit reactions. */
UCLASS()
class BOSSARENA_API ABossDemoSpiderActor : public APawn
{
	GENERATED_BODY()

public:
	ABossDemoSpiderActor();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual UPawnMovementComponent* GetMovementComponent() const override { return PolicyComponent; }

	/** Apply real Chaos impulse + gameplay damage/stagger reaction from a hitting projectile. */
	void HandlePhysicalProjectileHit(
		AActor* ProjectileActor,
		const FHitResult& Hit,
		UPrimitiveComponent* HitComponent,
		EBossDemoWeaponType WeaponType,
		const FVector& TravelDirection,
		float ImpulseNs,
		float BaseDamage);

	void ResetBoss(const FTransform& ResetTransform);
	void ToggleHoldFireTest();

	UUERLRobotMovementComponent* GetPolicyComponent() const { return PolicyComponent; }
	USkeletalMeshComponent* GetBossMesh() const { return BossMesh; }
	UStaticMeshComponent* GetWeakpointCoreMesh() const { return WeakpointCoreMesh; }

	float GetHealth() const { return Health; }
	float GetMaxHealth() const { return MaxHealth; }
	float GetLegStaggerMeter() const { return LegStaggerMeter; }
	EBossDemoAIState GetAIState() const { return AIState; }
	FString GetAIStateLabel() const;
	const FBossDemoHitRecord& GetLastHitRecord() const { return LastHitRecord; }
	const TMap<FName, bool>& GetFootContactMap() const { return FootContactStates; }
	FVector GetCommandedPlanarVelocity() const { return LastCommandedVelocity; }

	/** Set an explicit test target world point instead of scanning PlayerController pawn (used by tests). */
	void SetTargetLocationOverride(const FVector& InLocation)
	{
		bUseTargetLocationOverride = true;
		TargetLocationOverride = InLocation;
	}

	void ClearTargetLocationOverride() { bUseTargetLocationOverride = false; }

private:
	UFUNCTION()
	void HandleRobotFallen(FString Reason, float TiltDegrees, float GroundClearanceCm);

	UFUNCTION()
	void HandleFootContactChanged(FName ContactSourceName, bool bInContact, float ForceNewtons);

	void UpdateTacticalAI(float DeltaSeconds, const FUERLRobotTelemetry& Telemetry);
	FVector ComputeAvoidanceDirection(const FVector& RootLoc, const FVector& DesiredDir) const;
	void UpdateVisualFeedback(float DeltaSeconds);
	FVector ResolveTargetLocation() const;

	UPROPERTY(VisibleAnywhere, Category = "Boss")
	TObjectPtr<USkeletalMeshComponent> BossMesh = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Boss")
	TObjectPtr<UStaticMeshComponent> WeakpointCoreMesh = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Boss")
	TObjectPtr<UStaticMeshComponent> EyeSensorMesh = nullptr;

	UPROPERTY(VisibleAnywhere, Category = "Boss")
	TObjectPtr<UUERLRobotMovementComponent> PolicyComponent = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> CoreMaterial = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> EyeMaterial = nullptr;

	float MaxHealth = 1200.0f;
	float Health = 1200.0f;
	float LegStaggerMeter = 0.0f;
	EBossDemoAIState AIState = EBossDemoAIState::Hunting;
	float StateTimer = 0.0f;
	float ChargeCooldown = 4.5f;
	float TorqueRecoveryTimer = 0.0f;
	float CoreFlashTimer = 0.0f;
	float MeleeCooldown = 0.0f;
	float FlankSign = 1.0f;
	FVector LockedChargeDirection = FVector::ForwardVector;
	FVector LastCommandedVelocity = FVector::ZeroVector;
	FBossDemoHitRecord LastHitRecord;
	TMap<FName, bool> FootContactStates;

	bool bUseTargetLocationOverride = false;
	FVector TargetLocationOverride = FVector::ZeroVector;
};
