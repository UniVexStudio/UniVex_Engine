// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <vector>

#include "blueprint_nodes.h"

namespace AE::Blueprint::Nodes {

/// Registers the Ragdoll3D Blueprint nodes (go limp, powered ragdoll, get up, hits, blend and recovery).
void RegisterRagdollBlueprintNodes(std::vector<Asset::BlueprintNodeType>& out);

} // namespace AE::Blueprint::Nodes
