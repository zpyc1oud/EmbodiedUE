#include "BossDemo/BossDemoProjectile.h"

#include "BossDemo/BossDemoSpiderActor.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "UObject/ConstructorHelpers.h"

ABossDemoProjectile::ABossDemoProjectile()
{
	PrimaryActorTick.bCanEverTick = true;
	InitialLifeSpan = 4.0f;

	CollisionSphere = CreateDefaultSubobject<USphereComponent>(TEXT("CollisionSphere"));
	SetRootComponent(CollisionSphere);
	CollisionSphere->InitSphereRadius(5.0f);
	CollisionSphere->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	CollisionSphere->SetCollisionObjectType(ECC_PhysicsBody);
	CollisionSphere->SetCollisionResponseToAllChannels(ECR_Block);
	CollisionSphere->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
	CollisionSphere->SetNotifyRigidBodyCollision(true);
	CollisionSphere->SetGenerateOverlapEvents(true);
	CollisionSphere->SetSimulatePhysics(true);
	CollisionSphere->SetEnableGravity(true);
	CollisionSphere->SetUseCCD(true);
	CollisionSphere->SetLinearDamping(0.02f);

	VisualMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("VisualMesh"));
	VisualMesh->SetupAttachment(CollisionSphere);
	VisualMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	VisualMesh->SetCastShadow(false);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereFinder(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	if (SphereFinder.Succeeded())
	{
		VisualMesh->SetStaticMesh(SphereFinder.Object);
	}
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> MatFinder(
		TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	if (MatFinder.Succeeded())
	{
		VisualMesh->SetMaterial(0, MatFinder.Object);
	}
}

void ABossDemoProjectile::BeginPlay()
{
	Super::BeginPlay();
	PreviousLocation = GetActorLocation();
	if (CollisionSphere)
	{
		CollisionSphere->OnComponentHit.AddDynamic(this, &ABossDemoProjectile::OnSphereHit);
		CollisionSphere->OnComponentBeginOverlap.AddDynamic(this, &ABossDemoProjectile::OnSphereBeginOverlap);
	}
}

void ABossDemoProjectile::LaunchProjectile(
	EBossDemoWeaponType InWeaponType,
	const FVector& Direction,
	AActor* InInstigatorActor)
{
	WeaponType = InWeaponType;
	const FVector Dir = Direction.GetSafeNormal();
	if (InInstigatorActor && CollisionSphere)
	{
		CollisionSphere->IgnoreActorWhenMoving(InInstigatorActor, true);
	}

	float RadiusCm = 4.5f;
	float MassKg = 0.35f;
	float SpeedCmPerSec = 8500.0f;
	float Restitution = 0.25f;

	switch (WeaponType)
	{
	case EBossDemoWeaponType::KineticAutocannon:
		RadiusCm = 4.0f;
		MassKg = 0.35f;
		SpeedCmPerSec = 8800.0f;
		ExtraImpulseNs = 38.0f;
		BaseDamage = 14.0f;
		TrailColor = FLinearColor(1.0f, 0.72f, 0.18f, 1.0f);
		Restitution = 0.2f;
		break;

	case EBossDemoWeaponType::ConcussionRailSlug:
		RadiusCm = 8.5f;
		MassKg = 2.20f;
		SpeedCmPerSec = 7200.0f;
		ExtraImpulseNs = 140.0f;
		BaseDamage = 44.0f;
		TrailColor = FLinearColor(0.18f, 0.92f, 1.0f, 1.0f);
		Restitution = 0.15f;
		break;

	case EBossDemoWeaponType::ImpactCanister:
		RadiusCm = 9.5f;
		MassKg = 1.45f;
		SpeedCmPerSec = 4400.0f;
		ExtraImpulseNs = 58.0f;
		BaseDamage = 17.0f;
		TrailColor = FLinearColor(1.0f, 0.28f, 0.12f, 1.0f);
		Restitution = 0.62f;
		break;
	}

	if (CollisionSphere)
	{
		CollisionSphere->SetSphereRadius(RadiusCm, false);
		CollisionSphere->SetMassOverrideInKg(NAME_None, MassKg, true);
		UPhysicalMaterial* BounceMat = NewObject<UPhysicalMaterial>(this);
		BounceMat->Restitution = Restitution;
		BounceMat->Friction = 0.4f;
		CollisionSphere->SetPhysMaterialOverride(BounceMat);
		CollisionSphere->SetPhysicsLinearVelocity(Dir * SpeedCmPerSec);
	}

	if (VisualMesh)
	{
		const float MeshScale = (RadiusCm * 2.0f) / 100.0f;
		VisualMesh->SetRelativeScale3D(FVector(MeshScale));
		if (UMaterialInterface* BaseMat = VisualMesh->GetMaterial(0))
		{
			GlowMaterial = UMaterialInstanceDynamic::Create(BaseMat, this);
			GlowMaterial->SetVectorParameterValue(TEXT("Color"), TrailColor * 3.0f);
			VisualMesh->SetMaterial(0, GlowMaterial);
		}
	}

	PreviousLocation = GetActorLocation();
}

void ABossDemoProjectile::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	const FVector CurrentLocation = GetActorLocation();
	if (UWorld* World = GetWorld())
	{
		if (!bExplodedOrSettled && FVector::DistSquared(PreviousLocation, CurrentLocation) > 1.0f)
		{
			if (!bHasHitBoss)
			{
				FCollisionQueryParams Params(SCENE_QUERY_STAT(BossProjectileCoreSweep), false, this);
				if (AActor* InstigatorActor = GetInstigator())
				{
					Params.AddIgnoredActor(InstigatorActor);
				}
				FHitResult TraceHit;
				if (World->LineTraceSingleByChannel(TraceHit, PreviousLocation, CurrentLocation, ECC_Visibility, Params))
				{
					if (ABossDemoSpiderActor* Boss = Cast<ABossDemoSpiderActor>(TraceHit.GetActor()))
					{
						if (TraceHit.GetComponent() == Boss->GetWeakpointCoreMesh())
						{
							bHasHitBoss = true;
							bExplodedOrSettled = true;
							const FVector CurrentVel = CollisionSphere ? CollisionSphere->GetPhysicsLinearVelocity() : FVector::ZeroVector;
							const FVector TravelDir = CurrentVel.IsNearlyZero() ? (CurrentLocation - PreviousLocation).GetSafeNormal() : CurrentVel.GetSafeNormal();
							Boss->HandlePhysicalProjectileHit(
								this,
								TraceHit,
								TraceHit.GetComponent(),
								WeaponType,
								TravelDir,
								ExtraImpulseNs,
								BaseDamage);
							DrawDebugPoint(World, TraceHit.ImpactPoint, 20.0f, FColor::Red, false, 0.4f);
							SetLifeSpan(0.25f);
						}
					}
				}
			}
			DrawDebugLine(
				World,
				PreviousLocation,
				CurrentLocation,
				TrailColor.ToFColor(true),
				false,
				0.18f,
				0,
				WeaponType == EBossDemoWeaponType::ConcussionRailSlug ? 3.5f : 1.6f);
		}
	}
	PreviousLocation = CurrentLocation;
}

void ABossDemoProjectile::OnSphereHit(
	UPrimitiveComponent* HitComp,
	AActor* OtherActor,
	UPrimitiveComponent* OtherComp,
	FVector NormalImpulse,
	const FHitResult& Hit)
{
	if (!OtherActor || OtherActor == this || OtherActor == GetInstigator())
	{
		return;
	}

	const FVector CurrentVel = CollisionSphere ? CollisionSphere->GetPhysicsLinearVelocity() : FVector::ZeroVector;
	const FVector TravelDir = CurrentVel.IsNearlyZero() ? GetActorForwardVector() : CurrentVel.GetSafeNormal();

	if (ABossDemoSpiderActor* Boss = Cast<ABossDemoSpiderActor>(OtherActor))
	{
		if (bHasHitBoss)
		{
			return;
		}
		bHasHitBoss = true;
		bExplodedOrSettled = true;
		Boss->HandlePhysicalProjectileHit(
			this,
			Hit,
			OtherComp,
			WeaponType,
			TravelDir,
			ExtraImpulseNs,
			BaseDamage);
		if (UWorld* World = GetWorld())
		{
			DrawDebugPoint(World, Hit.ImpactPoint, 16.0f, FColor::Orange, false, 0.35f);
		}
		SetLifeSpan(0.25f);
		return;
	}

	if (WeaponType != EBossDemoWeaponType::ImpactCanister && !bExplodedOrSettled)
	{
		bExplodedOrSettled = true;
		if (UWorld* World = GetWorld())
		{
			DrawDebugPoint(World, Hit.ImpactPoint, 10.0f, TrailColor.ToFColor(true), false, 0.25f);
		}
		SetLifeSpan(0.75f);
	}
}

void ABossDemoProjectile::OnSphereBeginOverlap(
	UPrimitiveComponent* OverlappedComp,
	AActor* OtherActor,
	UPrimitiveComponent* OtherComp,
	int32 OtherBodyIndex,
	bool bFromSweep,
	const FHitResult& SweepResult)
{
	if (!OtherActor || OtherActor == this || OtherActor == GetInstigator() || bHasHitBoss)
	{
		return;
	}
	if (ABossDemoSpiderActor* Boss = Cast<ABossDemoSpiderActor>(OtherActor))
	{
		if (OtherComp && OtherComp == Boss->GetWeakpointCoreMesh())
		{
			bHasHitBoss = true;
			bExplodedOrSettled = true;
			const FVector CurrentVel = CollisionSphere ? CollisionSphere->GetPhysicsLinearVelocity() : FVector::ZeroVector;
			const FVector TravelDir = CurrentVel.IsNearlyZero() ? GetActorForwardVector() : CurrentVel.GetSafeNormal();
			FHitResult SyntheticHit = SweepResult;
			if (!SyntheticHit.bBlockingHit)
			{
				SyntheticHit.ImpactPoint = OtherComp->GetComponentLocation();
				SyntheticHit.BoneName = TEXT("base_link");
			}
			Boss->HandlePhysicalProjectileHit(
				this,
				SyntheticHit,
				OtherComp,
				WeaponType,
				TravelDir,
				ExtraImpulseNs,
				BaseDamage);
			if (UWorld* World = GetWorld())
			{
				DrawDebugPoint(World, SyntheticHit.ImpactPoint, 20.0f, FColor::Red, false, 0.4f);
			}
			SetLifeSpan(0.25f);
		}
	}
}
