#include "Misc/AutomationTest.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "UERLTerrainGenerator.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	FUERLTerrainConfig MakeRandomGridConfig(
		double CellSize,
		double BorderWidth,
		double GridWidth,
		double MinHeight,
		double MaxHeight,
		double Difficulty,
		uint64 Seed)
	{
		FUERLTerrainConfig Config;
		Config.NumLevels = 1;
		Config.CellSize[0] = CellSize;
		Config.CellSize[1] = CellSize;
		Config.BorderWidth = BorderWidth;
		FUERLTerrainTierConfig& Tier = Config.Tiers.AddDefaulted_GetRef();
		Tier.Level = 0;
		Tier.Primitive = EUERLTerrainPrimitive::Boxes;
		Tier.Seed = Seed;
		Tier.PlatformWidth = 0.8;
		Tier.Params = MakeShared<FJsonObject>();
		Tier.Params->SetNumberField(TEXT("grid_width"), GridWidth);
		Tier.Params->SetArrayField(TEXT("grid_height_range"), {
			MakeShared<FJsonValueNumber>(MinHeight), MakeShared<FJsonValueNumber>(MaxHeight) });
		Tier.Params->SetBoolField(TEXT("holes"), false);
		Tier.Params->SetStringField(TEXT("generator"), TEXT("random_grid"));
		Tier.Params->SetNumberField(TEXT("difficulty"), Difficulty);
		return Config;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLTerrainGeneratorTest,
	"UERL.Unit.Worker.TerrainGenerator",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLTerrainGeneratorTest::RunTest(const FString& Parameters)
{
	auto MakeHeightfieldParams = [](double DownsampledScale)
	{
		TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
		Params->SetArrayField(TEXT("noise_range"), {
			MakeShared<FJsonValueNumber>(0.05), MakeShared<FJsonValueNumber>(0.4) });
		Params->SetNumberField(TEXT("noise_step"), 0.02);
		Params->SetNumberField(TEXT("horizontal_scale"), 0.25);
		Params->SetNumberField(TEXT("vertical_scale"), 0.02);
		Params->SetNumberField(TEXT("downsampled_scale"), DownsampledScale);
		return Params;
	};

	FUERLTerrainConfig Config;
	Config.NumLevels = 3;
	Config.CellSize[0] = 4.0;
	Config.CellSize[1] = 4.0;
	Config.Tiers.Reserve(Config.NumLevels);

	FUERLTerrainTierConfig& Plane = Config.Tiers.AddDefaulted_GetRef();
	Plane.Level = 0;
	Plane.Primitive = EUERLTerrainPrimitive::Plane;
	Plane.Seed = 11;
	Plane.Params = MakeShared<FJsonObject>();

	FUERLTerrainTierConfig& Heightfield = Config.Tiers.AddDefaulted_GetRef();
	Heightfield.Level = 1;
	Heightfield.Primitive = EUERLTerrainPrimitive::Heightfield;
	Heightfield.Seed = 22;
	Heightfield.PlatformWidth = 1.0;
	Heightfield.Params = MakeHeightfieldParams(0.25);

	FUERLTerrainTierConfig& Boxes = Config.Tiers.AddDefaulted_GetRef();
	Boxes.Level = 2;
	Boxes.Primitive = EUERLTerrainPrimitive::Boxes;
	Boxes.Seed = 33;
	Boxes.PlatformWidth = 1.0;
	Boxes.Params = MakeShared<FJsonObject>();
	Boxes.Params->SetNumberField(TEXT("grid_width"), 0.5);
	Boxes.Params->SetArrayField(TEXT("grid_height_range"), {
		MakeShared<FJsonValueNumber>(0.025), MakeShared<FJsonValueNumber>(0.1) });
	Boxes.Params->SetBoolField(TEXT("holes"), false);

	const TArray<FVector> SlotOrigins = { FVector::ZeroVector, FVector(0.0, 400.0, 0.0) };
	TArray<FUERLTerrainTierPlan> First;
	TArray<FUERLTerrainTierPlan> Second;
	FString Error;
	const bool bFirstBuild = FUERLTerrainGenerator::BuildPlan(Config, SlotOrigins, First, Error);
	const bool bSecondBuild = FUERLTerrainGenerator::BuildPlan(Config, SlotOrigins, Second, Error);
	TestTrue(TEXT("all three terrain primitives build"), bFirstBuild);
	TestTrue(TEXT("same terrain input builds twice"), bSecondBuild);
	if (!bFirstBuild || !bSecondBuild || First.Num() != Second.Num() || First.Num() < 3)
	{
		AddError(TEXT("deterministic terrain plans have different tier counts"));
		return false;
	}
	bool bEqual = true;
	for (int32 TierIndex = 0; TierIndex < First.Num(); ++TierIndex)
	{
		const FUERLTerrainTierPlan& A = First[TierIndex];
		const FUERLTerrainTierPlan& B = Second[TierIndex];
		bEqual = bEqual && A.Level == B.Level && A.Samples.Num() == B.Samples.Num()
			&& A.Boxes.Num() == B.Boxes.Num() && A.Meshes.Num() == B.Meshes.Num();
		for (int32 SampleIndex = 0; SampleIndex < A.Samples.Num() && bEqual; ++SampleIndex)
		{
			bEqual = A.Samples[SampleIndex].Origin == B.Samples[SampleIndex].Origin
				&& A.Samples[SampleIndex].GroundHeight == B.Samples[SampleIndex].GroundHeight
				&& A.Samples[SampleIndex].GroundNormal == B.Samples[SampleIndex].GroundNormal;
		}
		for (int32 BoxIndex = 0; BoxIndex < A.Boxes.Num() && bEqual; ++BoxIndex)
		{
			bEqual = A.Boxes[BoxIndex].CenterMeters == B.Boxes[BoxIndex].CenterMeters
				&& A.Boxes[BoxIndex].ExtentMeters == B.Boxes[BoxIndex].ExtentMeters
				&& A.Boxes[BoxIndex].YawRadians == B.Boxes[BoxIndex].YawRadians;
		}
		for (int32 MeshIndex = 0; MeshIndex < A.Meshes.Num() && bEqual; ++MeshIndex)
		{
			bEqual = A.Meshes[MeshIndex].VerticesMeters == B.Meshes[MeshIndex].VerticesMeters
				&& A.Meshes[MeshIndex].Normals == B.Meshes[MeshIndex].Normals
				&& A.Meshes[MeshIndex].Triangles == B.Meshes[MeshIndex].Triangles;
		}
	}
	TestTrue(TEXT("same seed and params produce identical plans"), bEqual);
	if (!TestEqual(TEXT("plane uses solid geometry"), First[0].Boxes.Num(), 2)
		|| !TestEqual(TEXT("heightfield produces one mesh per Slot"), First[1].Meshes.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("first plane box belongs to Slot 0"), First[0].Boxes[0].SlotId, 0);
	TestEqual(TEXT("second plane box belongs to Slot 1"), First[0].Boxes[1].SlotId, 1);
	TestEqual(TEXT("first heightfield belongs to Slot 0"), First[1].Meshes[0].SlotId, 0);
	TestEqual(TEXT("second heightfield belongs to Slot 1"), First[1].Meshes[1].SlotId, 1);
	TestTrue(TEXT("boxes produce deterministic solid geometry"), First[2].Boxes.Num() > 0);

	const TArray<FVector> SharedSpawnOrigins = {
		FVector(-100.0, 0.0, 0.0), FVector(100.0, 0.0, 0.0),
	};
	TArray<FUERLTerrainTierPlan> SharedPlans;
	FString SharedError;
	const bool bSharedBuilt = FUERLTerrainGenerator::BuildSharedPlan(
		Config, SharedSpawnOrigins, SharedPlans, SharedError);
	TestTrue(FString::Printf(TEXT("shared terrain atlas builds: %s"), *SharedError), bSharedBuilt);
	if (bSharedBuilt && SharedPlans.Num() == 3)
	{
		TestEqual(TEXT("shared plane generates one geometry owner"), SharedPlans[0].Boxes.Num(), 1);
		if (!TestEqual(TEXT("shared heightfield generates one mesh"), SharedPlans[1].Meshes.Num(), 1))
		{
			return false;
		}
		TestEqual(TEXT("shared tier keeps one spawn sample per Slot"), SharedPlans[1].Samples.Num(), 2);
		TestEqual(TEXT("shared geometry has no Slot owner"),
			SharedPlans[1].Meshes[0].SlotId, INDEX_NONE);
	}

	// Regression: changing downsampled_scale must change the spatial frequency
	// while preserving the fine output grid resolution.
	FUERLTerrainConfig CoarseSampleConfig = Config;
	CoarseSampleConfig.Tiers[1].Params = MakeHeightfieldParams(0.5);
	TArray<FUERLTerrainTierPlan> CoarseSamplePlans;
	FString CoarseSampleError;
	const bool bCoarseSampleBuilt = FUERLTerrainGenerator::BuildPlan(
		CoarseSampleConfig, SlotOrigins, CoarseSamplePlans, CoarseSampleError);
	TestTrue(FString::Printf(TEXT("coarse-sampled heightfield builds: %s"), *CoarseSampleError), bCoarseSampleBuilt);
	if (bCoarseSampleBuilt && First.Num() > 1 && CoarseSamplePlans.Num() > 1)
	{
		const FUERLTerrainMeshSpec& BaseMesh = First[1].Meshes[0];
		if (!TestEqual(TEXT("coarse heightfield has two Slot meshes"), CoarseSamplePlans[1].Meshes.Num(), 2))
		{
			return false;
		}
		const FUERLTerrainMeshSpec& CoarseSampleMesh = CoarseSamplePlans[1].Meshes[0];
		if (!TestEqual(TEXT("downsampling preserves fine vertex count"),
			BaseMesh.VerticesMeters.Num(), CoarseSampleMesh.VerticesMeters.Num()))
		{
			return false;
		}
		bool bHeightfieldChanged = false;
		for (int32 Index = 0; Index < BaseMesh.VerticesMeters.Num(); ++Index)
		{
			if (!FMath::IsNearlyEqual(BaseMesh.VerticesMeters[Index].Z, CoarseSampleMesh.VerticesMeters[Index].Z))
			{
				bHeightfieldChanged = true;
				break;
			}
		}
		TestTrue(TEXT("downsampled_scale changes the generated spatial field"), bHeightfieldChanged);
	}

	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-TERRAIN-001: isolated and shared terrain plans are deterministic"));
	return bEqual && bSharedBuilt;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLHeightfieldResetWindowTest,
	"UERL.Unit.Worker.Terrain.HeightfieldResetWindow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLHeightfieldResetWindowTest::RunTest(const FString& Parameters)
{
	FUERLTerrainConfig NarrowConfig;
	NarrowConfig.NumLevels = 1;
	NarrowConfig.CellSize[0] = 4.0;
	NarrowConfig.CellSize[1] = 4.0;
	NarrowConfig.BorderWidth = 1.0;
	FUERLTerrainTierConfig& NarrowTier = NarrowConfig.Tiers.AddDefaulted_GetRef();
	NarrowTier.Level = 0;
	NarrowTier.Primitive = EUERLTerrainPrimitive::Heightfield;
	NarrowTier.Seed = 22;
	NarrowTier.PlatformWidth = 0.0;
	NarrowTier.Params = MakeShared<FJsonObject>();
	NarrowTier.Params->SetArrayField(TEXT("noise_range"), {
		MakeShared<FJsonValueNumber>(-0.1), MakeShared<FJsonValueNumber>(0.1) });
	NarrowTier.Params->SetNumberField(TEXT("noise_step"), 0.02);
	NarrowTier.Params->SetNumberField(TEXT("horizontal_scale"), 0.25);
	NarrowTier.Params->SetNumberField(TEXT("vertical_scale"), 0.02);
	NarrowTier.Params->SetNumberField(TEXT("downsampled_scale"), 0.5);

	FUERLTerrainConfig WideConfig = NarrowConfig;
	WideConfig.Tiers[0].PlatformWidth = 1.5;
	const TArray<FVector> SlotOrigins = { FVector::ZeroVector };
	TArray<FUERLTerrainTierPlan> NarrowPlans;
	TArray<FUERLTerrainTierPlan> WidePlans;
	FString NarrowError;
	FString WideError;
	const bool bNarrowBuilt = FUERLTerrainGenerator::BuildPlan(
		NarrowConfig, SlotOrigins, NarrowPlans, NarrowError);
	const bool bWideBuilt = FUERLTerrainGenerator::BuildPlan(
		WideConfig, SlotOrigins, WidePlans, WideError);
	TestTrue(FString::Printf(TEXT("heightfield without reset window builds: %s"), *NarrowError),
		bNarrowBuilt);
	TestTrue(FString::Printf(TEXT("heightfield with wider reset window builds: %s"), *WideError),
		bWideBuilt);
	if (!bNarrowBuilt || !bWideBuilt || NarrowPlans.Num() != 1 || WidePlans.Num() != 1)
	{
		return false;
	}
	if (NarrowPlans[0].Meshes.Num() != 1 || WidePlans[0].Meshes.Num() != 1)
	{
		AddError(TEXT("heightfield reset-window plans did not produce one mesh"));
		return false;
	}

	const FUERLTerrainMeshSpec& NarrowMesh = NarrowPlans[0].Meshes[0];
	const FUERLTerrainMeshSpec& WideMesh = WidePlans[0].Meshes[0];
	const bool bGeometryUnchanged = NarrowMesh.VerticesMeters == WideMesh.VerticesMeters
		&& NarrowMesh.Normals == WideMesh.Normals
		&& NarrowMesh.Triangles == WideMesh.Triangles;
	TestTrue(TEXT("reset window does not flatten or modify the heightfield"), bGeometryUnchanged);
	return bGeometryUnchanged;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLDiscreteRandomGridDeterminismTest,
	"UERL.Unit.Worker.DiscreteRandomGridDeterminism",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLDiscreteRandomGridDeterminismTest::RunTest(const FString& Parameters)
{
	const FUERLTerrainConfig Config = MakeRandomGridConfig(
		12.0, 1.0, 0.1, 0.01, 0.10, 1.0, 20260831);
	const TArray<FVector> SlotOrigins = { FVector::ZeroVector };
	TArray<FUERLTerrainTierPlan> First;
	TArray<FUERLTerrainTierPlan> Second;
	FString FirstError;
	FString SecondError;
	const bool bFirstBuilt = FUERLTerrainGenerator::BuildPlan(
		Config, SlotOrigins, First, FirstError);
	const bool bSecondBuilt = FUERLTerrainGenerator::BuildPlan(
		Config, SlotOrigins, Second, SecondError);
	TestTrue(FString::Printf(TEXT("first random-grid build: %s"), *FirstError), bFirstBuilt);
	TestTrue(FString::Printf(TEXT("second random-grid build: %s"), *SecondError), bSecondBuilt);
	if (!bFirstBuilt || !bSecondBuilt || First.Num() != 1 || Second.Num() != 1)
	{
		return false;
	}

	const FUERLTerrainTierPlan& FirstPlan = First[0];
	const FUERLTerrainTierPlan& SecondPlan = Second[0];
	bool bEqual = FirstPlan.Level == SecondPlan.Level
		&& FirstPlan.Samples.Num() == SecondPlan.Samples.Num()
		&& FirstPlan.Boxes.Num() == SecondPlan.Boxes.Num();
	for (int32 Index = 0; Index < FirstPlan.Samples.Num() && bEqual; ++Index)
	{
		bEqual = FirstPlan.Samples[Index].Origin == SecondPlan.Samples[Index].Origin
			&& FirstPlan.Samples[Index].GroundHeight == SecondPlan.Samples[Index].GroundHeight
			&& FirstPlan.Samples[Index].GroundNormal == SecondPlan.Samples[Index].GroundNormal;
	}
	for (int32 Index = 0; Index < FirstPlan.Boxes.Num() && bEqual; ++Index)
	{
		bEqual = FirstPlan.Boxes[Index].CenterMeters == SecondPlan.Boxes[Index].CenterMeters
			&& FirstPlan.Boxes[Index].ExtentMeters == SecondPlan.Boxes[Index].ExtentMeters
			&& FirstPlan.Boxes[Index].YawRadians == SecondPlan.Boxes[Index].YawRadians;
	}
	bEqual = bEqual && FirstPlan.CollisionMeshes.Num() == SecondPlan.CollisionMeshes.Num();
	for (int32 Index = 0; Index < FirstPlan.CollisionMeshes.Num() && bEqual; ++Index)
	{
		bEqual = FirstPlan.CollisionMeshes[Index].SlotId == SecondPlan.CollisionMeshes[Index].SlotId
			&& FirstPlan.CollisionMeshes[Index].VerticesMeters
				== SecondPlan.CollisionMeshes[Index].VerticesMeters
			&& FirstPlan.CollisionMeshes[Index].Normals == SecondPlan.CollisionMeshes[Index].Normals
			&& FirstPlan.CollisionMeshes[Index].Triangles == SecondPlan.CollisionMeshes[Index].Triangles;
	}
	TestTrue(TEXT("same random-grid seed and params produce identical plans"), bEqual);
	return bEqual;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLDiscreteRandomGridTerrainTest,
	"UERL.Unit.Worker.DiscreteRandomGridTerrain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLDiscreteRandomGridTerrainTest::RunTest(const FString& Parameters)
{
	FUERLTerrainConfig Config = MakeRandomGridConfig(
		12.0, 1.0, 0.1, 0.01, 0.10, 1.0, 20260831);
	TArray<FUERLTerrainTierPlan> Plans;
	FString Error;
	const bool bBuilt = FUERLTerrainGenerator::BuildPlan(
		Config, { FVector::ZeroVector }, Plans, Error);
	TestTrue(FString::Printf(TEXT("random-grid boxes build: %s"), *Error), bBuilt);
	if (!bBuilt || Plans.Num() != 1)
	{
		return false;
	}

	const TArray<FUERLTerrainBoxSpec>& Boxes = Plans[0].Boxes;
	const int32 GridX = 140;
	const int32 GridY = 140;
	TestEqual(TEXT("0.1 m raster covers every cell"), Boxes.Num(), GridX * GridY);
	if (Boxes.Num() != GridX * GridY)
	{
		return false;
	}

	double MinX = TNumericLimits<double>::Max();
	double MaxX = TNumericLimits<double>::Lowest();
	double MinY = TNumericLimits<double>::Max();
	double MaxY = TNumericLimits<double>::Lowest();
	double MinHeight = TNumericLimits<double>::Max();
	double MaxHeight = TNumericLimits<double>::Lowest();
	double SumA = 0.0;
	double SumB = 0.0;
	double SumAA = 0.0;
	double SumBB = 0.0;
	double SumAB = 0.0;
	int32 PairCount = 0;
	for (int32 Y = 0; Y < GridY; ++Y)
	{
		for (int32 X = 0; X < GridX; ++X)
		{
			const FUERLTerrainBoxSpec& Box = Boxes[Y * GridX + X];
			MinX = FMath::Min(MinX, Box.CenterMeters.X - Box.ExtentMeters.X);
			MaxX = FMath::Max(MaxX, Box.CenterMeters.X + Box.ExtentMeters.X);
			MinY = FMath::Min(MinY, Box.CenterMeters.Y - Box.ExtentMeters.Y);
			MaxY = FMath::Max(MaxY, Box.CenterMeters.Y + Box.ExtentMeters.Y);
			const double Height = Box.ExtentMeters.Z * 2.0;
			MinHeight = FMath::Min(MinHeight, Height);
			MaxHeight = FMath::Max(MaxHeight, Height);
			TestEqual(TEXT("box has the requested horizontal footprint"), Box.ExtentMeters.X, 0.05);
			TestEqual(TEXT("box has the requested vertical base"), Box.CenterMeters.Z - Box.ExtentMeters.Z, 0.0);
			if (X + 1 < GridX)
			{
				const double A = Box.ExtentMeters.Z * 2.0;
				const double B = Boxes[Y * GridX + X + 1].ExtentMeters.Z * 2.0;
				SumA += A;
				SumB += B;
				SumAA += A * A;
				SumBB += B * B;
				SumAB += A * B;
				++PairCount;
			}
		}
	}
	TestTrue(TEXT("box raster has no XY gap at the patch edge"),
		FMath::IsNearlyEqual(MinX, -7.0) && FMath::IsNearlyEqual(MaxX, 7.0)
		&& FMath::IsNearlyEqual(MinY, -7.0) && FMath::IsNearlyEqual(MaxY, 7.0));
	const double MeanA = SumA / PairCount;
	const double MeanB = SumB / PairCount;
	const double Covariance = SumAB / PairCount - MeanA * MeanB;
	const double VarianceA = SumAA / PairCount - MeanA * MeanA;
	const double VarianceB = SumBB / PairCount - MeanB * MeanB;
	const double Correlation = Covariance / FMath::Sqrt(VarianceA * VarianceB);
	TestTrue(TEXT("random-grid neighbors are independently sampled"), FMath::Abs(Correlation) < 0.15);
	TestTrue(TEXT("random-grid terrain produces visible relief"), MaxHeight - MinHeight > 0.04);
	TestTrue(TEXT("configured height range reaches a useful upper part"), MaxHeight > 0.08);
	TestTrue(TEXT("configured height range stays below its cap"), MaxHeight <= 0.10 + 1.0e-9);
	AddInfo(FString::Printf(TEXT("[VERIFY] discrete random-grid boxes: count=%d footprint=%.1fx%.1f height=%.4f..%.4f neighbor_corr=%.6f"),
		Boxes.Num(), MaxX - MinX, MaxY - MinY, MinHeight, MaxHeight,
		Correlation));

	const bool bTerrainValid = FMath::Abs(Correlation) < 0.15 && MaxHeight - MinHeight > 0.04
		&& FMath::IsNearlyEqual(MinX, -7.0) && FMath::IsNearlyEqual(MaxX, 7.0)
		&& FMath::IsNearlyEqual(MinY, -7.0) && FMath::IsNearlyEqual(MaxY, 7.0)
		&& MaxHeight > 0.08 && MaxHeight <= 0.10 + 1.0e-9;
	return bTerrainValid;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLDiscreteRandomGridSharedWorldTest,
	"UERL.Unit.Worker.DiscreteRandomGridSharedWorld",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLDiscreteRandomGridSharedWorldTest::RunTest(const FString& Parameters)
{
	const FUERLTerrainConfig Config = MakeRandomGridConfig(
		12.0, 1.0, 0.1, 0.01, 0.10, 1.0, 20260831);
	const int32 GridX = 140;
	const int32 GridY = 140;
	TArray<FVector> SharedSpawnOrigins;
	for (int32 Row = 0; Row < 8; ++Row)
	{
		for (int32 Column = 0; Column < 8; ++Column)
		{
			const double X = -4.5 + static_cast<double>(Column) * (9.0 / 7.0);
			const double Y = -4.5 + static_cast<double>(Row) * (9.0 / 7.0);
			SharedSpawnOrigins.Add(FVector(X * 100.0, Y * 100.0, 0.0));
		}
	}

	TArray<FUERLTerrainTierPlan> SharedPlans;
	FString SharedError;
	const bool bSharedBuilt = FUERLTerrainGenerator::BuildSharedPlan(
		Config, SharedSpawnOrigins, SharedPlans, SharedError);
	TestTrue(FString::Printf(TEXT("64-slot SharedWorld terrain builds: %s"), *SharedError), bSharedBuilt);
	if (!bSharedBuilt || SharedPlans.Num() != 1)
	{
		return false;
	}

	const TArray<FUERLTerrainBoxSpec>& SharedBoxes = SharedPlans[0].Boxes;
	const bool bExpectedRaster = SharedBoxes.Num() == GridX * GridY;
	TestEqual(TEXT("SharedWorld keeps one 0.1 m raster for all Slots"),
		SharedBoxes.Num(), GridX * GridY);
	if (!bExpectedRaster || SharedPlans[0].Samples.Num() != SharedSpawnOrigins.Num())
	{
		return false;
	}

	double SharedMaxAdjacentDelta = 0.0;
	for (int32 Y = 0; Y < GridY; ++Y)
	{
		for (int32 X = 0; X < GridX; ++X)
		{
			const double Height = SharedBoxes[Y * GridX + X].ExtentMeters.Z * 2.0;
			if (X + 1 < GridX)
			{
				SharedMaxAdjacentDelta = FMath::Max(
					SharedMaxAdjacentDelta,
					FMath::Abs(Height - SharedBoxes[Y * GridX + X + 1].ExtentMeters.Z * 2.0));
			}
			if (Y + 1 < GridY)
			{
				SharedMaxAdjacentDelta = FMath::Max(
					SharedMaxAdjacentDelta,
					FMath::Abs(Height - SharedBoxes[(Y + 1) * GridX + X].ExtentMeters.Z * 2.0));
			}
		}
	}

	double SharedMinSampleHeight = TNumericLimits<double>::Max();
	double SharedMaxSampleHeight = TNumericLimits<double>::Lowest();
	for (const FUERLTerrainSpawnSample& Sample : SharedPlans[0].Samples)
	{
		const double GroundHeight = Sample.GroundHeight / 100.0;
		if (!FMath::IsFinite(GroundHeight))
		{
			return false;
		}
		SharedMinSampleHeight = FMath::Min(SharedMinSampleHeight, GroundHeight);
		SharedMaxSampleHeight = FMath::Max(SharedMaxSampleHeight, GroundHeight);
	}

	const bool bSharedStep = SharedMaxAdjacentDelta > 0.04
		&& SharedMaxAdjacentDelta <= 0.09 + 1.0e-9;
	const bool bSpatiallyVaryingSamples = SharedMaxSampleHeight - SharedMinSampleHeight > 0.001;
	TestTrue(TEXT("SharedWorld keeps random-grid steps within the height envelope"), bSharedStep);
	TestTrue(TEXT("SharedWorld reset samples are finite and spatially varying"), bSpatiallyVaryingSamples);

	const FUERLTerrainConfig LowerDifficultyConfig = MakeRandomGridConfig(
		12.0, 1.0, 0.1, 0.01, 0.10, 0.15, 20260831);
	TArray<FUERLTerrainTierPlan> LowerDifficultyPlans;
	FString LowerDifficultyError;
	const bool bLowerDifficultyBuilt = FUERLTerrainGenerator::BuildSharedPlan(
		LowerDifficultyConfig, SharedSpawnOrigins, LowerDifficultyPlans, LowerDifficultyError);
	TestTrue(FString::Printf(TEXT("lower-difficulty random-grid plan builds: %s"), *LowerDifficultyError),
		bLowerDifficultyBuilt);
	double LowerDifficultyMaxHeight = TNumericLimits<double>::Lowest();
	if (bLowerDifficultyBuilt && LowerDifficultyPlans.Num() == 1)
	{
		for (const FUERLTerrainBoxSpec& Box : LowerDifficultyPlans[0].Boxes)
		{
			LowerDifficultyMaxHeight = FMath::Max(
				LowerDifficultyMaxHeight, Box.ExtentMeters.Z * 2.0);
		}
	}
	const double LowerDifficultyCap = 0.01 + 0.15 * (0.10 - 0.01);
	const bool bDifficultyReducesEnvelope = bLowerDifficultyBuilt
		&& LowerDifficultyMaxHeight > 0.01
		&& LowerDifficultyMaxHeight <= LowerDifficultyCap + 1.0e-9
		&& LowerDifficultyMaxHeight < SharedMaxSampleHeight;
	TestTrue(TEXT("random-grid difficulty reduces the generated height envelope"), bDifficultyReducesEnvelope);
	AddInfo(FString::Printf(TEXT("[VERIFY] SharedWorld boxes: max_adjacent_delta=%.4f step_slope=%.4f reset_height=%.4f..%.4f"),
		SharedMaxAdjacentDelta, SharedMaxAdjacentDelta / 0.1,
		SharedMinSampleHeight, SharedMaxSampleHeight));
	return bSharedStep && bSpatiallyVaryingSamples && bDifficultyReducesEnvelope;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLDiscreteRandomGridResetHeightTest,
	"UERL.Unit.Worker.DiscreteRandomGridResetHeight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLDiscreteRandomGridResetHeightTest::RunTest(const FString& Parameters)
{
	const FUERLTerrainConfig Config = MakeRandomGridConfig(
		1.0, 0.0, 1.0, 0.12, 0.24, 1.0, 20260831);
	TArray<FUERLTerrainTierPlan> Plans;
	FString Error;
	const bool bBuilt = FUERLTerrainGenerator::BuildSharedPlan(
		Config, { FVector::ZeroVector }, Plans, Error);
	TestTrue(FString::Printf(TEXT("single-cell SharedWorld terrain builds: %s"), *Error), bBuilt);
	if (!bBuilt || Plans.Num() != 1 || Plans[0].Samples.Num() != 1 || Plans[0].Boxes.Num() != 1)
	{
		return false;
	}

	const double BoxTop = Plans[0].Boxes[0].ExtentMeters.Z * 2.0;
	const bool bResetMatchesTop = FMath::IsNearlyEqual(
		Plans[0].Samples[0].GroundHeight, BoxTop * 100.0);
	TestTrue(TEXT("SharedWorld reset z equals the terrain top for a one-cell footprint"), bResetMatchesTop);
	return bResetMatchesTop;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLTerrainCatalogTest,
	"UERL.Unit.Worker.TerrainCatalog",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLTerrainCatalogTest::RunTest(const FString& Parameters)
{
	// Prove all four catalog terrains actually produce geometry in UE:
	// level 0 plane, 1 smooth heightfield, 2 blocky boxes, 3 hand-placed explicit boxes.
	FUERLTerrainConfig Config;
	Config.NumLevels = 4;
	Config.CellSize[0] = 4.0;
	Config.CellSize[1] = 4.0;
	Config.Tiers.Reserve(Config.NumLevels);

	FUERLTerrainTierConfig& Plane = Config.Tiers.AddDefaulted_GetRef();
	Plane.Level = 0;
	Plane.Primitive = EUERLTerrainPrimitive::Plane;
	Plane.Seed = 101;
	Plane.Params = MakeShared<FJsonObject>();

	FUERLTerrainTierConfig& Heightfield = Config.Tiers.AddDefaulted_GetRef();
	Heightfield.Level = 1;
	Heightfield.Primitive = EUERLTerrainPrimitive::Heightfield;
	Heightfield.Seed = 202;
	Heightfield.PlatformWidth = 1.0;
	Heightfield.Params = MakeShared<FJsonObject>();
	Heightfield.Params->SetArrayField(TEXT("noise_range"), {
		MakeShared<FJsonValueNumber>(0.02), MakeShared<FJsonValueNumber>(0.12) });
	Heightfield.Params->SetNumberField(TEXT("noise_step"), 0.01);
	Heightfield.Params->SetNumberField(TEXT("horizontal_scale"), 0.5);
	Heightfield.Params->SetNumberField(TEXT("vertical_scale"), 0.005);
	Heightfield.Params->SetNumberField(TEXT("downsampled_scale"), 1.5);

	FUERLTerrainTierConfig& Boxes = Config.Tiers.AddDefaulted_GetRef();
	Boxes.Level = 2;
	Boxes.Primitive = EUERLTerrainPrimitive::Boxes;
	Boxes.Seed = 303;
	Boxes.PlatformWidth = 1.0;
	Boxes.Params = MakeShared<FJsonObject>();
	Boxes.Params->SetNumberField(TEXT("grid_width"), 0.5);
	Boxes.Params->SetArrayField(TEXT("grid_height_range"), {
		MakeShared<FJsonValueNumber>(0.05), MakeShared<FJsonValueNumber>(0.2) });
	Boxes.Params->SetBoolField(TEXT("holes"), false);

	// Hand-placed obstacles enter through the boxes primitive's explicit escape hatch.
	FUERLTerrainTierConfig& Explicit = Config.Tiers.AddDefaulted_GetRef();
	Explicit.Level = 3;
	Explicit.Primitive = EUERLTerrainPrimitive::Boxes;
	Explicit.Seed = 404;
	Explicit.PlatformWidth = 1.0;
	Explicit.Params = MakeShared<FJsonObject>();
	{
		TSharedPtr<FJsonObject> Obstacle = MakeShared<FJsonObject>();
		Obstacle->SetArrayField(TEXT("pose"), {
			MakeShared<FJsonValueNumber>(0.5), MakeShared<FJsonValueNumber>(0.0),
			MakeShared<FJsonValueNumber>(0.15), MakeShared<FJsonValueNumber>(0.0) });
		Obstacle->SetArrayField(TEXT("extent"), {
			MakeShared<FJsonValueNumber>(0.2), MakeShared<FJsonValueNumber>(0.2),
			MakeShared<FJsonValueNumber>(0.15) });
		Explicit.Params->SetArrayField(TEXT("explicit"),
			{ MakeShared<FJsonValueObject>(Obstacle) });
	}

	const TArray<FVector> SlotOrigins = { FVector::ZeroVector, FVector(0.0, 400.0, 0.0) };
	TArray<FUERLTerrainTierPlan> Plans;
	TArray<FUERLTerrainTierPlan> Repeat;
	FString Error;
	const bool bBuilt = FUERLTerrainGenerator::BuildPlan(Config, SlotOrigins, Plans, Error);
	const bool bRebuilt = FUERLTerrainGenerator::BuildPlan(Config, SlotOrigins, Repeat, Error);
	TestTrue(FString::Printf(TEXT("all four catalog terrains build: %s"), *Error), bBuilt);
	TestTrue(TEXT("the same catalog config builds twice"), bRebuilt);
	if (!bBuilt || !bRebuilt || Plans.Num() != 4 || Repeat.Num() != 4)
	{
		AddError(TEXT("terrain catalog did not produce four tier plans"));
		return false;
	}

	// Each terrain must land non-empty geometry.
	TestEqual(TEXT("plane spawns solid geometry"), Plans[0].Boxes.Num(), 2);
	TestEqual(TEXT("heightfield spawns one mesh per Slot"), Plans[1].Meshes.Num(), 2);
	TestTrue(TEXT("smooth heightfield mesh carries vertices"),
		Plans[1].Meshes.Num() > 0 && Plans[1].Meshes[0].VerticesMeters.Num() > 0
		&& Plans[1].Meshes[0].Triangles.Num() > 0);
	if (Plans[1].Meshes.Num() > 0)
	{
		const FUERLTerrainMeshSpec& HeightfieldMesh = Plans[1].Meshes[0];
		double MinimumHeight = TNumericLimits<double>::Max();
		double MaximumHeight = TNumericLimits<double>::Lowest();
		for (const FVector& Vertex : HeightfieldMesh.VerticesMeters)
		{
			MinimumHeight = FMath::Min(MinimumHeight, Vertex.Z);
			MaximumHeight = FMath::Max(MaximumHeight, Vertex.Z);
		}
		TestTrue(TEXT("heightfield contains relief above the base datum"),
			MinimumHeight >= -KINDA_SMALL_NUMBER && MaximumHeight > KINDA_SMALL_NUMBER);

		if (!TestTrue(TEXT("heightfield indices form complete triangles"),
			HeightfieldMesh.Triangles.Num() > 0 && HeightfieldMesh.Triangles.Num() % 3 == 0))
		{
			return false;
		}
		bool bFacesUpward = true;
		for (int32 TriangleIndex = 0;
			TriangleIndex + 2 < HeightfieldMesh.Triangles.Num() && bFacesUpward;
			TriangleIndex += 3)
		{
			if (!TestTrue(TEXT("triangle references generated vertices"),
				HeightfieldMesh.VerticesMeters.IsValidIndex(HeightfieldMesh.Triangles[TriangleIndex])
				&& HeightfieldMesh.VerticesMeters.IsValidIndex(HeightfieldMesh.Triangles[TriangleIndex + 1])
				&& HeightfieldMesh.VerticesMeters.IsValidIndex(HeightfieldMesh.Triangles[TriangleIndex + 2])))
			{
				return false;
			}
			const FVector& A = HeightfieldMesh.VerticesMeters[HeightfieldMesh.Triangles[TriangleIndex]];
			const FVector& B = HeightfieldMesh.VerticesMeters[HeightfieldMesh.Triangles[TriangleIndex + 1]];
			const FVector& C = HeightfieldMesh.VerticesMeters[HeightfieldMesh.Triangles[TriangleIndex + 2]];
			// This is the same winding convention used by UE's procedural-mesh
			// tangent calculation: (B-C) x (A-C) must point upward.
			bFacesUpward = ((B - C) ^ (A - C)).Z > 0.0;
		}
		TestTrue(TEXT("heightfield triangles face upward"), bFacesUpward);
		AddInfo(FString::Printf(TEXT("heightfield Z range: %.4f..%.4f m"), MinimumHeight, MaximumHeight));
	}
	TestTrue(TEXT("blocky boxes spawn solid geometry"), Plans[2].Boxes.Num() > 0);
	// Explicit obstacle: one hand-placed box per Slot, at the requested extent.
	TestEqual(TEXT("explicit obstacles spawn one box per Slot"), Plans[3].Boxes.Num(), 2);
	if (Plans[3].Boxes.Num() > 0)
	{
		TestEqual(TEXT("explicit obstacle keeps the requested extent"),
			Plans[3].Boxes[0].ExtentMeters, FVector(0.2, 0.2, 0.15));
	}

	// Determinism across the whole catalog.
	bool bDeterministic = true;
	for (int32 TierIndex = 0; TierIndex < Plans.Num() && bDeterministic; ++TierIndex)
	{
		const FUERLTerrainTierPlan& A = Plans[TierIndex];
		const FUERLTerrainTierPlan& B = Repeat[TierIndex];
		bDeterministic = A.Boxes.Num() == B.Boxes.Num() && A.Meshes.Num() == B.Meshes.Num()
			&& A.Samples.Num() == B.Samples.Num();
		for (int32 BoxIndex = 0; BoxIndex < A.Boxes.Num() && bDeterministic; ++BoxIndex)
		{
			bDeterministic = A.Boxes[BoxIndex].CenterMeters == B.Boxes[BoxIndex].CenterMeters
				&& A.Boxes[BoxIndex].ExtentMeters == B.Boxes[BoxIndex].ExtentMeters;
		}
		for (int32 MeshIndex = 0; MeshIndex < A.Meshes.Num() && bDeterministic; ++MeshIndex)
		{
			bDeterministic = A.Meshes[MeshIndex].VerticesMeters == B.Meshes[MeshIndex].VerticesMeters;
		}
	}
	TestTrue(TEXT("the whole catalog is deterministic"), bDeterministic);

	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-TERRAIN-002: plane, heightfield, boxes, and hand-placed obstacles all spawn"));
	return bDeterministic;
}


#endif
