// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_pose_search_node.h"

#include "animation_clip_asset.h"
#include "animation_graph.h"
#include "posedrive_database_builder.h"
#include "skeleton_3d.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

using Asset::AnimationAssetBoneTrack;
using Asset::AnimationAssetPose;
using Asset::AnimationAssetRestBone;
using Asset::AnimationClipAsset;
using Scene::AnimationExternalParameter;
using Scene::AnimationExternalValueKind;
using Scene::AnimationGraphNode;
using Scene::AnimationGraphNodeKind;

#define SKIP_WITHOUT_RUST()                                  \
    if (!Native::IsAvailable()) {                            \
        GTEST_SKIP() << "the Rust core is not in this build"; \
    }

constexpr std::uint64_t kSlowGuid = 7U;
constexpr std::uint64_t kFastGuid = 8U;

/// A three second clip whose hips travel `speed` metres per second along the character's forward axis.
std::shared_ptr<AnimationClipAsset> MakeClip(const std::string& id, const float speed) {
    auto clip = std::make_shared<AnimationClipAsset>();
    clip->clipId = id;
    clip->durationSeconds = 3.0;
    clip->conformed = true;
    clip->rest = {AnimationAssetRestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                  AnimationAssetRestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const AnimationAssetPose start{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const AnimationAssetPose end{{0.0F, 1.0F, 3.0F * speed}, {}, {1.0F, 1.0F, 1.0F}};
    clip->bones = {AnimationAssetBoneTrack{"Hips", {{0.0, start}, {3.0, end}}}};
    return clip;
}

PoseSchema MoveSchema() {
    PoseSchema schema;
    schema.id = "node-schema";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"walk", "run"};
    FeatureChannel velocity;
    velocity.id = "velocity";
    velocity.kind = ChannelKind::RootVelocity;
    schema.channels = {velocity};
    return schema;
}

struct Fixture final {
    std::shared_ptr<AnimationClipAsset> slow = MakeClip("slow", 0.5F);
    std::shared_ptr<AnimationClipAsset> fast = MakeClip("fast", 2.0F);
    std::shared_ptr<PoseDatabase> database;
    std::vector<LibraryClip> bindings{{"slow", Asset::AssetGuid{kSlowGuid}}, {"fast", Asset::AssetGuid{kFastGuid}}};

    bool Build() {
        const std::vector<BuildClip> clips{BuildClip{slow.get(), true, 1U, {}}, BuildClip{fast.get(), true, 2U, {}}};
        BuildOptions options;
        options.index = IndexChoice::VpTree;
        database = std::make_shared<PoseDatabase>();
        return BuildPoseDatabase(MoveSchema(), clips, options, *database).IsOk();
    }
};

AnimationExternalParameter Text(std::string name, std::string text) {
    AnimationExternalParameter parameter;
    parameter.name = std::move(name);
    parameter.kind = AnimationExternalValueKind::Text;
    parameter.text = std::move(text);
    return parameter;
}

AnimationExternalParameter Number(std::string name, const float value) {
    AnimationExternalParameter parameter;
    parameter.name = std::move(name);
    parameter.kind = AnimationExternalValueKind::Float;
    parameter.value = value;
    return parameter;
}

AnimationGraphNode SearchNode(std::vector<AnimationExternalParameter> parameters) {
    AnimationGraphNode node;
    node.id = 2U;
    node.kind = AnimationGraphNodeKind::External;
    node.name = "Search";
    node.externalType = std::string{kPoseSearchNodeType};
    node.externalParameters = std::move(parameters);
    return node;
}

std::vector<AnimationExternalParameter> Standard() {
    return {Text("database", "moves"), Text("bind.velocity", "move"), Number("searchInterval", 0.1F),
            Number("minimumSwitch", 0.0F), Number("blend", 0.0F)};
}

Scene::Skeleton3DComponent Body() {
    Scene::Skeleton3DComponent skeleton;
    Scene::SkeletonBone hips;
    hips.name = "Hips";
    hips.localPosition = Math::Vector3{0.0F, 1.0F, 0.0F};
    Scene::SkeletonBone foot;
    foot.name = "LeftFoot";
    foot.parentIndex = 0;
    foot.localPosition = Math::Vector3{0.2F, -0.9F, 0.0F};
    skeleton.bones = {hips, foot};
    return skeleton;
}

// The library ---------------------------------------------------------------------------------------------------

TEST(PoseDriveLibraryTest, AddsFindsAndRemoves) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    ASSERT_TRUE(library.Add("moves", fixture.database, fixture.bindings).IsOk());
    EXPECT_EQ(library.Count(), 1U);
    EXPECT_EQ(library.Add("moves", fixture.database, fixture.bindings).code, LibraryCode::DuplicateId);
    EXPECT_EQ(library.Add("", fixture.database, fixture.bindings).code, LibraryCode::EmptyId);
    const auto entry = library.Find("moves");
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->ClipOf(Asset::AssetGuid{kFastGuid}), 1);
    EXPECT_EQ(entry->ClipOf(Asset::AssetGuid{99U}), -1);
    EXPECT_TRUE(library.Remove("moves"));
    EXPECT_FALSE(library.Remove("moves"));
    EXPECT_EQ(library.Find("moves"), nullptr);
    EXPECT_NE(entry->database, nullptr) << "a node that found the entry keeps it alive";
}

TEST(PoseDriveLibraryTest, RefusesBindingsThatDoNotFitTheDatabase) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    EXPECT_EQ(library.Add("a", fixture.database, std::span<const LibraryClip>(fixture.bindings).first(1U)).code,
              LibraryCode::UnboundClip);
    std::vector<LibraryClip> unknown = fixture.bindings;
    unknown[0].clipId = "nope";
    EXPECT_EQ(library.Add("a", fixture.database, unknown).code, LibraryCode::UnknownClip);
    std::vector<LibraryClip> shared = fixture.bindings;
    shared[1].guid = shared[0].guid;
    EXPECT_EQ(library.Add("a", fixture.database, shared).code, LibraryCode::DuplicateGuid);
    EXPECT_EQ(library.Add("a", nullptr, fixture.bindings).code, LibraryCode::NotLoaded);
    EXPECT_EQ(library.Count(), 0U);
}

TEST(PoseDriveLibraryTest, FindsTheRowNearestATime) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    ASSERT_TRUE(library.Add("moves", fixture.database, fixture.bindings).IsOk());
    const auto entry = library.Find("moves");
    ASSERT_NE(entry, nullptr);
    const std::int64_t row = entry->NearestRow(1U, 1.0);
    ASSERT_GE(row, 0);
    EXPECT_EQ(fixture.database->Sample(static_cast<std::uint32_t>(row)).clip, 1U);
    EXPECT_NEAR(fixture.database->Sample(static_cast<std::uint32_t>(row)).time, 1.0F, 0.02F);
    EXPECT_EQ(entry->NearestRow(1U, -5.0), static_cast<std::int64_t>(entry->clipFirstRow[1]));
    EXPECT_EQ(entry->NearestRow(1U, 99.0), static_cast<std::int64_t>(entry->clipEndRow[1]) - 1);
    EXPECT_EQ(entry->NearestRow(9U, 0.0), -1);
}

TEST(PoseDriveLibraryTest, ReplaceKeepsTheOldEntryAliveForItsUsers) {
    SKIP_WITHOUT_RUST();
    Fixture fixture;
    ASSERT_TRUE(fixture.Build());
    PoseDatabaseLibrary library;
    EXPECT_EQ(library.Replace("moves", fixture.database, fixture.bindings).code, LibraryCode::NotLoaded);
    ASSERT_TRUE(library.Add("moves", fixture.database, fixture.bindings).IsOk());
    const auto before = library.Find("moves");
    Fixture other;
    ASSERT_TRUE(other.Build());
    ASSERT_TRUE(library.Replace("moves", other.database, other.bindings).IsOk());
    EXPECT_NE(library.Find("moves"), before);
    EXPECT_NE(before->database, nullptr);
}

// Settings ------------------------------------------------------------------------------------------------------

class PoseSearchNodeTest : public ::testing::Test {
protected:
    void SetUp() override {
        SKIP_WITHOUT_RUST();
        ASSERT_EQ(Scene::AnimationExternalNodes().Count(), 0U) << "another test left a type registered";
        ASSERT_TRUE(fixture.Build());
        library = std::make_shared<PoseDatabaseLibrary>();
        ASSERT_TRUE(RegisterPoseSearchNode(Scene::AnimationExternalNodes(), library));
        registered = true;
    }
    void TearDown() override {
        if (registered) {
            EXPECT_TRUE(UnregisterPoseSearchNode(Scene::AnimationExternalNodes()));
        }
    }
    void Load() {
        ASSERT_TRUE(library->Add("moves", fixture.database, fixture.bindings).IsOk());
    }
    void MakeGraph(std::vector<AnimationExternalParameter> parameters) {
        graph = Scene::AnimationGraphComponent{};
        Scene::AnimationGraphNode output;
        output.id = 1U;
        output.kind = AnimationGraphNodeKind::Output;
        output.name = "Output";
        output.inputs = {2U};
        graph.nodes = {output, SearchNode(std::move(parameters))};
        Scene::AnimationParameter move;
        move.name = "move";
        move.type = Scene::AnimationParameterType::Vector3;
        graph.parameters = {move};
    }
    void SetMove(const float forward) {
        graph.parameters[0].vector = Math::Vector3{0.0F, 0.0F, forward};
    }
    bool Step(const float seconds = 0.1F) {
        return Scene::StepSkeletalAnimationGraph(graph, clipFor, seconds, skeleton, Scene::AnimationDriverComponent{});
    }
    [[nodiscard]] const PoseSearchInstance& Node() const {
        const PoseSearchInstance* instance = FindPoseSearchInstance(graph, 2U);
        EXPECT_NE(instance, nullptr);
        return *instance;
    }
    [[nodiscard]] std::uint64_t PlayingGuid() const {
        return graph.nodeStates[1].externalClip.value;
    }

    Fixture fixture;
    std::shared_ptr<PoseDatabaseLibrary> library;
    bool registered = false;
    Scene::AnimationGraphComponent graph;
    Scene::Skeleton3DComponent skeleton = Body();
    Scene::AnimationClipResolver clipFor = [this](const Asset::AssetGuid guid) -> const AnimationClipAsset* {
        return guid.value == kSlowGuid ? fixture.slow.get() : (guid.value == kFastGuid ? fixture.fast.get() : nullptr);
    };
};

TEST_F(PoseSearchNodeTest, ValidationNamesWhatIsWrong) {
    Load();
    const auto problem = [&](std::vector<AnimationExternalParameter> parameters) {
        return Scene::ValidateAnimationExternalNode(SearchNode(std::move(parameters)));
    };
    EXPECT_EQ(problem(Standard()), "");
    EXPECT_NE(problem({}).find("database"), std::string::npos);
    auto extra = Standard();
    extra.push_back(Number("searchIntervall", 1.0F));
    EXPECT_NE(problem(extra).find("searchIntervall"), std::string::npos);
    auto range = Standard();
    range.push_back(Number("candidates", 500.0F));
    EXPECT_NE(problem(range).find("candidates"), std::string::npos);
    auto wrongKind = Standard();
    wrongKind.push_back(Text("blend", "soon"));
    EXPECT_NE(problem(wrongKind).find("blend"), std::string::npos);
    auto badTag = Standard();
    badTag.push_back(Text("forbidTags", "sprint"));
    EXPECT_NE(problem(badTag).find("sprint"), std::string::npos);
    auto badChannel = Standard();
    badChannel.push_back(Text("bind.speed", "move"));
    EXPECT_NE(problem(badChannel).find("speed"), std::string::npos);
}

TEST_F(PoseSearchNodeTest, ASettingForADatabaseNotYetLoadedIsNotAnError) {
    EXPECT_EQ(Scene::ValidateAnimationExternalNode(SearchNode(Standard())), "");
}

// Running in a graph --------------------------------------------------------------------------------------------

TEST_F(PoseSearchNodeTest, WithoutADatabaseTheNodeSaysSoAndShowsNoPose) {
    MakeGraph(Standard());
    EXPECT_FALSE(Step()) << "nothing is playing, so the graph has no pose";
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoDatabase);
    EXPECT_EQ(PlayingGuid(), 0U);
    Load();
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::Initial) << "the database arriving later is picked up";
    EXPECT_EQ(PlayingGuid(), kSlowGuid);
}

TEST_F(PoseSearchNodeTest, TheQueryPicksTheClipThatMatchesAndSwitchesWhenItChanges) {
    Load();
    MakeGraph(Standard());
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    EXPECT_EQ(PlayingGuid(), kSlowGuid);
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::Initial);
    EXPECT_TRUE(Node().LastDecision().switched);

    // Same demand: it stays, and says why.
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(PlayingGuid(), kSlowGuid);
    EXPECT_NE(Node().LastDecision().reason, PoseSearchReason::BetterMatch);

    SetMove(2.0F);
    bool switched = false;
    for (int i = 0; i < 5 && !switched; ++i) {
        ASSERT_TRUE(Step());
        switched = PlayingGuid() == kFastGuid;
    }
    EXPECT_TRUE(switched);
    EXPECT_EQ(Node().LastDecision().clipId, "fast");
    EXPECT_NE(Scene::ExplainAnimationExternalNode(graph, 2U).find("better match"), std::string::npos)
        << Scene::ExplainAnimationExternalNode(graph, 2U);
    EXPECT_GE(Node().Searches(), 2U);
}

TEST_F(PoseSearchNodeTest, ATagFilterRestrictsTheChoice) {
    Load();
    auto parameters = Standard();
    parameters.push_back(Text("forbidTags", "run"));
    MakeGraph(parameters);
    SetMove(2.0F);   // asks for the fast clip, which is tagged run
    ASSERT_TRUE(Step());
    EXPECT_EQ(PlayingGuid(), kSlowGuid);

    auto onlyRun = Standard();
    onlyRun.push_back(Text("requireTags", "walk, run"));   // no sample carries both
    MakeGraph(onlyRun);
    EXPECT_FALSE(Step()) << "no candidate, so nothing plays";
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::NoCandidate);
}

TEST_F(PoseSearchNodeTest, AnUnboundChannelKeepsTheContinuingPose) {
    Load();
    MakeGraph({Text("database", "moves"), Number("searchInterval", 0.1F), Number("minimumSwitch", 0.0F)});
    SetMove(2.0F);   // nothing binds it
    ASSERT_TRUE(Step());
    const std::uint64_t first = PlayingGuid();
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(PlayingGuid(), first) << "with no demand there is nothing to pull it away";
}

TEST_F(PoseSearchNodeTest, ASwitchNeedsTheConfiguredImprovement) {
    Load();
    auto parameters = Standard();
    parameters.push_back(Number("minimumImprovement", 1.0F));   // no candidate can be 100% better
    MakeGraph(parameters);
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    SetMove(2.0F);
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(Step());
    }
    EXPECT_EQ(PlayingGuid(), kSlowGuid);
    EXPECT_EQ(Node().LastDecision().reason, PoseSearchReason::KeepCurrent);
}

TEST_F(PoseSearchNodeTest, ARepeatedQueryComesFromTheCache) {
    Load();
    MakeGraph({Text("database", "moves"), Text("bind.velocity", "move"), Number("searchInterval", 0.0F),
               Number("cacheMaxAgeFrames", 60.0F)});
    SetMove(2.0F);
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(Step(0.016F)) << i;
    }
    EXPECT_GE(Node().CacheHits(), 1U);
}

TEST_F(PoseSearchNodeTest, TheNodeIsDeterministic) {
    Load();
    const auto run = [&]() {
        MakeGraph(Standard());
        std::vector<std::uint64_t> played;
        for (int i = 0; i < 30; ++i) {
            SetMove(i < 10 ? 0.5F : 2.0F);
            EXPECT_TRUE(Step());
            played.push_back(PlayingGuid());
        }
        return played;
    };
    skeleton = Body();
    const auto first = run();
    skeleton = Body();
    const auto second = run();
    EXPECT_EQ(first, second);
}

TEST_F(PoseSearchNodeTest, ACopiedGraphDoesNotShareASearch) {
    Load();
    MakeGraph(Standard());
    SetMove(0.5F);
    ASSERT_TRUE(Step());
    Scene::AnimationGraphComponent copy = graph;
    EXPECT_NE(FindPoseSearchInstance(copy, 2U), FindPoseSearchInstance(graph, 2U));
}

TEST(PoseDriveNodeRegistrationTest, RefusesATwiceRegisteredTypeAndANullLibrary) {
    Scene::AnimationExternalNodeRegistry registry;
    EXPECT_FALSE(RegisterPoseSearchNode(registry, nullptr));
    auto library = std::make_shared<PoseDatabaseLibrary>();
    EXPECT_TRUE(RegisterPoseSearchNode(registry, library));
    EXPECT_FALSE(RegisterPoseSearchNode(registry, library));
    EXPECT_TRUE(UnregisterPoseSearchNode(registry));
    EXPECT_FALSE(UnregisterPoseSearchNode(registry));
}

} // namespace
} // namespace AE::PoseDrive
