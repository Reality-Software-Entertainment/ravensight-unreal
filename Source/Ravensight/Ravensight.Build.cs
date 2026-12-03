// Copyright 2026 Reality Software Entertainment. MIT licensed.

using UnrealBuildTool;

public class Ravensight : ModuleRules
{
	public Ravensight(ReadOnlyTargetRules Target) : base(Target)
	{
		// Every header in this module includes what it uses, so the shared PCH
		// path is safe. bEnforceIWYU / IWYUSupport are deliberately left at
		// their defaults: they were renamed in 5.2 and setting either one
		// pins the plugin to a narrower engine range than it needs.
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"HTTP",
				"Json",
				"JsonUtilities",
				"DeveloperSettings",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Projects",
				// GRHIAdapterName, for the gpu device field on POST /session.
				"RHI",
				// The playtest pause hook's loopback connection (RavensightPlaytestTime.cpp).
				"Sockets",
				"Networking",
			}
		);

		// The pause hook's game challenge takes its random bytes from the
		// engine's PlatformCrypto plugin on the desktop platforms the hook
		// runs on; nowhere else does it start.
		if (Target.Platform == UnrealTargetPlatform.Win64 || Target.Platform == UnrealTargetPlatform.Mac || Target.IsInPlatformGroup(UnrealPlatformGroup.Linux))
		{
			// FEncryptionContext::CreateRandomBytes lives in the context module,
			// PlatformCryptoContext since 5.6 (PlatformCryptoOpenSSL before).
			bool bContextModule = Target.Version.MajorVersion > 5 || Target.Version.MinorVersion >= 6;
			PrivateDependencyModuleNames.AddRange(new string[] { "PlatformCrypto", bContextModule ? "PlatformCryptoContext" : "PlatformCryptoOpenSSL" });
			PrivateDefinitions.Add("RAVENSIGHT_PLAYTEST_CRYPTO=1");
		}
		else
		{
			PrivateDefinitions.Add("RAVENSIGHT_PLAYTEST_CRYPTO=0");
		}

		// The IOS platform group, so the iOS file and UIKit go together on
		// tvOS and visionOS as well.
		if (Target.IsInPlatformGroup(UnrealPlatformGroup.IOS))
		{
			// Private/IOS/RavensightIOSBackgroundTask.mm wraps the background
			// flush in a UIKit background task. UnrealBuildTool compiles a
			// Private/IOS folder only for iOS, so other platforms never see it.
			PublicFrameworks.Add("UIKit");
		}
	}
}
