#include "UERLRobotPawn.h"

#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "UERLRobotMovementComponent.h"

AUERLRobotPawn::AUERLRobotPawn()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PostPhysics;

	RobotMesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("RobotMesh"));
	SetRootComponent(RobotMesh);
	RobotMesh->SetCollisionProfileName(TEXT("PhysicsActor"));
	RobotMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	RobotMesh->SetSimulatePhysics(true);
	RobotMesh->SetNotifyRigidBodyCollision(true);

	CameraAnchor = CreateDefaultSubobject<USceneComponent>(TEXT("CameraAnchor"));
	CameraAnchor->SetupAttachment(RobotMesh);
	CameraAnchor->SetUsingAbsoluteLocation(true);
	CameraAnchor->SetUsingAbsoluteRotation(true);

	RobotMovement = CreateDefaultSubobject<UUERLRobotMovementComponent>(TEXT("RobotMovement"));
	RobotMovement->SetUpdatedComponent(RobotMesh);
}

void AUERLRobotPawn::BeginPlay()
{
	Super::BeginPlay();
	SnapCameraAnchorToRobot();
}

void AUERLRobotPawn::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	UpdateCameraAnchor(DeltaSeconds);
}

UPawnMovementComponent* AUERLRobotPawn::GetMovementComponent() const
{
	return RobotMovement;
}

FVector AUERLRobotPawn::GetPawnViewLocation() const
{
	if (CameraAnchor && bCameraAnchorInitialized)
	{
		return CameraAnchor->GetComponentLocation();
	}
	return GetActorLocation() + CameraAnchorOffset;
}

void AUERLRobotPawn::SnapCameraAnchorToRobot()
{
	if (!CameraAnchor || !RobotMesh)
	{
		return;
	}
	const FVector TargetLocation = RobotMesh->GetComponentLocation() + CameraAnchorOffset;
	const FRotator TargetYawOnly(0.0f, RobotMesh->GetComponentRotation().Yaw, 0.0f);
	CameraAnchor->SetWorldLocationAndRotation(TargetLocation, TargetYawOnly);
	bCameraAnchorInitialized = true;
}

void AUERLRobotPawn::UpdateCameraAnchor(float DeltaSeconds)
{
	if (!CameraAnchor || !RobotMesh)
	{
		return;
	}
	const FVector TargetLocation = RobotMesh->GetComponentLocation() + CameraAnchorOffset;
	const FRotator TargetYawOnly(0.0f, RobotMesh->GetComponentRotation().Yaw, 0.0f);
	if (!bCameraAnchorInitialized || DeltaSeconds <= 0.0f)
	{
		CameraAnchor->SetWorldLocationAndRotation(TargetLocation, TargetYawOnly);
		bCameraAnchorInitialized = true;
		return;
	}

	const FVector CurrentLocation = CameraAnchor->GetComponentLocation();
	const FVector NewLocation = CameraAnchorLocationLagSpeed > 0.0f
		? FMath::VInterpTo(CurrentLocation, TargetLocation, DeltaSeconds, CameraAnchorLocationLagSpeed)
		: TargetLocation;

	const FRotator CurrentRotation = CameraAnchor->GetComponentRotation();
	const FRotator NewRotation = CameraAnchorYawLagSpeed > 0.0f
		? FMath::RInterpTo(CurrentRotation, TargetYawOnly, DeltaSeconds, CameraAnchorYawLagSpeed)
		: TargetYawOnly;

	CameraAnchor->SetWorldLocationAndRotation(NewLocation, FRotator(0.0f, NewRotation.Yaw, 0.0f));
}
