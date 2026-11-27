#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "BossDemo/BossDemoProjectile.h"
#include "BossDemo/BossDemoSpiderActor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PreviewScene.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyComponent.h"

namespace
{
	struct FBossPhysicsGuard
	{
		FBossPhysicsGuard()
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			OldTickAsync = Settings->bTickPhysicsAsync;
			OldSubstepping = Settings->bSubstepping;
			OldSubsteppingAsync = Settings->bSubsteppingAsync;
			OldSubstepDelta = Settings->MaxSubstepDeltaTime;
			OldMaxSubsteps = Settings->MaxSubsteps;
			OldMinDelta = Settings->MinPhysicsDeltaTime;
			Settings->bTickPhysicsAsync = false;
			Settings->bSubstepping = true;
			Settings->bSubsteppingAsync = false;
			Settings->MaxSubstepDeltaTime = 0.005f;
			Settings->MaxSubsteps = 7;
			Settings->MinPhysicsDeltaTime = 0.0f;
		}
		~FBossPhysicsGuard()
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			Settings->bTickPhysicsAsync = OldTickAsync;
			Settings->bSubstepping = OldSubstepping;
			Settings->bSubsteppingAsync = OldSubsteppingAsync;
			Settings->MaxSubstepDeltaTime = OldSubstepDelta;
			Settings->MaxSubsteps = OldMaxSubsteps;
			Settings->MinPhysicsDeltaTime = OldMinDelta;
		}
		bool OldTickAsync = false;
		bool OldSubstepping = false;
		bool OldSubsteppingAsync = false;
		float OldSubstepDelta = 0.0f;
		int32 OldMaxSubsteps = 0;
		float OldMinDelta = 0.0f;
	};

	void StepWorld(
		UWorld* World,
		float TotalSeconds,
		float Dt = 0.025f,
		ABossDemoSpiderActor* Boss = nullptr,
		ABossDemoProjectile* Projectile = nullptr)
	{
		const int32 Steps = FMath::Max(1, FMath::RoundToInt(TotalSeconds / Dt));
		for (int32 i = 0; i < Steps; ++i)
		{
			if (IsValid(Boss) && !Boss->HasActorBegunPlay())
			{
				Boss->Tick(Dt);
			}
			if (IsValid(Projectile) && !Projectile->HasActorBegunPlay())
			{
				Projectile->Tick(Dt);
			}
			World->Tick(ELevelTick::LEVELTICK_All, Dt);
			++GFrameCounter;
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBossArenaChaseAndBallisticImpactTest,
	"BossArena.Integration.BossDemo.ChaseAndBallisticImpact",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBossArenaChaseAndBallisticImpactTest::RunTest(const FString& Parameters)
{
	FBossPhysicsGuard PhysicsGuard;
	UUERLPolicyArtifactAsset* PolicyAsset = LoadObject<UUERLPolicyArtifactAsset>(
		nullptr, TEXT("/Game/BossDemo/DA_PhantomX_Boss3x.DA_PhantomX_Boss3x"));
	TestNotNull(TEXT("3.0x Boss policy artifact loads"), PolicyAsset);
	if (!PolicyAsset)
	{
		return false;
	}

	FPreviewScene PreviewScene(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* World = PreviewScene.GetWorld();
	TestNotNull(TEXT("preview world exists"), World);
	if (!World)
	{
		return false;
	}

	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	TestNotNull(TEXT("cube mesh exists"), Cube);
	if (!Cube)
	{
		return false;
	}

	AStaticMeshActor* Floor = World->SpawnActor<AStaticMeshActor>(FVector(0.0, 0.0, -50.0), FRotator::ZeroRotator);
	UStaticMeshComponent* FloorComp = Floor ? Floor->GetStaticMeshComponent() : nullptr;
	TestNotNull(TEXT("arena floor spawns"), FloorComp);
	if (!FloorComp)
	{
		return false;
	}
	FloorComp->SetStaticMesh(Cube);
	FloorComp->SetMobility(EComponentMobility::Static);
	FloorComp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	FloorComp->SetCollisionObjectType(ECC_WorldStatic);
	FloorComp->SetCollisionResponseToAllChannels(ECR_Block);
	FloorComp->SetWorldScale3D(FVector(50.0, 50.0, 1.0));

	ABossDemoSpiderActor* Boss = World->SpawnActor<ABossDemoSpiderActor>(
		ABossDemoSpiderActor::StaticClass(), FVector(0.0, 0.0, 48.0), FRotator::ZeroRotator);
	TestNotNull(TEXT("Boss actor spawns"), Boss);
	if (!Boss || !Boss->GetPolicyComponent())
	{
		return false;
	}

	Boss->GetPolicyComponent()->Artifact = PolicyAsset;
	Boss->SetTargetLocationOverride(FVector(1500.0, 0.0, 0.0));
	Boss->DispatchBeginPlay();
	if (!Boss->GetPolicyComponent()->IsRunning())
	{
		Boss->GetPolicyComponent()->StartPolicy();
	}
	// Tick bootstrap
	StepWorld(World, 0.10f, 0.025f, Boss);
	TestTrue(TEXT("Boss policy starts running"), Boss->GetPolicyComponent()->IsRunning());
	TestEqual(TEXT("No fault at startup"), Boss->GetPolicyComponent()->GetLastError(), FString());
	if (!Boss->GetPolicyComponent()->IsRunning())
	{
		return false;
	}

	FUERLPolicyTelemetrySummary StartTelemetry;
	Boss->GetPolicyComponent()->GetTelemetrySummary(StartTelemetry);
	const FVector StartBoneLoc = Boss->GetBossMesh() ? Boss->GetBossMesh()->GetBoneLocation(TEXT("base_link")) : Boss->GetActorLocation();

	// Phase 1: Chase target point along +X for 2.5 seconds.
	StepWorld(World, 2.50f, 0.025f, Boss);
	TestTrue(TEXT("Boss commands forward velocity > 0.5 m/s"), Boss->GetCommandedPlanarVelocity().X > 0.5f);
	FUERLPolicyTelemetrySummary ChaseTelemetry;
	Boss->GetPolicyComponent()->GetTelemetrySummary(ChaseTelemetry);
	const FVector ChaseBoneLoc = Boss->GetBossMesh() ? Boss->GetBossMesh()->GetBoneLocation(TEXT("base_link")) : Boss->GetActorLocation();
	const float DisplacementMeters = (ChaseBoneLoc - StartBoneLoc).Size2D() / 100.0f;
	AddInfo(FString::Printf(
		TEXT("Chase 2.5s: displacement=%.3f m fwd_x_cm=%.1f tilt=%.2f deg cmd_x=%.2f active=%d seq=%lld obs_dt=%.4f"),
		DisplacementMeters,
		ChaseBoneLoc.X - StartBoneLoc.X,
		ChaseTelemetry.RootTiltDegrees,
		Boss->GetCommandedPlanarVelocity().X,
		Boss->GetPolicyComponent()->IsRunning() ? 1 : 0,
		ChaseTelemetry.ControlFrameSequence,
		ChaseTelemetry.ObservationDtSeconds));
	TestTrue(TEXT("Boss moves toward chase target (> 0.6 m)"), DisplacementMeters > 0.6f);
	TestTrue(TEXT("Boss stays upright while chasing (< 35 deg)"), ChaseTelemetry.RootTiltDegrees < 35.0f);
	TestTrue(TEXT("Policy still active without fault"), Boss->GetPolicyComponent()->IsRunning());

	// Phase 2: Fire a heavy 2.2 kg ConcussionRailSlug laterally (-Y) at the Boss torso.
	const FVector PreImpactVel = ChaseTelemetry.ActualRootVelocityMps;
	const FVector BossCoreLoc = ChaseBoneLoc + FVector(2.5, 0.0, 2.0);
	const FVector ShotOrigin = BossCoreLoc + FVector(0.0, 180.0, 1.0);
	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	ABossDemoProjectile* Slug = World->SpawnActor<ABossDemoProjectile>(
		ShotOrigin, FRotator(0.0f, -90.0f, 0.0f), SpawnParams);
	TestNotNull(TEXT("ConcussionRailSlug spawns"), Slug);
	if (Slug)
	{
		Slug->DispatchBeginPlay();
		Slug->LaunchProjectile(EBossDemoWeaponType::ConcussionRailSlug, FVector(0.0f, -1.0f, 0.0f), nullptr);
	}

	StepWorld(World, 0.25f, 0.025f, Boss, Slug);
	TestTrue(TEXT("Projectile registered hit on Boss"), Boss->GetLastHitRecord().Zone != EBossDemoHitZone::None);
	TestTrue(TEXT("Ballistic impulse > 50 N*s"), Boss->GetLastHitRecord().ImpulseNs > 50.0f);

	// Verify RL policy recovers and stays running & upright 2.0s post-impact.
	StepWorld(World, 2.00f, 0.025f, Boss);
	FUERLPolicyTelemetrySummary RecoveryTelemetry;
	Boss->GetPolicyComponent()->GetTelemetrySummary(RecoveryTelemetry);
	AddInfo(FString::Printf(
		TEXT("Post-impact recovery: hit_zone=%d bone=%s impulse=%.1f N*s pre_vy=%.2f post_tilt=%.2f deg"),
		static_cast<int32>(Boss->GetLastHitRecord().Zone),
		*Boss->GetLastHitRecord().BoneName.ToString(),
		Boss->GetLastHitRecord().ImpulseNs,
		PreImpactVel.Y,
		RecoveryTelemetry.RootTiltDegrees));
	TestTrue(TEXT("Boss remains active after heavy projectile impact"), Boss->GetPolicyComponent()->IsRunning());
	TestTrue(TEXT("Boss stays upright or recovers (< 45 deg)"), RecoveryTelemetry.RootTiltDegrees < 45.0f);
	TestEqual(TEXT("No policy error after impact"), Boss->GetPolicyComponent()->GetLastError(), FString());
	Boss->GetPolicyComponent()->StopPolicy();
	return true;
}

#endif
