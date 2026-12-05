// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "retarget_humanoid.h"
#include "retarget_names.h"

namespace AE::Retarget {
namespace {

using NameCases = std::vector<std::pair<const char*, const char*>>;

void ExpectKeys(const NameCases& cases) {
    for (const auto& [name, key] : cases) {
        EXPECT_EQ(MakeBoneKey(name), key) << name;
    }
}

TEST(RetargetNamesTest, MakeBoneKey_ReadsTheSameBoneTheSameWayAcrossNamingStyles) {
    const std::vector<std::pair<const char*, const char*>> cases{
        {"upperarm_twist_01_l", "L|upperarm twist 1"},
        {"UpperArmTwist1_L", "L|upperarm twist 1"},
        {"mixamorig:LeftForeArm", "L|forearm"},
        {"lowerarm_r", "R|forearm"},
        {"calf_kneeBack_r", "R|shin knee back"},
        {"pelvis", "C|hips"},
        {"Hips", "C|hips"},
        {"spine_05", "C|spine 5"},
        {"IKFoot_L", "L|ik foot"},
        {"ik_foot_l", "L|ik foot"},
        {"Armature|Hand_L", "L|hand"},
        {"DEF-upper_arm.L", "L|upperarm"},
        {"center_of_mass", "C|com"},
        {"weapon_r", "R|prop"},
        {"attach", "C|mount"},
    };
    for (const auto& [name, key] : cases) {
        EXPECT_EQ(MakeBoneKey(name), key) << name;
    }
}

TEST(RetargetNamesTest, MakeBoneKey_ReadsCallOfDutyXmodelJointNames) {
    ExpectKeys({{"TAG_ORIGIN", "C|root"}, {"J_MainRoot", "C|hips"},
                {"J_Hip_LE", "L|thigh"}, {"J_Hip_RI", "R|thigh"},
                {"J_HipTwist_LE", "L|thigh twist"}, {"J_Knee_LE", "L|shin"},
                {"J_Ankle_RI", "R|foot"}, {"J_Ball_LE", "L|toe"},
                {"J_SpineLower", "C|spine"}, {"J_SpineUpper", "C|chest"},
                {"J_Spine4", "C|upper chest"}, {"J_Neck", "C|neck"}, {"J_Head", "C|head"}, {"J_Clavicle_LE", "L|clavicle"},
                {"J_Shoulder_LE", "L|upperarm"}, {"J_ShoulderTwist_RI", "R|upperarm twist"},
                {"J_Elbow_RI", "R|forearm"}, {"J_Wrist_LE", "L|hand"},
                {"J_WristTwist_LE", "L|forearm twist"},
                {"J_Index_LE_1", "L|index 1"}, {"J_Mid_RI_2", "R|middle 2"},
                {"J_Pinky_LE_3", "L|pinky 3"}, {"TAG_WEAPON_LEFT", "L|prop"},
                {"TAG_WEAPON_RIGHT", "R|prop"}});
}

// Every joint of a full Call of Duty character that stands for a humanoid bone (read from its skeleton: the joint and
// the humanoid slot it fills) is recognised as exactly that bone, on the right side.
TEST(RetargetNamesTest, MakeBoneKey_EveryCodHumanoidJointIsItsHumanoidSlot) {
    static const char* const kRows[] = {
        "tag_origin,Root",
        "j_mainroot,Hips",
        "j_hip_le,LeftUpperLeg",
        "j_hip_ri,RightUpperLeg",
        "j_spinelower,Spine",
        "j_knee_le,LeftLowerLeg",
        "j_knee_ri,RightLowerLeg",
        "j_ankle_le,LeftFoot",
        "j_ankle_ri,RightFoot",
        "j_spineupper,Chest",
        "j_ball_le,LeftToes",
        "j_ball_ri,RightToes",
        "j_spine4,UpperChest",
        "j_clavicle_le,LeftShoulder",
        "j_clavicle_ri,RightShoulder",
        "j_neck,Neck",
        "j_shoulder_le,LeftUpperArm",
        "j_shoulder_ri,RightUpperArm",
        "j_elbow_le,LeftLowerArm",
        "j_elbow_ri,RightLowerArm",
        "j_head,Head",
        "j_wrist_le,LeftHand",
        "j_wrist_ri,RightHand",
        "j_eyeball_le,LeftEye",
        "j_eyeball_ri,RightEye",
        "j_jaw,Jaw",
        "j_thumb_le_1,LeftThumbProximal",
        "j_thumb_ri_1,RightThumbProximal",
        "j_index_le_1,LeftIndexProximal",
        "j_index_ri_1,RightIndexProximal",
        "j_mid_le_1,LeftMiddleProximal",
        "j_mid_ri_1,RightMiddleProximal",
        "j_pinky_le_1,LeftLittleProximal",
        "j_pinky_ri_1,RightLittleProximal",
        "j_ring_le_1,LeftRingProximal",
        "j_ring_ri_1,RightRingProximal",
        "j_thumb_le_2,LeftThumbIntermediate",
        "j_thumb_ri_2,RightThumbIntermediate",
        "j_index_le_2,LeftIndexIntermediate",
        "j_index_ri_2,RightIndexIntermediate",
        "j_mid_le_2,LeftMiddleIntermediate",
        "j_mid_ri_2,RightMiddleIntermediate",
        "j_pinky_le_2,LeftLittleIntermediate",
        "j_pinky_ri_2,RightLittleIntermediate",
        "j_ring_le_2,LeftRingIntermediate",
        "j_ring_ri_2,RightRingIntermediate",
        "j_thumb_le_3,LeftThumbDistal",
        "j_thumb_ri_3,RightThumbDistal",
        "j_index_le_3,LeftIndexDistal",
        "j_index_ri_3,RightIndexDistal",
        "j_mid_le_3,LeftMiddleDistal",
        "j_mid_ri_3,RightMiddleDistal",
        "j_pinky_le_3,LeftLittleDistal",
        "j_pinky_ri_3,RightLittleDistal",
        "j_ring_le_3,LeftRingDistal",
        "j_ring_ri_3,RightRingDistal",
    };
    int rows = 0;
    for (const char* const entry : kRows) {
        const std::string line = entry;
        const auto comma = line.find(',');
        ASSERT_NE(comma, std::string::npos) << line;
        const std::string joint = line.substr(0U, comma);
        const std::string slot = line.substr(comma + 1U);
        EXPECT_EQ(MakeBoneKey(joint), MakeBoneKey(slot)) << joint << " should be " << slot;
        if (joint.ends_with("_le")) {
            EXPECT_EQ(MakeBoneKey(joint).front(), 'L') << joint;
        } else if (joint.ends_with("_ri")) {
            EXPECT_EQ(MakeBoneKey(joint).front(), 'R') << joint;
        }
        ++rows;
    }
    EXPECT_EQ(rows, 56);
    // The four joints that used to be folded into each other are four different bones.
    EXPECT_NE(MakeBoneKey("j_mainroot"), MakeBoneKey("tag_origin"));
    EXPECT_NE(MakeBoneKey("j_spinelower"), MakeBoneKey("j_spineupper"));
    EXPECT_NE(MakeBoneKey("j_spineupper"), MakeBoneKey("j_spine4"));
}

TEST(RetargetNamesTest, MakeBoneKey_ReadsAnAutoRiggerSkeleton) {
    const std::vector<std::pair<const char*, const char*>> cases{
        {"mixamorig:LeftShoulder", "L|clavicle"},  {"mixamorig:LeftArm", "L|upperarm"},
        {"mixamorig:LeftHand", "L|hand"},          {"mixamorig:LeftHandIndex1", "L|index 1"},
        {"mixamorig:LeftHandThumb3", "L|thumb 3"}, {"mixamorig:LeftUpLeg", "L|thigh"},
        {"mixamorig:RightLeg", "R|shin"},          {"mixamorig:LeftToeBase", "L|toe"},
        {"mixamorig:Spine2", "C|spine 2"},         {"mixamorig:HeadTop_End", "C|head top end"},
    };
    for (const auto& [name, key] : cases) {
        EXPECT_EQ(MakeBoneKey(name), key) << name;
    }
}

TEST(RetargetNamesTest, MakeBoneKey_ReadsUnityHumanoidBones) {
    ExpectKeys({{"Hips", "C|hips"},
                   {"Spine", "C|spine"},
                   {"UpperChest", "C|upper chest"},
                   {"LeftShoulder", "L|clavicle"},
                   {"LeftUpperArm", "L|upperarm"},
                   {"LeftLowerArm", "L|forearm"},
                   {"RightUpperLeg", "R|thigh"},
                   {"RightLowerLeg", "R|shin"},
                   {"RightToes", "R|toe"},
                   {"Left Thumb Proximal", "L|thumb 1"},
                   {"LeftThumbIntermediate", "L|thumb 2"},
                   {"LeftIndexDistal", "L|index 3"}});
}

TEST(RetargetNamesTest, MakeBoneKey_ReadsRokokoBones) {
    ExpectKeys({{"LeftInHandIndex", "L|index metacarpal"},
                   {"RightInHandPinky", "R|pinky metacarpal"},
                   {"LeftIndexProximal", "L|index 1"},
                   {"RightMiddleDistal", "R|middle 3"},
                   {"LeftHand", "L|hand"},
                   {"RightLowerLeg", "R|shin"}});
}

TEST(RetargetNamesTest, MakeBoneKey_ReadsRigifyDeformBones) {
    ExpectKeys({{"DEF-spine", "C|hips"},
                   {"DEF-spine.001", "C|spine 1"},
                   {"DEF-spine.003", "C|spine 3"},
                   {"DEF-spine.004", "C|neck 1"},
                   {"DEF-spine.005", "C|neck 2"},
                   {"DEF-spine.006", "C|head"},
                   {"DEF-shoulder.L", "L|clavicle"},
                   {"DEF-upper_arm.L", "L|upperarm"},
                   {"DEF-upper_arm.L.001", "L|upperarm twist 1"},
                   {"DEF-forearm.R.002", "R|forearm twist 2"},
                   {"DEF-hand.L", "L|hand"},
                   {"DEF-thigh.R", "R|thigh"},
                   {"DEF-shin.L", "L|shin"},
                   {"DEF-shin.L.001", "L|shin twist 1"},
                   {"DEF-foot.L", "L|foot"},
                   {"DEF-toe.R", "R|toe"},
                   {"DEF-f_index.01.L", "L|index 1"},
                   {"DEF-f_pinky.03.R", "R|pinky 3"},
                   {"DEF-thumb.02.L", "L|thumb 2"},
                   {"DEF-palm.01.L", "L|index metacarpal"},
                   {"DEF-palm.04.R", "R|pinky metacarpal"}});
}

TEST(RetargetNamesTest, MakeBoneKey_ReadsMocapAndBipedRigs) {
    ExpectKeys({{"Bip01 Pelvis", "C|hips"},
                   {"Bip01 Spine1", "C|spine 1"},
                   {"Bip01 L Thigh", "L|thigh"},
                   {"Bip01 L Calf", "L|shin"},
                   {"Bip01 R UpperArm", "R|upperarm"},
                   {"Bip01 R Forearm", "R|forearm"},
                   {"Bip01 L Toe0", "L|toe"},
                   {"Character1_LeftUpLeg", "L|thigh"},
                   {"Character1_RightForeArm", "R|forearm"},
                   {"Pelvis", "C|hips"},
                   {"L5", "C|spine"},
                   {"T8", "C|spine"},
                   {"RightUpperArm", "R|upperarm"},
                   {"RightToe", "R|toe"},
                   {"lThigh", "L|thigh"},
                   {"lThighBend", "L|thigh"},
                   {"rShldrBend", "R|upperarm"},
                   {"lCollar", "L|clavicle"}});
}

TEST(RetargetNamesTest, MakeHumanoidBoneName_SpellsKeysInPascalCaseWithASideSuffix) {
    EXPECT_EQ(MakeHumanoidBoneName("L|upperarm twist 1"), "UpperArmTwist1_L");
    EXPECT_EQ(MakeHumanoidBoneName("R|ik hand"), "IKHand_R");
    EXPECT_EQ(MakeHumanoidBoneName("C|com"), "CenterOfMass");
    EXPECT_EQ(MakeHumanoidBoneName("C|hips"), "Hips");
    EXPECT_EQ(MakeHumanoidBoneName("L|forearm out"), "ForeArmOuter_L");
}

// Every name the shipped reference uses reads back as its own key, so the reference's names are
// recognised by the matcher exactly like any other rig's.
TEST(RetargetNamesTest, EveryReferenceNameKeysBackToItself) {
    const HumanoidReference& reference = GetHumanoidReference();
    ASSERT_FALSE(reference.skeleton.bones.empty());
    for (std::size_t index = 0U; index < reference.skeleton.bones.size(); ++index) {
        const std::string& name = reference.skeleton.bones[index].name;
        EXPECT_EQ(MakeBoneKey(name), reference.info[index].key) << name;
        EXPECT_EQ(MakeHumanoidBoneName(reference.info[index].key), name) << name;
    }
}

} // namespace
} // namespace AE::Retarget
