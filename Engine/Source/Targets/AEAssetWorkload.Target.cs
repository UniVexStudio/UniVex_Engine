// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AEAssetWorkloadTarget : TargetRules
{
    public AEAssetWorkloadTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "ae_asset_workload";

        ExtraModuleNames.AddRange(new string[] {
            "AssetWorkloadApp"
        });
    }
}
