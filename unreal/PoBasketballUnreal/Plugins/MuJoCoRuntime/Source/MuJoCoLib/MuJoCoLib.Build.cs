using System.IO;
using UnrealBuildTool;

// Third-party wrapper for the vendored libmujoco 4.1.0 (ThirdParty/mujoco).
public class MuJoCoLib : ModuleRules
{
	public MuJoCoLib(ReadOnlyTargetRules Target) : base(Target)
	{
		Type = ModuleType.External;

		string ThirdParty = Path.GetFullPath(Path.Combine(ModuleDirectory, "..", "..", "ThirdParty", "mujoco"));
		PublicSystemIncludePaths.Add(Path.Combine(ThirdParty, "include"));

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			PublicAdditionalLibraries.Add(Path.Combine(ThirdParty, "lib", "mujoco.lib"));
			PublicDelayLoadDLLs.Add("mujoco.dll");
			RuntimeDependencies.Add("$(BinaryOutputDir)/mujoco.dll", Path.Combine(ThirdParty, "bin", "mujoco.dll"));
			PublicDefinitions.Add("MUJOCO_DLL_DIR=\"" + Path.Combine(ThirdParty, "bin").Replace("\\", "/") + "\"");
		}
		else if (Target.Platform == UnrealTargetPlatform.Android)
		{
			// libmujoco.so (MuJoCo 4.1.0, arm64-v8a, 16 KB pages) is linked directly and copied into the APK by the UPL.
			PublicAdditionalLibraries.Add(Path.Combine(ThirdParty, "lib", "Android", "arm64-v8a", "libmujoco.so"));
			AdditionalPropertiesForReceipt.Add("AndroidPlugin", Path.Combine(ModuleDirectory, "MuJoCoLib_UPL.xml"));
		}
	}
}
