#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "BossDemoProjectile.generated.h"

class UMaterialInstanceDynamic;
class USphereComponent;
class UStaticMeshComponent;

UENUM(BlueprintType)
enum class EBossDemoWeaponType : uint8
{
	KineticAutocannon,
	ConcussionRailSlug,
	ImpactCanister
};

/** Chaos-simulated physical projectile with real mass, gravity, CCD, and directional bone impulse. */
UCLASS()
class BOSSARENA_API ABossDemoProjectile : public AActor
{
	GENERATED_BODY()

public:
	ABossDemoProjectile();

	void LaunchProjectile(
		EBossDemoWeaponType InWeaponType,
		const FVector& Direction,
		AActor* InInstigatorActor);

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;

private:
	UFUNCTION()
	void OnSphereHit(
		UPrimitiveComponent* HitComp,
		AActor* OtherActor,
		UPrimitiveComponent* OtherComp,
		FVector NormalImpulse,
		const FHitResult& Hit);

	UFUNCTION()
	void OnSphereBeginOverlap(
		UPrimitiveComponent* OverlappedComp,
		AActor* OtherActor,
		UPrimitiveComponent* OtherComp,
		int32 OtherBodyIndex,
		bool bFromSweep,
		const FHitResult& SweepResult);

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USphereComponent> CollisionSphere = nullptr;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UStaticMeshComponent> VisualMesh = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> GlowMaterial = nullptr;

	EBossDemoWeaponType WeaponType = EBossDemoWeaponType::KineticAutocannon;
	float ExtraImpulseNs = 38.0f;
	float BaseDamage = 14.0f;
	bool bHasHitBoss = false;
	bool bExplodedOrSettled = false;
	FVector PreviousLocation = FVector::ZeroVector;
	FLinearColor TrailColor = FLinearColor(1.0f, 0.65f, 0.15f, 1.0f);
};
