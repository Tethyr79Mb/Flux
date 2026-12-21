#include "Panels/SettingsWindow.hpp"

#include "Search.hpp"

#include <Flux/Audio/AudioSystem.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Core/Version.hpp>
#include <Flux/Input/InputActions.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/UI/Context.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string_view>
#include <fstream>

namespace FluxEditor {
    using namespace Flux;
    using Json = nlohmann::json;

    namespace {
        constexpr std::array<float, 8> ScaleSteps{0.8f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f};
        constexpr std::array<std::string_view, 8> ScaleNames{"80 %", "90 %", "100 %", "110 %", "125 %", "150 %", "175 %", "200 %"};
        constexpr std::array<std::string_view, 2> DensityNames{"Compacte", "Confortable"};
        constexpr float MinScale = ScaleSteps.front();
        constexpr float MaxScale = ScaleSteps.back();
    }

    void SettingsWindow::Load(Engine& engine) {
        ApplyStyle(engine); // premier lancement ou fichier abîmé : apparence par défaut (densité compacte, titre sombre)
        std::ifstream file(FilePath(), std::ios::binary);
        if (!file.is_open()) {
            return;
        }
        const Json json = Json::parse(file, nullptr, false);
        if (json.is_discarded() || !json.is_object()) {
            return;
        }
        if (const auto theme = json.find("theme"); theme != json.end() && theme->is_string()) {
            const UI::Theme found = UI::ThemeFromName(theme->get<std::string>());
            if (found != UI::Theme::Count) {
                m_theme = found;
            }
        }
        if (const auto scale = json.find("uiScale"); scale != json.end() && scale->is_number()) {
            m_uiScale = std::clamp(scale->get<float>(), MinScale, MaxScale);
        }
        if (const auto compact = json.find("compact"); compact != json.end() && compact->is_boolean()) {
            m_compact = compact->get<bool>();
        }
        ApplyStyle(engine);
        if (const auto volume = json.find("volume"); volume != json.end() && volume->is_number()) {
            m_volume = std::clamp(volume->get<float>(), 0.0f, 1.0f);
            engine.GetAudio().SetMasterVolume(m_volume);
        }
        if (const auto bloom = json.find("bloom"); bloom != json.end() && bloom->is_number()) {
            m_bloom = std::clamp(bloom->get<float>(), 0.0f, 1.0f);
        }
        if (const auto enabled = json.find("bloomEnabled"); enabled != json.end() && enabled->is_boolean()) {
            m_bloomEnabled = enabled->get<bool>();
        }
        if (const auto temporal = json.find("temporalAA"); temporal != json.end() && temporal->is_boolean()) {
            m_temporalAA = temporal->get<bool>();
        }
        if (const auto upscaling = json.find("upscaling"); upscaling != json.end() && upscaling->is_string()) {
            const auto found = std::ranges::find(UpscalingKeys, upscaling->get<std::string>());
            if (found != UpscalingKeys.end()) {
                m_upscaling = static_cast<Upscaling>(found - UpscalingKeys.begin());
            }
        }
        if (const auto sharpness = json.find("sharpness"); sharpness != json.end() && sharpness->is_number()) {
            m_sharpness = std::clamp(sharpness->get<float>(), 0.0f, 1.0f);
        }
        if (const auto fov = json.find("fieldOfView"); fov != json.end() && fov->is_number()) {
            m_fieldOfView = std::clamp(fov->get<float>(), MinFieldOfView, MaxFieldOfView);
        }
        if (const auto hud = json.find("hudScale"); hud != json.end() && hud->is_number()) {
            m_hudScale = std::clamp(hud->get<float>(), MinHudScale, MaxHudScale);
        }
        if (const auto detail = json.find("groundDetail"); detail != json.end() && detail->is_string()) {
            const auto found = std::ranges::find(GroundDetailKeys, detail->get<std::string>());
            if (found != GroundDetailKeys.end()) {
                m_groundDetail = static_cast<GroundDetail>(found - GroundDetailKeys.begin());
            }
        }
        if (const auto quality = json.find("cloudQuality"); quality != json.end() && quality->is_string()) {
            const auto found = std::ranges::find(CloudQualityKeys, quality->get<std::string>());
            if (found != CloudQualityKeys.end()) {
                m_cloudQuality = static_cast<CloudQuality>(found - CloudQualityKeys.begin());
            }
        }
        if (const auto distance = json.find("vegetationDistance"); distance != json.end() && distance->is_string()) {
            const auto found = std::ranges::find(VegetationDistanceKeys, distance->get<std::string>());
            if (found != VegetationDistanceKeys.end()) {
                m_vegetationDistance = static_cast<VegetationDistance>(found - VegetationDistanceKeys.begin());
            }
        }
        if (const auto detail = json.find("modelDetail"); detail != json.end() && detail->is_string()) {
            const auto found = std::ranges::find(ModelDetailKeys, detail->get<std::string>());
            if (found != ModelDetailKeys.end()) {
                m_modelDetail = static_cast<ModelDetail>(found - ModelDetailKeys.begin());
            }
        }
        if (const auto occlusion = json.find("ambientOcclusion"); occlusion != json.end() && occlusion->is_string()) {
            const auto found = std::ranges::find(AmbientOcclusionQualityKeys, occlusion->get<std::string>());
            if (found != AmbientOcclusionQualityKeys.end()) {
                m_ambientOcclusion = static_cast<AmbientOcclusionQuality>(found - AmbientOcclusionQualityKeys.begin());
            }
        }
        if (const auto contact = json.find("contactShadows"); contact != json.end() && contact->is_string()) {
            const auto found = std::ranges::find(ContactShadowQualityKeys, contact->get<std::string>());
            if (found != ContactShadowQualityKeys.end()) {
                m_contactShadows = static_cast<ContactShadowQuality>(found - ContactShadowQualityKeys.begin());
            }
        }
        ApplyGraphics(engine);
    }

    void SettingsWindow::Save() const {
        const Json json{{"format", "flux.editor-settings"},
                        {"version", 1},
                        {"theme", UI::GetThemeNames()[static_cast<std::size_t>(m_theme)]},
                        {"uiScale", m_uiScale},
                        {"compact", m_compact},
                        {"volume", m_volume},
                        {"bloomEnabled", m_bloomEnabled},
                        {"bloom", m_bloom},
                        {"temporalAA", m_temporalAA},
                        {"upscaling", UpscalingKeys[static_cast<std::size_t>(m_upscaling)]},
                        {"sharpness", m_sharpness},
                        {"fieldOfView", m_fieldOfView},
                        {"hudScale", m_hudScale},
                        {"groundDetail", GroundDetailKeys[static_cast<std::size_t>(m_groundDetail)]},
                        {"cloudQuality", CloudQualityKeys[static_cast<std::size_t>(m_cloudQuality)]},
                        {"vegetationDistance", VegetationDistanceKeys[static_cast<std::size_t>(m_vegetationDistance)]},
                        {"modelDetail", ModelDetailKeys[static_cast<std::size_t>(m_modelDetail)]},
                        {"ambientOcclusion", AmbientOcclusionQualityKeys[static_cast<std::size_t>(m_ambientOcclusion)]},
                        {"contactShadows", ContactShadowQualityKeys[static_cast<std::size_t>(m_contactShadows)]}};
        std::ofstream file(FilePath(), std::ios::binary | std::ios::trunc);
        file << json.dump(2);
        if (!file) {
            Log::Warning("paramètres de l'éditeur non enregistrés");
        }
    }

    void SettingsWindow::ApplyGraphics(Engine& engine) const {
        Renderer& renderer = engine.GetRenderer();
        renderer.SetBloom(m_bloomEnabled ? m_bloom : 0.0f);
        renderer.SetTemporalAA(m_temporalAA);
        renderer.SetUpscaling(m_upscaling);
        renderer.SetSharpness(m_sharpness);
        engine.SetFieldOfView(m_fieldOfView);
        engine.SetHudScale(m_hudScale);
        renderer.SetGroundDetail(m_groundDetail);
        renderer.SetCloudQuality(m_cloudQuality);
        renderer.SetVegetationDistance(m_vegetationDistance);
        renderer.SetModelDetail(m_modelDetail);
        renderer.SetAmbientOcclusion(m_ambientOcclusion);
        renderer.SetContactShadows(m_contactShadows);
    }

    void SettingsWindow::ApplyStyle(Engine& engine) const {
        const UI::Style theme = UI::Style::FromTheme(m_theme);
        engine.GetUi().SetStyle((m_compact ? theme.Compact() : theme).Scaled(m_uiScale)); // visible dès la frame suivante
        engine.GetWindow().SetDarkTitleBar(m_theme != UI::Theme::Light);
    }

    std::filesystem::path SettingsWindow::FilePath() {
        return Platform::GetExecutableDirectory() / "FluxEditor.settings.json";
    }


    namespace {
        // Préréglages des graphismes : de quoi partir vite, chaque réglage reste modifiable ensuite. Élevé = valeurs
        // par défaut. Ultra garde la pleine définition (FSR Natif AA lisse sans réduire l'image).
        struct GraphicsPreset
        {
            std::string_view name;
            Upscaling upscaling;
            GroundDetail groundDetail;
            CloudQuality cloudQuality;
            VegetationDistance vegetationDistance;
            ModelDetail modelDetail;
            AmbientOcclusionQuality ambientOcclusion;
            ContactShadowQuality contactShadows;
        };
        constexpr std::array<GraphicsPreset, 4> GraphicsPresets{{
            {"Bas", Upscaling::FsrPerformance, GroundDetail::Low, CloudQuality::Low, VegetationDistance::Low, ModelDetail::Low,
             AmbientOcclusionQuality::Medium, ContactShadowQuality::Medium},
            {"Moyen", Upscaling::FsrBalanced, GroundDetail::Medium, CloudQuality::Medium, VegetationDistance::Medium,
             ModelDetail::Medium, AmbientOcclusionQuality::Medium, ContactShadowQuality::Medium},
            {"Élevé", DefaultUpscaling, DefaultGroundDetail, DefaultCloudQuality, DefaultVegetationDistance, DefaultModelDetail,
             DefaultAmbientOcclusionQuality, DefaultContactShadowQuality},
            {"Ultra", Upscaling::FsrNativeAA, GroundDetail::Ultra, CloudQuality::High, VegetationDistance::Ultra, ModelDetail::Ultra,
             AmbientOcclusionQuality::High, ContactShadowQuality::High},
        }};

        struct Category
        {
            std::string_view name;
            UI::Icon icon;
            std::string_view summary; // sous le titre de la page
        };
        constexpr std::array<Category, 5> Categories{{
            {"Graphiques", UI::Icon::Monitor, "Qualité de l'image et coût pour la carte graphique."},
            {"Son", UI::Icon::Sound, "Volume de l'éditeur et du mode Jouer."},
            {"Touches", UI::Icon::Keyboard, "Les mêmes pour l'éditeur et le jeu (Touches.json, à côté de l'exécutable)."},
            {"Interface", UI::Icon::Window, "Apparence de l'éditeur."},
            {"Système", UI::Icon::Info, "Carte graphique, version et fichiers de réglages."},
        }};
    }

    void SettingsWindow::Draw(Engine& engine) {
        if (!m_open) {
            return;
        }
        UI::Context& ui = engine.GetUi();
        const Math::Vector2i screen = engine.GetWindow().GetSize();
        // Tailles suivant celle de l'interface (Interface > Taille), comme le texte.
        const float scale = ui.GetStyle().fontSize / 15.0f;
        const float width = std::round(760.0f * scale);
        const float height = std::round(540.0f * scale);
        // Au milieu de l'écran à la première ouverture ; ensuite là où on l'a laissée.
        ui.SetNextPanelIcon(UI::Icon::Settings);
        if (ui.BeginPanel("Paramètres", {(static_cast<float>(screen.x) - width) * 0.5f,
                                         std::max(0.0f, (static_cast<float>(screen.y) - height) * 0.5f)},
                          width, height, &m_open)) {
            ui.BeginChild("catégories", std::round(180.0f * scale), 0.0f);
            for (std::size_t i = 0; i < Categories.size(); ++i) {
                if (ui.Selectable(Categories[i].name, Categories[i].icon, m_tab == static_cast<Tab>(i))) {
                    m_tab = static_cast<Tab>(i);
                }
            }
            ui.EndChild();
            ui.SameLine();
            ui.BeginChild("page", 0.0f, 0.0f, false);
            const Category& category = Categories[static_cast<std::size_t>(m_tab)];
            ui.Heading(category.name, category.icon);
            ui.TextDisabled(category.summary);
            switch (m_tab) {
                case Tab::Graphics: DrawGraphics(engine); break;
                case Tab::Sound: DrawSound(engine); break;
                case Tab::Keys: DrawKeys(engine); break;
                case Tab::Interface: DrawInterface(engine); break;
                case Tab::System: DrawSystem(engine); break;
            }
            ui.EndChild();
        }
        ui.EndPanel();
    }

    void SettingsWindow::DrawGraphics(Engine& engine) {
        UI::Context& ui = engine.GetUi();
        Renderer& renderer = engine.GetRenderer();

        ui.SectionTitle("Préréglage");
        // Enfoncé quand les réglages en cours sont exactement ceux du préréglage ; aucun : « Personnalisé ».
        bool custom = true;
        for (const GraphicsPreset& preset : GraphicsPresets) {
            bool active = m_upscaling == preset.upscaling && m_groundDetail == preset.groundDetail
                       && m_cloudQuality == preset.cloudQuality && m_vegetationDistance == preset.vegetationDistance
                       && m_modelDetail == preset.modelDetail && m_ambientOcclusion == preset.ambientOcclusion
                       && m_contactShadows == preset.contactShadows;
            custom = custom && !active;
            if (&preset != GraphicsPresets.data()) {
                ui.SameLine();
            }
            if (ui.ToggleButton(preset.name, UI::Icon::None, active)) {
                m_upscaling = preset.upscaling;
                m_groundDetail = preset.groundDetail;
                m_cloudQuality = preset.cloudQuality;
                m_vegetationDistance = preset.vegetationDistance;
                m_modelDetail = preset.modelDetail;
                m_ambientOcclusion = preset.ambientOcclusion;
                m_contactShadows = preset.contactShadows;
                ApplyGraphics(engine);
                Save();
            }
        }
        ui.HelpText(custom ? "Personnalisé : les réglages ne suivent aucun préréglage."
                           : "Règle d'un coup la mise à l'échelle, le détail du sol et des modèles, les nuages et la "
                             "végétation, l'occlusion ambiante et les ombres de contact.");

        ui.SectionTitle("Affichage");
        bool vsync = renderer.IsVSyncEnabled();
        if (ui.Checkbox("Synchronisation verticale (V-Sync)", vsync)) {
            renderer.SetVSync(vsync);
        }
        ui.HelpText("Cale les images sur l'écran : pas de déchirure, mais pas plus d'images/s que sa fréquence.");
        // Indice 0 : 2 images (Renderer::MinSwapchainImages).
        static constexpr std::array<std::string_view, 2> SwapchainLabels{"2 (moins de retard)", "3 (plus fluide)"};
        int swapchain = static_cast<int>(renderer.GetSwapchainImages() - Renderer::MinSwapchainImages);
        if (ui.Choice("Images d'avance", swapchain, SwapchainLabels)) {
            renderer.SetSwapchainImages(Renderer::MinSwapchainImages + static_cast<std::uint32_t>(swapchain));
        }
        ui.HelpText("Avec la V-Sync, 2 images répondent une image plus tôt (16,7 ms à 60 Hz) tant que la carte graphique "
                    "suit l'écran ; 3 évitent un à-coup quand une image dépasse. Sans V-Sync, garder 3.");
        if (ui.DragFloat("Champ de vision (°)", m_fieldOfView, 0.2f, MinFieldOfView, MaxFieldOfView, 0)) {
            engine.SetFieldOfView(m_fieldOfView);
            m_fieldOfViewChanged = true;
        }
        if (m_fieldOfViewChanged && !ui.IsItemActive()) {
            m_fieldOfViewChanged = false;
            Save();
        }
        ui.HelpText("Angle horizontal pour un écran 16:9 ; plus large en ultra-large. La caméra du jeu et celle de l'éditeur.");
        float hudPercent = m_hudScale * 100.0f;
        if (ui.DragFloat("Taille du HUD (%)", hudPercent, 0.5f, MinHudScale * 100.0f, MaxHudScale * 100.0f, 0)) {
            m_hudScale = hudPercent / 100.0f;
            engine.SetHudScale(m_hudScale);
            m_hudScaleChanged = true;
        }
        if (m_hudScaleChanged && !ui.IsItemActive()) {
            m_hudScaleChanged = false;
            Save();
        }
        ui.HelpText("Anneau de vol, manche et textes autour du réticule, en mode Jouer et dans le jeu.");
        int upscaling = static_cast<int>(m_upscaling);
        if (ui.Choice("Mise à l'échelle", upscaling, UpscalingLabels)) {
            m_upscaling = static_cast<Upscaling>(upscaling);
            renderer.SetUpscaling(m_upscaling);
            Save();
        }
        ui.HelpText("FSR dessine la scène plus petite puis l'agrandit : plus d'images/s quand la carte graphique limite. "
                    "Il lisse aussi les bords, à la place du TAA.");
        if (IsFsr(m_upscaling)) {
            if (!renderer.IsUpscalingAvailable()) {
                ui.LabelText("FSR", "indisponible (voir la console) : rendu en Natif");
            } else if (const std::string_view active = renderer.GetActiveUpscaler(); !active.empty()) {
                ui.LabelText("Version active", active); // 4.1 ou son repli 3.1, selon le GPU
            }
            float percent = m_sharpness * 100.0f;
            if (ui.DragFloat("Netteté FSR (%)", percent, 0.5f, 0.0, 100.0, 0)) {
                m_sharpness = percent / 100.0f;
                renderer.SetSharpness(m_sharpness);
                m_sharpnessChanged = true;
            }
            // Enregistré au lâcher, pas à chaque pixel glissé.
            if (m_sharpnessChanged && !ui.IsItemActive()) {
                m_sharpnessChanged = false;
                Save();
            }
        } else {
            if (ui.Checkbox("Anticrénelage temporel (TAA)", m_temporalAA)) {
                renderer.SetTemporalAA(m_temporalAA);
                Save();
            }
            ui.HelpText("Lisse les bords en escalier et le grain des nuages en mélangeant les images successives.");
        }

        ui.SectionTitle("Qualité");
        int detail = static_cast<int>(m_groundDetail);
        if (ui.Choice("Détail du sol", detail, GroundDetailLabels)) {
            m_groundDetail = static_cast<GroundDetail>(detail);
            renderer.SetGroundDetail(m_groundDetail);
            Save();
        }
        ui.HelpText("Distance où le sol des planètes devient moins fin : plus élevé, plus de tuiles à calculer.");
        int vegetation = static_cast<int>(m_vegetationDistance);
        if (ui.Choice("Distance de la végétation", vegetation, VegetationDistanceLabels)) {
            m_vegetationDistance = static_cast<VegetationDistance>(vegetation);
            renderer.SetVegetationDistance(m_vegetationDistance);
            Save();
        }
        ui.HelpText("Distance d'affichage des arbres : 50 %, 75 %, 100 % ou 150 % de la portée de chaque planète. Ultra "
                    "dessine environ deux fois plus de plaines d'arbres qu'Élevé.");
        int models = static_cast<int>(m_modelDetail);
        if (ui.Choice("Détail des modèles", models, ModelDetailLabels)) {
            m_modelDetail = static_cast<ModelDetail>(models);
            renderer.SetModelDetail(m_modelDetail);
            Save();
        }
        ui.HelpText("Écart toléré à l'écran avant qu'un modèle passe à une version simplifiée : 4, 2, 1 ou 0,5 pixel. "
                    "Plus bas, les modèles se simplifient plus tôt.");
        int clouds = static_cast<int>(m_cloudQuality);
        if (ui.Choice("Qualité des nuages", clouds, CloudQualityLabels)) {
            m_cloudQuality = static_cast<CloudQuality>(clouds);
            renderer.SetCloudQuality(m_cloudQuality);
            Save();
        }
        ui.HelpText("Pas de calcul dans les nuages : Bas coûte environ 40 % d'Élevé, avec plus de grain.");
        int occlusion = static_cast<int>(m_ambientOcclusion);
        if (ui.Choice("Occlusion ambiante", occlusion, AmbientOcclusionQualityLabels)) {
            m_ambientOcclusion = static_cast<AmbientOcclusionQuality>(occlusion);
            renderer.SetAmbientOcclusion(m_ambientOcclusion);
            Save();
        }
        ui.HelpText("Assombrit la lumière ambiante dans les coins, sous et entre les objets (GTAO). Moyenne calcule un "
                    "pixel sur quatre, pour les petites cartes graphiques. Portée et force : dans le Ciel de la scène.");
        int contact = static_cast<int>(m_contactShadows);
        if (ui.Choice("Ombres de contact", contact, ContactShadowQualityLabels)) {
            m_contactShadows = static_cast<ContactShadowQuality>(contact);
            renderer.SetContactShadows(m_contactShadows);
            Save();
        }
        ui.HelpText("Ombres fines du soleil là où un objet touche une surface, que les cartes d'ombres ne voient pas. "
                    "Sans effet avec les ombres en ray tracing. Moyenne cherche deux fois moins loin, pour les petites "
                    "cartes graphiques. Longueur et épaisseur : dans le Ciel de la scène.");
        if (renderer.GetTimings().rayTracing) {
            // Pour comparer, pas enregistrés : le ray tracing reste actif au lancement suivant.
            bool rayShadows = renderer.IsRayTracingShadows();
            if (ui.Checkbox("Ombres des objets en rayons", rayShadows)) {
                renderer.SetRayTracedShadows(rayShadows);
            }
            bool rayReflections = renderer.IsRayTracingReflections();
            if (ui.Checkbox("Reflets en rayons", rayReflections)) {
                renderer.SetRayTracedReflections(rayReflections);
            }
            bool nrdReflections = renderer.UsesNrdReflections();
            if (rayReflections && ui.Checkbox("Reflets débruités par NRD", nrdReflections)) {
                renderer.SetNrdReflections(nrdReflections);
            }
            ui.HelpText("Décochés : cartes d'ombres et sonde de reflets, comme sur une carte graphique sans ray tracing. "
                        "NRD : débruiteur de NVIDIA ; décoché, le lissage du moteur. Non enregistrés.");
        }

        ui.SectionTitle("Effets");
        if (ui.Checkbox("Bloom", m_bloomEnabled)) {
            renderer.SetBloom(m_bloomEnabled ? m_bloom : 0.0f);
            Save();
        }
        ui.HelpText("Fait déborder la lumière des zones très lumineuses : soleil, flammes, émissifs.");
        if (m_bloomEnabled) {
            float percent = m_bloom * 100.0f;
            if (ui.DragFloat("Intensité du bloom (%)", percent, 0.05f, 0.0, 30.0, 1)) {
                m_bloom = percent / 100.0f;
                renderer.SetBloom(m_bloom);
                m_bloomChanged = true;
            }
            if (m_bloomChanged && !ui.IsItemActive()) {
                m_bloomChanged = false;
                Save();
            }
        }

        ui.SectionTitle("");
        if (ui.Button("Rétablir les graphismes par défaut", UI::Icon::Undo)) {
            m_upscaling = DefaultUpscaling;
            m_sharpness = DefaultSharpness;
            m_fieldOfView = DefaultFieldOfView;
            m_temporalAA = true;
            m_groundDetail = DefaultGroundDetail;
            m_cloudQuality = DefaultCloudQuality;
            m_vegetationDistance = DefaultVegetationDistance;
            m_modelDetail = DefaultModelDetail;
            m_ambientOcclusion = DefaultAmbientOcclusionQuality;
            m_contactShadows = DefaultContactShadowQuality;
            m_bloomEnabled = true;
            m_bloom = Renderer::DefaultBloom;
            ApplyGraphics(engine);
            Save();
        }
    }

    void SettingsWindow::DrawSound(Engine& engine) {
        UI::Context& ui = engine.GetUi();
        AudioSystem& audio = engine.GetAudio();
        ui.SectionTitle("Volume");
        float percent = m_volume * 100.0f;
        if (ui.DragFloat("Volume général (%)", percent, 0.5f, 0.0, 100.0, 0)) {
            m_volume = percent / 100.0f;
            audio.SetMasterVolume(m_volume);
            m_volumeChanged = true;
        }
        // Enregistré au lâcher, pas à chaque pixel glissé.
        if (m_volumeChanged && !ui.IsItemActive()) {
            m_volumeChanged = false;
            Save();
        }
        ui.HelpText("Les sons (composant Son) jouent en mode Jouer.");

        ui.SectionTitle("Sortie");
        ui.LabelText("Sortie son", audio.IsAvailable() ? "active" : "aucune : l'éditeur reste muet");

        ui.SectionTitle("");
        if (ui.Button("Rétablir le son par défaut", UI::Icon::Undo)) {
            m_volume = 1.0f;
            audio.SetMasterVolume(m_volume);
            Save();
        }
    }

    void SettingsWindow::DrawKeys(Engine& engine) {
        UI::Context& ui = engine.GetUi();
        ui.SectionTitle("Actions");
        ui.SearchField("recherche", m_keySearch, "Rechercher une action...");
        ui.HelpText("Clic sur une touche, puis la nouvelle touche (Échap annule). Elle remplace la principale ; la seconde "
                    "reste.");
        // Actions du moteur et du jeu chargé, rangées par catégorie ; une catégorie sans action trouvée disparaît.
        const SearchQuery query(m_keySearch);
        const InputActions& actions = engine.GetInputActions();
        std::string_view category;
        std::uint32_t row = 0;
        bool found = false;
        for (const InputAction& action : actions.GetActions()) {
            ++row;
            if (!query.Matches(action.name) && !query.Matches(action.category)) {
                continue;
            }
            found = true;
            if (action.category != category) {
                category = action.category;
                ui.SectionTitle(category);
            }
            ui.PushId(row);
            const bool waiting = engine.GetKeyRebinding() == action.name && !engine.IsGamepadRebinding();
            if (ui.LabelButton(action.name, waiting ? std::string("Appuyez sur une touche...") : actions.GetKeysText(action.name),
                               waiting)) {
                engine.StartKeyRebinding(action.name);
            }
            ui.PopId();
        }
        if (!found) {
            ui.TextDisabled("Aucune action ne correspond.");
        }
        ui.SectionTitle("");
        if (ui.Button("Touches par défaut", UI::Icon::Undo)) {
            engine.ResetInputActions();
        }
    }

    void SettingsWindow::DrawInterface(Engine& engine) {
        UI::Context& ui = engine.GetUi();
        ui.SectionTitle("Apparence");
        int theme = static_cast<int>(m_theme);
        if (ui.Choice("Thème", theme, UI::GetThemeNames())) {
            m_theme = static_cast<UI::Theme>(theme);
            ApplyStyle(engine);
            Save();
        }
        ui.HelpText("Couleurs des panneaux, des champs et de l'accent.");
        // Une liste plutôt qu'un curseur : tout se remet en page à chaque valeur, le champ glissé fuirait sous la souris.
        int scale = static_cast<int>(std::ranges::min_element(ScaleSteps, {}, [this](float step) {
                                         return std::abs(step - m_uiScale);
                                     }) - ScaleSteps.begin());
        if (ui.Choice("Taille de l'interface", scale, ScaleNames)) {
            m_uiScale = ScaleSteps[static_cast<std::size_t>(scale)];
            ApplyStyle(engine);
            Save();
        }
        ui.HelpText("Texte, marges et boutons. La largeur des panneaux se règle à la souris.");
        int density = m_compact ? 0 : 1;
        if (ui.Choice("Densité", density, DensityNames)) {
            m_compact = density == 0;
            ApplyStyle(engine);
            Save();
        }
        ui.HelpText("Compacte : texte plus petit et marges serrées, plus de réglages visibles à la fois.");

        ui.SectionTitle("");
        if (ui.Button("Rétablir l'interface par défaut", UI::Icon::Undo)) {
            m_theme = UI::Theme::Dark;
            m_uiScale = 1.0f;
            m_compact = true;
            ApplyStyle(engine);
            Save();
        }
    }

    void SettingsWindow::DrawSystem(Engine& engine) {
        UI::Context& ui = engine.GetUi();
        const Renderer& renderer = engine.GetRenderer();
        ui.SectionTitle("Carte graphique");
        ui.LabelText("Modèle", renderer.GetDeviceName());
        ui.LabelText("Vulkan", renderer.GetApiVersion());
        ui.LabelText("Présentation", std::format("{}, {} images", renderer.GetPresentModeName(), renderer.GetSwapchainImageCount()));
        const Math::Vector2i size = renderer.GetRenderSize();
        ui.LabelText("Scène dessinée en", std::format("{} x {}", size.x, size.y));

        ui.SectionTitle("FluxEngine");
        ui.LabelText("Version", GetFullVersion());
        ui.LabelText("Réglages", "FluxEditor.settings.json");
        ui.HelpText("À côté de FluxEditor.exe ; supprimer ce fichier rend tous les réglages par défaut.");
    }
}
