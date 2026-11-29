// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <vector>

#include "blueprint_nodes.h"

namespace AE::Blueprint::Nodes {

/// Registers Transform Blueprint nodes (Position, Rotation, Scale, Directions, Visibility).
void RegisterTransformBlueprintNodes(std::vector<Asset::BlueprintNodeType>& out);

} // namespace AE::Blueprint::Nodes
