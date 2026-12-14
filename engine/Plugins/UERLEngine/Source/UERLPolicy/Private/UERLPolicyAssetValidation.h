#pragma once

#include "CoreMinimal.h"

class FUERLPolicyArtifact;
class USkeletalMesh;

namespace UERLPolicyAssetValidation
{
	bool ValidateCandidateMeshTopology(
		const FUERLPolicyArtifact& ParsedArtifact,
		USkeletalMesh* CandidateMesh,
		const TCHAR* MeshPropertyLabel,
		FString& OutError);
}
