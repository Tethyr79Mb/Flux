// Graphe de rendu (Renderer/RenderGraph) : ordre des passes et des étapes, passes et étapes sautées, heures du GPU
// aux mêmes cases d'une image à l'autre, barrières des textures déclarées, description refusée quand une passe lit
// ce que rien n'a encore écrit, et enregistrement en parallèle (groupes de passes dans des listes de Fork, étapes d'une
// passe dans des listes secondaires) qui donne les mêmes commandes dans le même ordre.
#include "Check.hpp"

#include "Flux/Core/JobSystem.hpp"
#include "Renderer/RenderGraph.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace Flux;

namespace {
    class NamedTexture final : public RHI::Texture {
        public:
        NamedTexture(const char* textureName, RHI::Format textureFormat) : name(textureName), format(textureFormat) {}
        RHI::Extent GetExtent() const override { return {1, 1}; }
        RHI::Format GetFormat() const override { return format; }
        const char* name;
        RHI::Format format;
    };

    // Liste de commandes qui note seulement ce que le graphe lui demande.
    class RecordingCommands final : public RHI::CommandList {
        public:
        std::vector<std::string> log;

        std::vector<RHI::TextureUse> uses; // toutes, dans l'ordre
        std::map<const RHI::Texture*, RHI::TextureAccess> noted; // usage noté par PlanTextures
        bool forks = false; // Fork rend des listes (sinon vide, comme une liste parallèle)
        std::vector<std::unique_ptr<RecordingCommands>> children;
        std::vector<RHI::CommandList*> childPointers;

        std::span<RHI::CommandList* const> Fork(std::uint32_t count) override {
            if (!forks) {
                return {};
            }
            children.clear();
            childPointers.clear();
            for (std::uint32_t i = 0; i < count; ++i) {
                children.push_back(std::make_unique<RecordingCommands>());
                childPointers.push_back(children.back().get());
            }
            return childPointers;
        }
        // File de calcul : la liste des calculs à part, et dans `log` où elle part et où elle est attendue.
        bool computes = false;
        std::vector<std::unique_ptr<RecordingCommands>> asyncLists;
        RHI::CommandList* ForkAsync() override {
            if (!computes) {
                return nullptr;
            }
            log.emplace_back("départ des calculs");
            asyncLists.push_back(std::make_unique<RecordingCommands>());
            return asyncLists.back().get();
        }
        void JoinAsync() override { log.emplace_back("attente des calculs"); }
        void PlanTextures(std::span<RHI::TextureUse> list) override {
            for (RHI::TextureUse& use : list) {
                const auto found = noted.find(use.texture);
                use.from = found != noted.end() ? found->second : RHI::TextureAccess::None;
                noted[use.texture] = use.access;
            }
        }
        void UseTextures(std::span<const RHI::TextureUse> list) override {
            std::string line = "barrières";
            for (const RHI::TextureUse& use : list) {
                constexpr std::array names{"rien", "couleur", "profondeur", "lue", "calcul"};
                const auto* named = dynamic_cast<const NamedTexture*>(use.texture);
                line += std::format(" {}:{}{}", named ? named->name : "?", names[static_cast<std::size_t>(use.access)],
                                    use.discard ? " jetée" : "");
                uses.push_back(use);
            }
            log.push_back(line);
        }
        void BeginRenderPass(const RHI::RenderPassDesc&) override { log.emplace_back("début de passe"); }
        bool secondaries = false; // BeginParallelRenderPass rend des listes (sinon vide, passe commencée ici)
        std::vector<std::unique_ptr<RecordingCommands>> inside;
        std::vector<RHI::CommandList*> insidePointers;
        std::span<RHI::CommandList* const> BeginParallelRenderPass(const RHI::RenderPassDesc& desc, std::uint32_t count) override {
            if (!secondaries) {
                BeginRenderPass(desc);
                return {};
            }
            log.push_back(std::format("début de passe en {} listes", count));
            inside.clear();
            insidePointers.clear();
            for (std::uint32_t i = 0; i < count; ++i) {
                inside.push_back(std::make_unique<RecordingCommands>());
                insidePointers.push_back(inside.back().get());
            }
            return insidePointers;
        }
        void EndRenderPass() override { log.emplace_back("fin de passe"); }
        void SetViewport(const RHI::Viewport&) override { log.emplace_back("vue"); }
        void SetScissor(const RHI::Rect&) override {}
        void ClearDepth(const RHI::Rect&, float) override {}
        void BindPipeline(const RHI::Pipeline&) override {}
        void SetBindGroup(std::uint32_t, const RHI::BindGroup&) override {}
        void PushResources(std::initializer_list<RHI::PushedResource>) override {}
        void BindVertexBuffers(std::uint32_t, std::span<const RHI::Buffer* const>) override {}
        void BindIndexBuffer(const RHI::Buffer&) override {}
        void PushConstants(const void*, std::uint32_t) override {}
        void Draw(std::uint32_t, std::uint32_t) override {}
        void DrawIndexed(std::uint32_t, std::uint32_t, std::uint32_t) override {}
        void DrawIndexedIndirect(const RHI::Buffer&, std::uint64_t, std::uint32_t) override {}
        void DrawMeshTasks(std::uint32_t) override {}
        void Dispatch(std::uint32_t, std::uint32_t, std::uint32_t) override {}
        void ComputeBarrier(RHI::ComputeReaders) override {}
        void GenerateMipmaps(const RHI::Texture&) override {}
        void CopyBuffer(const RHI::Buffer&, std::uint64_t, RHI::Buffer&, std::uint64_t, std::uint64_t) override {}
        void CopyTextureToBuffer(const RHI::Texture&, RHI::Buffer&) override {}
        void BuildBottomLevels(std::span<RHI::AccelerationStructure* const>, const RHI::Buffer&) override {}
        void BuildTopLevel(RHI::AccelerationStructure&, std::span<const RHI::AccelerationInstance>, const RHI::Buffer&) override {}
        void WriteTimestamp(std::uint32_t slot) override { log.push_back("heure " + std::to_string(slot)); }
        void BeginStep(const char* name) override { log.push_back(std::string("étape ") + name); }
    };
}

bool RunRenderGraphTests() {
    using Lifetime = RenderGraph::Lifetime;
    RenderGraph graph;
    const auto history = graph.AddResource("historique", Lifetime::Previous);
    const auto shadows = graph.AddResource("ombres");
    const auto image = graph.AddResource("image");
    bool scene = true;
    bool grid = false;
    graph.AddPass("ombres").When([&] { return scene; }).Writes(shadows).Step("ombres", [](RHI::CommandList& c) { c.Draw(3, 0); });
    graph.AddPass("scène")
        .When([&] { return scene; })
        .Reads(shadows)
        .Reads(history)
        .Writes(image)
        .Writes(history)
        .Begin([](RHI::CommandList& c) { c.BeginRenderPass({}); })
        .Step("opaques", [](RHI::CommandList& c) { c.Draw(3, 0); })
        .Step("grille", [](RHI::CommandList& c) { c.Draw(3, 0); }, [&] { return grid; });
    graph.AddPass("interface").Reads(image).Step("interface", [](RHI::CommandList& c) { c.Draw(3, 0); });
    CHECK(graph.Compile().has_value());
    CHECK(graph.GetTimestampCount() == 5);

    RecordingCommands commands;
    graph.Execute(commands, GpuStamps::None);
    const std::vector<std::string> plain{"étape ombres", "début de passe", "étape opaques", "fin de passe", "étape interface"};
    CHECK(commands.log == plain);

    // Heures : une au début et une après chaque étape, même sautée (ici la grille, puis toute la scène).
    commands.log.clear();
    graph.Execute(commands, GpuStamps::Steps);
    CHECK(commands.log.size() == plain.size() + 5);
    CHECK(commands.log.front() == "heure 0" && commands.log.back() == "heure 4");
    scene = false;
    commands.log.clear();
    graph.Execute(commands, GpuStamps::Steps);
    const std::vector<std::string> sceneless{"heure 0", "heure 1", "heure 2", "heure 3", "étape interface", "heure 4"};
    CHECK(commands.log == sceneless);
    // Temps de l'image seul : la première et la dernière heure.
    commands.log.clear();
    graph.Execute(commands, GpuStamps::Frame);
    CHECK((commands.log == std::vector<std::string>{"heure 0", "étape interface", "heure 4"}));
    CHECK(graph.ReadFrameMilliseconds(std::vector<double>{0.0, -1.0, -1.0, -1.0, 4.5}) == 4.5);
    CHECK(graph.ReadFrameMilliseconds(std::vector<double>{0.0, 1.0, 2.0, 3.0, -1.0}) < 0.0);
    CHECK(graph.ReadFrameMilliseconds({}) < 0.0);

    // Temps : la passe de deux étapes, puis chacune ; une heure inconnue rend la ligne inconnue.
    const std::vector<double> stamps{10.0, 11.0, 13.0, 13.5, -1.0};
    const auto timings = graph.ReadTimings(stamps);
    CHECK(timings.size() == 5);
    CHECK(std::string(timings[0].name) == "ombres" && !timings[0].step && timings[0].milliseconds == 1.0);
    CHECK(std::string(timings[1].name) == "scène" && timings[1].milliseconds == 2.5);
    CHECK(timings[2].step && timings[2].milliseconds == 2.0 && timings[3].step && timings[3].milliseconds == 0.5);
    CHECK(std::string(timings[4].name) == "interface" && timings[4].milliseconds < 0.0);

    // Barrières : textures lues puis écrites (cible de couleur, ou de profondeur selon le format) ; contenu jeté
    // seulement pour une texture de l'image ; texture absente à cette image (source nulle) ignorée.
    {
        RenderGraph textures;
        const NamedTexture shadowTexture("ombres", RHI::Format::D32Float);
        const NamedTexture colorTexture("couleur", RHI::Format::RGBA16Float);
        const NamedTexture depthTexture("profondeur", RHI::Format::D32Float);
        const NamedTexture* optional = nullptr;
        const auto shadowMap = textures.AddTexture("ombres", Lifetime::Previous, [&] { return &shadowTexture; });
        const auto color = textures.AddTexture("couleur", Lifetime::Frame, [&] { return &colorTexture; });
        const auto sceneDepth = textures.AddTexture("profondeur", Lifetime::Frame, [&] { return &depthTexture; });
        const auto extra = textures.AddTexture("facultative", Lifetime::Frame, [&] { return optional; });
        textures.AddPass("ombres").Writes(shadowMap).Step("ombres", [](RHI::CommandList&) {});
        textures.AddPass("scène").Reads(shadowMap).Writes(color).Writes(sceneDepth).Writes(extra).Step("scène", [](RHI::CommandList&) {});
        textures.AddPass("fin").Reads(color).Step("fin", [](RHI::CommandList&) {});
        CHECK(textures.Compile().has_value());
        RecordingCommands recorded;
        textures.Execute(recorded, GpuStamps::None);
        const std::vector<std::string> expected{
            "barrières ombres:profondeur", "étape ombres",
            "barrières ombres:lue couleur:couleur jetée profondeur:profondeur jetée", "étape scène",
            "barrières couleur:lue", "étape fin"};
        CHECK(recorded.log == expected);

        // Scène coupée en deux par une passe qui la lit (les nuages) : seule la première écriture de l'image jette le
        // contenu, la seconde reprend ce que la première a dessiné.
        RenderGraph split;
        const auto splitColor = split.AddTexture("couleur", Lifetime::Frame, [&] { return &colorTexture; });
        const auto splitDepth = split.AddTexture("profondeur", Lifetime::Frame, [&] { return &depthTexture; });
        split.AddPass("scène").Writes(splitColor).Writes(splitDepth).Step("scène", [](RHI::CommandList&) {});
        split.AddPass("nuages").Reads(splitDepth).Step("nuages", [](RHI::CommandList&) {});
        split.AddPass("transparents").Writes(splitColor).Writes(splitDepth).Step("transparents", [](RHI::CommandList&) {});
        CHECK(split.Compile().has_value());
        RecordingCommands splitRecorded;
        split.Execute(splitRecorded, GpuStamps::None);
        const std::vector<std::string> splitExpected{
            "barrières couleur:couleur jetée profondeur:profondeur jetée", "étape scène",
            "barrières profondeur:lue", "étape nuages",
            "barrières couleur:couleur profondeur:profondeur", "étape transparents"};
        CHECK(splitRecorded.log == splitExpected);

        // Une même texture lue et écrite par une passe : refusé (un seul usage à la fois).
        RenderGraph both;
        const auto feedback = both.AddTexture("historique", Lifetime::Previous, [&] { return &colorTexture; });
        both.AddPass("anticrénelage").Reads(feedback).Writes(feedback).Step("anticrénelage", [](RHI::CommandList&) {});
        CHECK(!both.Compile().has_value());
    }

    // Textures de travail : créées à la taille demandée, recréées seulement quand elle change ; un historique a deux
    // exemplaires, la passe lit le dernier écrit et écrit l'autre, qui devient le dernier écrit.
    if (auto device = RHI::Device::CreateHeadless(); device) {
        using TextureSize = RenderGraph::TextureSize;
        RenderGraph work;
        const auto color = work.CreateTexture("couleur", Lifetime::Frame, {RHI::Format::RGBA16Float});
        const auto previous = work.CreateTexture("historique", Lifetime::Previous, {RHI::Format::RGBA16Float});
        const auto windowDepth = work.CreateTexture("profondeur", Lifetime::Frame, {RHI::Format::D32Float, TextureSize::Window, false});
        work.AddPass("scène").Writes(color).Step("scène", [](RHI::CommandList&) {});
        work.AddPass("anticrénelage").Reads(color).Reads(previous).Writes(previous).Step("anticrénelage", [](RHI::CommandList&) {});
        work.AddPass("fin").Reads(previous).Writes(windowDepth).Step("fin", [](RHI::CommandList&) {});
        CHECK(work.Compile().has_value());
        CHECK(work.GetTexture(color) == nullptr);
        const auto resized = work.ResizeTextures(**device, TextureSize::View, {64, 32});
        CHECK(resized.has_value() && *resized);
        CHECK(work.GetTexture(windowDepth) == nullptr); // taille de la fenêtre : pas encore demandée
        CHECK(work.GetTexture(color) && work.GetTexture(color)->GetExtent() == (RHI::Extent{64, 32}));
        const RHI::Texture* first = work.GetCopy(previous, 0);
        const RHI::Texture* second = work.GetCopy(previous, 1);
        CHECK(first && second && first != second);
        const auto same = work.ResizeTextures(**device, TextureSize::View, {64, 32});
        CHECK(same.has_value() && !*same && work.GetCopy(previous, 0) == first);

        RecordingCommands recorded;
        CHECK(work.GetWriteCopy(previous) == 1);
        work.Execute(recorded, GpuStamps::None);
        // scène : couleur ; anticrénelage : couleur lue, exemplaire 0 lu, exemplaire 1 écrit (jeté) ; fin : 1 lu.
        CHECK(recorded.uses.size() == 5);
        CHECK(recorded.uses[2].texture == first && recorded.uses[2].access == RHI::TextureAccess::Sampled);
        CHECK(recorded.uses[3].texture == second && recorded.uses[3].access == RHI::TextureAccess::ColorTarget && recorded.uses[3].discard);
        CHECK(recorded.uses[4].texture == second && recorded.uses[4].access == RHI::TextureAccess::Sampled);
        CHECK(work.GetTexture(previous) == second && work.GetWriteCopy(previous) == 0);
        recorded.uses.clear();
        work.Execute(recorded, GpuStamps::None);
        CHECK(recorded.uses.size() == 5 && recorded.uses[2].texture == second && recorded.uses[3].texture == first);

        const auto bigger = work.ResizeTextures(**device, TextureSize::View, {128, 64});
        CHECK(bigger.has_value() && *bigger && work.GetTexture(color)->GetExtent() == (RHI::Extent{128, 64}));
        CHECK(work.GetWriteCopy(previous) == 1); // recommence au premier exemplaire
    } else {
        GpuMissing("graphe de rendu (textures)", device.error().c_str());
    }

    // En parallèle : les passes coupées en 3 groupes, chacun dans sa liste, donnent les mêmes commandes dans le même
    // ordre (heure 0 dans la liste principale) ; les Prepare passent avant tout enregistrement, dans l'ordre ; une liste
    // pose les barrières prévues, même pour une texture qu'une liste d'avant a changée.
    {
        const NamedTexture colorTexture("couleur", RHI::Format::RGBA16Float);
        std::vector<std::string> prepared;
        RenderGraph parallel;
        const auto color = parallel.AddTexture("couleur", Lifetime::Frame, [&] { return &colorTexture; });
        const auto other = parallel.AddResource("autre");
        parallel.AddPass("scène").Writes(color).Prepare([&] { prepared.emplace_back("scène"); })
            .Step("scène", [](RHI::CommandList& c) { c.Draw(3, 0); });
        parallel.AddPass("calcul").Writes(other).Step("calcul", [](RHI::CommandList& c) { c.Dispatch(1, 1, 1); });
        parallel.AddPass("bloom").Reads(color).Prepare([&] { prepared.emplace_back("bloom"); })
            .Step("bloom", [](RHI::CommandList& c) { c.Draw(3, 0); });
        parallel.AddPass("fin").Reads(color).Reads(other).Step("fin", [](RHI::CommandList& c) { c.Draw(3, 0); });
        CHECK(parallel.Compile().has_value());

        RecordingCommands serial;
        parallel.Execute(serial, GpuStamps::Steps);
        CHECK(parallel.GetListCount() == 1);

        JobSystem jobs(2);
        parallel.SetParallelism(3, 0.0); // 0 : autant de listes que permis, quel que soit le temps mesuré
        prepared.clear();
        RecordingCommands forked;
        forked.forks = true;
        parallel.Execute(forked, GpuStamps::Steps, &jobs);
        CHECK(parallel.GetListCount() == 3 && forked.children.size() == 3);
        CHECK(forked.log == std::vector<std::string>{"heure 0"});
        CHECK((prepared == std::vector<std::string>{"scène", "bloom"}));
        std::vector<std::string> joined{"heure 0"};
        for (const auto& child : forked.children) {
            CHECK(!child->log.empty()); // chaque groupe a au moins une passe
            joined.insert(joined.end(), child->log.begin(), child->log.end());
        }
        CHECK(joined == serial.log);
        // bloom lit la couleur écrite par « scène », dans une autre liste : barrière prévue depuis la cible.
        bool found = false;
        for (const auto& child : forked.children) {
            for (const RHI::TextureUse& use : child->uses) {
                if (use.access == RHI::TextureAccess::Sampled) {
                    found = use.from == RHI::TextureAccess::ColorTarget;
                    break;
                }
            }
            if (found) {
                break;
            }
        }
        CHECK(found);
        // Fork refusé (liste parallèle, trop de listes) : tout dans la liste donnée.
        RecordingCommands refused;
        parallel.Execute(refused, GpuStamps::Steps, &jobs);
        CHECK(parallel.GetListCount() == 1 && refused.log == serial.log);
        CHECK(parallel.ReadTimings({})[0].cpuMilliseconds >= 0.0);
    }

    // Étapes en listes secondaires : chacune dans la sienne, réglée par `setup`, avec son heure ; mises bout à bout
    // dans la passe, elles donnent les commandes de la passe enregistrée dans une seule liste.
    {
        bool third = false;
        RenderGraph split;
        const auto target = split.AddResource("cible");
        split.AddPass("scène")
            .Writes(target)
            .BeginParallel([] { return RHI::RenderPassDesc{}; }, [](RHI::CommandList& c) { c.SetViewport({}); })
            .Step("objets", [](RHI::CommandList& c) { c.Draw(3, 0); })
            .Step("sol", [](RHI::CommandList& c) { c.Draw(3, 0); })
            .Step("ciel", [](RHI::CommandList& c) { c.Draw(3, 0); }, [&] { return third; });
        CHECK(split.Compile().has_value());

        RecordingCommands alone;
        split.Execute(alone, GpuStamps::Steps);
        CHECK((alone.log == std::vector<std::string>{"heure 0", "début de passe", "vue", "étape objets", "heure 1",
                                                     "étape sol", "heure 2", "heure 3", "fin de passe"}));

        JobSystem jobs(2);
        RecordingCommands parent;
        parent.secondaries = true;
        split.Execute(parent, GpuStamps::Steps, &jobs);
        CHECK((parent.log == std::vector<std::string>{"heure 0", "début de passe en 3 listes", "fin de passe"}));
        CHECK(parent.inside.size() == 3);
        CHECK((parent.inside[0]->log == std::vector<std::string>{"vue", "étape objets", "heure 1"}));
        CHECK((parent.inside[1]->log == std::vector<std::string>{"vue", "étape sol", "heure 2"}));
        CHECK((parent.inside[2]->log == std::vector<std::string>{"vue", "heure 3"})); // étape sautée : heure gardée
        // Listes refusées (image de la swapchain, trop de listes) : tout dans la liste, comme sans fils.
        RecordingCommands refused;
        split.Execute(refused, GpuStamps::Steps, &jobs);
        CHECK(refused.log == alone.log);
    }

    // File de calcul : la passe Async part quand du dessin la sépare de la première qui la lit, et celle-ci l'attend ;
    // sinon (réglage coupé, GPU sans cette file, rien à dessiner entre-temps, personne ne la lit) elle reste à sa place.
    {
        bool shadowsDrawn = true;
        bool lit = true;
        RenderGraph async;
        const auto tiles = async.AddResource("tuiles");
        const auto structures = async.AddResource("structures");
        const auto shadowMap = async.AddResource("ombres");
        const auto step = [](RHI::CommandList&) {};
        async.AddPass("calculs").Writes(tiles).Step("calculs", step);
        async.AddPass("ray tracing").Async().Reads(tiles).Writes(structures).Step("structures", step).Step("scène", step);
        async.AddPass("ombres").When([&] { return shadowsDrawn; }).Reads(tiles).Writes(shadowMap).Step("ombres", step);
        async.AddPass("éclairage").When([&] { return lit; }).Reads(structures).Reads(tiles).Step("éclairage", step);
        async.AddPass("fin").Step("fin", step);
        CHECK(async.Compile().has_value());
        CHECK(async.GetTimestampCount() == 8); // début, 6 étapes, début de la passe Async

        const std::vector<std::string> inPlace{"étape calculs", "étape structures", "étape scène", "étape ombres",
                                               "étape éclairage", "étape fin"};
        const auto execute = [&](bool computes) {
            RecordingCommands recorded;
            recorded.computes = computes;
            async.Execute(recorded, GpuStamps::None);
            return recorded.log;
        };
        CHECK(execute(true) == inPlace && async.GetAsyncPassCount() == 0); // non par défaut
        async.SetAsyncCompute(true);
        CHECK((execute(true) == std::vector<std::string>{"étape calculs", "départ des calculs", "étape ombres",
                                                         "attente des calculs", "étape éclairage", "étape fin"}));
        CHECK(async.GetAsyncPassCount() == 1);
        std::vector<std::string> withoutQueue = execute(false);
        std::erase(withoutQueue, "attente des calculs"); // sans effet quand rien n'est parti
        CHECK(withoutQueue == inPlace && async.GetAsyncPassCount() == 0);
        shadowsDrawn = false;
        CHECK(!std::ranges::contains(execute(true), "départ des calculs"));
        shadowsDrawn = true;
        lit = false;
        CHECK(!std::ranges::contains(execute(true), "départ des calculs"));
        lit = true;

        // Heures : la passe partie note son début ; la suivante compte depuis la fin de la file graphique.
        RecordingCommands timed;
        timed.computes = true;
        async.Execute(timed, GpuStamps::Steps);
        CHECK((timed.asyncLists[0]->log == std::vector<std::string>{"heure 7", "étape structures", "heure 2", "étape scène", "heure 3"}));
        const auto parted = async.ReadTimings(std::vector<double>{0.0, 1.0, 4.0, 6.0, 5.0, 8.0, 9.0, 1.5});
        CHECK(parted[1].milliseconds == 4.5 && parted[2].milliseconds == 2.5 && parted[3].milliseconds == 2.0);
        CHECK(parted[4].milliseconds == 4.0 && parted[5].milliseconds == 3.0);
        const auto placed = async.ReadTimings(std::vector<double>{0.0, 1.0, 4.0, 6.0, 7.0, 8.0, 9.0, -1.0});
        CHECK(placed[1].milliseconds == 5.0 && placed[4].milliseconds == 1.0);
        RecordingCommands frameOnly;
        frameOnly.computes = true;
        async.Execute(frameOnly, GpuStamps::Frame);
        CHECK(!std::ranges::contains(frameOnly.asyncLists[0]->log, "heure 7"));

        // Une texture ou une passe de dessin : refusées.
        const NamedTexture colorTexture("couleur", RHI::Format::RGBA16Float);
        RenderGraph textured;
        const auto color = textured.AddTexture("couleur", Lifetime::Previous, [&] { return &colorTexture; });
        textured.AddPass("occlusion").Async().Reads(color).Step("occlusion", step);
        CHECK(!textured.Compile().has_value());
        RenderGraph drawn;
        drawn.AddPass("ombres").Async().Begin(step).Step("ombres", step);
        CHECK(!drawn.Compile().has_value());
    }

    // Lire avant toute écriture de l'image : refusé, en nommant la passe et la ressource.
    RenderGraph wrong;
    const auto depth = wrong.AddResource("profondeur");
    wrong.AddPass("pyramide").Reads(depth).Step("pyramide", [](RHI::CommandList&) {});
    wrong.AddPass("scène").Writes(depth).Step("scène", [](RHI::CommandList&) {});
    const auto compiled = wrong.Compile();
    CHECK(!compiled.has_value());
    CHECK(compiled.error().find("pyramide") != std::string::npos && compiled.error().find("profondeur") != std::string::npos);
    // Écrire une ressource remplie hors du graphe : refusé aussi.
    RenderGraph external;
    const auto uploads = external.AddResource("envois", Lifetime::External);
    external.AddPass("calculs").Writes(uploads).Step("calculs", [](RHI::CommandList&) {});
    CHECK(!external.Compile().has_value());
    return true;
}
