# AEBuildTool (AEBT)

**AEBuildTool (AEBT)** is the dedicated C# build system for the **AfterlightEngine**, built on the module-rules model of established engine build tools. It replaces complex CMake configurations with clean, type-safe, and modular C# build scripts (`*.Build.cs` and `*.Target.cs`).

---

## 🚀 Key Features

1. **Module-Rules C# Build Architecture**:
   - Each engine module defines its build rules in a `[ModuleName].Build.cs` inheriting from `AEBuildTool.ModuleRules`.
   - Each target binary (Game, Editor, Tools, Tests) defines a `[TargetName].Target.cs` inheriting from `AEBuildTool.TargetRules`.
   - Dependency propagation: Public dependencies export include paths, macro definitions, and system libraries down the DAG.
2. **True Standalone Portable Runner**:
   - Includes `aebt.py`, `aebt.sh` (Linux/macOS), and `aebt.bat` (Windows).
   - Can execute directly on development machines without requiring a pre-installed .NET SDK runtime.
   - Automatically handles embedded code generation (e.g. `embed_file.py` for humanoid rig references and TTF fonts).
3. **High-Performance Parallel & Incremental Compilation**:
   - Direct compiler toolchain invocation (`g++`, `clang++`, `cl.exe`).
   - Fast incremental caching (`.aebt/cache.json`) with header dependency tracking (`-MMD -MF`).
   - Parallel worker pool (`-j N`).
4. **Side-by-Side Coexistence**:
   - Works side-by-side with existing `CMakeLists.txt` workflows without breaking existing CMake builds.

---

## 📁 Directory Structure

```
Engine/Tools/AEBT/
├── AEBT.Core/              # Core build engine library (ModuleRules, TargetRules, ActionGraph, Toolchains)
│   ├── ModuleRules.cs
│   ├── TargetRules.cs
│   ├── ActionGraph/
│   └── Toolchains/
├── AEBT.App/               # C# CLI application (Program.cs)
├── AEBT.csproj             # .NET 8.0 SDK project
├── aebt.py                 # Standalone Python runner with integrated C# parser and parallel toolchain
├── README.md               # This documentation
aebt.sh                     # Root Linux/macOS launcher
aebt.bat                    # Root Windows launcher
```

---

## 🛠️ Usage

From the engine root directory:

### 1. Build a Target
```bash
# Build the standalone project packager
./aebt.sh build AEPack Linux Debug

# Build the runtime engine binary (headless / game)
./aebt.sh build AERuntime Linux Debug

# Build all engine tests
./aebt.sh build AETests Linux Debug

# Customize parallel jobs (default: all CPU cores)
./aebt.sh build AEPack Linux Debug -j 4
```

### 2. Inspect Discovered Modules & Targets
```bash
# List all 40+ engine modules discovered across Engine/Runtime and Engine/Editor
./aebt.sh --list-modules

# List all registered engine targets
./aebt.sh --list-targets
```

### 3. Clean Build Artifacts
```bash
./aebt.sh clean
```

---

## 📝 Authoring Rules

### Module Rules (`*.Build.cs`)
```csharp
using AEBuildTool;

public class MyModule : ModuleRules
{
    public MyModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Math"
        });

        PrivateDependencyModuleNames.AddRange(new string[] {
            "Utilities"
        });

        PublicDefinitions.AddRange(new string[] {
            "MY_MODULE_API_VERSION=1"
        });

        ExcludedFiles.AddRange(new string[] {
            "unused_file.cpp"
        });
    }
}
```

### Target Rules (`*.Target.cs`)
```csharp
using AEBuildTool;

public class MyGameTarget : TargetRules
{
    public MyGameTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Game;
        OutputName = "my_game";

        ExtraModuleNames.AddRange(new string[] {
            "Engine",
            "MyGameplayModule"
        });
    }
}
```

---

## 🎯 Engine Targets

| Target | Type | Output Binary | Description |
| :--- | :--- | :--- | :--- |
| `AEPack` | Program | `.aebt/bin/<Platform>/<Config>/uve_pack` | Standalone asset cooker and project packaging tool |
| `AERuntime` | Game | `.aebt/bin/<Platform>/<Config>/uve_runtime` | Standalone engine executable (supports `--headless`) |
| `AEEditor` | Editor | `.aebt/bin/<Platform>/<Config>/uve_editor` | AfterlightEngine Editor Foundation application |
| `AETests` | Test | `.aebt/bin/<Platform>/<Config>/AETests` | Full engine test suite linking GoogleTest |
