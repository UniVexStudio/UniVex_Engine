// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class BlueprintModule : ModuleRules
{
    public BlueprintModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Asset",
            "Logging",
        });

        PublicIncludePaths.AddRange(new string[] {
            "Assets",
            "Core",
            "Debug",
            "Nodes",
            "Nodes/Categories",
            "Nodes/Networking",
            "Platform",
            "Profiling",
            "Resources",
            "Serialization",
            "Compiler/Frontend",
            "Compiler/Backend",
            "Runtime/VirtualMachine",
            "Runtime/Variables",
            "Runtime/ObjectBinding",
        });

        PrivateIncludePaths.AddRange(new string[] {
            "Compiler/Intermediate",
        });

        ExcludedFiles.AddRange(new string[] {
            "blueprint_compiler_main.cpp",
            "Editor/",
        });
    }
}
