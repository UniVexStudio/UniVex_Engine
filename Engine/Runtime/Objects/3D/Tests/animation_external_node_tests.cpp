// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "animation_clip_asset.h"
#include "animation_external_node.h"
#include "animation_graph.h"
#include "animation_graph_component.h"
#include "skeleton_3d.h"

namespace AE::Scene {
namespace {

using Kind = AnimationGraphNodeKind;

/// A two-bone arm: Shoulder at the origin, Hand 1 above it.
[[nodiscard]] Skeleton3DComponent Arm() {
    Skeleton3DComponent skeleton;
    SkeletonBone shoulder;
    shoulder.name = "Shoulder";
    SkeletonBone hand;
    hand.name = "Hand";
    hand.parentIndex = 0;
    hand.localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    skeleton.bones = {shoulder, hand};
    return skeleton;
}

/// A one-second clip holding the hand `height` above the shoulder, with an event at 0.5 s.
[[nodiscard]] Asset::AnimationClipAsset HandAt(const float height) {
    Asset::AnimationClipAsset clip;
    clip.durationSeconds = 1.0;
    for (const char* name : {"Shoulder", "Hand"}) {
        Asset::AnimationAssetSample a;
        a.pose.position = std::string(name) == "Hand" ? Math::Vector3{0.0F, height, 0.0F} : Math::Vector3{};
        Asset::AnimationAssetSample b = a;
        b.timeSeconds = 1.0;
        clip.bones.push_back(Asset::AnimationAssetBoneTrack{name, {a, b}});
    }
    return clip;
}

using Script = std::function<std::optional<AnimationExternalPlayback>(int step, const AnimationExternalContext&)>;

/// A node type whose decisions a test writes as a lambda.
class ScriptedType final : public IAnimationExternalNodeType {
public:
    explicit ScriptedType(Script script, std::string problem = {}) : m_script(std::move(script)), m_problem(std::move(problem)) {}
    [[nodiscard]] std::string_view TypeName() const noexcept override {
        return "test.scripted";
    }
    [[nodiscard]] std::string Validate(const AnimationGraphNode&) const override {
        return m_problem;
    }
    [[nodiscard]] std::unique_ptr<IAnimationExternalNodeInstance> Create(const AnimationGraphNode&) const override {
        return std::make_unique<Instance>(m_script);
    }

private:
    class Instance final : public IAnimationExternalNodeInstance {
    public:
        explicit Instance(Script script) : m_script(std::move(script)) {}
        [[nodiscard]] std::unique_ptr<IAnimationExternalInstance> Clone() const override {
            return std::make_unique<Instance>(*this);
        }
        [[nodiscard]] std::optional<AnimationExternalPlayback> Step(const AnimationExternalContext& context) override {
            return m_script(m_step++, context);
        }
        [[nodiscard]] std::string Explain() const override {
            return "step " + std::to_string(m_step);
        }

    private:
        Script m_script;
        int m_step = 0;
    };
    Script m_script;
    std::string m_problem;
};

[[nodiscard]] AnimationGraphNode Node(const std::uint32_t id, const Kind kind, std::vector<std::uint32_t> inputs) {
    AnimationGraphNode node;
    node.id = id;
    node.kind = kind;
    node.name = "Node" + std::to_string(id);
    node.inputs = std::move(inputs);
    return node;
}

class AnimationExternalNodeTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_EQ(AnimationExternalNodes().Count(), 0U) << "another test left a type registered";
        graph.nodes = {Node(1U, Kind::Output, {2U}), Node(2U, Kind::External, {})};
        graph.nodes[1].externalType = "test.scripted";
    }
    void TearDown() override {
        AnimationExternalNodes().Unregister("test.scripted");
    }
    void Register(Script script, std::string problem = {}) {
        ASSERT_TRUE(AnimationExternalNodes().Register(std::make_shared<ScriptedType>(std::move(script), std::move(problem))));
    }
    bool Step(const float seconds = 0.1F) {
        return StepSkeletalAnimationGraph(graph, clipFor, seconds, skeleton, AnimationDriverComponent{});
    }
    float HandHeight() const {
        return skeleton.pose[1].position.y;
    }

    Skeleton3DComponent skeleton = Arm();
    Asset::AnimationClipAsset low = HandAt(1.0F);
    Asset::AnimationClipAsset high = HandAt(3.0F);
    AnimationGraphComponent graph;
    AnimationClipResolver clipFor = [this](const Asset::AssetGuid guid) -> const Asset::AnimationClipAsset* {
        return guid.value == 7U ? &low : (guid.value == 8U ? &high : nullptr);
    };
};

TEST_F(AnimationExternalNodeTest, ATypeChoosesTheClipAndTheEngineSamplesIt) {
    Register([](const int step, const AnimationExternalContext& context) -> std::optional<AnimationExternalPlayback> {
        if (step == 0) {
            EXPECT_FALSE(context.playing);
            AnimationExternalPlayback playback;
            playback.clip = Asset::AssetGuid{8U};
            playback.timeSeconds = 0.25;
            return playback;
        }
        EXPECT_TRUE(context.playing);
        EXPECT_EQ(context.playingClip.value, 8U);
        return std::nullopt;
    });
    ASSERT_EQ(DescribeAnimationGraphProblem(graph), "");
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F);
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F) << "no answer keeps the animation going";
    // The node played on by the engine: 0.25 + 0.1 + 0.1.
    EXPECT_NEAR(graph.nodeStates[1].externalTimeSeconds, 0.45, 1e-5);
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 2");
}

TEST_F(AnimationExternalNodeTest, ASwitchFadesFromWhatWasPlaying) {
    Register([](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        AnimationExternalPlayback playback;
        if (step == 0) {
            playback.clip = Asset::AssetGuid{7U};
            return playback;
        }
        if (step == 1) {
            playback.clip = Asset::AssetGuid{8U};
            playback.fadeSeconds = 0.4F;
            return playback;
        }
        return std::nullopt;
    });
    ASSERT_TRUE(Step(0.1F));
    EXPECT_FLOAT_EQ(HandHeight(), 1.0F);
    ASSERT_TRUE(Step(0.1F));   // the switch: a quarter of the 0.4 s fade has passed
    EXPECT_NEAR(HandHeight(), 1.0F + 2.0F * 0.25F, 1e-4F);
    ASSERT_TRUE(Step(0.2F));
    EXPECT_NEAR(HandHeight(), 1.0F + 2.0F * 0.75F, 1e-4F);
    ASSERT_TRUE(Step(0.2F));
    EXPECT_NEAR(HandHeight(), 3.0F, 1e-4F);
    EXPECT_EQ(graph.nodeStates[1].externalFromClip.value, 0U) << "the fade is over";
}

TEST_F(AnimationExternalNodeTest, ACutSwitchesAtOnce) {
    Register([](const int step, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        AnimationExternalPlayback playback;
        playback.clip = Asset::AssetGuid{step == 0 ? 7U : 8U};
        playback.fadeSeconds = 0.0F;
        return step <= 1 ? std::optional{playback} : std::nullopt;
    });
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 1.0F);
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(HandHeight(), 3.0F);
}

TEST_F(AnimationExternalNodeTest, ATypeNobodyRegisteredShowsNoPoseAndIsNotAnError) {
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");
    EXPECT_FALSE(Step());
    EXPECT_EQ(ValidateAnimationExternalNode(graph.nodes[1]), "");
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "");
}

TEST_F(AnimationExternalNodeTest, AClipThatIsNotLoadedShowsNoPose) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> {
        AnimationExternalPlayback playback;
        playback.clip = Asset::AssetGuid{99U};
        return playback;
    });
    EXPECT_FALSE(Step());
}

TEST_F(AnimationExternalNodeTest, TheTypeHasItsSayOnTheSettings) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> { return std::nullopt; },
             "needs a database");
    EXPECT_EQ(ValidateAnimationExternalNode(graph.nodes[1]), "needs a database");
    EXPECT_EQ(ValidateAnimationExternalNode(graph.nodes[0]), "") << "only External nodes ask a type";
}

TEST_F(AnimationExternalNodeTest, ParametersAreHandedToTheType) {
    AnimationParameter speed;
    speed.name = "Speed";
    speed.value = 4.5F;
    graph.parameters = {speed};
    float seen = 0.0F;
    Register([&seen](const int, const AnimationExternalContext& context) -> std::optional<AnimationExternalPlayback> {
        seen = context.parameters.at(0).value;
        return std::nullopt;
    });
    (void)Step();
    EXPECT_FLOAT_EQ(seen, 4.5F);
}

TEST_F(AnimationExternalNodeTest, ResettingTheGraphMakesANewInstance) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> { return std::nullopt; });
    (void)Step();
    (void)Step();
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 2");
    ResetAnimationGraph(graph);
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "");
    (void)Step();
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 1");
}

TEST_F(AnimationExternalNodeTest, CopyingAGraphDoesNotShareAnInstance) {
    Register([](const int, const AnimationExternalContext&) -> std::optional<AnimationExternalPlayback> { return std::nullopt; });
    (void)Step();
    AnimationGraphComponent copy = graph;
    (void)Step();
    EXPECT_EQ(ExplainAnimationExternalNode(graph, 2U), "step 2");
    EXPECT_EQ(ExplainAnimationExternalNode(copy, 2U), "step 1");
}

TEST(AnimationExternalNodeValidationTest, ChecksWhatTheGraphCanCheck) {
    AnimationGraphComponent graph;
    graph.nodes = {Node(1U, Kind::Output, {2U}), Node(2U, Kind::External, {})};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "an External node needs a type";
    graph.nodes[1].externalType = "plugin.node";
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");

    graph.nodes[1].externalParameters = {AnimationExternalParameter{"a", AnimationExternalValueKind::Float, 1.0F, {}},
                                         AnimationExternalParameter{"a", AnimationExternalValueKind::Float, 2.0F, {}}};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "a name used twice";
    graph.nodes[1].externalParameters[1].name = "b";
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");
    graph.nodes[1].externalParameters[1].value = std::nanf("");
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "");
    graph.nodes[1].externalParameters[1].value = 0.0F;
    graph.nodes[1].externalParameters[1].text = "text on a float";
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "");
    graph.nodes[1].externalParameters[1] = AnimationExternalParameter{"b", AnimationExternalValueKind::Text, 0.0F, std::string(600U, 'x')};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "text over the limit";
    graph.nodes[1].externalParameters[1].text = "ok";
    EXPECT_EQ(DescribeAnimationGraphProblem(graph), "");

    graph.nodes[1].inputs = {0U};
    EXPECT_NE(DescribeAnimationGraphProblem(graph), "") << "an External node has no inputs";
    graph.nodes[1].inputs.clear();

    AnimationGraphComponent clipGraph;
    clipGraph.nodes[1].externalType = "plugin.node";
    EXPECT_NE(DescribeAnimationGraphProblem(clipGraph), "") << "only External nodes carry a type";
}

TEST(AnimationExternalNodeRegistryTest, RegistersFindsAndRemoves) {
    AnimationExternalNodeRegistry registry;
    EXPECT_FALSE(registry.Register(nullptr));
    const auto type = std::make_shared<ScriptedType>(Script{});
    EXPECT_TRUE(registry.Register(type));
    EXPECT_FALSE(registry.Register(type)) << "the name is taken";
    EXPECT_EQ(registry.Find("test.scripted"), type);
    EXPECT_EQ(registry.Find("other"), nullptr);
    EXPECT_EQ(registry.Count(), 1U);
    EXPECT_TRUE(registry.Unregister("test.scripted"));
    EXPECT_FALSE(registry.Unregister("test.scripted"));
    EXPECT_EQ(registry.Count(), 0U);
}

} // namespace
} // namespace AE::Scene
