// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <vector>

#include "blueprint_nodes.h"

namespace AE::Blueprint::Nodes {

/// Registers Animation, Montage, Animation Graph, and Animation Sequencer Blueprint nodes.
void RegisterAnimationBlueprintNodes(std::vector<Asset::BlueprintNodeType>& out);

} // namespace AE::Blueprint::Nodes
