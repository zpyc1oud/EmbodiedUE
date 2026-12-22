#include "Misc/AutomationTest.h"
#include "UERLHeightFieldInput.h"
#include "UERLRayGroundInput.h"
#include "UERLSlotCollisionPlan.h"
#include "UERLStaticHeightField.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "PreviewScene.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUERLHeightFieldInputTest, "UERL.Integration.Robot.HeightField.Input",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLHeightFieldInputTest::RunTest(const FString&)
{
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(false).SetTransactional(false).SetEditor(false));
	UWorld* World = Scene.GetWorld();
	if (!TestNotNull(TEXT("world"), World)) { return false; }
	// Serialized-grid fixtures have NO collision: any accidental fallback to rays must fail.
	auto CreateBaker = [World](const FVector& Origin, TArray<float> Heights)
	{
		auto* Source = World->SpawnActor<AStaticMeshActor>();
		auto* Baker = World->SpawnActor<AUERLHeightFieldBaker>(AUERLHeightFieldBaker::StaticClass(),
			Origin, FRotator::ZeroRotator);
		if (!Source || !Baker) { return static_cast<AUERLHeightFieldBaker*>(nullptr); }
		Baker->BakedGroundSources = {Source};
		Baker->HeightField = NewObject<UUERLStaticHeightField>(Baker);
		auto& Grid = Baker->HeightField->Grid;
		Grid.OriginCm = Origin;
		Grid.Cells = FIntPoint(2, 2);
		Grid.CellSizeCm = 10.0;
		Grid.HeightsCm = MoveTemp(Heights);
		Grid.ValidBits = {0b0111}; // (1,1) is a hole
		Grid.Sources.Add(TEXT("fixture"));
		return Baker;
	};
	auto* A = CreateBaker(FVector(0, 0, 0), {10, 20, 30, 0});
	auto* B = CreateBaker(FVector(20, 0, 0), {60, 70, 80, 0});
	if (!A || !B) { AddError(TEXT("missing grids")); return false; }

	FString Error;
	FUERLSlotCollisionPlan Plan;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error))
	{
		AddError(Error); return false;
	}
	FUERLInputRegistry Registry;
	if (!Registry.RegisterFactory(MakeUERLHeightFieldInputFactory(), Error))
	{
		AddError(Error); return false;
	}
	FUERLInputSpec Spec;
	Spec.Name = TEXT("scan");
	Spec.ProviderId = TEXT("uerl.height_field");
	Spec.Attachment = TEXT("root");
	Spec.ParametersJson = TEXT("{\"offsets_m\":[[0,0],[0.1,0],[0.2,0]],\"start_height_m\":0.2,\"end_depth_m\":0.5}");
	FUERLInputSlotBinding Train;
	Train.World = World;
	Train.Slot.SlotId = 0;
	Train.Slot.AtlasColumn = 0;
	Train.Slot.CollisionProfile = Plan.Profile(0);
	Train.SceneBindings.Add(TEXT("ground"), {A->BakedGroundSources[0].Get()});
	FTransform Pose(FQuat::Identity, FVector(5, 5, 50));
	Train.TransformReaders.Add(TEXT("root"), [&Pose](FTransform& Out, FString&) { Out = Pose; return true; });
	FUERLInputSlotBinding Game = Train;
	Game.Slot.SlotId = 1;
	Game.Slot.AtlasColumn = INDEX_NONE;
	Game.Slot.CollisionProfile = Plan.Profile(1);
	Game.Slot.TerrainQueryPurpose = EUERLTerrainQueryPurpose::DeploymentWorldStatic;
	Game.SceneBindings.Reset();

	FUERLCompiledInputSet Inputs;
	if (!Inputs.Bind(Registry, {Spec}, {Train, Game}, Error)) { AddError(Error); return false; }
	const auto& Fields = Inputs.GetFields();
	TestTrue(TEXT("new provider source and unchanged observation field"),
		Fields.Num() == 1 && Fields[0].Name == FName(TEXT("input.scan.height"))
		&& Fields[0].Source == TEXT("uerl.height_field") && Fields[0].Unit == TEXT("m")
		&& Fields[0].CoordinateFrame == TEXT("world/z-relative") && Fields[0].Semantic == TEXT("terrain_height")
		&& Fields[0].Width == 3);
	FUERLInputSampleStamp Stamp;
	Stamp.Sequence = 1;
	Stamp.SolverTimeSeconds = 0.02;
	TConstArrayView<float> Values;
	auto Check = [&Values](float X, float Y, float Z)
	{
		return Values.Num() == 3 && FMath::IsNearlyEqual(Values[0], X, 1e-5f)
			&& FMath::IsNearlyEqual(Values[1], Y, 1e-5f) && FMath::IsNearlyEqual(Values[2], Z, 1e-5f);
	};
	TestTrue(TEXT("training column uses its own bake, end on crossing neighbouring column"),
		Inputs.Sample(0, Stamp, Values, Error) && Check(-.4f, -.3f, -.5f));
	TestFalse(TEXT("game does not stitch probes across disjoint map bakes"),
		Inputs.Sample(1, Stamp, Values, Error));
	Pose = FTransform(FRotator(0, 90, 0).Quaternion(), FVector(5, 5, 50));
	Stamp.Sequence++;
	Stamp.SolverTimeSeconds += .02;
	TestTrue(TEXT("yaw aligned offsets follow root world rotation"),
		Inputs.Sample(0, Stamp, Values, Error) && Check(-.4f, -.2f, -.5f));
	TestFalse(TEXT("game fault remains latched"), Inputs.Sample(1, Stamp, Values, Error));
	TestTrue(TEXT("fault does not publish partial values"), Values.IsEmpty());

	// Explicit deployment binding cannot read neighbour; clearance flips sign, range is enforced.
	Spec.ParametersJson = TEXT("{\"offsets_m\":[[0,0]],\"start_height_m\":0.2,\"end_depth_m\":0.5,\"output\":\"clearance\",\"alignment\":\"world\"}");
	// No explicit binding: root inside B selects B independently of the original training route.
	if (!Inputs.Bind(Registry, {Spec}, {Game}, Error)) { AddError(Error); return false; }
	Spec.SceneBindings = {TEXT("gruond")};
	TestFalse(TEXT("unknown logical binding cannot fall back to map ground"),
		Inputs.Bind(Registry, {Spec}, {Game}, Error));
	Spec.SceneBindings.Reset();
	if (!Inputs.Bind(Registry, {Spec}, {Game}, Error)) { AddError(Error); return false; }
	Pose = FTransform(FQuat::Identity, FVector(25, 5, 80));
	TestTrue(TEXT("game root selects unique grid B"),
		Inputs.Sample(1, Stamp, Values, Error) && Values.Num() == 1 && FMath::IsNearlyEqual(Values[0], .2f));
	Pose.SetLocation(FVector(35, 15, 80));
	Stamp.Sequence++;
	Stamp.SolverTimeSeconds += .02;
	TestFalse(TEXT("game hole faults"), Inputs.Sample(1, Stamp, Values, Error));
	Game.SceneBindings = Train.SceneBindings;
	if (!Inputs.Bind(Registry, {Spec}, {Train, Game}, Error)) { AddError(Error); return false; }
	Pose = FTransform(FQuat::Identity, FVector(5, 5, 50));
	TestTrue(TEXT("clearance reverses height sign"),
		Inputs.Sample(1, Stamp, Values, Error) && Values.Num() == 1 && FMath::IsNearlyEqual(Values[0], .4f));
	Pose.SetLocation(FVector(25, 5, 50));
	Stamp.Sequence++;
	Stamp.SolverTimeSeconds += .02;
	TestFalse(TEXT("explicit deployment does not use neighbour's baked surface"), Inputs.Sample(1, Stamp, Values, Error));
	Pose.SetLocation(FVector(5, 5, -20));
	TestTrue(TEXT("surface above query start becomes the Atlas end sentinel"),
		Inputs.Sample(0, Stamp, Values, Error) && Values.Num() == 1 && FMath::IsNearlyEqual(Values[0], .5f));
	Pose.SetLocation(FVector(5, 5, 100));
	Stamp.Sequence++;
	Stamp.SolverTimeSeconds += .02;
	TestTrue(TEXT("surface below query end becomes the Atlas end sentinel"),
		Inputs.Sample(0, Stamp, Values, Error) && Values.Num() == 1 && FMath::IsNearlyEqual(Values[0], .5f));

	Pose.SetLocation(FVector(5, 5, -10));
	Stamp.Sequence++;
	Stamp.SolverTimeSeconds += .02;
	TestTrue(TEXT("upper vertical range boundary is inclusive"),
		Inputs.Sample(0, Stamp, Values, Error) && Values.Num() == 1 && FMath::IsNearlyEqual(Values[0], -.2f));

	// In world alignment the yaw does not turn the horizontal offsets.
	Spec.ParametersJson = TEXT("{\"offsets_m\":[[0.1,0]],\"alignment\":\"world\"}");
	if (!Inputs.Bind(Registry, {Spec}, {Train}, Error)) { AddError(Error); return false; }
	Pose = FTransform(FRotator(0, 90, 0).Quaternion(), FVector(5, 5, 50));
	TestTrue(TEXT("world aligned offset ignores root yaw"),
		Inputs.Sample(0, Stamp, Values, Error) && Values.Num() == 1 && FMath::IsNearlyEqual(Values[0], -.3f));

	// Rebinding is mandatory after replacing the baked data asset.
	if (!Inputs.Bind(Registry, {Spec}, {Train}, Error)) { AddError(Error); return false; }
	Pose.SetLocation(FVector(5, 5, 50));
	A->HeightField = NewObject<UUERLStaticHeightField>(A);
	TestFalse(TEXT("asset replacement invalidates cached slot"), Inputs.Sample(0, Stamp, Values, Error));
	A->HeightField = nullptr;
	TestFalse(TEXT("slot cannot rebind missing asset"), Inputs.Bind(Registry, {Spec}, {Train}, Error));

	Train.SceneBindings.Reset();
	TestFalse(TEXT("training cannot bind without explicit ground"), Inputs.Bind(Registry, {Spec}, {Train}, Error));
	Train.SceneBindings.Add(TEXT("ground"), {A->BakedGroundSources[0].Get(), B->BakedGroundSources[0].Get()});
	TestFalse(TEXT("mismatched allowed actors cannot use a partial bake"),
		Inputs.Bind(Registry, {Spec}, {Train}, Error));
	Spec.ParametersJson = TEXT("{}");
	// A second game bake covering root makes selection ambiguous, not priority-ordered.
	A->Destroy();
	auto* C = CreateBaker(FVector(20, 0, 0), {55, 65, 75, 0});
	if (!C) { AddError(TEXT("missing overlapping grid")); return false; }
	Game.SceneBindings.Reset();
	if (!Inputs.Bind(Registry, {Spec}, {Game}, Error)) { AddError(Error); return false; }
	Pose.SetLocation(FVector(25, 5, 80));
	TestFalse(TEXT("overlapping root coverage faults"), Inputs.Sample(1, Stamp, Values, Error));
	C->Destroy();
	if (!Inputs.Bind(Registry, {Spec}, {Game}, Error)) { AddError(Error); return false; }
	B->BakedGroundSources[0]->Destroy();
	TestFalse(TEXT("destroyed source faults rather than sampling stale geometry"),
		Inputs.Sample(1, Stamp, Values, Error));
	B->Destroy();
	B = CreateBaker(FVector(20, 0, 0), {60, 70, 80, 0});
	if (!B || !Inputs.Bind(Registry, {Spec}, {Game}, Error)) { AddError(Error); return false; }
	B->Destroy();
	TestFalse(TEXT("destroyed map bake faults rather than sampling stale asset"),
		Inputs.Sample(1, Stamp, Values, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUERLHeightFieldRayParityTest, "UERL.Integration.Robot.HeightField.RayParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLHeightFieldRayParityTest::RunTest(const FString&)
{
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(true).ShouldSimulatePhysics(true).SetTransactional(false).SetEditor(false));
	UWorld* World = Scene.GetWorld();
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("world"), World) || !TestNotNull(TEXT("cube fixture"), Cube)) { return false; }
	auto Box = [World, Cube](const FVector& Pos, const FVector& Scale)
	{
		auto* Actor = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), Pos, FRotator::ZeroRotator);
		if (!Actor) { return Actor; }
		auto* Mesh = Actor->GetStaticMeshComponent();
		Mesh->SetStaticMesh(Cube);
		Mesh->SetMobility(EComponentMobility::Static);
		Mesh->SetWorldScale3D(Scale);
		Mesh->SetCollisionObjectType(ECC_WorldStatic);
		Mesh->SetCollisionResponseToAllChannels(ECR_Block);
		Mesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		return Actor;
	};
	// Both colliders are real convex solids. The step's bottom touches the floor
	// (Z=0); it begins precisely at the X=10cm cell boundary.
	auto* Floor = Box(FVector(15, 15, -5), FVector(.30, .30, .10));
	auto* Step = Box(FVector(20, 15, 3), FVector(.20, .30, .06));
	auto* Baker = World->SpawnActor<AUERLHeightFieldBaker>();
	if (!Floor || !Step || !Baker) { AddError(TEXT("missing collision fixture")); return false; }
	Baker->Cells = FIntPoint(4, 3);
	Baker->CellSizeCm = 10;
	Baker->GroundSources = {Floor, Step};
	Baker->HeightField = NewObject<UUERLStaticHeightField>(Baker);
	FString Error;
	if (!Baker->Bake(Error)) { AddError(Error); return false; }

	FUERLSlotCollisionPlan Plan;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)) { AddError(Error); return false; }
	FUERLInputRegistry Registry;
	if (!Registry.RegisterFactory(MakeUERLRayGroundInputFactory(), Error)
		|| !Registry.RegisterFactory(MakeUERLHeightFieldInputFactory(), Error))
	{ AddError(Error); return false; }
	FUERLInputSpec Ray;
	Ray.Name = TEXT("ray");
	Ray.ProviderId = TEXT("uerl.ray_ground");
	Ray.Attachment = TEXT("root");
	Ray.ParametersJson = TEXT("{\"offsets_m\":[[0,0],[0.1,0],[0,0.1]],\"start_height_m\":0.3,\"end_depth_m\":0.8}");
	FUERLInputSpec Baked = Ray;
	Baked.Name = TEXT("baked");
	Baked.ProviderId = TEXT("uerl.height_field");
	FUERLInputSlotBinding Binding;
	Binding.World = World;
	Binding.Slot.SlotId = 0;
	Binding.Slot.AtlasColumn = 0;
	Binding.Slot.CollisionProfile = Plan.Profile(0);
	Binding.SceneBindings.Add(TEXT("ground"), {Floor, Step});
	FTransform Pose;
	Binding.TransformReaders.Add(TEXT("root"), [&Pose](FTransform& Out, FString&) { Out = Pose; return true; });
	FUERLCompiledInputSet Inputs;
	if (!Inputs.Bind(Registry, {Ray, Baked}, {Binding}, Error)) { AddError(Error); return false; }
	FUERLInputSampleStamp Stamp;
	TConstArrayView<float> Values;
	auto Compare = [&](const TCHAR* Label, const FVector& Root, double Yaw, const FVector& Expected)
	{
		Pose = FTransform(FRotator(0, Yaw, 0).Quaternion(), Root);
		Stamp.Sequence++;
		Stamp.SolverTimeSeconds += .02;
		if (!Inputs.Sample(0, Stamp, Values, Error) || Values.Num() != 6)
		{
			AddError(FString::Printf(TEXT("%s: %s"), Label, *Error)); return;
		}
		for (int32 I = 0; I < 3; ++I)
		{
			// 0.2mm tolerance for float collision hit positions. No tolerance is
			// intended across the discontinuity; both sides have asserted heights.
			TestTrue(FString::Printf(TEXT("%s probe %d ray matches baked"), Label, I),
				FMath::IsNearlyEqual(Values[I], Values[I + 3], 2.e-4f));
			TestTrue(FString::Printf(TEXT("%s probe %d height is correct"), Label, I),
				FMath::IsNearlyEqual(static_cast<double>(Values[I + 3]), Expected[I], 2.e-4));
		}
	};
	Compare(TEXT("level and step cell centres"), FVector(5, 15, 50), 0, FVector(-.50, -.44, -.50));
	Compare(TEXT("yaw rotates offsets"), FVector(15, 15, 50), 90, FVector(-.44, -.44, -.50));
	Compare(TEXT("left of step edge"), FVector(9.9, 15, 50), 0, FVector(-.50, -.44, -.50));
	Compare(TEXT("right of step edge"), FVector(10.1, 15, 50), 0, FVector(-.44, -.44, -.44));
	Compare(TEXT("Atlas hole uses end of the query"), FVector(25, 15, 50), 0, FVector(-.44, -.80, -.44));
	return true;
}
#endif
