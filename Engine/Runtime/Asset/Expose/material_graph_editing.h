// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "material_graph_asset.h"

namespace AE::Asset {

// The edits a material graph editor makes, as plain functions over the asset, so each is testable
// without a window and the editor only decides which to call.

/// One more than the largest node id (ids are never zero).
[[nodiscard]] std::uint32_t NextMaterialGraphNodeId(const MaterialGraphAsset& graph) noexcept;

/// Adds a node of `kind` at (x, y), its constants and inputs at their defaults. Answers its id, or 0
/// (and adds nothing) for a second PBR Output or a graph that is full.
std::uint32_t AddMaterialGraphNode(MaterialGraphAsset& graph, MaterialGraphNodeKind kind, float x, float y);

/// Removes the nodes `ids` and every link that touches them. The PBR Output is never removed.
/// Answers how many nodes went.
std::size_t RemoveMaterialGraphNodes(MaterialGraphAsset& graph, const std::vector<std::uint32_t>& ids);

/// Whether `from`'s output could feed `to`'s input: both pins exist, it is not out of the PBR Output,
/// not into the node itself, and it makes no loop. `why` gets the reason when not.
[[nodiscard]] bool CanConnectMaterialGraph(const MaterialGraphAsset& graph, std::uint32_t fromNode, std::uint32_t fromOutput,
                                           std::uint32_t toNode, std::uint32_t toInput, std::string* why = nullptr);

/// Makes the link, replacing whatever fed that input. False (nothing changed) when it cannot be made.
bool ConnectMaterialGraph(MaterialGraphAsset& graph, std::uint32_t fromNode, std::uint32_t fromOutput, std::uint32_t toNode,
                          std::uint32_t toInput, std::string* why = nullptr);

/// Takes the link off an input. False when nothing fed it.
bool DisconnectMaterialGraphInput(MaterialGraphAsset& graph, std::uint32_t toNode, std::uint32_t toInput);

/// What an input reads while nothing is wired to it. False for a node or input that is not there or a
/// number that is not finite.
bool SetMaterialGraphInputDefault(MaterialGraphAsset& graph, std::uint32_t nodeId, std::size_t input, float value);

[[nodiscard]] MaterialGraphNode* FindMaterialGraphNode(MaterialGraphAsset& graph, std::uint32_t id) noexcept;
[[nodiscard]] const MaterialGraphNode* FindMaterialGraphNode(const MaterialGraphAsset& graph, std::uint32_t id) noexcept;

} // namespace AE::Asset
