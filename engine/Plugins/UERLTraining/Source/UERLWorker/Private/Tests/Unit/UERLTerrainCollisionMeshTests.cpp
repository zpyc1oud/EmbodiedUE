#include "Misc/AutomationTest.h"

#include "Components/BoxComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "PreviewScene.h"
#include "ProceduralMeshComponent.h"
#include "UERLSlotCollisionPlan.h"
#include "UERLTerrainGenerator.h"

#if WITH_DEV_AUTOMATION_TESTS


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLIndexedDiscreteCollisionMeshTest,
	"UERL.Unit.Worker.Terrain.IndexedDiscreteCollisionMesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLIndexedDiscreteCollisionMeshTest::RunTest(const FString& Parameters)
{
	FString Error;

	FUERLTerrainConfig GridConfig;
	GridConfig.NumLevels = 1;
	GridConfig.CellSize[0] = 1.0;
	GridConfig.CellSize[1] = 1.0;
	GridConfig.BorderWidth = 0.0;
	FUERLTerrainTierConfig& GridTier = GridConfig.Tiers.AddDefaulted_GetRef();
	GridTier.Level = 0;
	GridTier.Primitive = EUERLTerrainPrimitive::Boxes;
	GridTier.Seed = 17;
	GridTier.Params = MakeShared<FJsonObject>();
	GridTier.Params->SetNumberField(TEXT("grid_width"), 0.5);
	GridTier.Params->SetArrayField(TEXT("grid_height_range"), {
		MakeShared<FJsonValueNumber>(0.1), MakeShared<FJsonValueNumber>(0.1) });
	GridTier.Params->SetBoolField(TEXT("holes"), false);

	TArray<FUERLTerrainTierPlan> GridPlans;
	TestTrue(TEXT("regular discrete grid builds"),
		FUERLTerrainGenerator::BuildSharedPlan(
			GridConfig, { FVector::ZeroVector }, GridPlans, Error));
	if (GridPlans.Num() != 1 || GridPlans[0].CollisionMeshes.Num() != 1)
	{
		AddError(Error);
		return false;
	}

	const FUERLTerrainMeshSpec& GridMesh = GridPlans[0].CollisionMeshes[0];
	TestEqual(TEXT("2x2 grid indexes top corners and reuses boundary vertices"),
		GridMesh.VerticesMeters.Num(), 24);
	TestEqual(TEXT("indexed grid keeps the original 24 triangles"),
		GridMesh.Triangles.Num(), 72);
	bool bGridIndicesInRange = true;
	for (const int32 Index : GridMesh.Triangles)
	{
		bGridIndicesInRange = bGridIndicesInRange
			&& Index >= 0 && Index < GridMesh.VerticesMeters.Num();
	}
	TestTrue(TEXT("indexed grid triangles stay within the vertex buffer"), bGridIndicesInRange);

	FUERLTerrainConfig HoleConfig;
	HoleConfig.NumLevels = 1;
	HoleConfig.CellSize[0] = 2.0;
	HoleConfig.CellSize[1] = 2.0;
	HoleConfig.BorderWidth = 0.0;
	FUERLTerrainTierConfig& HoleTier = HoleConfig.Tiers.AddDefaulted_GetRef();
	HoleTier.Level = 0;
	HoleTier.Primitive = EUERLTerrainPrimitive::Boxes;
	HoleTier.Seed = 29;
	HoleTier.PlatformWidth = 0.5;
	HoleTier.Params = MakeShared<FJsonObject>();
	HoleTier.Params->SetNumberField(TEXT("grid_width"), 0.5);
	HoleTier.Params->SetArrayField(TEXT("grid_height_range"), {
		MakeShared<FJsonValueNumber>(0.1), MakeShared<FJsonValueNumber>(0.9) });
	HoleTier.Params->SetBoolField(TEXT("holes"), true);

	TArray<FUERLTerrainTierPlan> HolePlans;
	TestTrue(TEXT("grid with holes and height steps builds"),
		FUERLTerrainGenerator::BuildSharedPlan(
			HoleConfig, { FVector::ZeroVector }, HolePlans, Error));
	if (HolePlans.Num() != 1 || HolePlans[0].CollisionMeshes.Num() != 1)
	{
		AddError(Error);
		return false;
	}

	const FUERLTerrainTierPlan& HolePlan = HolePlans[0];
	TestEqual(TEXT("hole grid keeps only the cross cells"), HolePlan.Boxes.Num(), 12);
	const FUERLTerrainMeshSpec& HoleMesh = HolePlan.CollisionMeshes[0];
	bool bHoleIndicesInRange = true;
	for (const int32 Index : HoleMesh.Triangles)
	{
		bHoleIndicesInRange = bHoleIndicesInRange
			&& Index >= 0 && Index < HoleMesh.VerticesMeters.Num();
	}
	TestTrue(TEXT("hole and step triangles stay within the vertex buffer"), bHoleIndicesInRange);

	FUERLTerrainConfig ExplicitConfig = GridConfig;
	ExplicitConfig.Tiers.Reset();
	FUERLTerrainTierConfig& ExplicitTier = ExplicitConfig.Tiers.AddDefaulted_GetRef();
	ExplicitTier.Level = 0;
	ExplicitTier.Primitive = EUERLTerrainPrimitive::Boxes;
	ExplicitTier.Params = MakeShared<FJsonObject>();
	TSharedPtr<FJsonObject> ExplicitBox = MakeShared<FJsonObject>();
	ExplicitBox->SetArrayField(TEXT("pose"), {
		MakeShared<FJsonValueNumber>(0.0), MakeShared<FJsonValueNumber>(0.0),
		MakeShared<FJsonValueNumber>(0.5), MakeShared<FJsonValueNumber>(0.0) });
	ExplicitBox->SetArrayField(TEXT("extent"), {
		MakeShared<FJsonValueNumber>(0.25), MakeShared<FJsonValueNumber>(0.25),
		MakeShared<FJsonValueNumber>(0.5) });
	ExplicitTier.Params->SetArrayField(TEXT("explicit"), {
		MakeShared<FJsonValueObject>(ExplicitBox) });

	TArray<FUERLTerrainTierPlan> ExplicitPlans;
	TestTrue(TEXT("explicit discrete box builds"),
		FUERLTerrainGenerator::BuildSharedPlan(
			ExplicitConfig, { FVector::ZeroVector }, ExplicitPlans, Error));
	if (ExplicitPlans.Num() != 1 || ExplicitPlans[0].CollisionMeshes.Num() != 1)
	{
		AddError(Error);
		return false;
	}

	const FUERLTerrainMeshSpec& ExplicitMesh = ExplicitPlans[0].CollisionMeshes[0];
	TestEqual(TEXT("explicit box keeps 12 triangles"), ExplicitMesh.Triangles.Num(), 36);
	TestEqual(TEXT("explicit box shares its 8 corner vertices"),
		ExplicitMesh.VerticesMeters.Num(), 8);
	bool bExplicitIndicesInRange = true;
	for (const int32 Index : ExplicitMesh.Triangles)
	{
		bExplicitIndicesInRange = bExplicitIndicesInRange
			&& Index >= 0 && Index < ExplicitMesh.VerticesMeters.Num();
	}
	TestTrue(TEXT("explicit box triangles stay within the vertex buffer"), bExplicitIndicesInRange);
	AddInfo(TEXT("[VERIFY] indexed discrete collision preserves triangles while reusing corner vertices"));
	return bGridIndicesInRange && bHoleIndicesInRange && bExplicitIndicesInRange;
}

#endif
