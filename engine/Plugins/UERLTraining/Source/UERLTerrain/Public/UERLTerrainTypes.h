#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "UERLInterfaceTypes.h"

struct UERLTERRAIN_API FUERLTerrainSpawnSample
{
	FVector Origin = FVector::ZeroVector;
	double GroundHeight = 0.0;
	FVector GroundNormal = FVector::UpVector;
};

struct UERLTERRAIN_API FUERLTerrainBoxSpec
{
	int32 SlotId = INDEX_NONE;
	FVector CenterMeters = FVector::ZeroVector;
	FVector ExtentMeters = FVector::ZeroVector;
	double YawRadians = 0.0;

	bool operator==(const FUERLTerrainBoxSpec& Other) const
	{
		return SlotId == Other.SlotId
			&& CenterMeters == Other.CenterMeters
			&& ExtentMeters == Other.ExtentMeters
			&& YawRadians == Other.YawRadians;
	}

	bool operator!=(const FUERLTerrainBoxSpec& Other) const
	{
		return !(*this == Other);
	}
};

struct UERLTERRAIN_API FUERLTerrainMeshSpec
{
	int32 SlotId = INDEX_NONE;
	TArray<FVector> VerticesMeters;
	TArray<FVector> Normals;
	TArray<int32> Triangles;
};

struct UERLTERRAIN_API FUERLTerrainTierPlan
{
	int32 Level = 0;
	TArray<FUERLTerrainSpawnSample> Samples;
	TArray<FUERLTerrainBoxSpec> Boxes;
	TArray<FUERLTerrainMeshSpec> Meshes;
	TArray<FUERLTerrainMeshSpec> CollisionMeshes;
};

struct UERLTERRAIN_API FUERLSubTerrainRequest
{
	double Difficulty = 0.0;
	double CellSize[2] = { 0.0, 0.0 };
	double BorderWidth = 0.0;
	double PlatformWidth = 0.0;
	uint64 Seed = 0;
	int32 SlotId = INDEX_NONE;
	FVector PatchOriginMeters = FVector::ZeroVector;
	TArray<FVector2D> ResetCenters;
	TSharedPtr<FJsonObject> Params;
};

struct UERLTERRAIN_API FUERLTerrainPatch
{
	TArray<FUERLTerrainBoxSpec> Boxes;
	TArray<FUERLTerrainMeshSpec> Meshes;
	TArray<FUERLTerrainMeshSpec> CollisionMeshes;
	TArray<double> ResetHeights;
	TArray<FVector2D> ResetCenters;
};
