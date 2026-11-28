#pragma once

#include "CoreMinimal.h"

class FCompilerResultsLog;
class UBlueprint;

/**
 * Compile-time Blueprint validator for UUERLRobotMovementComponent / UUERLPhysicalControlComponent templates and command calls.
 * Hooks FKismetCompilerContext::OnPreCompileBlueprint and unregisters cleanly on module unload.
 */
class FUERLPolicyBlueprintValidator
{
public:
	void Startup();
	void Shutdown();

	/** Pure validation entry point usable both by the pre-compile hook and Automation tests. */
	static void ValidateBlueprint(UBlueprint* Blueprint, FCompilerResultsLog& MessageLog);

private:
	static void HandlePreCompileBlueprint(UBlueprint* Blueprint);

	FDelegateHandle PreCompileHandle;
};
