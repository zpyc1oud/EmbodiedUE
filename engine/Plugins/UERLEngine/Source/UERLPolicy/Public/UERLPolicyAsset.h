#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyAsset.generated.h"

class UAssetImportData;
class UNNEModelData;
class USkeletalMesh;

/** Editor-visible, derived capability and timing summary for a UERL policy asset. */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLPolicyAssetOverview
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	FName RobotId;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	FName TaskId;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	EUERLControlInterfaceKind ControlKind = EUERLControlInterfaceKind::Custom;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	int32 JointCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	bool bFloatingBase = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	bool bUsesTerrainScan = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	bool bUsesFootContact = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview", meta = (Units = "cm/s"))
	float RecommendedMaxForwardSpeedCmPerSec = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview", meta = (Units = "cm/s"))
	float RecommendedMaxStrafeSpeedCmPerSec = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview", meta = (Units = "deg/s"))
	float RecommendedMaxTurnRateDegPerSec = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	bool bSupportsStrafe = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview", meta = (Units = "ms"))
	float TrainingPhysicsStepMs = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview", meta = (Units = "ms"))
	float ControlWindowMinMs = 0.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview", meta = (Units = "ms"))
	float ControlWindowMaxMs = 0.0f;

	void Reset();
	void ReadFrom(const FUERLPolicyArtifact& Artifact);
};

/** Game-facing default values and UE-unit bounds for one non-locomotion command channel. */
USTRUCT(BlueprintType)
struct UERLPOLICY_API FUERLPolicyChannelDefault
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Commands")
	FName Name;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Commands")
	TArray<FName> Units;

	UPROPERTY(EditAnywhere, EditFixedSize, BlueprintReadOnly, Category = "Commands")
	TArray<float> DefaultValues;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Commands")
	TArray<float> RecommendedMin;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Commands")
	TArray<float> RecommendedMax;
};

/** Native UE DataAsset carrying an imported .uerlpol payload, target SkeletalMesh, and UE-unit defaults. */
UCLASS(BlueprintType)
class UERLPOLICY_API UUERLPolicyAsset final : public UDataAsset
{
	GENERATED_BODY()

public:
	/** Opaque .uerlpol payload retained for runtime parsing and NNE loading. */
	UPROPERTY()
	TArray<uint8> ArtifactBytes;

	/** Pre-cooked NNE model data subobject serialized for cooked runtime inference. */
	UPROPERTY()
	TObjectPtr<UNNEModelData> CookedModelData = nullptr;

	/** SkeletalMesh asset bound to this policy and verified against its actuator/observation topology. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Robot")
	TObjectPtr<USkeletalMesh> TargetMesh = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Locomotion", meta = (EditCondition = "HasPlanarLocomotion", Units = "cm/s", ClampMin = "0.0"))
	float DefaultMaxForwardSpeed = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Locomotion", meta = (EditCondition = "HasStrafeLocomotion", Units = "cm/s", ClampMin = "0.0"))
	float DefaultMaxStrafeSpeed = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Locomotion", meta = (EditCondition = "HasPlanarLocomotion", Units = "deg/s", ClampMin = "0.0"))
	float DefaultMaxTurnRate = 0.0f;

	UFUNCTION()
	bool HasPlanarLocomotion() const
	{
		return Overview.ControlKind == EUERLControlInterfaceKind::PlanarLocomotion;
	}

	UFUNCTION()
	bool HasStrafeLocomotion() const
	{
		return HasPlanarLocomotion() && Overview.bSupportsStrafe;
	}

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Commands")
	TArray<FUERLPolicyChannelDefault> CustomChannelDefaults;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Overview")
	FUERLPolicyAssetOverview Overview;

#if WITH_EDITORONLY_DATA
	UPROPERTY(VisibleAnywhere, Instanced, Category = "ImportSettings")
	TObjectPtr<UAssetImportData> AssetImportData;
#endif

	virtual void PostInitProperties() override;
	virtual void PostLoad() override;

	/** Parse stored .uerlpol bytes through FUERLPolicyArtifact. */
	bool LoadArtifact(FUERLPolicyArtifact& OutArtifact, FString& OutError) const;

	/** Replace stored .uerlpol bytes and refresh Overview and UE-unit defaults atomically. */
	bool SetImportedBytes(TConstArrayView<uint8> Bytes, FString& OutError);

	/** Validate TargetMesh against the artifact's reflected PhysicsAsset topology. */
	bool ValidateTargetMesh(FString& OutError) const;

	/** Validate an arbitrary candidate mesh against a parsed artifact without mutating the asset. */
	static bool ValidateCandidateMesh(
		const FUERLPolicyArtifact& ParsedArtifact,
		USkeletalMesh* CandidateMesh,
		FString& OutError);

	/** Validate bytes and TargetMesh together with actionable editor diagnostics. */
	bool ValidateForDeployment(FString& OutError) const;

#if WITH_EDITOR
	virtual void PreSave(FObjectPreSaveContext SaveContext) override;
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;

private:
	void RefreshCookedModelDataFromArtifact(const FUERLPolicyArtifact& ParsedArtifact);
#endif
};
