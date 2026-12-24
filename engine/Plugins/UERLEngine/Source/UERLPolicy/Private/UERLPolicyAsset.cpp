#include "UERLPolicyAsset.h"

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#endif
#include "Engine/SkeletalMesh.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#include "UERLPolicyNetwork.h"
#include "UObject/ObjectSaveContext.h"
#endif
#include "NNEModelData.h"
#include "UERLPolicyAssetValidation.h"
#include "UERLPolicyLog.h"

namespace
{
	FName ConvertSIToUEUnitName(FName SIUnit)
	{
		static const FName UnitMetersPerSec(TEXT("m/s"));
		static const FName UnitRadPerSec(TEXT("rad/s"));
		static const FName UnitMeters(TEXT("m"));
		static const FName UnitRadians(TEXT("rad"));
		static const FName UnitScalar(TEXT("scalar"));
		static const FName UnitCmPerSec(TEXT("cm/s"));
		static const FName UnitDegPerSec(TEXT("deg/s"));
		static const FName UnitCm(TEXT("cm"));
		static const FName UnitDeg(TEXT("deg"));

		if (SIUnit == UnitMetersPerSec)
		{
			return UnitCmPerSec;
		}
		if (SIUnit == UnitRadPerSec)
		{
			return UnitDegPerSec;
		}
		if (SIUnit == UnitMeters)
		{
			return UnitCm;
		}
		if (SIUnit == UnitRadians)
		{
			return UnitDeg;
		}
		if (SIUnit == UnitScalar)
		{
			return UnitScalar;
		}
		return SIUnit;
	}

	float ConvertSIToUEValue(float Value, FName SIUnit)
	{
		static const FName UnitMetersPerSec(TEXT("m/s"));
		static const FName UnitRadPerSec(TEXT("rad/s"));
		static const FName UnitMeters(TEXT("m"));
		static const FName UnitRadians(TEXT("rad"));
		static const FName UnitScalar(TEXT("scalar"));

		if (SIUnit == UnitMetersPerSec || SIUnit == UnitMeters)
		{
			return Value * 100.0f;
		}
		if (SIUnit == UnitRadPerSec || SIUnit == UnitRadians)
		{
			return FMath::RadiansToDegrees(Value);
		}
		if (SIUnit == UnitScalar)
		{
			return Value;
		}
		return Value;
	}

	bool HasBodyStateFieldSuffix(const FUERLObservationPlan& Plan, const TCHAR* Suffix)
	{
		for (const FName FieldName : Plan.StateRequirements)
		{
			const FString FieldText = FieldName.ToString();
			if (FieldText.StartsWith(TEXT("robot.body.")) && FieldText.EndsWith(Suffix))
			{
				return true;
			}
		}
		return false;
	}
}

void FUERLPolicyAssetOverview::Reset()
{
	RobotId = NAME_None;
	TaskId = NAME_None;
	ControlKind = EUERLControlInterfaceKind::Custom;
	JointCount = 0;
	bFloatingBase = false;
	bUsesTerrainScan = false;
	bUsesFootContact = false;
	RecommendedMaxForwardSpeedCmPerSec = 0.0f;
	RecommendedMaxStrafeSpeedCmPerSec = 0.0f;
	RecommendedMaxTurnRateDegPerSec = 0.0f;
	bSupportsStrafe = false;
	TrainingPhysicsStepMs = 0.0f;
	ControlWindowMinMs = 0.0f;
	ControlWindowMaxMs = 0.0f;
}

void FUERLPolicyAssetOverview::ReadFrom(const FUERLPolicyArtifact& Artifact)
{
	Reset();

	RobotId = Artifact.RobotId();
	TaskId = Artifact.TaskId();
	const FUERLControlInterface& Control = Artifact.ControlInterface();
	ControlKind = Control.Kind;
	JointCount = Artifact.RobotRuntime().Actuators.Num();

	const FUERLObservationPlan& ObsPlan = Artifact.ObservationPlan();
	bFloatingBase = HasBodyStateFieldSuffix(ObsPlan, TEXT(".body_pose"));
	bUsesFootContact = HasBodyStateFieldSuffix(ObsPlan, TEXT(".contact"))
		|| HasBodyStateFieldSuffix(ObsPlan, TEXT(".contact_force"));
	bUsesTerrainScan = HasBodyStateFieldSuffix(ObsPlan, TEXT(".terrain_height"));
	if (!bUsesTerrainScan)
	{
		for (const FUERLResolvedInput& Input : Artifact.InputRequirements())
		{
			if (Input.Spec.ProviderId == TEXT("uerl.ray_ground") || Input.Spec.ProviderId == TEXT("uerl.height_field"))
			{
				bUsesTerrainScan = true;
				break;
			}
		}
	}

	if (Control.IsPlanarLocomotion())
	{
		if (const FUERLControlChannelSpec* LocoChannel = Control.FindChannel(Control.Locomotion.Channel))
		{
			const int32 ForwardIdx = Control.Locomotion.ForwardIndex;
			const int32 YawIdx = Control.Locomotion.YawRateIndex;
			if (LocoChannel->RecommendedMax.IsValidIndex(ForwardIdx) && LocoChannel->Units.IsValidIndex(ForwardIdx))
			{
				RecommendedMaxForwardSpeedCmPerSec = FMath::Max(
					0.0f,
					ConvertSIToUEValue(LocoChannel->RecommendedMax[ForwardIdx], LocoChannel->Units[ForwardIdx]));
			}
			if (LocoChannel->RecommendedMax.IsValidIndex(YawIdx) && LocoChannel->Units.IsValidIndex(YawIdx))
			{
				RecommendedMaxTurnRateDegPerSec = FMath::Max(
					0.0f,
					ConvertSIToUEValue(LocoChannel->RecommendedMax[YawIdx], LocoChannel->Units[YawIdx]));
			}
			bSupportsStrafe = Control.Locomotion.bHasLateral && Control.Locomotion.LateralIndex != INDEX_NONE;
			if (bSupportsStrafe)
			{
				const int32 LateralIdx = Control.Locomotion.LateralIndex;
				if (LocoChannel->RecommendedMax.IsValidIndex(LateralIdx) && LocoChannel->Units.IsValidIndex(LateralIdx))
				{
					RecommendedMaxStrafeSpeedCmPerSec = FMath::Max(
						0.0f,
						ConvertSIToUEValue(LocoChannel->RecommendedMax[LateralIdx], LocoChannel->Units[LateralIdx]));
				}
			}
		}
	}

	const FUERLPolicyArtifactTiming& Timing = Artifact.Timing();
	TrainingPhysicsStepMs = static_cast<float>(Timing.PhysicsDt * 1000.0);
	ControlWindowMinMs = static_cast<float>(Timing.DtMin() * 1000.0);
	ControlWindowMaxMs = static_cast<float>(Timing.DtMax() * 1000.0);
}

void UUERLPolicyAsset::PostInitProperties()
{
#if WITH_EDITORONLY_DATA
	if (!HasAnyFlags(RF_ClassDefaultObject | RF_NeedLoad))
	{
		AssetImportData = NewObject<UAssetImportData>(this, TEXT("AssetImportData"));
	}
#endif
	Super::PostInitProperties();
}

void UUERLPolicyAsset::PostLoad()
{
	Super::PostLoad();
#if WITH_EDITORONLY_DATA
	if (AssetImportData == nullptr)
	{
		AssetImportData = NewObject<UAssetImportData>(this, TEXT("AssetImportData"));
	}
#endif
}

bool UUERLPolicyAsset::LoadArtifact(FUERLPolicyArtifact& OutArtifact, FString& OutError) const
{
	if (ArtifactBytes.IsEmpty())
	{
		OutError = TEXT("policy asset has no ArtifactBytes");
		return false;
	}
	return OutArtifact.LoadFromBytes(ArtifactBytes, OutError);
}

bool UUERLPolicyAsset::SetImportedBytes(TConstArrayView<uint8> Bytes, FString& OutError)
{
	FUERLPolicyArtifact Parsed;
	if (!Parsed.LoadFromBytes(Bytes, OutError))
	{
		return false;
	}

#if WITH_EDITOR
	FUERLPolicyNetwork Candidate;
	if (!Candidate.Build(Parsed, OutError))
	{
		return false;
	}
	if (Parsed.FrameWidth() != Candidate.InputWidth()
		|| Parsed.ActionPlan().PolicyWidth != Candidate.PolicyActionWidth()
		|| Parsed.RobotRuntime().Actuators.Num() != Candidate.ActuatorTargetsWidth())
	{
		OutError = TEXT("ONNX tensor widths disagree with deployment metadata");
		return false;
	}
#endif
	ArtifactBytes.Reset(Bytes.Num());
	ArtifactBytes.Append(Bytes.GetData(), Bytes.Num());
	Overview.ReadFrom(Parsed);

	const FUERLControlInterface& Control = Parsed.ControlInterface();
	if (Control.IsPlanarLocomotion())
	{
		DefaultMaxForwardSpeed = Overview.RecommendedMaxForwardSpeedCmPerSec;
		DefaultMaxStrafeSpeed = Overview.bSupportsStrafe ? Overview.RecommendedMaxStrafeSpeedCmPerSec : 0.0f;
		DefaultMaxTurnRate = Overview.RecommendedMaxTurnRateDegPerSec;
	}
	else
	{
		DefaultMaxForwardSpeed = 0.0f;
		DefaultMaxStrafeSpeed = 0.0f;
		DefaultMaxTurnRate = 0.0f;
	}

	CustomChannelDefaults.Reset();
	for (const FUERLControlChannelSpec& Channel : Control.Channels)
	{
		if (Control.IsPlanarLocomotion() && Channel.Name == Control.Locomotion.Channel)
		{
			continue;
		}

		FUERLPolicyChannelDefault& Entry = CustomChannelDefaults.AddDefaulted_GetRef();
		Entry.Name = Channel.Name;
		Entry.Units.Reserve(Channel.Width);
		Entry.DefaultValues.Reserve(Channel.Width);
		Entry.RecommendedMin.Reserve(Channel.Width);
		Entry.RecommendedMax.Reserve(Channel.Width);

		for (int32 Index = 0; Index < Channel.Width; ++Index)
		{
			const FName SIUnit = Channel.Units.IsValidIndex(Index) ? Channel.Units[Index] : FName(TEXT("scalar"));
			Entry.Units.Add(ConvertSIToUEUnitName(SIUnit));
			Entry.DefaultValues.Add(ConvertSIToUEValue(Channel.DefaultValues[Index], SIUnit));
			Entry.RecommendedMin.Add(ConvertSIToUEValue(Channel.RecommendedMin[Index], SIUnit));
			Entry.RecommendedMax.Add(ConvertSIToUEValue(Channel.RecommendedMax[Index], SIUnit));
		}
	}

#if WITH_EDITOR
	RefreshCookedModelDataFromArtifact(Parsed);
#endif

	OutError.Reset();
	return true;
}

bool UUERLPolicyAsset::ValidateCandidateMesh(
	const FUERLPolicyArtifact& ParsedArtifact,
	USkeletalMesh* CandidateMesh,
	FString& OutError)
{
	return UERLPolicyAssetValidation::ValidateCandidateMeshTopology(
		ParsedArtifact,
		CandidateMesh,
		TEXT("TargetMesh"),
		OutError);
}

bool UUERLPolicyAsset::ValidateTargetMesh(FString& OutError) const
{
	OutError.Reset();
	if (!TargetMesh)
	{
		OutError = TEXT("policy asset requires a TargetMesh reference");
		return false;
	}
	FUERLPolicyArtifact Parsed;
	if (!ArtifactBytes.IsEmpty() && !LoadArtifact(Parsed, OutError))
	{
		return false;
	}
	return ValidateCandidateMesh(Parsed, TargetMesh, OutError);
}

bool UUERLPolicyAsset::ValidateForDeployment(FString& OutError) const
{
	FUERLPolicyArtifact Parsed;
	if (!LoadArtifact(Parsed, OutError))
	{
		OutError += TEXT("; reimport the .onnx source to repair the asset");
		return false;
	}
	if (!TargetMesh)
	{
		OutError = FString::Printf(
			TEXT("policy asset '%s' has no TargetMesh; assign a compatible SkeletalMesh in the asset editor"),
			*GetPathName());
		return false;
	}
	if (!ValidateCandidateMesh(Parsed, TargetMesh, OutError))
	{
		return false;
	}
	OutError.Reset();
	return true;
}

#if WITH_EDITOR
void UUERLPolicyAsset::RefreshCookedModelDataFromArtifact(const FUERLPolicyArtifact& ParsedArtifact)
{
	const TConstArrayView<uint8> OnnxBytes = ParsedArtifact.OnnxBytes();
	if (OnnxBytes.IsEmpty())
	{
		CookedModelData = nullptr;
		return;
	}

	if (CookedModelData == nullptr || CookedModelData->GetOuter() != this)
	{
		CookedModelData = NewObject<UNNEModelData>(
			this,
			TEXT("CookedModelData"),
			GetMaskedFlags(RF_PropagateToSubObjects));
	}

	CookedModelData->Init(
		TEXT("onnx"),
		TConstArrayView64<uint8>(OnnxBytes.GetData(), static_cast<int64>(OnnxBytes.Num())));

	const FString TargetRuntime(GUERLPolicyNneRuntimeName);
	CookedModelData->SetTargetRuntimes(MakeArrayView(&TargetRuntime, 1));
}

void UUERLPolicyAsset::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);

	if (ArtifactBytes.IsEmpty())
	{
		CookedModelData = nullptr;
		return;
	}

	FUERLPolicyArtifact Parsed;
	FString ParseError;
	if (!LoadArtifact(Parsed, ParseError))
	{
		UE_LOG(
			LogUERLPolicy,
			Warning,
			TEXT("[UUERLPolicyAsset::PreSave] Skipping CookedModelData refresh for '%s': %s"),
			*GetPathName(),
			*ParseError);
		CookedModelData = nullptr;
		return;
	}

	RefreshCookedModelDataFromArtifact(Parsed);
}

EDataValidationResult UUERLPolicyAsset::IsDataValid(FDataValidationContext& Context) const
{
	FString Error;
	if (!ValidateForDeployment(Error))
	{
		Context.AddError(FText::FromString(Error));
		return EDataValidationResult::Invalid;
	}
	return EDataValidationResult::Valid;
}
#endif
