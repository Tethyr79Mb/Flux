#include "Flux/Animation/BodyZones.hpp"

#include <array>

namespace Flux::BodyZones {
    namespace {
        constexpr std::array<std::string_view, Count> Names{
            "Tête", "Cou", "Buste", "Ventre", "Bassin", "BrasG", "BrasD", "AvantBrasG", "AvantBrasD",
            "MainG", "MainD", "CuisseG", "CuisseD", "JambeG", "JambeD", "PiedG", "PiedD"};

        // Os de Mixamo (début du nom, sans préfixe) et leur zone ; « LeftHand » couvre aussi les doigts
        // (LeftHandIndex1…), « LeftArm » est cherché après « LeftForeArm » qui le contiendrait sinon.
        struct BoneZone
        {
            std::string_view prefix;
            int zone;
        };
        constexpr std::array<BoneZone, 21> Bones{{
            {"HeadTop", 0}, {"Head", 0}, {"Neck", 1}, {"Spine2", 2}, {"Spine1", 3}, {"Spine", 3}, {"Hips", 4},
            {"LeftShoulder", 5}, {"LeftArm", 5}, {"RightShoulder", 6}, {"RightArm", 6},
            {"LeftForeArm", 7}, {"RightForeArm", 8}, {"LeftHand", 9}, {"RightHand", 10},
            {"LeftUpLeg", 11}, {"RightUpLeg", 12}, {"LeftLeg", 13}, {"RightLeg", 14},
            {"LeftFoot", 15}, {"RightFoot", 16}}};
    }

    std::string_view Name(int zone) {
        return zone >= 0 && zone < Count ? Names[static_cast<std::size_t>(zone)] : std::string_view{};
    }

    int OfBone(std::string_view bone) {
        if (const std::size_t colon = bone.rfind(':'); colon != std::string_view::npos) {
            bone = bone.substr(colon + 1);
        }
        if (bone.starts_with("LeftToe")) {
            return 15;
        }
        if (bone.starts_with("RightToe")) {
            return 16;
        }
        for (const BoneZone& entry : Bones) {
            if (bone.starts_with(entry.prefix)) {
                return entry.zone;
            }
        }
        return -1;
    }

    std::uint32_t Parse(std::string_view text) {
        std::uint32_t bits = 0;
        while (!text.empty()) {
            const std::size_t start = text.find_first_not_of(" ,;\t\n");
            if (start == std::string_view::npos) {
                break;
            }
            text = text.substr(start);
            const std::size_t end = text.find_first_of(" ,;\t\n");
            const std::string_view word = text.substr(0, end);
            for (int z = 0; z < Count; ++z) {
                if (Names[static_cast<std::size_t>(z)] == word) {
                    bits |= 1u << z;
                }
            }
            text = end == std::string_view::npos ? std::string_view{} : text.substr(end);
        }
        return bits;
    }
}
