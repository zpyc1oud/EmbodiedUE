#pragma once

#include "CoreMinimal.h"

class FCompilerResultsLog;
class UBlueprint;

class FUERLPolicyBlueprintValidator
{
public:
	void Startup();
	void Shutdown();

	static void ValidateBlueprint(UBlueprint* Blueprint, FCompilerResultsLog& MessageLog);

private:
	static void HandlePreCompileBlueprint(UBlueprint* Blueprint);

	FDelegateHandle PreCompileHandle;
};
