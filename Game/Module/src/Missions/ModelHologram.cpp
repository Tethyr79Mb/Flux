#include "Missions/ModelHologram.hpp"

#include <Flux/Assets/Model.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Components/Sky.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace Game {
    using namespace Flux;
    using Math::Vector3d;
    using Math::Vector3f;

    namespace {
        constexpr int ImageSize = 384;
        constexpr int SettleFrames = 20;  // images après le chargement du modèle : l'anticrénelage se pose
        constexpr int MaxFrames = 900;    // un modèle chargé ailleurs sans fin : la photo est prise quand même
        constexpr int ReadFrames = 30;    // lecture jamais arrivée : abandon
        constexpr auto IdleDelay = std::chrono::seconds(3); // plus rien à photographier : la vue rend sa mémoire

        // L'entité, ou le premier de ses enfants, qui porte un modèle.
        Entity FindModel(const Scene& scene, Entity entity) {
            const auto shown = [&](Entity candidate) {
                const auto* model = scene.TryGet<ModelComponent>(candidate);
                return model && !model->model.empty();
            };
            if (!scene.IsValid(entity) || shown(entity)) {
                return scene.IsValid(entity) ? entity : Entity{NullEntity};
            }
            Entity found = NullEntity;
            scene.ForEachChild(entity, [&](Entity child) {
                if (found == NullEntity && shown(child)) {
                    found = child;
                }
            });
            return found;
        }

        // Le modèle et sa pose, tels qu'ils sont à cet instant.
        Entity CopyModel(const Scene& from, Entity source, Scene& to, Entity parent) {
            const Entity copy = to.CreateEntity("Modèle", parent);
            to.Add<ModelComponent>(copy, from.Get<ModelComponent>(source));
            if (const auto* animator = from.TryGet<AnimatorComponent>(source)) {
                to.Add<AnimatorComponent>(copy, *animator);
            }
            return copy;
        }

        // Lampe à distance mètres du sujet qui l'éclaire de lux (LightComponent::lumens).
        void AddLamp(Scene& scene, const Vector3d& position, double distance, float lux) {
            const Entity lamp = scene.CreateEntity("Lampe");
            scene.Get<TransformComponent>(lamp).position = position;
            LightComponent& light = scene.Add<LightComponent>(lamp);
            light.lumens = static_cast<float>(4.0 * std::numbers::pi * distance * distance * lux);
            light.range = static_cast<float>(distance * 4.0);
        }
    }

    void TintHologram(ImageData& image, bool cutout) {
        const auto lumaOf = [](const std::uint8_t* pixel) {
            using Math::LinearColor;
            return 0.2126f * LinearColor::SrgbToLinear(static_cast<float>(pixel[0]) / 255.0f)
                   + 0.7152f * LinearColor::SrgbToLinear(static_cast<float>(pixel[1]) / 255.0f)
                   + 0.0722f * LinearColor::SrgbToLinear(static_cast<float>(pixel[2]) / 255.0f);
        };
        // Blanc : la clarté que 1 % des points éclairés dépasse, quelle que soit la couleur du modèle.
        std::array<std::size_t, 256> histogram{};
        std::size_t lit = 0;
        for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
            const auto level = static_cast<std::size_t>(std::clamp(std::sqrt(lumaOf(&image.rgba[i])) * 255.0f, 0.0f, 255.0f));
            if (level > 8) {
                ++histogram[level];
                ++lit;
            }
        }
        std::size_t above = 0;
        std::size_t white = 255;
        while (white > 40 && above + histogram[white] <= lit / 100) {
            above += histogram[white--];
        }
        const float top = static_cast<float>(white) / 255.0f;
        const auto encode = [](float linear) {
            return static_cast<std::uint8_t>(std::lround(255.0f * Math::LinearColor::LinearToSrgb(std::clamp(linear, 0.0f, 1.0f))));
        };
        for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
            const float level = std::min(std::sqrt(lumaOf(&image.rgba[i])) / top, 1.0f);
            if (cutout) {
                // Blanc plus ou moins transparent : la carte lui donne sa couleur (bleu-vert, rouge pour un ennemi).
                image.rgba[i] = image.rgba[i + 1] = image.rgba[i + 2] = encode(0.35f + 0.65f * level);
                const float alpha = std::clamp((level - 0.03f) / 0.25f, 0.0f, 1.0f);
                image.rgba[i + 3] = static_cast<std::uint8_t>(std::lround(255.0f * std::min(alpha, 0.55f + 0.45f * level)));
            } else {
                const float light = level * level;
                image.rgba[i] = encode(0.012f + 0.55f * light * light + 0.16f * light);
                image.rgba[i + 1] = encode(0.045f + 0.80f * light);
                image.rgba[i + 2] = encode(0.060f + 0.86f * light);
                image.rgba[i + 3] = 255;
            }
        }
    }

    ModelHolograms::~ModelHolograms() {
        if (m_view) {
            m_renderer->DestroyView(*m_view);
        }
    }

    std::optional<UI::TextureInfo> ModelHolograms::Get(Engine& engine, Entity entity, Framing framing) {
        const Scene& scene = engine.GetScene();
        const Entity source = FindModel(scene, entity);
        const Project* project = engine.GetProject();
        if (source == NullEntity || !project) {
            return std::nullopt;
        }
        const ModelComponent& model = scene.Get<ModelComponent>(source);
        std::string key = model.model + '\n' + model.materials + (framing == Framing::Face ? "\nvisage" : "\nentier");
        if (const auto known = m_images.find(key); known != m_images.end()) {
            return known->second;
        }
        if (m_step != Step::Idle) {
            return std::nullopt; // un à la fois ; redemandé à la prochaine image
        }

        m_images.emplace(key, std::nullopt);
        m_key = std::move(key);
        m_framing = framing;
        m_scene.Clear();
        const Entity copy = CopyModel(scene, source, m_scene, NullEntity);
        if (framing == Framing::Face) {
            const auto* character = scene.TryGet<CharacterComponent>(entity);
            m_height = character ? character->height : 1.8f;
            // Ses vêtements, qui suivent son squelette.
            scene.ForEachChild(source, [&](Entity child) {
                if (const auto* worn = scene.TryGet<ModelComponent>(child); worn && worn->followParent && worn->visible) {
                    CopyModel(scene, child, m_scene, copy);
                }
            });
            std::promise<std::expected<Math::Box3f, std::string>> known;
            known.set_value(Math::Box3f{{-0.5f, 0.0f, -0.5f}, {0.5f, m_height, 0.5f}});
            m_bounds = known.get_future();
        } else {
            // La version de loin suffit à cette taille ; elle est déjà chargée avec l'autre.
            ModelComponent& shown = m_scene.Get<ModelComponent>(copy);
            if (!shown.farModel.empty()) {
                shown.model = std::exchange(shown.farModel, {});
            }
            // Géométrie seule, sur un autre fil : la taille du modèle, pour le cadrer.
            m_bounds = std::async(std::launch::async, [path = project->assetsDirectory / Platform::PathFromUtf8(shown.model)]()
                                                          -> std::expected<Math::Box3f, std::string> {
                auto loaded = LoadModelFile(path, false, false);
                if (!loaded) {
                    return std::unexpected(loaded.error());
                }
                return loaded->bounds;
            });
        }
        m_step = Step::Bounds;
        return std::nullopt;
    }

    void ModelHolograms::Update(Engine& engine) {
        if (m_step == Step::Idle) {
            if (m_view && std::chrono::steady_clock::now() - m_idleSince > IdleDelay) {
                m_renderer->DestroyView(*m_view);
                m_view.reset();
            }
            return;
        }
        if (m_step == Step::Bounds) {
            if (m_bounds.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                return;
            }
            const std::expected<Math::Box3f, std::string> bounds = m_bounds.get();
            m_renderer = &engine.GetRenderer();
            if (bounds && !m_view) {
                m_view = m_renderer->CreateView();
            }
            if (!bounds || !m_view) {
                Finish(std::nullopt);
                return;
            }
            Start(*bounds);
        }

        m_renderer->DrawView(*m_view, m_scene, m_camera, {ImageSize, ImageSize});
        ++m_frames;
        if (m_step == Step::Draw) {
            // Quelques images d'abord : le rendu n'a vu la demande du modèle qu'à son premier dessin.
            const bool loading = m_frames < 3 || m_renderer->GetTimings().modelsLoading > 0;
            m_settledFrames = loading ? 0 : m_settledFrames + 1;
            if (m_settledFrames >= SettleFrames || m_frames >= MaxFrames) {
                m_renderer->ReadViewImage(*m_view);
                m_step = Step::Read;
                m_frames = 0;
            }
        } else if (std::optional<ImageData> image = m_renderer->TakeViewImage(*m_view)) {
            Finish(std::move(image));
        } else if (m_frames >= ReadFrames) {
            Finish(std::nullopt);
        }
    }

    void ModelHolograms::Start(const Math::Box3f& bounds) {
        // Fond noir : il deviendra transparent. Exposition fixe : l'automatique suivrait ce noir.
        SkyComponent& sky = m_scene.Add<SkyComponent>(m_scene.CreateEntity("Ciel"));
        sky.nebula = sky.galaxy = sky.stars = 0.0f;
        sky.luminance = 0.0f;
        sky.autoExposure = false;
        sky.exposure = 0.0f;
        sky.sunColor = {1.0f, 1.0f, 1.0f};
        sky.sunIlluminance = 60000.0f;

        const bool face = m_framing == Framing::Face;
        Vector3d target = Vector3d(bounds.GetCenter());
        double radius = std::max(0.5 * Math::Length(Vector3d(bounds.GetSize())), 0.05);
        if (face) {
            target = {0.0, 0.905 * m_height, 0.0}; // vers le menton : la tête et le haut des épaules
            radius = 0.12 * m_height;
        }
        // Les modèles regardent vers +z : la caméra leur fait face, un peu de côté.
        m_camera = {};
        m_camera.yaw = face ? 0.28f : 0.7f;
        m_camera.pitch = face ? -0.03f : -0.3f;
        m_camera.verticalFov = face ? 0.42f : 0.6f;
        const double distance = (face ? 1.0 : 0.76) * radius / std::sin(0.5 * static_cast<double>(m_camera.verticalFov));
        const Vector3d ahead(m_camera.GetForward());
        const Vector3d right(m_camera.GetRight());
        m_camera.position.offset = target - ahead * distance;
        m_camera.nearPlane = static_cast<float>(std::clamp(distance * 0.01, 0.005, 0.5));

        // Soleil de trois quarts, contre-jour de l'autre côté, un peu de lumière de face.
        sky.sunElevation = 38.0f;
        sky.sunAzimuth = face ? 55.0f : 75.0f;
        const double lamp = 2.5 * radius;
        const Vector3d above{0.0, 1.0, 0.0};
        AddLamp(m_scene, target + (ahead * 0.55 - right * 0.8 + above * 0.25) * lamp, lamp, 45000.0f);
        AddLamp(m_scene, target + (right * -0.3 - ahead * 0.95) * lamp, lamp, 14000.0f);

        m_frames = 0;
        m_settledFrames = 0;
        m_step = Step::Draw;
    }

    void ModelHolograms::Finish(std::optional<ImageData> image) {
        if (image) {
            TintHologram(*image, m_framing == Framing::Whole);
            m_images[m_key] = m_renderer->CreateTexture(*image);
        }
        m_step = Step::Idle;
        m_frames = 0;
        m_idleSince = std::chrono::steady_clock::now();
    }
}
