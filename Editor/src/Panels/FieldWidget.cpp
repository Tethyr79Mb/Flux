#include "Panels/FieldWidget.hpp"

#include "Panels/AssetPicker.hpp"
#include "Panels/FontList.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/UI/Context.hpp>

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace FluxEditor {
    using namespace Flux;

    bool DrawFieldWidget(Engine& engine, const std::string& label, const FieldInfo& field, void* value) {
        UI::Context& ui = engine.GetUi();
        const FieldOptions& o = field.options;
        if (!o.unit.empty()) {
            ui.SetNextUnit(o.unit);
        }
        switch (field.type) {
            case FieldType::Bool:
                return ui.Checkbox(label, *static_cast<bool*>(value));
            case FieldType::Int:
                return ui.DragInt(label, *static_cast<std::int32_t*>(value), static_cast<float>(o.speed), o.min, o.max);
            case FieldType::Float:
                return ui.DragFloat(label, *static_cast<float*>(value), static_cast<float>(o.speed), o.min, o.max, o.decimals);
            case FieldType::Double:
                return ui.DragDouble(label, *static_cast<double*>(value), o.speed, o.min, o.max, o.decimals);
            case FieldType::Vector3f:
                return ui.DragFloat3(label, *static_cast<Math::Vector3f*>(value), static_cast<float>(o.speed), o.min, o.max,
                                     o.decimals);
            case FieldType::Vector3d:
                return ui.DragDouble3(label, *static_cast<Math::Vector3d*>(value), o.speed, o.min, o.max, o.decimals);
            case FieldType::Color:
                return o.alpha ? ui.ColorEdit4(label, *static_cast<Math::LinearColor*>(value))
                               : ui.ColorEdit3(label, *static_cast<Math::LinearColor*>(value));
            case FieldType::String: {
                auto& text = *static_cast<std::string*>(value);
                if (field.asset == AssetType::Font) {
                    return FontChoice(engine, label, text);
                }
                if (field.asset == AssetType::None || field.asset == AssetType::Animation) {
                    return ui.InputText(label, text);
                }
                bool browse = false;
                bool changed = ui.InputTextBrowse(label, text, browse);
                if (browse) {
                    // Boîte de dialogue modale : la frame attend le choix.
                    if (std::optional<std::string> chosen = ChooseAsset(engine, field.asset, text); chosen && *chosen != text) {
                        text = std::move(*chosen);
                        changed = true;
                    }
                }
                return changed;
            }
            case FieldType::Enum: {
                std::vector<std::string_view> names;
                int index = -1;
                const std::int64_t current = field.getEnum(value);
                for (const EnumOption& option : field.enumOptions) {
                    if (option.value == current) {
                        index = static_cast<int>(names.size());
                    }
                    names.push_back(option.label);
                }
                if (!ui.Choice(label, index, names)) {
                    return false;
                }
                field.setEnum(value, field.enumOptions[static_cast<std::size_t>(index)].value);
                return true;
            }
            case FieldType::Quaternion: // réglée en angles par l'inspecteur
            case FieldType::EntityRef:
            case FieldType::Byte: break; // état du jeu, jamais dans ComponentInfo::fields
        }
        return false;
    }
}
