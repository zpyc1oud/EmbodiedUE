#include "Misc/AutomationTest.h"
#include "UERLStaticHeightField.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "Misc/DataValidation.h"
#include "PreviewScene.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUERLStaticHeightFieldBakeTest, "UERL.Integration.Robot.StaticHeightField.Bake",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLStaticHeightFieldBakeTest::RunTest(const FString&)
{
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
		.SetCreatePhysicsScene(true).ShouldSimulatePhysics(true).SetTransactional(false).SetEditor(false));
	UWorld* World = Scene.GetWorld();
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("world"), World) || !TestNotNull(TEXT("cube fixture"), Cube)) { return false; }
	auto Box = [World, Cube](FVector Pos, FVector Scale, FRotator Rot = FRotator::ZeroRotator)
	{
		auto* Actor = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), Pos, Rot);
		if (!Actor) { return Actor; }
		UStaticMeshComponent* C = Actor->GetStaticMeshComponent();
		C->SetMobility(EComponentMobility::Static);
		C->SetStaticMesh(Cube);
		C->SetWorldScale3D(Scale);
		C->SetCollisionObjectType(ECC_WorldStatic);
		C->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		return Actor;
	};

	// The floor ends at x=30. Left/right cells at the step edge are not interpolated.
	auto* Baker = World->SpawnActor<AUERLHeightFieldBaker>();
	auto* Floor = Box(FVector(15, 5, -5), FVector(.30, .10, .10));
	auto* Step = Box(FVector(20, 5, 3), FVector(.20, .10, .06));
	auto* Platform = Box(FVector(20, 5, 20), FVector(.20, .10, .06));
	if (!Baker || !Floor || !Step || !Platform) { AddError(TEXT("failed to create bake fixture")); return false; }
	Baker->Cells = FIntPoint(4, 1);
	Baker->CellSizeCm = 10;
	Baker->GroundSources = {Floor, Step}; // intentionally exclude Platform
	Baker->HeightField = NewObject<UUERLStaticHeightField>();
	FString Error;
	if (!Baker->Bake(Error)) { AddError(Error); return false; }
	const auto& Grid = Baker->HeightField->Grid;
	double Z = -99;
	TestTrue(TEXT("plane before step"), Grid.TryGetWorldHeightCm({9.999, 5}, Z) && FMath::IsNearlyEqual(Z, 0., 0.01));
	TestTrue(TEXT("step starts at cell boundary"), Grid.TryGetWorldHeightCm({10, 5}, Z) && FMath::IsNearlyEqual(Z, 6., 0.01));
	TestFalse(TEXT("interior hole"), Grid.TryGetWorldHeightCm({35, 5}, Z));
	TestFalse(TEXT("upper bound exclusive"), Grid.TryGetWorldHeightCm({40, 5}, Z));
	TestFalse(TEXT("negative x never clamps"), Grid.TryGetWorldHeightCm({-0.01, 5}, Z));

	FDataValidationContext Fresh;
	TestTrue(TEXT("fresh bake valid"), Baker->IsDataValid(Fresh) == EDataValidationResult::Valid);
	Baker->GroundSources = {Floor};
	FDataValidationContext Stale;
	TestTrue(TEXT("changed ground selection stale"), Baker->IsDataValid(Stale) == EDataValidationResult::Invalid);
	Baker->GroundSources = {Floor, Step, Platform};
	TestFalse(TEXT("stacked floors rejected"), Baker->Bake(Error));
	TestTrue(TEXT("bad rebake leaves previous grid intact"), Grid.TryGetWorldHeightCm({15, 5}, Z) && FMath::IsNearlyEqual(Z, 6., 0.01));

	auto* Slope = Box(FVector(15, 5, 0), FVector(1, .2, .04), FRotator(15, 0, 0));
	if (!Slope) { AddError(TEXT("missing slope fixture")); return false; }
	Baker->GroundSources = {Slope};
	if (!Baker->Bake(Error)) { AddError(Error); return false; }
	double Left = 0, Right = 0;
	TestTrue(TEXT("tilted solid retains slope at cell centres"), Grid.TryGetWorldHeightCm({5, 5}, Left)
		&& Grid.TryGetWorldHeightCm({25, 5}, Right)
		&& FMath::IsNearlyEqual(FMath::Abs(Right - Left), 20.0 * FMath::Tan(FMath::DegreesToRadians(15.0)), .03));
	return true;
}
#endif
