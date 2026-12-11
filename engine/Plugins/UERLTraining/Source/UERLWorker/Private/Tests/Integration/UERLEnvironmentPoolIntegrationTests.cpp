#include "Tests/UERLEnvironmentPoolTestSupport.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

using namespace UERLEnvironmentPoolTestSupport;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLEnvironmentPoolTerrainAtlasResetTest,
	"UERL.Integration.Worker.EnvironmentPool.AC_UE_INTEGRATION_ENV_POOL_004.TerrainAtlasReset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLEnvironmentPoolTerrainAtlasResetTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.SetTransactional(false)
			.SetEditor(false));
	TSharedRef<IUERLEnvironmentFactory> EnvironmentFactory = UERLIsolatedGrid::MakeFactory();
	FUERLProviderConfig EnvironmentConfigInput;
	EnvironmentConfigInput.Scalars.Add(UERLIsolatedGrid::SpacingX, 5.0);
	EnvironmentConfigInput.Scalars.Add(UERLIsolatedGrid::SpacingY, 5.0);
	EnvironmentConfigInput.Scalars.Add(UERLIsolatedGrid::Columns, 1.0);
	FUERLProviderConfig EnvironmentConfig;
	FString Error;
	TestTrue(TEXT("isolated-grid terrain config validates"), EnvironmentFactory->ValidateConfig(
		EnvironmentConfigInput, EnvironmentConfig, Error));

	TSharedRef<FResetProbe> Probe = MakeShared<FResetProbe>();
	TSharedRef<IUERLRobotFactory> RobotFactory = MakeShared<FProbeRobotFactory>(Probe);
	FUERLProviderConfig RobotConfig;
	FUERLResetBinding& Binding = RobotConfig.ResetBindings.AddDefaulted_GetRef();
	Binding.Index = 0;
	Binding.Name = TEXT("probe.position");
	Binding.TargetType = TEXT("joint_position");

	FUERLTerrainConfig Terrain;
	Terrain.NumLevels = 2;
	Terrain.CellSize[0] = 4.0;
	Terrain.CellSize[1] = 4.0;
	for (int32 Level = 0; Level < Terrain.NumLevels; ++Level)
	{
		FUERLTerrainTierConfig& Tier = Terrain.Tiers.AddDefaulted_GetRef();
		Tier.Level = Level;
		Tier.Primitive = EUERLTerrainPrimitive::Plane;
		Tier.Params = MakeShared<FJsonObject>();
	}

	FUERLEnvironmentPool Pool;
	TestTrue(TEXT("pool creates one isolated procedural Slot"), Pool.Create(
		*Scene->GetWorld(), 1,
		EnvironmentFactory, EnvironmentConfig,
		RobotFactory, RobotConfig,
		{}, Terrain, Error));
	if (Probe->Slots.Num() != 1 || Probe->Slots[0].EnvironmentActors.Num() != 2)
	{
		AddError(Error);
		return false;
	}
	const TWeakObjectPtr<AActor> AtlasOwner = Probe->Slots[0].EnvironmentActors.Last();
	TestTrue(TEXT("procedural Slot exposes a live atlas owner"), AtlasOwner.IsValid());

	TestTrue(TEXT("initialization selects the first pre-generated level"), Pool.InitializeSlots({ 0 }, Error));
	const FVector Level0Origin = Probe->LastOrigin;
	TestTrue(TEXT("reset selects the second pre-generated level"),
		Pool.ResetSlots({ 0 }, { 1 }, { 0.25f }, Error));
	TestTrue(TEXT("terrain level reset changes only the selected origin"),
		FMath::IsNearlyEqual(Probe->LastOrigin.X - Level0Origin.X, 400.0)
			&& FMath::IsNearlyEqual(Probe->LastOrigin.Y, Level0Origin.Y)
			&& FMath::IsNearlyEqual(Probe->LastOrigin.Z, Level0Origin.Z));
	TestTrue(TEXT("terrain level reset keeps the static atlas owner"),
		AtlasOwner.IsValid() && Probe->Slots[0].EnvironmentActors.Last() == AtlasOwner);
	AddInfo(TEXT("[VERIFY] AC-UE-INTEGRATION-ENV-POOL-004: terrain reset selects a cached level without rebuilding the atlas"));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLEnvironmentPoolSharedGroundFrictionTest,
	"UERL.Integration.Worker.EnvironmentPool.AC_UE_INTEGRATION_ENV_POOL_006.SharedGroundFrictionStaysPerSlot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLEnvironmentPoolSharedGroundFrictionTest::RunTest(const FString& Parameters)
{
	FModuleManager::Get().LoadModuleChecked(TEXT("UERLRobot"));
	TUniquePtr<FPreviewScene> Scene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.SetTransactional(false)
			.SetEditor(false));
	UWorld& World = *Scene->GetWorld();
	AActor* GroundOwner = World.SpawnActor<AActor>();
	UBoxComponent* Ground = NewObject<UBoxComponent>(GroundOwner);
	GroundOwner->SetRootComponent(Ground);
	Ground->SetBoxExtent(FVector(1000.0, 1000.0, 50.0));
	Ground->SetWorldLocation(FVector(0.0, 0.0, -50.0));
	Ground->SetCollisionObjectType(ECC_WorldStatic);
	Ground->SetCollisionResponseToAllChannels(ECR_Block);
	Ground->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	Ground->RegisterComponent();

	FString Error;
	TSharedRef<IUERLEnvironmentFactory> EnvironmentFactory = UERLSharedMap::MakeFactory();
	FUERLProviderConfig EnvironmentInput;
	EnvironmentInput.Scalars.Add(UERLSharedMap::SpacingX, 3.0);
	EnvironmentInput.Scalars.Add(UERLSharedMap::SpacingY, 3.0);
	EnvironmentInput.Scalars.Add(UERLSharedMap::Columns, 2.0);
	FUERLProviderConfig EnvironmentConfig;
	const TSharedPtr<IUERLRobotFactory> RobotFactory = FUERLRobotRegistry::Get().Resolve(
		FName(TEXT("uerl.robot.skeletal_mesh")), Error);
	FUERLProviderConfig RobotInput;
	RobotInput.AssetPath = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");
	FUERLProviderConfig RobotConfig;
	if (!EnvironmentFactory->ValidateConfig(EnvironmentInput, EnvironmentConfig, Error)
		|| !RobotFactory.IsValid()
		|| !RobotFactory->ValidateConfig(RobotInput, RobotConfig, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLEnvironmentPool Pool;
	FUERLTerrainConfig EmptyTerrain;
	if (!Pool.Create(
			World, 2, EnvironmentFactory, EnvironmentConfig,
			RobotFactory.ToSharedRef(), RobotConfig, {}, EmptyTerrain, Error)
		|| !Pool.InitializeSlots({}, Error))
	{
		AddError(Error);
		return false;
	}

	// Static >= dynamic so Chaos' max(dynamic, static) static rule keeps the declared value.
	const FVector SlotFriction[] = { FVector(0.9, 0.6, 0.0), FVector(1.05, 0.8, 0.0) };
	FUERLEventBatch Event;
	Event.Kind = EUERLEventKind::GroundFriction;
	Event.SlotIds = { 0, 1 };
	Event.Values = { SlotFriction[0], SlotFriction[1] };
	TestTrue(TEXT("per-Slot ground friction applies on one shared ground"), Pool.ApplyEvent(Event, Error));

	TArray<USkeletalMeshComponent*> Robots;
	for (TActorIterator<AActor> It(&World); It; ++It)
	{
		if (USkeletalMeshComponent* Candidate = It->FindComponentByClass<USkeletalMeshComponent>())
		{
			Robots.Add(Candidate);
		}
	}
	// SharedMap places Slot 0 first along +X.
	Robots.Sort([](const USkeletalMeshComponent& Left, const USkeletalMeshComponent& Right)
	{
		return Left.GetComponentLocation().X < Right.GetComponentLocation().X;
	});
	TestEqual(TEXT("both Slot robots spawned on the shared ground"), Robots.Num(), 2);
	UPhysicalMaterial* GroundMaterial = Ground->GetBodyInstance()->GetSimplePhysicalMaterial();
	TestNotNull(TEXT("shared ground exposes a neutralized physical material"), GroundMaterial);
	if (GroundMaterial)
	{
		TestEqual(TEXT("shared ground uses Multiply combine mode"),
			GroundMaterial->FrictionCombineMode, TEnumAsByte<EFrictionCombineMode::Type>(EFrictionCombineMode::Multiply));
		TestTrue(TEXT("shared ground overrides friction combine mode"), GroundMaterial->bOverrideFrictionCombineMode);
		TestTrue(TEXT("shared ground dynamic friction is neutralized to 1.0"),
			FMath::IsNearlyEqual(static_cast<double>(GroundMaterial->Friction), 1.0, 1.0e-5));
		TestTrue(TEXT("shared ground static friction is neutralized to 1.0"),
			FMath::IsNearlyEqual(static_cast<double>(GroundMaterial->StaticFriction), 1.0, 1.0e-5));
	}
	for (int32 SlotId = 0; SlotId < Robots.Num() && SlotId < 2; ++SlotId)
	{
		UPhysicalMaterial* RobotMaterial = Robots[SlotId]->GetPhysicsMaterialOverride();
		TestNotNull(TEXT("each Slot robot carries its own friction material"), RobotMaterial);
		if (!RobotMaterial || !GroundMaterial)
		{
			continue;
		}
		TestEqual(TEXT("Slot robot uses Multiply combine mode"),
			RobotMaterial->FrictionCombineMode, TEnumAsByte<EFrictionCombineMode::Type>(EFrictionCombineMode::Multiply));
		TestTrue(TEXT("Slot robot overrides friction combine mode"), RobotMaterial->bOverrideFrictionCombineMode);
		const double Dynamic = static_cast<double>(RobotMaterial->Friction) * static_cast<double>(GroundMaterial->Friction);
		const double Static = static_cast<double>(FMath::Max(RobotMaterial->Friction, RobotMaterial->StaticFriction))
			* static_cast<double>(FMath::Max(GroundMaterial->Friction, GroundMaterial->StaticFriction));
		AddInfo(FString::Printf(TEXT("[VERIFY] Slot %d contact friction static=%.4f dynamic=%.4f"), SlotId, Static, Dynamic));
		TestTrue(TEXT("contact static friction equals the declared Slot value"),
			FMath::IsNearlyEqual(Static, SlotFriction[SlotId].X, 1.0e-5));
		TestTrue(TEXT("contact dynamic friction equals the declared Slot value"),
			FMath::IsNearlyEqual(Dynamic, SlotFriction[SlotId].Y, 1.0e-5));
	}
	// Repeated events must not replace the saved original with the transient material.
	TestTrue(TEXT("repeated ground friction applies"), Pool.ApplyEvent(Event, Error));
	Pool.Destroy();
	TestNull(TEXT("shutdown restores an absent authored material override"), Ground->GetPhysicsMaterialOverride());

	UPhysicalMaterial* AuthoredMaterial = NewObject<UPhysicalMaterial>(GroundOwner);
	AuthoredMaterial->Friction = 0.4f;
	Ground->SetPhysMaterialOverride(AuthoredMaterial);
	if (!Pool.Create(
			World, 2, EnvironmentFactory, EnvironmentConfig,
			RobotFactory.ToSharedRef(), RobotConfig, {}, EmptyTerrain, Error)
		|| !Pool.InitializeSlots({}, Error))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("friction replaces an authored override"), Pool.ApplyEvent(Event, Error));
	TestTrue(TEXT("repeated friction preserves the original override"), Pool.ApplyEvent(Event, Error));
	Pool.Destroy();
	TestTrue(TEXT("shutdown restores the original authored material override"),
		Ground->GetPhysicsMaterialOverride() == AuthoredMaterial);
	AddInfo(TEXT("[VERIFY] AC-UE-INTEGRATION-ENV-POOL-006: SharedWorld Slots keep distinct Chaos contact friction on one ground"));
	return true;
}

#endif
