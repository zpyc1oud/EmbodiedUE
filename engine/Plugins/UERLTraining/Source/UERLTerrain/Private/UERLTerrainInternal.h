#pragma once

#include "UERLSubTerrainGenerator.h"
#include "UERLTerrainTypes.h"

namespace UERLTerrainInternal
{
	inline constexpr double CentimetresPerMetre = 100.0;

	using FValidateParamsFn = bool (*)(const FJsonObject&, FString&);
	using FGeneratePatchFn = bool (*)(const FUERLSubTerrainRequest&, FUERLTerrainPatch&, FString&);

	inline TSharedRef<IUERLSubTerrainGenerator> MakeSubTerrainGenerator(
		FName InId,
		FValidateParamsFn InValidateFn,
		FGeneratePatchFn InGenerateFn)
	{
		class FUERLBoundSubTerrainGenerator final : public IUERLSubTerrainGenerator
		{
		public:
			FUERLBoundSubTerrainGenerator(
				FName InGeneratorId,
				FValidateParamsFn InValidate,
				FGeneratePatchFn InGenerate)
				: GeneratorId(InGeneratorId)
				, ValidateFn(InValidate)
				, GenerateFn(InGenerate)
			{
			}

			virtual FName Id() const override { return GeneratorId; }

			virtual bool ValidateParams(const FJsonObject& Params, FString& OutError) const override
			{
				return ValidateFn(Params, OutError);
			}

			virtual bool Generate(
				const FUERLSubTerrainRequest& Request,
				FUERLTerrainPatch& OutPatch,
				FString& OutError) const override
			{
				return GenerateFn(Request, OutPatch, OutError);
			}

		private:
			FName GeneratorId;
			FValidateParamsFn ValidateFn;
			FGeneratePatchFn GenerateFn;
		};

		return MakeShared<FUERLBoundSubTerrainGenerator>(InId, InValidateFn, InGenerateFn);
	}

	FName PrimitiveId(EUERLTerrainPrimitive Primitive);

	FVector PatchOriginMeters(
		const FUERLTerrainConfig& Config,
		int32 Level,
		const FVector& SlotOriginCm);

	bool MakeRequest(
		const FUERLTerrainConfig& Config,
		const FUERLTerrainTierConfig& Tier,
		int32 SlotId,
		const FVector& PatchOriginMetersValue,
		const TArray<FVector2D>& ResetCenters,
		FUERLSubTerrainRequest& OutRequest,
		FString& OutError);

	bool GeneratePlanePatch(
		const FUERLSubTerrainRequest& Request,
		FUERLTerrainPatch& OutPatch,
		FString& OutError);

	bool GenerateHeightfieldPatch(
		const FUERLSubTerrainRequest& Request,
		FUERLTerrainPatch& OutPatch,
		FString& OutError);

	bool GenerateBoxesPatch(
		const FUERLSubTerrainRequest& Request,
		FUERLTerrainPatch& OutPatch,
		FString& OutError);

	bool ValidatePlaneParams(const FJsonObject& Params, FString& OutError);
	bool ValidateHeightfieldParams(const FJsonObject& Params, FString& OutError);
	bool ValidateBoxesParams(const FJsonObject& Params, FString& OutError);
	bool ShouldAdjustBoxesResetHeight(const FUERLTerrainTierConfig& Tier, bool& OutAdjust, FString& OutError);

	void AppendPatchToPlan(const FUERLTerrainPatch& Patch, FUERLTerrainTierPlan& OutPlan);
}
