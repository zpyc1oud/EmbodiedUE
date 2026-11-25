#pragma once

#include "CoreMinimal.h"
#include "EditorReimportHandler.h"
#include "Factories/Factory.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyArtifactFactory.generated.h"

UCLASS()
class UERLPOLICYEDITOR_API UUERLPolicyArtifactFactory final : public UFactory
{
	GENERATED_BODY()

public:
	UUERLPolicyArtifactFactory();

	virtual bool FactoryCanImport(const FString& Filename) override;
	virtual UObject* FactoryCreateFile(
		UClass* InClass,
		UObject* InParent,
		FName InName,
		EObjectFlags Flags,
		const FString& Filename,
		const TCHAR* Parms,
		FFeedbackContext* Warn,
		bool& bOutOperationCanceled) override;

	/**
	 * Scan /UERLEngine and /Game for SkeletalMeshes whose reflected PhysicsAsset topology
	 * satisfies every actuator and observation required by Asset. Assigns RobotMesh only when
	 * a unique or uniquely top-scoring match exists (fail-closed on 0 or ambiguous ties).
	 */
	static bool AutoMatchRobotMesh(UUERLPolicyArtifactAsset* Asset, FString& OutStatusMessage);
};

/** Reimport source handler; parse failure leaves the existing asset untouched. */
class FUERLPolicyArtifactReimportHandler final : public FReimportHandler
{
public:
	virtual bool CanReimport(UObject* Obj, TArray<FString>& OutFilenames) override;
	virtual void SetReimportPaths(UObject* Obj, const TArray<FString>& NewReimportPaths) override;
	virtual EReimportResult::Type Reimport(UObject* Obj) override;
};
