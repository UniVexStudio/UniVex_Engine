// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "material_graph_editing.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace AE::Asset {

namespace {

[[nodiscard]] bool Reaches(const MaterialGraphAsset& graph, const std::uint32_t start, const std::uint32_t target) {
    // Follows the links forward: does `start` (through what it feeds) reach `target`?
    std::vector<std::uint32_t> pending{start};
    std::unordered_set<std::uint32_t> seen{start};
    while (!pending.empty()) {
        const std::uint32_t node = pending.back();
        pending.pop_back();
        if (node == target) {
            return true;
        }
        for (const MaterialGraphLink& link : graph.links) {
            if (link.fromNodeId == node && seen.insert(link.toNodeId).second) {
                pending.push_back(link.toNodeId);
            }
        }
    }
    return false;
}

} // namespace

std::uint32_t NextMaterialGraphNodeId(const MaterialGraphAsset& graph) noexcept {
    std::uint32_t largest = 0U;
    for (const MaterialGraphNode& node : graph.nodes) {
        largest = std::max(largest, node.id);
    }
    return largest + 1U;
}

MaterialGraphNode* FindMaterialGraphNode(MaterialGraphAsset& graph, const std::uint32_t id) noexcept {
    const auto found = std::ranges::find(graph.nodes, id, &MaterialGraphNode::id);
    return found == graph.nodes.end() ? nullptr : &*found;
}

const MaterialGraphNode* FindMaterialGraphNode(const MaterialGraphAsset& graph, const std::uint32_t id) noexcept {
    const auto found = std::ranges::find(graph.nodes, id, &MaterialGraphNode::id);
    return found == graph.nodes.end() ? nullptr : &*found;
}

std::uint32_t AddMaterialGraphNode(MaterialGraphAsset& graph, const MaterialGraphNodeKind kind, const float x, const float y) {
    if (!IsMaterialGraphNodeKindValid(static_cast<std::uint32_t>(kind)) || graph.nodes.size() >= kMaximumMaterialGraphNodes) {
        return 0U;
    }
    if (kind == MaterialGraphNodeKind::PbrOutput &&
        std::ranges::any_of(graph.nodes, [](const MaterialGraphNode& n) { return n.kind == MaterialGraphNodeKind::PbrOutput; })) {
        return 0U;
    }
    MaterialGraphNode node;
    node.id = NextMaterialGraphNodeId(graph);
    node.kind = kind;
    node.posX = std::isfinite(x) ? x : 0.0F;
    node.posY = std::isfinite(y) ? y : 0.0F;
    switch (kind) {
        case MaterialGraphNodeKind::ConstantFloat: node.value = {0.5F, 0.0F, 0.0F, 0.0F}; break;
        case MaterialGraphNodeKind::ConstantVec3: node.value = {0.0F, 0.0F, 0.0F, 1.0F}; break;
        case MaterialGraphNodeKind::Color: node.value = {0.8F, 0.8F, 0.8F, 1.0F}; break;
        default: break;
    }
    graph.nodes.push_back(std::move(node));
    return graph.nodes.back().id;
}

std::size_t RemoveMaterialGraphNodes(MaterialGraphAsset& graph, const std::vector<std::uint32_t>& ids) {
    const std::unordered_set<std::uint32_t> doomed(ids.begin(), ids.end());
    const std::size_t before = graph.nodes.size();
    std::erase_if(graph.nodes, [&doomed](const MaterialGraphNode& n) {
        return n.kind != MaterialGraphNodeKind::PbrOutput && doomed.contains(n.id);
    });
    std::unordered_set<std::uint32_t> alive;
    for (const MaterialGraphNode& n : graph.nodes) {
        alive.insert(n.id);
    }
    std::erase_if(graph.links, [&alive](const MaterialGraphLink& l) {
        return !alive.contains(l.fromNodeId) || !alive.contains(l.toNodeId);
    });
    return before - graph.nodes.size();
}

bool CanConnectMaterialGraph(const MaterialGraphAsset& graph, const std::uint32_t fromNode, const std::uint32_t fromOutput,
                             const std::uint32_t toNode, const std::uint32_t toInput, std::string* why) {
    const auto fail = [why](const char* reason) {
        if (why != nullptr) {
            *why = reason;
        }
        return false;
    };
    const MaterialGraphNode* const from = FindMaterialGraphNode(graph, fromNode);
    const MaterialGraphNode* const to = FindMaterialGraphNode(graph, toNode);
    if (from == nullptr || to == nullptr) {
        return fail("That node is not in the graph");
    }
    if (fromNode == toNode) {
        return fail("A node cannot feed itself");
    }
    if (from->kind == MaterialGraphNodeKind::PbrOutput) {
        return fail("The output has nothing to give to another node");
    }
    if (fromOutput >= MaterialGraphNodeInfoOf(from->kind).outputs.size() || toInput >= MaterialGraphNodeInfoOf(to->kind).inputs.size()) {
        return fail("That pin is not there");
    }
    if (Reaches(graph, toNode, fromNode)) {
        return fail("That wire would make a loop");
    }
    if (graph.links.size() >= kMaximumMaterialGraphLinks) {
        return fail("The graph has too many links");
    }
    return true;
}

bool ConnectMaterialGraph(MaterialGraphAsset& graph, const std::uint32_t fromNode, const std::uint32_t fromOutput,
                          const std::uint32_t toNode, const std::uint32_t toInput, std::string* why) {
    if (!CanConnectMaterialGraph(graph, fromNode, fromOutput, toNode, toInput, why)) {
        return false;
    }
    std::erase_if(graph.links, [toNode, toInput](const MaterialGraphLink& l) { return l.toNodeId == toNode && l.toInputIndex == toInput; });
    graph.links.push_back(MaterialGraphLink{fromNode, fromOutput, toNode, toInput});
    return true;
}

bool DisconnectMaterialGraphInput(MaterialGraphAsset& graph, const std::uint32_t toNode, const std::uint32_t toInput) {
    const std::size_t before = graph.links.size();
    std::erase_if(graph.links, [toNode, toInput](const MaterialGraphLink& l) { return l.toNodeId == toNode && l.toInputIndex == toInput; });
    return graph.links.size() != before;
}

bool SetMaterialGraphInputDefault(MaterialGraphAsset& graph, const std::uint32_t nodeId, const std::size_t input, const float value) {
    MaterialGraphNode* const node = FindMaterialGraphNode(graph, nodeId);
    if (node == nullptr || !std::isfinite(value)) {
        return false;
    }
    const MaterialGraphNodeInfo& info = MaterialGraphNodeInfoOf(node->kind);
    if (input >= info.inputs.size()) {
        return false;
    }
    if (node->inputDefaults.size() < info.inputs.size()) {
        const std::size_t old = node->inputDefaults.size();
        node->inputDefaults.resize(info.inputs.size());
        for (std::size_t i = old; i < info.inputs.size(); ++i) {
            node->inputDefaults[i] = info.inputs[i].defaultValue;
        }
    }
    node->inputDefaults[input] = value;
    return true;
}

} // namespace AE::Asset
