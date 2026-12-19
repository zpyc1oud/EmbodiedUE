#pragma once

#include "CoreMinimal.h"

class FJsonObject;

#if WITH_DEV_AUTOMATION_TESTS
namespace UERLPolicyArtifactTestsPrivate
{
	UERLPOLICY_API bool ReadArtifactJson(const TArray<uint8>& Bytes, TSharedPtr<FJsonObject>& OutObject, FString& OutError);
	UERLPOLICY_API bool RewriteArtifactJson(
		const TArray<uint8>& Original,
		const TSharedRef<FJsonObject>& Root,
		TArray<uint8>& OutBytes,
		FString& OutError);
}
#endif
