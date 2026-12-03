// Copyright 2026 Reality Software Entertainment. MIT licensed.

using UnrealBuildTool;

// Local playtest frames and mouse: lets the ravensight-playtest CLI read the
// game's own frames and press its mouse over a pipe it hands the game at
// launch. Inert unless the game is started with -RavensightPlaytestFd=<fd>.
// No network, no files, no analytics.
public class RavensightPlaytest : ModuleRules
{
	public RavensightPlaytest(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"InputCore",
				"Slate",
				"ApplicationCore",
				"SlateCore",
			}
		);
	}
}
