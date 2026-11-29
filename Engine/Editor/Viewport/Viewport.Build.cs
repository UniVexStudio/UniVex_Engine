// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class ViewportModule : ModuleRules
{
    public ViewportModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Engine",
            "World",
            "Scene",
            "Math",
            "Platform",
            "Logging",
            "Prism"
        });

        PublicIncludePaths.AddRange(new string[] {
            "app",
            "Expose",
            "Internal"
        });

        PublicDefinitions.AddRange(new string[] {
            "GLEW_STATIC",
            "GLEW_NO_GLU"
        });

        PublicSystemLibraries.AddRange(new string[] {
            "GL",
            "GLX",
            "X11"
        });
    }
}
