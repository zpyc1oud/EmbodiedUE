#pragma once

#include "CoreMinimal.h"

class FUERLPolicyArtifact;
class USkeletalMesh;

namespace UERLPolicyAssetValidation
{
	/**
	 * Validate a candidate SkeletalMesh's reflected PhysicsAsset topology against
	 * a parsed policy artifact's actuators, declared input attachments, and
	 * observation plan state requirements.
	 */
	bool ValidateCandidateMeshTopology(
		const FUERLPolicyArtifact& ParsedArtifact,
		USkeletalMesh* CandidateMesh,
		const TCHAR* MeshPropertyLabel,
		FString& OutError);
}
