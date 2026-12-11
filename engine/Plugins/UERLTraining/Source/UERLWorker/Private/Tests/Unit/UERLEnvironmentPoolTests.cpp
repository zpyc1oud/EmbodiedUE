#include "Tests/UERLEnvironmentPoolTestSupport.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

using namespace UERLEnvironmentPoolTestSupport;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLEnvironmentPoolCanonicalInitializeTest,
	"UERL.Unit.Worker.EnvironmentPool.AC_UE_UNIT_ENV_POOL_001.CanonicalInitialize",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLEnvironmentPoolCanonicalInitializeTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.SetTransactional(false)
			.SetEditor(false));
	TSharedRef<FResetProbe> Probe = MakeShared<FResetProbe>();
	TSharedRef<IUERLEnvironmentFactory> EnvironmentFactory = MakeShared<FProbeEnvironmentFactory>();
	TSharedRef<IUERLRobotFactory> RobotFactory = MakeShared<FProbeRobotFactory>(Probe);

	FUERLProviderConfig RobotConfig;
	FUERLResetBinding& Binding = RobotConfig.ResetBindings.AddDefaulted_GetRef();
	Binding.Index = 0;
	Binding.Name = TEXT("probe.position");
	Binding.TargetType = TEXT("joint_position");

	FUERLEnvironmentPool Pool;
	FUERLProviderConfig EmptyConfig;
	FUERLTerrainConfig EmptyTerrain;
	FString Error;
	if (!TestTrue(TEXT("probe Environment Pool creates"), Pool.Create(
		*Scene->GetWorld(), 1,
		EnvironmentFactory, EmptyConfig,
		RobotFactory, RobotConfig,
		{}, EmptyTerrain, Error)))
	{
		return false;
	}
	TestTrue(TEXT("Initialize uses the Robot canonical state"), Pool.InitializeSlots({}, Error));
	TestTrue(TEXT("non-zero canonical position survives Initialize"), FMath::IsNearlyEqual(Probe->Position, 0.35));
	if (!TestEqual(TEXT("one initialized episode"), Pool.EpisodeIndices().Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("Initialize does not advance the episode"), Pool.EpisodeIndices()[0], uint64(0));

	TestTrue(TEXT("episode Reset accepts an explicit zero override"), Pool.ResetSlots({ 0 }, {}, { 0.0f }, Error));
	TestTrue(TEXT("zero remains a legal Python-owned value"), FMath::IsNearlyZero(Probe->Position));
	if (!TestEqual(TEXT("one reset episode"), Pool.EpisodeIndices().Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("episode Reset advances the episode"), Pool.EpisodeIndices()[0], uint64(1));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-ENV-POOL-001: Initialize preserves non-zero canonical state; Reset applies zero override"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLEnvironmentPoolResetTransactionTest,
	"UERL.Unit.Worker.EnvironmentPool.AC_UE_UNIT_ENV_POOL_002.ResetTransaction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLEnvironmentPoolResetTransactionTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.SetTransactional(false)
			.SetEditor(false));
	TSharedRef<FResetProbe> Probe = MakeShared<FResetProbe>();
	TSharedRef<IUERLEnvironmentFactory> EnvironmentFactory = MakeShared<FProbeEnvironmentFactory>();
	TSharedRef<IUERLRobotFactory> RobotFactory = MakeShared<FProbeRobotFactory>(Probe);

	FUERLProviderConfig RobotConfig;
	FUERLResetBinding& Binding = RobotConfig.ResetBindings.AddDefaulted_GetRef();
	Binding.Index = 0;
	Binding.Name = TEXT("probe.position");
	Binding.TargetType = TEXT("joint_position");

	FUERLEnvironmentPool Pool;
	FUERLProviderConfig EmptyConfig;
	FUERLTerrainConfig EmptyTerrain;
	FString Error;
	if (!TestTrue(TEXT("probe Environment Pool creates"), Pool.Create(
		*Scene->GetWorld(), 1,
		EnvironmentFactory, EmptyConfig,
		RobotFactory, RobotConfig,
		{}, EmptyTerrain, Error)))
	{
		return false;
	}
	TestTrue(TEXT("Initialize establishes the canonical Robot state"), Pool.InitializeSlots({}, Error));

	Probe->FailReset = true;
	const double PositionBeforeFailedReset = Probe->Position;
	TestFalse(TEXT("a rejected Robot reset fails the transaction"), Pool.ResetSlots({ 0 }, {}, { 0.25f }, Error));
	if (!TestEqual(TEXT("rejected reset retains one episode"), Pool.EpisodeIndices().Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("a rejected reset does not advance the episode"), Pool.EpisodeIndices()[0], uint64(0));
	TestTrue(TEXT("a rejected reset does not change Robot state"),
		FMath::IsNearlyEqual(Probe->Position, PositionBeforeFailedReset));
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-ENV-POOL-002: rejected reset does not commit episode or Robot state"));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLEnvironmentPoolSharedWorldTest,
	"UERL.Unit.Worker.EnvironmentPool.AC_UE_UNIT_ENV_POOL_005.SharedWorld",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLEnvironmentPoolSharedWorldTest::RunTest(const FString& Parameters)
{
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

	TSharedRef<IUERLEnvironmentFactory> EnvironmentFactory = UERLSharedMap::MakeFactory();
	FUERLProviderConfig EnvironmentInput;
	EnvironmentInput.Scalars.Add(UERLSharedMap::SpacingX, 1.0);
	EnvironmentInput.Scalars.Add(UERLSharedMap::SpacingY, 1.0);
	EnvironmentInput.Scalars.Add(UERLSharedMap::Columns, 2.0);
	FUERLProviderConfig EnvironmentConfig;
	FString Error;
	if (!EnvironmentFactory->ValidateConfig(EnvironmentInput, EnvironmentConfig, Error))
	{
		AddError(Error);
		return false;
	}
	TSharedRef<FSharedSlotProbe> Probe = MakeShared<FSharedSlotProbe>();
	TSharedRef<IUERLRobotFactory> RobotFactory = MakeShared<FSharedProbeRobotFactory>(Probe);
	FUERLProviderConfig RobotConfig;
	FUERLTerrainConfig EmptyTerrain;
	FUERLEnvironmentPool Pool;
	TestTrue(TEXT("EnvironmentPool accepts a shared map with no per-Slot actor ownership"), Pool.Create(
		World, 2,
		EnvironmentFactory, EnvironmentConfig,
		RobotFactory, RobotConfig,
		{}, EmptyTerrain, Error));
	TestEqual(TEXT("Robot receives both shared-world Slot contexts"), Probe->Slots.Num(), 2);
	for (const FUERLSlotContext& Slot : Probe->Slots)
	{
		TestTrue(TEXT("shared-world Slot has no Environment-owned actors"), Slot.EnvironmentActors.IsEmpty());
		TestEqual(TEXT("shared-world Slot receives a SharedWorld profile"),
			Slot.CollisionProfile.Scope(), EUERLEnvironmentCollisionScope::SharedWorld);
	}
	TestTrue(TEXT("shared-world Slots initialize through the normal reset lifecycle"),
		Pool.InitializeSlots({}, Error));
	TestEqual(TEXT("Initialize resets every shared-world Robot row"), Probe->ResetRows, 2);
	TestTrue(TEXT("shared-world sparse reset uses the normal pool path"),
		Pool.ResetSlots({ 1 }, {}, {}, Error));
	TestEqual(TEXT("sparse reset reaches only the selected shared-world Robot row"), Probe->ResetRows, 1);
	FUERLBatchBinding EmptyBinding;
	float StateData[2] = {};
	FUERLNamedStateWriter Writer(EmptyBinding, { StateData, 2, 1 });
	TestTrue(TEXT("state collection succeeds"), Pool.CollectState({ 0, 1 }, Writer, Error));
	TestEqual(TEXT("state collection reaches every selected shared-world Robot row"),
		Probe->CollectedRows, 2);

	FUERLTerrainConfig ProceduralTerrain;
	ProceduralTerrain.NumLevels = 1;
	ProceduralTerrain.CellSize[0] = 4.0;
	ProceduralTerrain.CellSize[1] = 4.0;
	FUERLTerrainTierConfig& Plane = ProceduralTerrain.Tiers.AddDefaulted_GetRef();
	Plane.Level = 0;
	Plane.Primitive = EUERLTerrainPrimitive::Plane;
	Plane.Params = MakeShared<FJsonObject>();
	Ground->SetBoxExtent(FVector(25.0, 25.0, 50.0));
	Ground->SetWorldLocation(FVector(150.0, 150.0, -50.0));
	TestFalse(TEXT("shared-world procedural terrain rejects WorldStatic outside the spawn rays"), Pool.Create(
		World, 2,
		EnvironmentFactory, EnvironmentConfig,
		RobotFactory, RobotConfig,
		{}, ProceduralTerrain, Error));
	Ground->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Error.Reset();
	const bool bCreatedProcedural = Pool.Create(
		World, 2,
		EnvironmentFactory, EnvironmentConfig,
		RobotFactory, RobotConfig,
		{}, ProceduralTerrain, Error);
	TestTrue(TEXT("shared-world Environment accepts procedural terrain without overlapping collision"),
		bCreatedProcedural);
	if (!bCreatedProcedural)
	{
		AddError(Error);
	}
	TestTrue(TEXT("shared procedural terrain leaves the pool created"), Pool.IsCreated());
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-ENV-POOL-005: SharedWorld completes authored and procedural lifecycle"));
	return true;
}


#endif
