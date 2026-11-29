// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ae_file_envelope.h"
#include "motion_montage_asset.h"
#include "motion_montage_editing.h"

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace AE::Asset::Tests {
namespace {

[[nodiscard]] MotionMontageAsset MakeAttack() {
    MotionMontageAsset montage;
    AddMontageSegment(montage, AssetGuid{11U}, 1.0);   // 0.0 - 1.0
    AddMontageSegment(montage, AssetGuid{22U}, 0.5);   // 1.0 - 1.5
    montage.segments[1].loops = 2U;                          // 1.0 - 2.0
    return montage;
}

} // namespace

TEST(MotionMontageAssetTest, SegmentsPlayEndToEnd) {
    MotionMontageAsset montage = MakeAttack();
    EXPECT_DOUBLE_EQ(MontageLength(montage), 2.0);
    EXPECT_DOUBLE_EQ(MontageSegmentStart(montage, 1U), 1.0);
    ASSERT_EQ(montage.sections.size(), 1U) << "the first clip brings a Default section";
    EXPECT_EQ(montage.sections.front().name, "Default");

    auto at = MapMontageTime(montage, 0.25);
    ASSERT_TRUE(at.has_value());
    EXPECT_EQ(at->segment, 0U);
    EXPECT_DOUBLE_EQ(at->clipTime, 0.25);
    at = MapMontageTime(montage, 1.75);   // second loop of the 0.5 s clip
    ASSERT_TRUE(at.has_value());
    EXPECT_EQ(at->segment, 1U);
    EXPECT_NEAR(at->clipTime, 0.25, 1e-9);
    at = MapMontageTime(montage, 2.0);
    ASSERT_TRUE(at.has_value());
    EXPECT_NEAR(at->clipTime, 0.5, 1e-9) << "the very end shows the clip's last pose";

    montage.segments[0].rate = 2.0;   // the first clip now takes half the time
    EXPECT_DOUBLE_EQ(MontageLength(montage), 1.5);
    ASSERT_TRUE(MoveMontageSegment(montage, 1U, 0U));
    EXPECT_EQ(montage.segments[0].clip.value, 22U);
    ASSERT_TRUE(RemoveMontageSegment(montage, 0U));
    EXPECT_DOUBLE_EQ(MontageLength(montage), 0.5);
}

TEST(MotionMontageAssetTest, SectionsLinkRenameAndRemove) {
    MotionMontageAsset montage = MakeAttack();
    ASSERT_TRUE(RenameMontageSection(montage, "Default", "Start"));
    const std::string attack1 = AddMontageSection(montage, "Attack1", 0.5);
    const std::string attack2 = AddMontageSection(montage, "Attack2", 1.0);
    EXPECT_EQ(attack1, "Attack1");
    EXPECT_EQ(FindMontageSection(montage, "Start")->next, "Attack1") << "a new section continues the one it cuts";
    EXPECT_EQ(FindMontageSection(montage, "Attack1")->next, "Attack2");
    EXPECT_EQ(AddMontageSection(montage, "Attack1", 1.5), "Attack1 2") << "names stay unique";
    EXPECT_EQ(MontageSectionAt(montage, 0.75)->name, "Attack1");
    EXPECT_DOUBLE_EQ(MontageSectionEnd(montage, "Attack1"), 1.0);

    ASSERT_TRUE(SetMontageSectionNext(montage, "Attack2", "Attack2"));   // loop
    EXPECT_FALSE(SetMontageSectionNext(montage, "Attack2", "Nowhere"));
    ASSERT_TRUE(RenameMontageSection(montage, "Attack2", "Combo"));
    EXPECT_EQ(FindMontageSection(montage, "Attack1")->next, "Combo");
    EXPECT_EQ(FindMontageSection(montage, "Combo")->next, "Combo");
    EXPECT_FALSE(RenameMontageSection(montage, "Combo", "Start")) << "a taken name is refused";

    ASSERT_TRUE(RemoveMontageSection(montage, "Attack1"));
    EXPECT_EQ(FindMontageSection(montage, "Start")->next, "Combo") << "what led to it now leads where it led";
}

TEST(MotionMontageAssetTest, CurvesAreLinearAndClamped) {
    MotionMontageAsset montage = MakeAttack();
    SetMontageCurveKey(montage, "Damage", 0.0, 0.0F);
    SetMontageCurveKey(montage, "Damage", 1.0, 10.0F);
    SetMontageCurveKey(montage, "Damage", 1.0, 20.0F);   // replaces
    EXPECT_FLOAT_EQ(EvaluateMontageCurve(montage, "Damage", 0.5), 10.0F);
    EXPECT_FLOAT_EQ(EvaluateMontageCurve(montage, "Damage", 5.0), 20.0F);
    EXPECT_FLOAT_EQ(EvaluateMontageCurve(montage, "Missing", 0.5), 0.0F);
}

TEST(MotionMontageAssetTest, SaveThenLoadRoundTrips) {
    const std::filesystem::path path = "ae_motion_montage_round_trip.aemontage";
    std::filesystem::remove(path);
    MotionMontageAsset montage = MakeAttack();
    static_cast<void>(AddMontageSection(montage, "Attack", 1.0));
    ASSERT_TRUE(SetMontageSectionNext(montage, "Attack", "Attack"));
    AddMontageNotify(montage, "hit", 1.2, 0U);
    AddMontageNotifyState(montage, "hit_window", 1.1, 1.4, 1U);
    SetMontageCurveKey(montage, "Speed", 0.5, 2.0F);
    montage.previewEntity = AssetGuid{99U};
    montage.blendInSeconds = 0.1;
    montage.autoBlendOut = false;
    montage.rootMotion = MontageRootMotion::InPlace;
    montage.slot = "UpperBody";
    ASSERT_TRUE(SaveMotionMontageAsset(montage, path));

    MotionMontageAsset loaded;
    ASSERT_TRUE(LoadMotionMontageAsset(path, loaded));
    EXPECT_EQ(loaded, montage);
    EXPECT_EQ(loaded.notifyTracks, 2U);

    MotionMontageAsset broken = montage;
    broken.sections.push_back(broken.sections.front());   // a duplicate name
    EXPECT_FALSE(SaveMotionMontageAsset(broken, path));
    std::filesystem::remove(path);
}

} // namespace AE::Asset::Tests

namespace AE::Asset::Tests {

TEST(MotionMontageAssetTest, NotifiesCanBeLaidOutBeforeAnyClip) {
    MotionMontageAsset montage;
    const std::size_t notify = AddMontageNotify(montage, "step", 0.6, 0U);
    EXPECT_DOUBLE_EQ(montage.notifies[notify].time, 0.6) << "not pulled back to 0 when the montage has no clip yet";
    AddMontageNotify(montage, "late", 5.0, 0U);
    EXPECT_DOUBLE_EQ(montage.notifies.back().time, kMontageEmptyTimelineSeconds);
}

TEST(MotionMontageAssetTest, NotifyTracksAreNamedAndRemoved) {
    MotionMontageAsset montage = MakeAttack();
    montage.notifyTracks = 3U;
    AddMontageNotify(montage, "a", 0.1, 0U);
    AddMontageNotify(montage, "b", 0.2, 1U);
    AddMontageNotifyState(montage, "c", 0.3, 0.5, 2U);
    EXPECT_EQ(MontageNotifyTrackName(montage, 1U), "Notify 2");
    SetMontageNotifyTrackName(montage, 2U, "Sounds");
    EXPECT_EQ(MontageNotifyTrackName(montage, 2U), "Sounds");
    ASSERT_TRUE(RemoveMontageNotifyTrack(montage, 1U));
    EXPECT_EQ(montage.notifyTracks, 2U);
    ASSERT_EQ(montage.notifies.size(), 1U) << "what was on the removed track goes with it";
    ASSERT_EQ(montage.notifyStates.size(), 1U);
    EXPECT_EQ(montage.notifyStates.front().track, 1U) << "the tracks below move up";
    EXPECT_EQ(MontageNotifyTrackName(montage, 1U), "Sounds") << "and keep their names";
    EXPECT_TRUE(RemoveMontageNotifyTrack(montage, 1U));
    EXPECT_FALSE(RemoveMontageNotifyTrack(montage, 0U)) << "the last track stays";
}

TEST(MotionMontageAssetTest, NotifyColoursAndTrackNamesRoundTrip) {
    MotionMontageAsset montage = MakeAttack();
    AddMontageNotify(montage, "hit", 0.5, 0U);
    montage.notifies.front().colour = 0xE05A5AU;
    SetMontageNotifyTrackName(montage, 0U, "Combat");
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "ae_montage_colour_test.aemontage";
    ASSERT_TRUE(SaveMotionMontageAsset(montage, path));
    MotionMontageAsset read;
    ASSERT_TRUE(LoadMotionMontageAsset(path, read));
    EXPECT_EQ(read, montage);
    std::filesystem::remove(path);
}

namespace {

/// A montage file written by hand: `notifies` is the JSON array text of its notifies.
[[nodiscard]] bool WriteMontageFile(const std::filesystem::path& path, const std::string& notifies,
                                    const std::string& notifyStates = "[]") {
    const std::string text =
        "{\"format\":\"ae-montage-v1\",\"segments\":[{\"clip\":11,\"clipLength\":1.0}],"
        "\"sections\":[{\"name\":\"Default\",\"time\":0.0,\"next\":\"\"}],\"notifies\":" + notifies +
        ",\"notifyStates\":" + notifyStates + "}";
    const auto* const bytes = reinterpret_cast<const std::byte*>(text.data());
    return WriteAeFile(path, AssetKind::MotionMontage, std::vector<std::byte>(bytes, bytes + text.size()));
}

[[nodiscard]] MontageNotifyAction MakeEffectAction() {
    MontageNotifyAction action;
    action.kind = MontageNotifyKind::Vfx;
    action.asset = "Effects/Slash.aefx";
    action.bone = "hand_r";
    action.offset = Math::Vector3{0.0F, 0.1F, 0.25F};
    action.rotationDegrees = Math::Vector3{0.0F, 90.0F, 0.0F};
    action.follow = false;
    return action;
}

} // namespace

TEST(MotionMontageAssetTest, TypedNotifiesRoundTripAndTheDefaultsStayOutOfTheFile) {
    const std::filesystem::path path = "ae_motion_montage_typed_notifies.aemontage";
    std::filesystem::remove(path);
    MotionMontageAsset montage = MakeAttack();
    const std::size_t slash = AddMontageNotify(montage, "slash", 0.2, 0U);
    montage.notifies[slash].action = MakeEffectAction();
    const std::size_t step = AddMontageNotify(montage, "step", 0.4, 0U);
    montage.notifies[step].action.kind = MontageNotifyKind::Sound;
    montage.notifies[step].action.asset = "Sounds/Step.wav";
    montage.notifies[step].action.bone = "foot_l";
    montage.notifies[step].action.volume = 0.5F;
    const std::size_t land = AddMontageNotify(montage, "land", 0.6, 0U);
    montage.notifies[land].action.kind = MontageNotifyKind::CameraShake;
    montage.notifies[land].action.shakeStrength = 0.5F;
    montage.notifies[land].action.shakeSeconds = 0.8F;
    const std::size_t plain = AddMontageNotify(montage, "plain", 0.8, 0U);
    const std::size_t trail = AddMontageNotifyState(montage, "trail", 0.1, 0.5, 1U);
    montage.notifyStates[trail].action = MakeEffectAction();
    montage.notifyStates[trail].action.follow = true;
    ASSERT_TRUE(SaveMotionMontageAsset(montage, path));

    MotionMontageAsset loaded;
    ASSERT_TRUE(LoadMotionMontageAsset(path, loaded));
    EXPECT_EQ(loaded, montage);
    EXPECT_EQ(loaded.notifies[slash].action.kind, MontageNotifyKind::Vfx);
    EXPECT_EQ(loaded.notifies[slash].action.bone, "hand_r");
    EXPECT_FLOAT_EQ(loaded.notifies[slash].action.offset.z, 0.25F);
    EXPECT_FALSE(loaded.notifies[slash].action.follow);
    EXPECT_EQ(loaded.notifies[land].action.kind, MontageNotifyKind::CameraShake);
    EXPECT_EQ(loaded.notifies[plain].action.kind, MontageNotifyKind::Event);
    EXPECT_EQ(loaded.notifyStates[trail].action.kind, MontageNotifyKind::Vfx);
    EXPECT_TRUE(loaded.notifyStates[trail].action.follow);

    // A plain notify adds nothing to its entry (the file stays what it was before notifies had actions).
    const std::optional<std::pair<AeFileHeader, std::vector<std::byte>>> file = ReadAeFile(path);
    ASSERT_TRUE(file.has_value());
    const std::string text(reinterpret_cast<const char*>(file->second.data()), file->second.size());
    EXPECT_NE(text.find("\"kind\":\"vfx\""), std::string::npos);
    EXPECT_NE(text.find("\"kind\":\"sound\""), std::string::npos);
    EXPECT_NE(text.find("\"kind\":\"shake\""), std::string::npos);
    EXPECT_EQ(text.find("\"kind\":\"event\""), std::string::npos);
    std::filesystem::remove(path);
}

TEST(MotionMontageAssetTest, NotifiesWithoutAKindLoadAsEventsAndAnUnknownKindFailsTheLoad) {
    const std::filesystem::path path = "ae_motion_montage_kinds.aemontage";
    std::filesystem::remove(path);
    ASSERT_TRUE(WriteMontageFile(path, "[{\"name\":\"hit\",\"time\":0.5,\"track\":0}]",
                                 "[{\"name\":\"window\",\"begin\":0.1,\"end\":0.3,\"track\":0}]"));
    MotionMontageAsset loaded;
    ASSERT_TRUE(LoadMotionMontageAsset(path, loaded));
    ASSERT_EQ(loaded.notifies.size(), 1U);
    EXPECT_EQ(loaded.notifies[0].action.kind, MontageNotifyKind::Event);
    EXPECT_EQ(loaded.notifyStates[0].action.kind, MontageNotifyKind::Event);

    // A kind this engine does not know (a file from a newer one) fails to load: it must not quietly lose what the notify does.
    ASSERT_TRUE(WriteMontageFile(path, "[{\"name\":\"hit\",\"time\":0.5,\"kind\":\"teleport\"}]"));
    MotionMontageAsset untouched;
    untouched.slot = "Kept";
    EXPECT_FALSE(LoadMotionMontageAsset(path, untouched));
    EXPECT_EQ(untouched.slot, "Kept") << "a failed load leaves the output alone";
    ASSERT_TRUE(WriteMontageFile(path, "[]", "[{\"name\":\"w\",\"begin\":0.1,\"end\":0.3,\"kind\":\"smell\"}]"));
    EXPECT_FALSE(LoadMotionMontageAsset(path, untouched));
    std::filesystem::remove(path);
}

TEST(MotionMontageAssetTest, ActionsAreCheckedWhenSavedAndWhenLoaded) {
    const std::filesystem::path path = "ae_motion_montage_bad_actions.aemontage";
    std::filesystem::remove(path);
    EXPECT_TRUE(IsMontageNotifyActionValid(MontageNotifyAction{}));
    EXPECT_TRUE(IsMontageNotifyActionValid(MakeEffectAction()));

    MontageNotifyAction action = MakeEffectAction();
    action.asset.clear();
    EXPECT_FALSE(IsMontageNotifyActionValid(action)) << "an effect names its file";
    action = MakeEffectAction();
    action.asset = "Effects/Slash.png";
    EXPECT_FALSE(IsMontageNotifyActionValid(action)) << "and it is a .aefx";
    action = MakeEffectAction();
    action.asset = std::string(kMaximumMontageAssetPathBytes + 1U, 'a') + ".aefx";
    EXPECT_FALSE(IsMontageNotifyActionValid(action));
    action = MakeEffectAction();
    action.offset.x = std::nanf("");
    EXPECT_FALSE(IsMontageNotifyActionValid(action));
    action = MakeEffectAction();
    action.rotationDegrees.y = 1.0e9F;
    EXPECT_FALSE(IsMontageNotifyActionValid(action));
    action = MakeEffectAction();
    action.bone = std::string(kMaximumMontageNameBytes + 1U, 'b');
    EXPECT_FALSE(IsMontageNotifyActionValid(action));

    action = MontageNotifyAction{};
    action.kind = MontageNotifyKind::Sound;
    EXPECT_FALSE(IsMontageNotifyActionValid(action)) << "a sound names its file";
    action.asset = "Sounds/Step.wav";
    EXPECT_TRUE(IsMontageNotifyActionValid(action));
    action.volume = 5.0F;
    EXPECT_FALSE(IsMontageNotifyActionValid(action));
    action.volume = -1.0F;
    EXPECT_FALSE(IsMontageNotifyActionValid(action));

    action = MontageNotifyAction{};
    action.kind = MontageNotifyKind::CameraShake;
    EXPECT_TRUE(IsMontageNotifyActionValid(action));
    action.shakeSeconds = 0.0F;
    EXPECT_FALSE(IsMontageNotifyActionValid(action));
    action.shakeSeconds = 1.0F;
    action.shakeStrength = 11.0F;
    EXPECT_FALSE(IsMontageNotifyActionValid(action));
    action.kind = static_cast<MontageNotifyKind>(9);
    EXPECT_FALSE(IsMontageNotifyActionValid(action));

    // Save refuses a montage holding one; load refuses a file holding one.
    MotionMontageAsset montage = MakeAttack();
    const std::size_t index = AddMontageNotify(montage, "slash", 0.2, 0U);
    montage.notifies[index].action = MakeEffectAction();
    montage.notifies[index].action.asset.clear();
    EXPECT_FALSE(SaveMotionMontageAsset(montage, path));
    ASSERT_TRUE(WriteMontageFile(path, "[{\"name\":\"slash\",\"time\":0.2,\"kind\":\"vfx\",\"asset\":\"x.png\"}]"));
    MotionMontageAsset loaded;
    EXPECT_FALSE(LoadMotionMontageAsset(path, loaded));
    std::filesystem::remove(path);

    MontageNotifyKind parsed = MontageNotifyKind::Event;
    EXPECT_TRUE(TryParseMontageNotifyKind("shake", parsed));
    EXPECT_EQ(parsed, MontageNotifyKind::CameraShake);
    EXPECT_FALSE(TryParseMontageNotifyKind("Shake", parsed)) << "names are exact";
    EXPECT_FALSE(TryParseMontageNotifyKind("", parsed));
}

} // namespace AE::Asset::Tests
