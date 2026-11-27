#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Character.h"
#include "BossDemo/BossDemoProjectile.h"
#include "BossDemo/BossDemoSpiderActor.h"
#include "BossDemoPlayerCharacter.generated.h"

class UCameraComponent;
class UStaticMeshComponent;

/** First-person ARC Raiders-inspired shooter character battling the 3.0x Giant Boss. */
UCLASS()
class BOSSARENA_API ABossDemoPlayerCharacter : public ACharacter
{
	GENERATED_BODY()

public:
	ABossDemoPlayerCharacter();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void SetupPlayerInputComponent(UInputComponent* PlayerInputComponent) override;

	void NotifyBossHit(const FBossDemoHitRecord& Record);
	void ApplyBossShockwaveDamage(float Amount, const FVector& LaunchVelocity);

	float GetHealth() const { return Health; }
	float GetMaxHealth() const { return MaxHealth; }
	float GetShield() const { return Shield; }
	float GetMaxShield() const { return MaxShield; }
	EBossDemoWeaponType GetActiveWeapon() const { return ActiveWeapon; }
	FString GetActiveWeaponName() const;
	bool IsTelemetryOverlayVisible() const { return bShowTelemetryOverlay; }
	const FBossDemoHitRecord& GetRecentHitMarker() const { return RecentHitMarker; }
	int32 GetActiveFpsCap() const { return ActiveFpsCap; }

private:
	void MoveForward(float Value);
	void MoveBackward(float Value);
	void MoveRight(float Value);
	void MoveLeft(float Value);
	void LookYaw(float Value);
	void LookPitch(float Value);

	void StartFire();
	void StopFire();
	void FireShot();

	void StartSprint();
	void StopSprint();

	void SelectAutocannon();
	void SelectRailSlug();
	void SelectCanister();
	void CycleWeaponNext();
	void CycleWeaponPrev();
	void OnResetPressed();
	void OnToggleBossHoldPressed();
	void OnToggleTelemetryPressed();
	void SetFps30();
	void SetFps60();
	void SetFpsUncapped();
	void UpdateWeaponVisuals();

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UCameraComponent> FirstPersonCamera = nullptr;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UStaticMeshComponent> WeaponBodyMesh = nullptr;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UStaticMeshComponent> WeaponAccentMesh = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> AccentMaterial = nullptr;

	EBossDemoWeaponType ActiveWeapon = EBossDemoWeaponType::ConcussionRailSlug;
	bool bIsFiring = false;
	float FireCooldown = 0.0f;
	float RecoilOffset = 0.0f;
	float WalkSpeed = 620.0f;
	float SprintSpeed = 940.0f;

	float Health = 100.0f;
	float MaxHealth = 100.0f;
	float Shield = 60.0f;
	float MaxShield = 60.0f;
	float TimeSinceDamaged = 5.0f;

	bool bShowTelemetryOverlay = true;
	int32 ActiveFpsCap = 0;
	FBossDemoHitRecord RecentHitMarker;
};
