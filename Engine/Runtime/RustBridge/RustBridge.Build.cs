// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

// The C++ side of the engine's Rust library (Engine/Rust/ae_rust): the C declarations of its functions and small C++ wrappers
// over them. The library itself is built by AEBT (a cargo step) and linked into every target; this module is compiled
// against it only when the library was built (AE_HAS_RUST=1).
public class RustBridgeModule : ModuleRules
{
    public RustBridgeModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
        });
    }
}
