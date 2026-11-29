// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

using AEBuildTool;

public class AEAssetWorkloadTarget : TargetRules
{
    public AEAssetWorkloadTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "uve_asset_workload";

        ExtraModuleNames.AddRange(new string[] {
            "AssetWorkloadApp"
        });
    }
}
