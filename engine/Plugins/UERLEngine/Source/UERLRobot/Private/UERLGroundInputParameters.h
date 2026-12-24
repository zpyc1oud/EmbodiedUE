#pragma once

#include "UERLInputProvider.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace UERLGroundInput
{
	struct FParameters
	{
		TArray<FVector2D> Offsets = {FVector2D::ZeroVector};
		double StartHeightM = 1.0;
		double EndDepthM = 2.0;
		FString Alignment = TEXT("yaw");
		FString Output = TEXT("height");
	};

	inline bool Parse(const FUERLInputSpec& Spec, FParameters& Out, FString& OutError)
	{
		TSharedPtr<FJsonObject> Json;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Spec.ParametersJson), Json) || !Json)
		{
			OutError = TEXT("ray parameters must be an object"); return false;
		}
		const TSet<FString> Allowed = {TEXT("offsets_m"), TEXT("start_height_m"), TEXT("end_depth_m"),
			TEXT("alignment"), TEXT("output")};
		for (const auto& Pair : Json->Values)
		{
			if (!Allowed.Contains(FString(Pair.Key)))
			{
				OutError = FString::Printf(TEXT("unknown ray parameter '%s'"), *Pair.Key); return false;
			}
		}
		if (Json->HasField(TEXT("offsets_m")))
		{
			const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
			if (!Json->TryGetArrayField(TEXT("offsets_m"), Rows) || !Rows || Rows->IsEmpty())
			{
				OutError = TEXT("offsets_m must contain XY pairs"); return false;
			}
			Out.Offsets.Reset();
			for (const TSharedPtr<FJsonValue>& Row : *Rows)
			{
				if (!Row || Row->Type != EJson::Array || Row->AsArray().Num() != 2)
				{
					OutError = TEXT("offsets_m entries must contain two numbers"); return false;
				}
				const TArray<TSharedPtr<FJsonValue>>& XY = Row->AsArray();
				if (XY[0]->Type != EJson::Number || XY[1]->Type != EJson::Number
					|| !FMath::IsFinite(XY[0]->AsNumber() * 100.0) || !FMath::IsFinite(XY[1]->AsNumber() * 100.0))
				{
					OutError = TEXT("offsets_m coordinates must be finite numbers"); return false;
				}
				Out.Offsets.Add(FVector2D(XY[0]->AsNumber(), XY[1]->AsNumber()));
			}
		}
		auto Distance = [&Json, &OutError](const TCHAR* Name, double& Value)
		{
			if (Json->HasField(Name) && !Json->TryGetNumberField(Name, Value))
			{
				OutError = FString::Printf(TEXT("%s must be a number"), Name); return false;
			}
			if (!FMath::IsFinite(Value * 100.0) || Value <= 0.0)
			{
				OutError = FString::Printf(TEXT("%s must be finite and positive"), Name); return false;
			}
			return true;
		};
		if (!Distance(TEXT("start_height_m"), Out.StartHeightM) || !Distance(TEXT("end_depth_m"), Out.EndDepthM))
		{ return false; }
		if ((Json->HasField(TEXT("alignment")) && !Json->TryGetStringField(TEXT("alignment"), Out.Alignment))
			|| (Out.Alignment != TEXT("yaw") && Out.Alignment != TEXT("world")))
		{
			OutError = TEXT("alignment must be yaw or world"); return false;
		}
		if ((Json->HasField(TEXT("output")) && !Json->TryGetStringField(TEXT("output"), Out.Output))
			|| (Out.Output != TEXT("height") && Out.Output != TEXT("clearance")))
		{
			OutError = TEXT("output must be height or clearance"); return false;
		}
		return true;
	}

	inline bool Validate(const FString& Id, int32 Version, const FUERLInputSpec& Spec,
		FUERLInputSpec& OutSpec, TArray<FUERLFieldDescriptor>& Fields, FString& OutError)
	{
		if (Spec.ProviderId != Id || Spec.ProviderVersion != Version || Spec.Attachment.IsEmpty()
			|| Spec.SceneBindings.Num() > 1)
		{
			OutError = TEXT("ray input requires version 1, an attachment and one logical ground binding"); return false;
		}
		FParameters Parameters;
		if (!Parse(Spec, Parameters, OutError)) { return false; }
		OutSpec = Spec;
		if (OutSpec.SceneBindings.IsEmpty()) { OutSpec.SceneBindings.Add(TEXT("ground")); }
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Rows;
		for (const FVector2D& XY : Parameters.Offsets)
		{
			TArray<TSharedPtr<FJsonValue>> Pair = {MakeShared<FJsonValueNumber>(XY.X), MakeShared<FJsonValueNumber>(XY.Y)};
			Rows.Add(MakeShared<FJsonValueArray>(Pair));
		}
		Json->SetArrayField(TEXT("offsets_m"), Rows);
		Json->SetNumberField(TEXT("start_height_m"), Parameters.StartHeightM);
		Json->SetNumberField(TEXT("end_depth_m"), Parameters.EndDepthM);
		Json->SetStringField(TEXT("alignment"), Parameters.Alignment);
		Json->SetStringField(TEXT("output"), Parameters.Output);
		OutSpec.ParametersJson.Reset();
		FJsonSerializer::Serialize(Json, TJsonWriterFactory<>::Create(&OutSpec.ParametersJson));
		FUERLFieldDescriptor Field;
		Field.Name = FName(*FString::Printf(TEXT("input.%s.%s"), *Spec.Name, *Parameters.Output));
		Field.Shape = {Parameters.Offsets.Num()}; Field.Width = Parameters.Offsets.Num();
		Field.Unit = TEXT("m"); Field.CoordinateFrame = TEXT("world/z-relative"); Field.Source = Id;
		Field.Semantic = Parameters.Output == TEXT("height") ? TEXT("terrain_height") : TEXT("ground_clearance");
		Fields.Add(Field);
		return true;
	}
}
