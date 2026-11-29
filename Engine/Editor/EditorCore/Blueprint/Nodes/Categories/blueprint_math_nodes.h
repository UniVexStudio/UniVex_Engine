// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <vector>

#include "blueprint_nodes.h"

namespace AE::Blueprint::Nodes {

/// Registers Math Blueprint nodes (Float, Int, Boolean, Compare, Trig, Vector, Random).
void RegisterMathBlueprintNodes(std::vector<Asset::BlueprintNodeType>& out);

} // namespace AE::Blueprint::Nodes
