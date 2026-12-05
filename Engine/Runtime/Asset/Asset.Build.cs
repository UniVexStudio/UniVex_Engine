// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AssetModule : ModuleRules
{
    public AssetModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Memory",
            "Math",
            "Threading",
            "Events",
            "Utilities"
        });

        ExcludedFiles.AddRange(new string[] {
            "desktop:texture_compression_encode_stub.cpp",
            "android:texture_compression_encode.cpp"
        });

        PublicDefinitions.AddRange(new string[] {
            "desktop:AE_HAS_BASIS_ENCODER=1",
            "android:AE_HAS_BASIS_ENCODER=0"
        });

        PublicSystemLibraries.AddRange(new string[] {
            "z",
            "jpeg"
        });
    }
}
