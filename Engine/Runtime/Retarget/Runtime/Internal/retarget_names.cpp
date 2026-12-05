// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "retarget_names.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace AE::Retarget {
namespace {

[[nodiscard]] bool IsUpper(const char c) noexcept { return std::isupper(static_cast<unsigned char>(c)) != 0; }
[[nodiscard]] bool IsLower(const char c) noexcept { return std::islower(static_cast<unsigned char>(c)) != 0; }
[[nodiscard]] bool IsDigit(const char c) noexcept { return std::isdigit(static_cast<unsigned char>(c)) != 0; }
[[nodiscard]] bool IsAlnum(const char c) noexcept { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

/// Splits on punctuation, lower-to-upper case changes ("upperArm"), the end of a capital run
/// before a lowercase letter ("IKFoot" -> "IK", "Foot") and letter/digit changes ("Spine01").
[[nodiscard]] std::vector<std::string> SplitWords(const std::string_view name) {
    std::vector<std::string> words;
    std::string current;
    const auto flush = [&]() {
        if (!current.empty()) {
            words.push_back(current);
            current.clear();
        }
    };
    for (std::size_t i = 0U; i < name.size(); ++i) {
        const char c = name[i];
        if (!IsAlnum(c)) {
            flush();
            continue;
        }
        if (!current.empty()) {
            const char previous = current.back();
            const bool caseStep = IsLower(previous) && IsUpper(c);
            const bool capitalRunEnds =
                IsUpper(previous) && IsUpper(c) && i + 1U < name.size() && IsLower(name[i + 1U]);
            const bool digitStep = IsDigit(previous) != IsDigit(c);
            if (caseStep || capitalRunEnds || digitStep) {
                flush();
            }
        }
        current.push_back(c);
    }
    flush();
    for (std::string& word : words) {
        std::ranges::transform(word, word.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (IsDigit(word.front())) {
            // "01" and "1" are the same bone number.
            const auto first = word.find_first_not_of('0');
            word = first == std::string::npos ? std::string{"0"} : word.substr(first);
        }
    }
    return words;
}

/// Words that name one thing several ways, folded to one.
[[nodiscard]] std::string CanonicalWord(const std::string& word) {
    static constexpr std::pair<const char*, const char*> kSynonyms[]{
        {"le", "l"}, {"ri", "r"}, {"mid", "middle"},
        {"pelvis", "hips"},     {"hip", "hips"},          {"lowerarm", "forearm"}, {"arm", "upperarm"},
        {"calf", "shin"},       {"leg", "shin"},          {"lowerleg", "shin"},    {"upleg", "thigh"},
        {"upperleg", "thigh"},  {"ball", "toe"},          {"toebase", "toe"},      {"toes", "toe"},
        {"collar", "clavicle"}, {"shoulder", "clavicle"}, {"little", "pinky"},     {"weapon", "prop"},
        {"gun", "prop"},        {"attach", "mount"},      {"cor", "corrective"},   {"fwd", "front"},
        {"forward", "front"},   {"bck", "back"},          {"lwr", "lower"},        {"inner", "in"},
        {"outer", "out"},       {"scapula", "scap"},      {"centerofmass", "com"}, {"left", "l"},
        {"right", "r"},         {"centre", "center"},     {"thumbs", "thumb"},
        // Unity and Rokoko name a finger's bones by their anatomy.
        {"proximal", "1"},      {"intermediate", "2"},    {"distal", "3"},
        // Xsens, Perception Neuron, DAZ and other mocap and character rigs.
        {"ab", "spine"},        {"shldr", "upperarm"},
        {"uarm", "upperarm"},   {"farm", "forearm"},
    };
    for (const auto& [from, to] : kSynonyms) {
        if (word == from) {
            return to;
        }
    }
    return word;
}

/// The humanoid bone each Call of Duty XMODEL joint is (read from a full character's skeleton: the joint, and the
/// humanoid slot it fills). Sides are in the joint's own name (_le, _ri), so a slot is named with its side as well.
/// A joint not listed (twists, helpers, the face rig, IK and tags) is recognised by the general rules below.
[[nodiscard]] const char* CodHumanoidSlot(const std::string& loweredName) {
    static constexpr std::array<std::pair<const char*, const char*>, 56> kCodBones{{
        {"tag_origin", "Root"},
        {"j_mainroot", "Hips"},
        {"j_hip_le", "LeftUpperLeg"},
        {"j_hip_ri", "RightUpperLeg"},
        {"j_spinelower", "Spine"},
        {"j_knee_le", "LeftLowerLeg"},
        {"j_knee_ri", "RightLowerLeg"},
        {"j_ankle_le", "LeftFoot"},
        {"j_ankle_ri", "RightFoot"},
        {"j_spineupper", "Chest"},
        {"j_ball_le", "LeftToes"},
        {"j_ball_ri", "RightToes"},
        {"j_spine4", "UpperChest"},
        {"j_clavicle_le", "LeftShoulder"},
        {"j_clavicle_ri", "RightShoulder"},
        {"j_neck", "Neck"},
        {"j_shoulder_le", "LeftUpperArm"},
        {"j_shoulder_ri", "RightUpperArm"},
        {"j_elbow_le", "LeftLowerArm"},
        {"j_elbow_ri", "RightLowerArm"},
        {"j_head", "Head"},
        {"j_wrist_le", "LeftHand"},
        {"j_wrist_ri", "RightHand"},
        {"j_eyeball_le", "LeftEye"},
        {"j_eyeball_ri", "RightEye"},
        {"j_jaw", "Jaw"},
        {"j_thumb_le_1", "LeftThumbProximal"},
        {"j_thumb_ri_1", "RightThumbProximal"},
        {"j_index_le_1", "LeftIndexProximal"},
        {"j_index_ri_1", "RightIndexProximal"},
        {"j_mid_le_1", "LeftMiddleProximal"},
        {"j_mid_ri_1", "RightMiddleProximal"},
        {"j_pinky_le_1", "LeftLittleProximal"},
        {"j_pinky_ri_1", "RightLittleProximal"},
        {"j_ring_le_1", "LeftRingProximal"},
        {"j_ring_ri_1", "RightRingProximal"},
        {"j_thumb_le_2", "LeftThumbIntermediate"},
        {"j_thumb_ri_2", "RightThumbIntermediate"},
        {"j_index_le_2", "LeftIndexIntermediate"},
        {"j_index_ri_2", "RightIndexIntermediate"},
        {"j_mid_le_2", "LeftMiddleIntermediate"},
        {"j_mid_ri_2", "RightMiddleIntermediate"},
        {"j_pinky_le_2", "LeftLittleIntermediate"},
        {"j_pinky_ri_2", "RightLittleIntermediate"},
        {"j_ring_le_2", "LeftRingIntermediate"},
        {"j_ring_ri_2", "RightRingIntermediate"},
        {"j_thumb_le_3", "LeftThumbDistal"},
        {"j_thumb_ri_3", "RightThumbDistal"},
        {"j_index_le_3", "LeftIndexDistal"},
        {"j_index_ri_3", "RightIndexDistal"},
        {"j_mid_le_3", "LeftMiddleDistal"},
        {"j_mid_ri_3", "RightMiddleDistal"},
        {"j_pinky_le_3", "LeftLittleDistal"},
        {"j_pinky_ri_3", "RightLittleDistal"},
        {"j_ring_le_3", "LeftRingDistal"},
        {"j_ring_ri_3", "RightRingDistal"},
    }};
    for (const auto& [joint, slot] : kCodBones) {
        if (loweredName == joint) {
            return slot;
        }
    }
    return nullptr;
}

/// Names a rig adds around the bone's own name: namespaces, "def_" and "jnt_" prefixes.
[[nodiscard]] bool IsFiller(const std::string& word) {
    static const std::array<const char*, 8> kFiller{"mixamorig", "def", "jnt", "joint", "bip", "bone", "bend", "j"};
    return std::ranges::find(kFiller, word) != kFiller.end();
}

[[nodiscard]] bool IsFinger(const std::string& word) {
    return word == "thumb" || word == "index" || word == "middle" || word == "ring" || word == "pinky";
}

[[nodiscard]] bool IsAllDigits(const std::string& word) {
    return !word.empty() && std::ranges::all_of(word, [](const char c) { return IsDigit(c); });
}

[[nodiscard]] std::string Lower(const std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// Blender's Rigify names its deform bones "DEF-..." and numbers them ".001": the numbers mean
/// different things than in other rigs, so they are read by their own rules.
void ApplyRigifyRules(std::vector<std::string>& parts) {
    if (parts.empty()) {
        return;
    }
    if (parts.size() == 1U && parts[0] == "spine") {
        parts = {"hips"}; // DEF-spine sits at the hips; the numbered ones climb from there
        return;
    }
    if (parts.size() == 2U && parts[0] == "spine" && IsAllDigits(parts[1])) {
        const int number = std::stoi(parts[1]);
        if (number >= 4 && number <= 5) {
            parts = {"neck", std::to_string(number - 3)};
        } else if (number == 6) {
            parts = {"head"};
        }
        return;
    }
    if (parts.size() == 2U && IsAllDigits(parts[1]) &&
        (parts[0] == "upperarm" || parts[0] == "forearm" || parts[0] == "thigh" || parts[0] == "shin")) {
        parts.insert(parts.begin() + 1, "twist"); // DEF-upper_arm.L.001 is the first twist bone
        return;
    }
    if (parts.size() == 2U && parts[0] == "palm" && IsAllDigits(parts[1])) {
        static const std::array<const char*, 4> kFingers{"index", "middle", "ring", "pinky"};
        if (const int number = std::stoi(parts[1]); number >= 1 && number <= 4) {
            parts = {kFingers[static_cast<std::size_t>(number - 1)], "metacarpal"};
        }
    }
}

} // namespace

std::string MakeBoneKey(const std::string_view rawName) {
    // A namespace ("rig:Hand", "Armature|Hand") belongs to the file, not the bone.
    std::string_view name = rawName;
    if (const auto cut = name.find_last_of(":|"); cut != std::string_view::npos) {
        name = name.substr(cut + 1U);
    }
    const std::string lowered = Lower(name);
    // Call of Duty XMODEL rigs: the joints that stand for a humanoid bone are that bone, whatever the game calls them
    // (j_mainroot is the hips, j_spineupper the chest, j_spine4 the upper chest ...).
    if (const char* const slot = CodHumanoidSlot(lowered); slot != nullptr) {
        return MakeBoneKey(slot);
    }
    if (lowered == "tag_weapon_left") return "L|prop";
    if (lowered == "tag_weapon_right") return "R|prop";
    const bool codJoint = lowered.starts_with("j_");
    // Xsens names its spine after the vertebra it sits at; "L5" is not a left "5".
    if (lowered == "l5" || lowered == "l3" || lowered == "t12" || lowered == "t8") {
        return "C|spine";
    }
    const bool rigify = lowered.starts_with("def-") || lowered.starts_with("def_");
    std::vector<std::string> words;
    const std::vector<std::string> split = SplitWords(name);
    for (std::size_t i = 0U; i < split.size(); ++i) {
        const std::string& word = split[i];
        // "Bip01", "Character1_", and "mixamorig1" are a rig's prefix, number included.
        if ((word == "bip" || word == "character" || word == "mixamorig") && i + 1U < split.size() &&
            IsAllDigits(split[i + 1U])) {
            ++i;
            continue;
        }
        // A toe's "0" ("Toe0"), and Rigify's "f_" in front of a finger, say nothing.
        if (word == "0" && i > 0U && split[i - 1U] == "toe") {
            continue;
        }
        if (word == "f" && i + 1U < split.size() && IsFinger(CanonicalWord(split[i + 1U]))) {
            continue;
        }
        if (!IsFiller(word)) {
            words.push_back(word);
        }
    }
    // Two-word names for one part, merged before synonyms run ("up leg" is the thigh, "leg" alone
    // is the shin; "fore arm" is the forearm, "arm" alone the upper arm).
    std::vector<std::string> merged;
    for (std::size_t i = 0U; i < words.size(); ++i) {
        const std::string& word = words[i];
        const std::string next = i + 1U < words.size() ? words[i + 1U] : std::string{};
        const std::string after = i + 2U < words.size() ? words[i + 2U] : std::string{};
        if ((word == "upper" || word == "up") && next == "arm") {
            merged.emplace_back("upperarm");
            ++i;
        } else if ((word == "fore" || word == "lower") && next == "arm") {
            merged.emplace_back("forearm");
            ++i;
        } else if ((word == "upper" || word == "up") && next == "leg") {
            merged.emplace_back("thigh");
            ++i;
        } else if (word == "lower" && next == "leg") {
            merged.emplace_back("shin");
            ++i;
        } else if (word == "toe" && next == "base") {
            merged.emplace_back("toe");
            ++i;
        } else if (word == "center" && next == "of" && after == "mass") {
            merged.emplace_back("com");
            i += 2U;
        } else if (word == "in" && next == "hand" && IsFinger(CanonicalWord(after))) {
            // Rokoko's "LeftInHandIndex" is the bone inside the hand: the metacarpal.
            merged.push_back(after);
            merged.emplace_back("metacarpal");
            i += 2U;
        } else if (word == "hand" && IsFinger(CanonicalWord(next))) {
            // "HandIndex1": the finger, not the hand.
        } else {
            merged.push_back(word);
        }
    }
    if (codJoint) {
        if (!merged.empty()) {
            std::string& word = merged.front();
            if (word == "hip") word = "thigh";
            else if (word == "wrist" && merged.size() > 1U && merged[1] == "twist") word = "forearm";
            else if (word == "knee") word = "shin";
            else if (word == "ankle") word = "foot";
            else if (word == "shoulder") word = "upperarm";
            else if (word == "elbow") word = "forearm";
            else if (word == "wrist") word = "hand";
        }
    }
    char side = 'C';
    std::vector<std::string> parts;
    for (const std::string& word : merged) {
        const std::string canonical = CanonicalWord(word);
        if (canonical == "l" || canonical == "r") {
            side = canonical == "l" ? 'L' : 'R';
            continue;
        }
        parts.push_back(canonical);
    }
    if (rigify) {
        ApplyRigifyRules(parts);
    }
    std::string key;
    for (const std::string& part : parts) {
        key += key.empty() ? part : " " + part;
    }
    return std::string{side} + "|" + key;
}

std::string MakeHumanoidBoneName(const std::string_view key) {
    static const std::array<std::pair<const char*, const char*>, 13> kWords{{
        {"upperarm", "UpperArm"},
        {"forearm", "ForeArm"},
        {"ik", "IK"},
        {"com", "CenterOfMass"},
        {"in", "Inner"},
        {"out", "Outer"},
        {"scap", "Scapula"},
        {"pec", "Pec"},
        {"tricep", "Tricep"},
        {"bicep", "Bicep"},
        {"prop", "Prop"},
        {"mount", "Mount"},
        {"hips", "Hips"},
    }};
    const auto bar = key.find('|');
    const char side = bar == std::string_view::npos || bar == 0U ? 'C' : key.front();
    const std::string_view words = bar == std::string_view::npos ? key : key.substr(bar + 1U);
    std::string name;
    std::size_t start = 0U;
    while (start <= words.size()) {
        const std::size_t end = std::min(words.find(' ', start), words.size());
        const std::string word{words.substr(start, end - start)};
        if (!word.empty()) {
            const auto special = std::ranges::find_if(kWords, [&word](const auto& entry) { return word == entry.first; });
            if (special != kWords.end()) {
                name += special->second;
            } else {
                std::string pascal = word;
                pascal.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(pascal.front())));
                name += pascal;
            }
        }
        start = end + 1U;
    }
    if (side == 'L' || side == 'R') {
        name += side == 'L' ? "_L" : "_R";
    }
    return name;
}

} // namespace AE::Retarget
