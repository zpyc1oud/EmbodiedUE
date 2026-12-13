using UnrealBuildTool;

public class UERLPolicy : ModuleRules
{
	public UERLPolicy(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		// Plan types and FUERLFieldDescriptor live in UERLInterface (landed tickets
		// 02 / 13). Do not depend on UERLWorker or UERLTransport.
		PublicDependencyModuleNames.AddRange(new[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"UERLInterface",
			"UERLRobot",
		});

		PrivateDependencyModuleNames.AddRange(new[]
		{
			"Json",
			// NNE interface only; NNERuntimeORT is declared in UERLEngine.uplugin
			// so GetRuntime("NNERuntimeORTCpu") resolves at runtime without a link dep.
			"NNE",
		});

		if (Target.bBuildEditor || Target.bBuildDeveloperTools)
		{
			// AIController / PathFollowingComponent and FUERLInputRegistry are only used by Private/Tests/.
			PrivateDependencyModuleNames.Add("AIModule");
			PrivateDependencyModuleNames.Add("UERLProvider");
		}

		SetupGameplayDebuggerSupport(Target);
	}
}
