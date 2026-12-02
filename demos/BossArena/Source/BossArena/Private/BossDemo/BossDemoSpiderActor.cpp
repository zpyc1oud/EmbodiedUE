#include "BossDemo/BossDemoSpiderActor.h"

#include "BossDemo/BossDemoPlayerCharacter.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "PhysicsEngine/BodyInstance.h"
#include "UObject/ConstructorHelpers.h"
#include "UERLPolicyAsset.h"

ABossDemoSpiderActor::ABossDemoSpiderActor()
{
	PrimaryActorTick.bCanEverTick = true;

	BossMesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("BossMesh"));
	SetRootComponent(BossMesh);
	BossMesh->SetCollisionProfileName(TEXT("PhysicsActor"));
	BossMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	BossMesh->SetSimulatePhysics(true);
	BossMesh->SetNotifyRigidBodyCollision(true);

	static ConstructorHelpers::FObjectFinder<USkeletalMesh> MeshFinder(
		TEXT("/Game/BossDemo/Robot/SK_PhantomX_Boss.SK_PhantomX_Boss"));
	if (MeshFinder.Succeeded())
	{
		BossMesh->SetSkeletalMeshAsset(MeshFinder.Object);
	}

	WeakpointCoreMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("WeakpointCoreMesh"));
	WeakpointCoreMesh->SetupAttachment(BossMesh, TEXT("base_link"));
	WeakpointCoreMesh->SetRelativeLocation(FVector(0.0f, 0.0f, 22.0f));
	WeakpointCoreMesh->SetRelativeScale3D(FVector(0.36f, 0.36f, 0.32f));
	WeakpointCoreMesh->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	WeakpointCoreMesh->SetGenerateOverlapEvents(true);
	WeakpointCoreMesh->SetCollisionObjectType(ECC_WorldDynamic);
	WeakpointCoreMesh->SetCollisionResponseToAllChannels(ECR_Ignore);
	WeakpointCoreMesh->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Overlap);
	WeakpointCoreMesh->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);

	EyeSensorMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("EyeSensorMesh"));
	EyeSensorMesh->SetupAttachment(BossMesh, TEXT("base_link"));
	EyeSensorMesh->SetRelativeLocation(FVector(26.0f, 0.0f, 6.0f));
	EyeSensorMesh->SetRelativeScale3D(FVector(0.14f, 0.22f, 0.12f));
	EyeSensorMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereFinder(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	if (SphereFinder.Succeeded())
	{
		WeakpointCoreMesh->SetStaticMesh(SphereFinder.Object);
		EyeSensorMesh->SetStaticMesh(SphereFinder.Object);
	}

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> BasicMatFinder(
		TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	if (BasicMatFinder.Succeeded())
	{
		WeakpointCoreMesh->SetMaterial(0, BasicMatFinder.Object);
		EyeSensorMesh->SetMaterial(0, BasicMatFinder.Object);
	}

	PolicyComponent = CreateDefaultSubobject<UUERLRobotMovementComponent>(TEXT("PolicyComponent"));
	PolicyComponent->SetUpdatedComponent(BossMesh);
	PolicyComponent->InputMode = EUERLRobotInputMode::Manual;
	PolicyComponent->RotationMode = EUERLRobotRotationMode::Manual;
	PolicyComponent->bAutoActivate = true;
	PolicyComponent->bOverrideSpeedLimits = true;
	PolicyComponent->MaxForwardSpeed = 185.0f;
	PolicyComponent->MaxStrafeSpeed = 90.0f;
	PolicyComponent->MaxTurnRate = 90.0f;
	PolicyComponent->CommandSmoothingRate = 0.0f;
	PolicyComponent->bEnableFallDetection = true;
	PolicyComponent->FallTiltAngle = 68.0f;
	PolicyComponent->bEnableContactEvents = true;
	PolicyComponent->ContactImpactThreshold = 6.0f;

	static ConstructorHelpers::FObjectFinder<UUERLPolicyAsset> PolicyFinder(
		TEXT("/Game/BossDemo/DA_PhantomX_Boss3x.DA_PhantomX_Boss3x"));
	if (PolicyFinder.Succeeded())
	{
		PolicyComponent->DefaultBehavior = PolicyFinder.Object;
	}
}

void ABossDemoSpiderActor::BeginPlay()
{
	int32 UerlPort = 0;
	if (FParse::Value(FCommandLine::Get(), TEXT("uerlport="), UerlPort) && UerlPort > 0)
	{
		if (PolicyComponent)
		{
			PolicyComponent->bAutoActivate = false;
			PolicyComponent->SetComponentTickEnabled(false);
		}
		if (BossMesh)
		{
			BossMesh->SetSimulatePhysics(false);
			BossMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
		if (WeakpointCoreMesh)
		{
			WeakpointCoreMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
		SetActorEnableCollision(false);
		SetActorHiddenInGame(true);
		SetActorTickEnabled(false);
		Super::BeginPlay();
		Destroy();
		return;
	}

	Super::BeginPlay();

	if (WeakpointCoreMesh)
	{
		if (UMaterialInterface* Mat = WeakpointCoreMesh->GetMaterial(0))
		{
			CoreMaterial = UMaterialInstanceDynamic::Create(Mat, this);
			CoreMaterial->SetVectorParameterValue(TEXT("Color"), FLinearColor(2.2f, 0.45f, 0.05f, 1.0f));
			WeakpointCoreMesh->SetMaterial(0, CoreMaterial);
		}
	}
	if (EyeSensorMesh)
	{
		if (UMaterialInterface* Mat = EyeSensorMesh->GetMaterial(0))
		{
			EyeMaterial = UMaterialInstanceDynamic::Create(Mat, this);
			EyeMaterial->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.2f, 0.8f, 2.0f, 1.0f));
			EyeSensorMesh->SetMaterial(0, EyeMaterial);
		}
	}

	if (PolicyComponent)
	{
		PolicyComponent->OnRobotFallen.AddDynamic(this, &ABossDemoSpiderActor::HandleRobotFallen);
		PolicyComponent->OnFootContactChanged.AddDynamic(this, &ABossDemoSpiderActor::HandleFootContactChanged);
	}
}

void ABossDemoSpiderActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (MeleeCooldown > 0.0f)
	{
		MeleeCooldown = FMath::Max(0.0f, MeleeCooldown - DeltaSeconds);
	}
	if (CoreFlashTimer > 0.0f)
	{
		CoreFlashTimer = FMath::Max(0.0f, CoreFlashTimer - DeltaSeconds);
	}
	if (TorqueRecoveryTimer > 0.0f)
	{
		TorqueRecoveryTimer = FMath::Max(0.0f, TorqueRecoveryTimer - DeltaSeconds);
		if (TorqueRecoveryTimer <= 0.0f && PolicyComponent && AIState != EBossDemoAIState::Fallen && AIState != EBossDemoAIState::Disabled)
		{
			PolicyComponent->SetActuatorStrengthScale(1.0f, 0.35f);
			if (AIState == EBossDemoAIState::Staggered)
			{
				AIState = EBossDemoAIState::Hunting;
			}
		}
	}
	LegStaggerMeter = FMath::Max(0.0f, LegStaggerMeter - 12.0f * DeltaSeconds);

	const FUERLRobotTelemetry Telemetry = PolicyComponent ? PolicyComponent->GetTelemetry() : FUERLRobotTelemetry();

	UpdateTacticalAI(DeltaSeconds, Telemetry);
	UpdateVisualFeedback(DeltaSeconds);
}

void ABossDemoSpiderActor::HandlePhysicalProjectileHit(
	AActor* ProjectileActor,
	const FHitResult& Hit,
	UPrimitiveComponent* HitComponent,
	EBossDemoWeaponType WeaponType,
	const FVector& TravelDirection,
	float ImpulseNs,
	float BaseDamage)
{
	if (!BossMesh || AIState == EBossDemoAIState::Disabled)
	{
		return;
	}

	const bool bCoreHit = (HitComponent == WeakpointCoreMesh);
	FName AppliedBone = Hit.BoneName;
	if (AppliedBone.IsNone() || bCoreHit)
	{
		AppliedBone = TEXT("base_link");
	}

	EBossDemoHitZone Zone = EBossDemoHitZone::Armor;
	float FinalDamage = BaseDamage;
	FVector PhysicalImpulseDir = TravelDirection.GetSafeNormal();
	// Slight upward component on heavy hits lets Chaos show natural weight shift & leg recovery.
	PhysicalImpulseDir = (PhysicalImpulseDir + FVector(0.0f, 0.0f, 0.14f)).GetSafeNormal();
	// Convert SI N*s to UE cm*kg/s (multiply by 100).
	const float ChaosImpulseCmKgPerSec = ImpulseNs * 100.0f;

	if (bCoreHit)
	{
		Zone = EBossDemoHitZone::CoreCritical;
		FinalDamage = BaseDamage * 2.5f;
		CoreFlashTimer = 0.25f;
		BossMesh->AddImpulseAtLocation(
			PhysicalImpulseDir * (ChaosImpulseCmKgPerSec * 1.15f),
			Hit.ImpactPoint,
			TEXT("base_link"));
		if (PolicyComponent && (AIState == EBossDemoAIState::TelegraphCharge || AIState == EBossDemoAIState::Charging || WeaponType == EBossDemoWeaponType::ConcussionRailSlug))
		{
			AIState = EBossDemoAIState::Staggered;
			StateTimer = 1.0f;
			TorqueRecoveryTimer = 0.9f;
			PolicyComponent->SetActuatorStrengthScale(0.38f, 0.04f);
		}
	}
	else if (AppliedBone != TEXT("base_link"))
	{
		Zone = EBossDemoHitZone::Leg;
		FinalDamage = BaseDamage * 1.15f;
		BossMesh->AddImpulseAtLocation(
			PhysicalImpulseDir * (ChaosImpulseCmKgPerSec * 0.75f),
			Hit.ImpactPoint,
			AppliedBone);
		BossMesh->AddImpulse(PhysicalImpulseDir * (ChaosImpulseCmKgPerSec * 0.45f), TEXT("base_link"), false);
		LegStaggerMeter = FMath::Min(100.0f, LegStaggerMeter + ImpulseNs * 0.45f);
		if (LegStaggerMeter >= 100.0f && PolicyComponent && AIState != EBossDemoAIState::Fallen)
		{
			LegStaggerMeter = 0.0f;
			AIState = EBossDemoAIState::Staggered;
			StateTimer = 0.8f;
			TorqueRecoveryTimer = 0.7f;
			PolicyComponent->SetActuatorStrengthScale(0.55f, 0.05f);
		}
	}
	else
	{
		Zone = EBossDemoHitZone::Armor;
		BossMesh->AddImpulseAtLocation(
			PhysicalImpulseDir * ChaosImpulseCmKgPerSec,
			Hit.ImpactPoint,
			TEXT("base_link"));
		if (WeaponType == EBossDemoWeaponType::ConcussionRailSlug && PolicyComponent && AIState == EBossDemoAIState::TelegraphCharge)
		{
			AIState = EBossDemoAIState::Staggered;
			StateTimer = 0.75f;
			TorqueRecoveryTimer = 0.6f;
			PolicyComponent->SetActuatorStrengthScale(0.60f, 0.04f);
		}
	}

	Health = FMath::Max(0.0f, Health - FinalDamage);
	if (Health <= 0.0f && AIState != EBossDemoAIState::Disabled)
	{
		AIState = EBossDemoAIState::Disabled;
		if (PolicyComponent)
		{
			PolicyComponent->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
			PolicyComponent->SetActuatorStrengthScale(0.0f, 0.15f);
		}
	}

	const double WorldTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	LastHitRecord = FBossDemoHitRecord{Zone, AppliedBone, ImpulseNs, FinalDamage, WorldTime};

	if (APawn* InstigatorPawn = Cast<APawn>(ProjectileActor ? ProjectileActor->GetInstigator() : nullptr))
	{
		if (ABossDemoPlayerCharacter* PlayerChar = Cast<ABossDemoPlayerCharacter>(InstigatorPawn))
		{
			PlayerChar->NotifyBossHit(LastHitRecord);
		}
	}
}

void ABossDemoSpiderActor::HandleRobotFallen(
	FString Reason,
	float TiltDegrees,
	float GroundClearanceCm)
{
	if (AIState == EBossDemoAIState::Fallen || AIState == EBossDemoAIState::Disabled)
	{
		return;
	}
	AIState = Health <= 0.0f ? EBossDemoAIState::Disabled : EBossDemoAIState::Fallen;
	StateTimer = 2.6f;
	TorqueRecoveryTimer = 0.0f;
	if (PolicyComponent)
	{
		PolicyComponent->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
		PolicyComponent->SetActuatorStrengthScale(0.0f, 0.08f);
	}
}

void ABossDemoSpiderActor::HandleFootContactChanged(
	FName ContactSourceName,
	bool bInContact,
	float ForceNewtons)
{
	FootContactStates.Add(ContactSourceName, bInContact);
	if (bInContact && ForceNewtons > 180.0f)
	{
		if (UWorld* World = GetWorld())
		{
			if (BossMesh)
			{
				const FVector Loc = BossMesh->GetSocketLocation(ContactSourceName);
				DrawDebugCircle(
					World,
					FVector(Loc.X, Loc.Y, Loc.Z + 2.0f),
					24.0f,
					12,
					FColor(180, 180, 180, 140),
					false,
					0.16f,
					0,
					1.5f,
					FVector(1, 0, 0),
					FVector(0, 1, 0),
					false);
			}
		}
	}
}

void ABossDemoSpiderActor::ResetBoss(const FTransform& ResetTransform)
{
	Health = MaxHealth;
	LegStaggerMeter = 0.0f;
	AIState = EBossDemoAIState::Hunting;
	StateTimer = 0.0f;
	ChargeCooldown = 4.5f;
	TorqueRecoveryTimer = 0.0f;
	CoreFlashTimer = 0.0f;
	LastCommandedVelocity = FVector::ZeroVector;
	SetActorTransform(ResetTransform, false, nullptr, ETeleportType::TeleportPhysics);
	if (PolicyComponent)
	{
		PolicyComponent->SetActuatorStrengthScale(1.0f, 0.0f);
		PolicyComponent->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
		PolicyComponent->ResetPose();
	}
}

void ABossDemoSpiderActor::ToggleHoldFireTest()
{
	if (AIState == EBossDemoAIState::HoldFireTest)
	{
		AIState = EBossDemoAIState::Hunting;
	}
	else if (AIState != EBossDemoAIState::Fallen && AIState != EBossDemoAIState::Disabled)
	{
		AIState = EBossDemoAIState::HoldFireTest;
	}
}

FString ABossDemoSpiderActor::GetAIStateLabel() const
{
	switch (AIState)
	{
	case EBossDemoAIState::Hunting: return TEXT("HUNTING");
	case EBossDemoAIState::Flanking: return TEXT("FLANKING");
	case EBossDemoAIState::TelegraphCharge: return TEXT("TELEGRAPH CHARGE!");
	case EBossDemoAIState::Charging: return TEXT("PREDATOR CHARGE");
	case EBossDemoAIState::Staggered: return TEXT("STAGGERED");
	case EBossDemoAIState::HoldFireTest: return TEXT("HOLD (IMPACT TEST)");
	case EBossDemoAIState::Fallen: return TEXT("FALLEN / REBOOTING");
	case EBossDemoAIState::Disabled: return TEXT("DISABLED");
	}
	return TEXT("UNKNOWN");
}

FVector ABossDemoSpiderActor::ResolveTargetLocation() const
{
	if (bUseTargetLocationOverride)
	{
		return TargetLocationOverride;
	}
	if (UWorld* World = GetWorld())
	{
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (APawn* Pawn = PC->GetPawn())
			{
				return Pawn->GetActorLocation();
			}
		}
	}
	return BossMesh ? BossMesh->GetBoneLocation(TEXT("base_link")) : GetActorLocation();
}

FVector ABossDemoSpiderActor::ComputeAvoidanceDirection(const FVector& RootLoc, const FVector& DesiredDir) const
{
	UWorld* World = GetWorld();
	if (!World || DesiredDir.IsNearlyZero())
	{
		return DesiredDir;
	}

	FCollisionQueryParams Params(SCENE_QUERY_STAT(BossDemoObstacleTrace), false, this);
	const float ProbeDistCm = 320.0f;
	const FVector Start = RootLoc + FVector(0.0f, 0.0f, 20.0f);
	FVector Steering = DesiredDir;

	for (const float AngleDeg : {-35.0f, 0.0f, 35.0f})
	{
		const FVector RayDir = FRotator(0.0f, AngleDeg, 0.0f).RotateVector(DesiredDir);
		FHitResult Hit;
		if (World->LineTraceSingleByChannel(Hit, Start, Start + RayDir * ProbeDistCm, ECC_WorldStatic, Params))
		{
			const float Strength = 1.0f - (Hit.Distance / ProbeDistCm);
			const FVector Side = AngleDeg == 0.0f
				? FVector::CrossProduct(FVector::UpVector, DesiredDir) * FlankSign
				: -FRotator(0.0f, FMath::Sign(AngleDeg) * 90.0f, 0.0f).RotateVector(DesiredDir);
			Steering += Side * (1.35f * Strength);
		}
	}
	Steering.Z = 0.0f;
	return Steering.GetSafeNormal();
}

void ABossDemoSpiderActor::UpdateTacticalAI(float DeltaSeconds, const FUERLRobotTelemetry& Telemetry)
{
	if (!PolicyComponent || !PolicyComponent->IsActive())
	{
		return;
	}

	if (AIState == EBossDemoAIState::Disabled)
	{
		LastCommandedVelocity = FVector::ZeroVector;
		PolicyComponent->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
		return;
	}

	if (AIState == EBossDemoAIState::Fallen)
	{
		LastCommandedVelocity = FVector::ZeroVector;
		PolicyComponent->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
		StateTimer -= DeltaSeconds;
		if (StateTimer <= 0.0f && Health > 0.0f)
		{
			const FVector CurLoc = BossMesh ? BossMesh->GetBoneLocation(TEXT("base_link")) : GetActorLocation();
			const float Yaw = GetActorRotation().Yaw;
			SetActorLocationAndRotation(
				FVector(CurLoc.X, CurLoc.Y, 55.0f),
				FRotator(0.0f, Yaw, 0.0f),
				false,
				nullptr,
				ETeleportType::TeleportPhysics);
			PolicyComponent->ResetPose();
			PolicyComponent->SetActuatorStrengthScale(1.0f, 0.3f);
			AIState = EBossDemoAIState::Hunting;
		}
		return;
	}

	if (AIState == EBossDemoAIState::HoldFireTest)
	{
		LastCommandedVelocity = FVector::ZeroVector;
		PolicyComponent->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
		return;
	}

	if (AIState == EBossDemoAIState::Staggered)
	{
		StateTimer -= DeltaSeconds;
		LastCommandedVelocity = FVector::ZeroVector;
		PolicyComponent->SetManualVelocityCommand(0.0f, 0.0f, 0.0f);
		if (StateTimer <= 0.0f)
		{
			AIState = EBossDemoAIState::Hunting;
		}
		return;
	}

	const FVector BossLoc = BossMesh ? BossMesh->GetBoneLocation(TEXT("base_link")) : GetActorLocation();
	const FVector TargetLoc = ResolveTargetLocation();
	FVector ToTarget = TargetLoc - BossLoc;
	ToTarget.Z = 0.0f;
	const float DistM = ToTarget.Size() / 100.0f;
	const FVector DesiredDir = ToTarget.GetSafeNormal();

	if (DistM < 2.25f && MeleeCooldown <= 0.0f && !bUseTargetLocationOverride)
	{
		if (UWorld* World = GetWorld())
		{
			if (APlayerController* PC = World->GetFirstPlayerController())
			{
				if (ABossDemoPlayerCharacter* PlayerChar = Cast<ABossDemoPlayerCharacter>(PC->GetPawn()))
				{
					PlayerChar->ApplyBossShockwaveDamage(18.0f, (DesiredDir + FVector(0, 0, 0.25f)).GetSafeNormal() * 750.0f);
					MeleeCooldown = 1.8f;
				}
			}
		}
	}

	float CmdFwd = 0.0f;
	float CmdLat = 0.0f;
	float CmdYaw = 0.0f;

	const FQuat RootQuat = BossMesh ? BossMesh->GetComponentQuat() : GetActorQuat();
	const FVector Forward = RootQuat.GetForwardVector();
	const FVector Right = RootQuat.GetRightVector();
	const FVector SafeForward = FVector(Forward.X, Forward.Y, 0.0f).GetSafeNormal();
	const FVector SafeRight = FVector(Right.X, Right.Y, 0.0f).GetSafeNormal();

	auto ComputeYawToDir = [&](const FVector& TargetDir) -> float
	{
		if (TargetDir.IsNearlyZero() || SafeForward.IsNearlyZero())
		{
			return 0.0f;
		}
		const float TargetAngle = FMath::Atan2(TargetDir.Y, TargetDir.X);
		const float CurrentAngle = FMath::Atan2(SafeForward.Y, SafeForward.X);
		const float Err = FMath::UnwindRadians(TargetAngle - CurrentAngle);
		return FMath::Clamp(Err * 1.4f, -0.85f, 0.85f);
	};

	if (AIState == EBossDemoAIState::TelegraphCharge)
	{
		StateTimer -= DeltaSeconds;
		CmdFwd = 0.0f;
		CmdLat = 0.0f;
		CmdYaw = ComputeYawToDir(DesiredDir);
		if (StateTimer <= 0.0f)
		{
			LockedChargeDirection = DesiredDir.IsNearlyZero() ? SafeForward : DesiredDir;
			AIState = EBossDemoAIState::Charging;
			StateTimer = 2.0f;
		}
	}
	else if (AIState == EBossDemoAIState::Charging)
	{
		StateTimer -= DeltaSeconds;
		const FVector SteerDir = ComputeAvoidanceDirection(BossLoc, LockedChargeDirection);
		CmdFwd = FMath::Clamp(FVector::DotProduct(SteerDir, SafeForward) * 1.55f, -0.3f, 1.55f);
		CmdLat = 0.0f;
		CmdYaw = ComputeYawToDir(DesiredDir);
		if (StateTimer <= 0.0f || DistM < 2.2f)
		{
			AIState = EBossDemoAIState::Hunting;
			ChargeCooldown = 6.0f;
			FlankSign = -FlankSign;
		}
	}
	else
	{
		ChargeCooldown -= DeltaSeconds;
		if (!bUseTargetLocationOverride && ChargeCooldown <= 0.0f && DistM > 5.0f && DistM < 18.0f)
		{
			AIState = EBossDemoAIState::TelegraphCharge;
			StateTimer = 0.85f;
		}
		else
		{
			const FVector SteerDir = ComputeAvoidanceDirection(BossLoc, DesiredDir);
			const float TargetSpeed = DistM > 3.2f ? 1.30f : (DistM > 1.8f ? 0.65f : 0.0f);
			CmdFwd = FMath::Clamp(FVector::DotProduct(SteerDir, SafeForward) * TargetSpeed, -0.3f, 1.45f);
			CmdLat = 0.0f;
			CmdYaw = ComputeYawToDir(DesiredDir);
		}
	}

	LastCommandedVelocity = FVector(CmdFwd, CmdLat, CmdYaw);
	PolicyComponent->SetManualVelocityCommand(
		CmdFwd * 100.0f,
		CmdLat * 100.0f,
		FMath::RadiansToDegrees(CmdYaw));
}

void ABossDemoSpiderActor::UpdateVisualFeedback(float DeltaSeconds)
{
	if (CoreMaterial)
	{
		FLinearColor CoreColor = FLinearColor(2.2f, 0.45f, 0.05f, 1.0f);
		if (AIState == EBossDemoAIState::TelegraphCharge || AIState == EBossDemoAIState::Charging)
		{
			CoreColor = FLinearColor(4.5f, 0.25f, 0.10f, 1.0f);
		}
		if (CoreFlashTimer > 0.0f)
		{
			CoreColor = FLinearColor(5.0f, 4.0f, 1.0f, 1.0f);
		}
		CoreMaterial->SetVectorParameterValue(TEXT("Color"), CoreColor);
	}
	if (EyeMaterial)
	{
		const FLinearColor EyeColor = (AIState == EBossDemoAIState::TelegraphCharge || AIState == EBossDemoAIState::Charging)
			? FLinearColor(4.5f, 0.1f, 0.1f, 1.0f)
			: FLinearColor(0.2f, 0.9f, 2.2f, 1.0f);
		EyeMaterial->SetVectorParameterValue(TEXT("Color"), EyeColor);
	}
	if (AIState == EBossDemoAIState::TelegraphCharge && EyeSensorMesh && GetWorld())
	{
		const FVector EyeStart = EyeSensorMesh->GetComponentLocation();
		const FVector Target = ResolveTargetLocation() + FVector(0.0f, 0.0f, 45.0f);
		DrawDebugLine(GetWorld(), EyeStart, Target, FColor::Red, false, 0.03f, 0, 2.8f);
	}
}
