using UnrealBuildTool;

public class UERLPolicy : ModuleRules
{
	public UERLPolicy(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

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
			"NNE",
		});

		if (Target.bBuildEditor || Target.bBuildDeveloperTools)
		{
			PrivateDependencyModuleNames.Add("AIModule");
			PrivateDependencyModuleNames.Add("UERLProvider");
		}

		SetupGameplayDebuggerSupport(Target);
	}
}
