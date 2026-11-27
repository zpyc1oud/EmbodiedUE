#include "BossDemo/BossDemoPlayerCharacter.h"

#include "BossDemo/BossDemoGameMode.h"
#include "Camera/CameraComponent.h"
#include "Components/InputComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "InputCoreTypes.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "UObject/ConstructorHelpers.h"

ABossDemoPlayerCharacter::ABossDemoPlayerCharacter()
{
	PrimaryActorTick.bCanEverTick = true;

	bUseControllerRotationYaw = true;
	if (UCharacterMovementComponent* MoveComp = GetCharacterMovement())
	{
		MoveComp->MaxWalkSpeed = WalkSpeed;
		MoveComp->JumpZVelocity = 560.0f;
		MoveComp->AirControl = 0.45f;
	}

	FirstPersonCamera = CreateDefaultSubobject<UCameraComponent>(TEXT("FirstPersonCamera"));
	FirstPersonCamera->SetupAttachment(GetRootComponent());
	FirstPersonCamera->SetRelativeLocation(FVector(0.0f, 0.0f, 68.0f));
	FirstPersonCamera->bUsePawnControlRotation = true;
	FirstPersonCamera->SetFieldOfView(90.0f);

	WeaponBodyMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("WeaponBodyMesh"));
	WeaponBodyMesh->SetupAttachment(FirstPersonCamera);
	WeaponBodyMesh->SetRelativeLocation(FVector(46.0f, 20.0f, -18.0f));
	WeaponBodyMesh->SetRelativeScale3D(FVector(0.55f, 0.09f, 0.11f));
	WeaponBodyMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	WeaponBodyMesh->SetCastShadow(false);

	WeaponAccentMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("WeaponAccentMesh"));
	WeaponAccentMesh->SetupAttachment(WeaponBodyMesh);
	WeaponAccentMesh->SetRelativeLocation(FVector(12.0f, 0.0f, 45.0f));
	WeaponAccentMesh->SetRelativeScale3D(FVector(0.60f, 0.55f, 0.30f));
	WeaponAccentMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	WeaponAccentMesh->SetCastShadow(false);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CubeFinder(TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (CubeFinder.Succeeded())
	{
		WeaponBodyMesh->SetStaticMesh(CubeFinder.Object);
		WeaponAccentMesh->SetStaticMesh(CubeFinder.Object);
	}
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> MatFinder(
		TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	if (MatFinder.Succeeded())
	{
		WeaponBodyMesh->SetMaterial(0, MatFinder.Object);
		WeaponAccentMesh->SetMaterial(0, MatFinder.Object);
	}
}

void ABossDemoPlayerCharacter::BeginPlay()
{
	Super::BeginPlay();
	if (WeaponAccentMesh)
	{
		if (UMaterialInterface* Mat = WeaponAccentMesh->GetMaterial(0))
		{
			AccentMaterial = UMaterialInstanceDynamic::Create(Mat, this);
			WeaponAccentMesh->SetMaterial(0, AccentMaterial);
		}
	}
	UpdateWeaponVisuals();
}

void ABossDemoPlayerCharacter::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	TimeSinceDamaged += DeltaSeconds;
	if (TimeSinceDamaged > 3.5f && Shield < MaxShield)
	{
		Shield = FMath::Min(MaxShield, Shield + 14.0f * DeltaSeconds);
	}

	if (FireCooldown > 0.0f)
	{
		FireCooldown = FMath::Max(0.0f, FireCooldown - DeltaSeconds);
	}
	if (bIsFiring && FireCooldown <= 0.0f)
	{
		FireShot();
	}

	RecoilOffset = FMath::FInterpTo(RecoilOffset, 0.0f, DeltaSeconds, 14.0f);
	if (WeaponBodyMesh)
	{
		WeaponBodyMesh->SetRelativeLocation(FVector(46.0f - RecoilOffset, 20.0f, -18.0f));
	}
}

void ABossDemoPlayerCharacter::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);
	if (!PlayerInputComponent)
	{
		return;
	}

	PlayerInputComponent->BindAxisKey(EKeys::W, this, &ABossDemoPlayerCharacter::MoveForward);
	PlayerInputComponent->BindAxisKey(EKeys::S, this, &ABossDemoPlayerCharacter::MoveBackward);
	PlayerInputComponent->BindAxisKey(EKeys::D, this, &ABossDemoPlayerCharacter::MoveRight);
	PlayerInputComponent->BindAxisKey(EKeys::A, this, &ABossDemoPlayerCharacter::MoveLeft);
	PlayerInputComponent->BindAxisKey(EKeys::MouseX, this, &ABossDemoPlayerCharacter::LookYaw);
	PlayerInputComponent->BindAxisKey(EKeys::MouseY, this, &ABossDemoPlayerCharacter::LookPitch);

	PlayerInputComponent->BindKey(EKeys::SpaceBar, IE_Pressed, this, &ACharacter::Jump);
	PlayerInputComponent->BindKey(EKeys::SpaceBar, IE_Released, this, &ACharacter::StopJumping);
	PlayerInputComponent->BindKey(EKeys::LeftShift, IE_Pressed, this, &ABossDemoPlayerCharacter::StartSprint);
	PlayerInputComponent->BindKey(EKeys::LeftShift, IE_Released, this, &ABossDemoPlayerCharacter::StopSprint);

	PlayerInputComponent->BindKey(EKeys::LeftMouseButton, IE_Pressed, this, &ABossDemoPlayerCharacter::StartFire);
	PlayerInputComponent->BindKey(EKeys::LeftMouseButton, IE_Released, this, &ABossDemoPlayerCharacter::StopFire);
	PlayerInputComponent->BindKey(EKeys::RightMouseButton, IE_Pressed, this, &ABossDemoPlayerCharacter::CycleWeaponNext);
	PlayerInputComponent->BindKey(EKeys::Q, IE_Pressed, this, &ABossDemoPlayerCharacter::CycleWeaponNext);
	PlayerInputComponent->BindKey(EKeys::MouseScrollUp, IE_Pressed, this, &ABossDemoPlayerCharacter::CycleWeaponNext);
	PlayerInputComponent->BindKey(EKeys::MouseScrollDown, IE_Pressed, this, &ABossDemoPlayerCharacter::CycleWeaponPrev);

	PlayerInputComponent->BindKey(EKeys::One, IE_Pressed, this, &ABossDemoPlayerCharacter::SelectAutocannon);
	PlayerInputComponent->BindKey(EKeys::Two, IE_Pressed, this, &ABossDemoPlayerCharacter::SelectRailSlug);
	PlayerInputComponent->BindKey(EKeys::Three, IE_Pressed, this, &ABossDemoPlayerCharacter::SelectCanister);

	PlayerInputComponent->BindKey(EKeys::R, IE_Pressed, this, &ABossDemoPlayerCharacter::OnResetPressed);
	PlayerInputComponent->BindKey(EKeys::T, IE_Pressed, this, &ABossDemoPlayerCharacter::OnToggleBossHoldPressed);
	PlayerInputComponent->BindKey(EKeys::F1, IE_Pressed, this, &ABossDemoPlayerCharacter::OnToggleTelemetryPressed);
	PlayerInputComponent->BindKey(EKeys::F2, IE_Pressed, this, &ABossDemoPlayerCharacter::SetFps30);
	PlayerInputComponent->BindKey(EKeys::F3, IE_Pressed, this, &ABossDemoPlayerCharacter::SetFps60);
	PlayerInputComponent->BindKey(EKeys::F4, IE_Pressed, this, &ABossDemoPlayerCharacter::SetFpsUncapped);
}

void ABossDemoPlayerCharacter::MoveForward(float Value)
{
	if (!FMath::IsNearlyZero(Value))
	{
		AddMovementInput(GetActorForwardVector(), Value);
	}
}

void ABossDemoPlayerCharacter::MoveBackward(float Value)
{
	MoveForward(-Value);
}

void ABossDemoPlayerCharacter::MoveRight(float Value)
{
	if (!FMath::IsNearlyZero(Value))
	{
		AddMovementInput(GetActorRightVector(), Value);
	}
}

void ABossDemoPlayerCharacter::MoveLeft(float Value)
{
	MoveRight(-Value);
}

void ABossDemoPlayerCharacter::LookYaw(float Value)
{
	AddControllerYawInput(Value * 0.75f);
}

void ABossDemoPlayerCharacter::LookPitch(float Value)
{
	AddControllerPitchInput(-Value * 0.75f);
}

void ABossDemoPlayerCharacter::StartFire()
{
	bIsFiring = true;
	if (FireCooldown <= 0.0f)
	{
		FireShot();
	}
}

void ABossDemoPlayerCharacter::StopFire()
{
	bIsFiring = false;
}

void ABossDemoPlayerCharacter::FireShot()
{
	UWorld* World = GetWorld();
	if (!World || !FirstPersonCamera)
	{
		return;
	}

	const FVector MuzzleOrigin = FirstPersonCamera->GetComponentLocation()
		+ FirstPersonCamera->GetForwardVector() * 95.0f
		+ FirstPersonCamera->GetRightVector() * 14.0f
		+ FirstPersonCamera->GetUpVector() * -10.0f;
	const FVector AimDir = FirstPersonCamera->GetForwardVector();

	FActorSpawnParameters SpawnParams;
	SpawnParams.Owner = this;
	SpawnParams.Instigator = this;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	if (ActiveWeapon == EBossDemoWeaponType::ImpactCanister)
	{
		FireCooldown = 0.65f;
		RecoilOffset = 10.0f;
		for (int32 Pellet = -1; Pellet <= 1; ++Pellet)
		{
			const FVector SpreadDir = FRotator(FMath::FRandRange(-1.5f, 1.5f), Pellet * 2.4f, 0.0f).RotateVector(AimDir);
			if (ABossDemoProjectile* Proj = World->SpawnActor<ABossDemoProjectile>(MuzzleOrigin, SpreadDir.Rotation(), SpawnParams))
			{
				Proj->LaunchProjectile(ActiveWeapon, SpreadDir, this);
			}
		}
	}
	else
	{
		FireCooldown = ActiveWeapon == EBossDemoWeaponType::KineticAutocannon ? 0.13f : 0.48f;
		RecoilOffset = ActiveWeapon == EBossDemoWeaponType::KineticAutocannon ? 4.5f : 11.5f;
		if (ABossDemoProjectile* Proj = World->SpawnActor<ABossDemoProjectile>(MuzzleOrigin, AimDir.Rotation(), SpawnParams))
		{
			Proj->LaunchProjectile(ActiveWeapon, AimDir, this);
		}
	}
}

void ABossDemoPlayerCharacter::StartSprint()
{
	if (UCharacterMovementComponent* MoveComp = GetCharacterMovement())
	{
		MoveComp->MaxWalkSpeed = SprintSpeed;
	}
}

void ABossDemoPlayerCharacter::StopSprint()
{
	if (UCharacterMovementComponent* MoveComp = GetCharacterMovement())
	{
		MoveComp->MaxWalkSpeed = WalkSpeed;
	}
}

void ABossDemoPlayerCharacter::SelectAutocannon()
{
	ActiveWeapon = EBossDemoWeaponType::KineticAutocannon;
	UpdateWeaponVisuals();
}

void ABossDemoPlayerCharacter::SelectRailSlug()
{
	ActiveWeapon = EBossDemoWeaponType::ConcussionRailSlug;
	UpdateWeaponVisuals();
}

void ABossDemoPlayerCharacter::SelectCanister()
{
	ActiveWeapon = EBossDemoWeaponType::ImpactCanister;
	UpdateWeaponVisuals();
}

void ABossDemoPlayerCharacter::CycleWeaponNext()
{
	const int32 Next = (static_cast<int32>(ActiveWeapon) + 1) % 3;
	ActiveWeapon = static_cast<EBossDemoWeaponType>(Next);
	UpdateWeaponVisuals();
}

void ABossDemoPlayerCharacter::CycleWeaponPrev()
{
	const int32 Prev = (static_cast<int32>(ActiveWeapon) + 2) % 3;
	ActiveWeapon = static_cast<EBossDemoWeaponType>(Prev);
	UpdateWeaponVisuals();
}

void ABossDemoPlayerCharacter::OnResetPressed()
{
	Health = MaxHealth;
	Shield = MaxShield;
	if (UWorld* World = GetWorld())
	{
		if (ABossDemoGameMode* GM = World->GetAuthGameMode<ABossDemoGameMode>())
		{
			GM->ResetArena();
		}
	}
}

void ABossDemoPlayerCharacter::OnToggleBossHoldPressed()
{
	if (UWorld* World = GetWorld())
	{
		if (ABossDemoGameMode* GM = World->GetAuthGameMode<ABossDemoGameMode>())
		{
			if (ABossDemoSpiderActor* Boss = GM->FindActiveBoss())
			{
				Boss->ToggleHoldFireTest();
			}
		}
	}
}

void ABossDemoPlayerCharacter::OnToggleTelemetryPressed()
{
	bShowTelemetryOverlay = !bShowTelemetryOverlay;
}

void ABossDemoPlayerCharacter::SetFps30()
{
	ActiveFpsCap = 30;
	if (GEngine) { GEngine->SetMaxFPS(30.0f); }
}

void ABossDemoPlayerCharacter::SetFps60()
{
	ActiveFpsCap = 60;
	if (GEngine) { GEngine->SetMaxFPS(60.0f); }
}

void ABossDemoPlayerCharacter::SetFpsUncapped()
{
	ActiveFpsCap = 0;
	if (GEngine) { GEngine->SetMaxFPS(0.0f); }
}

void ABossDemoPlayerCharacter::UpdateWeaponVisuals()
{
	if (!AccentMaterial)
	{
		return;
	}
	FLinearColor Color = FLinearColor(0.18f, 0.92f, 1.0f, 1.0f);
	if (ActiveWeapon == EBossDemoWeaponType::KineticAutocannon)
	{
		Color = FLinearColor(1.0f, 0.72f, 0.18f, 1.0f);
	}
	else if (ActiveWeapon == EBossDemoWeaponType::ImpactCanister)
	{
		Color = FLinearColor(1.0f, 0.28f, 0.12f, 1.0f);
	}
	AccentMaterial->SetVectorParameterValue(TEXT("Color"), Color * 2.5f);
}

void ABossDemoPlayerCharacter::NotifyBossHit(const FBossDemoHitRecord& Record)
{
	RecentHitMarker = Record;
}

void ABossDemoPlayerCharacter::ApplyBossShockwaveDamage(float Amount, const FVector& LaunchVelocity)
{
	TimeSinceDamaged = 0.0f;
	float Remaining = Amount;
	if (Shield > 0.0f)
	{
		const float Absorbed = FMath::Min(Shield, Remaining);
		Shield -= Absorbed;
		Remaining -= Absorbed;
	}
	Health = FMath::Max(0.0f, Health - Remaining);
	LaunchCharacter(LaunchVelocity, false, true);
	if (Health <= 0.0f)
	{
		OnResetPressed();
	}
}

FString ABossDemoPlayerCharacter::GetActiveWeaponName() const
{
	switch (ActiveWeapon)
	{
	case EBossDemoWeaponType::KineticAutocannon: return TEXT("[1] AUTOCANNON (0.35 kg | 38 N*s)");
	case EBossDemoWeaponType::ConcussionRailSlug: return TEXT("[2] RAIL-SLUG (2.20 kg | 140 N*s)");
	case EBossDemoWeaponType::ImpactCanister: return TEXT("[3] CANISTER x3 (1.45 kg | 58 N*s)");
	}
	return TEXT("UNKNOWN");
}
