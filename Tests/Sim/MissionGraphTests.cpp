// Missions en graphe : lecture du fichier, défauts signalés, déroulement (chemins en parallèle, attente, minuterie,
// échec) et reprise d'une sauvegarde.
#include "Check.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionNodes.hpp"
#include "Missions/Missions.hpp"
#include "Navigation/Warp.hpp"
#include "Player/Wallet.hpp"

#include "Flux/Core/Project.hpp"
#include "Flux/Core/Simulation.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Scene.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Flux;
namespace Missions = Game::Missions;

namespace {
    std::string Wrap(std::string_view steps) {
        return std::format(R"({{"format": "flux.mission", "version": 1, "title": "Essai", "briefing": "Ordre", "steps": [{}]}})", steps);
    }

    // Deux groupes à détruire, « Toutes », puis payer ; en parallèle, une minuterie mène à l'échec.
    constexpr std::string_view TwoGroups = R"(
        {"id": "a", "type": "start", "next": {"done": ["s1", "s2", "delai"]}},
        {"id": "s1", "type": "spawn", "settings": {"group": "un", "count": 2, "distance": 4000}, "next": {"done": ["d1"]}},
        {"id": "s2", "type": "spawn", "settings": {"group": "deux", "count": 1, "distance": 9000}, "next": {"done": ["d2"]}},
        {"id": "d1", "type": "destroy", "settings": {"group": "un"}, "next": {"done": ["tous"]}},
        {"id": "d2", "type": "destroy", "settings": {"group": "deux"}, "next": {"done": ["tous"]}},
        {"id": "tous", "type": "all", "next": {"done": ["prime"]}},
        {"id": "prime", "type": "pay", "settings": {"reward": 1200}, "next": {"done": ["fin"]}},
        {"id": "fin", "type": "success"},
        {"id": "delai", "type": "timer", "settings": {"seconds": 1.0}, "next": {"done": ["perdu"]}},
        {"id": "perdu", "type": "failure"})";

    bool Files() {
        const auto graph = Game::MissionFile::Parse(Wrap(TwoGroups));
        CHECK(graph.has_value());
        CHECK(graph->title == "Essai" && graph->steps.size() == 10 && Game::FindMissionProblems(*graph).empty());
        CHECK(graph->CountLinksTo(graph->FindStep("tous")) == 2 && Missions::GetReward(*graph) == 1200);
        CHECK(Missions::CountEnemies(*graph) == 3);
        // Écrit puis relu : le même fichier.
        const std::string text = Game::MissionFile::ToString(*graph);
        const auto again = Game::MissionFile::Parse(text);
        CHECK(again.has_value() && Game::MissionFile::ToString(*again) == text);
        // Chaque sorte s'écrit et se relit.
        Game::MissionGraph every;
        for (const Game::MissionNodeType& type : Game::GetMissionNodeTypes()) {
            every.AddStep(type.info.key, type.info.key);
        }
        CHECK(Game::MissionFile::Parse(Game::MissionFile::ToString(every)).has_value());

        // Fichiers abîmés : refusés, et l'erreur dit où.
        const auto refuses = [](std::string_view steps, std::string_view expected) {
            const auto parsed = Game::MissionFile::Parse(Wrap(steps));
            return !parsed && parsed.error().find(expected) != std::string::npos;
        };
        CHECK(!Game::MissionFile::Parse("{").has_value() && !Game::MissionFile::Parse("{}").has_value());
        CHECK(refuses(R"({"id": "x", "type": "vol"})", "vol"));
        CHECK(refuses(R"({"id": "x", "type": "start", "next": {"done": ["y"]}})", "absente"));
        CHECK(refuses(R"({"id": "x", "type": "start", "next": {"fini": []}})", "fini"));
        CHECK(refuses(R"({"id": "x", "type": "pay", "settings": {"prime": 3}})", "prime"));
        CHECK(refuses(R"({"id": "x", "type": "start"}, {"id": "x", "type": "success"})", "déjà"));

        // Lisibles mais pas jouables : l'étape en cause est nommée.
        const auto problem = [](std::string_view steps, std::string_view step) {
            const auto parsed = Game::MissionFile::Parse(Wrap(steps));
            if (!parsed) {
                return false;
            }
            const auto problems = Game::FindMissionProblems(*parsed);
            return std::ranges::any_of(problems, [&](const Game::MissionProblem& found) { return found.step == parsed->FindStep(step); });
        };
        CHECK(problem(R"({"id": "x", "type": "start"})", "")); // pas de fin
        CHECK(problem(R"({"id": "x", "type": "success"})", "")); // pas de départ
        CHECK(problem(R"({"id": "x", "type": "start", "next": {"done": ["y"]}}, {"id": "y", "type": "success"}, {"id": "z", "type": "message"})", "z"));
        CHECK(problem(R"({"id": "x", "type": "start", "next": {"done": ["y"]}}, {"id": "y", "type": "destroy", "settings": {"group": "nul"},
                          "next": {"done": ["z"]}}, {"id": "z", "type": "success"})", "y"));
        CHECK(problem(R"({"id": "x", "type": "start", "next": {"done": ["y"]}}, {"id": "y", "type": "message", "next": {"done": ["w", "z"]}},
                          {"id": "w", "type": "all", "next": {"done": ["y"]}}, {"id": "z", "type": "success"})", "w")); // boucle

        // Étape retirée (éditeur) : ses liens partent, les autres visent toujours la bonne étape.
        auto edited = Game::MissionFile::Parse(Wrap(TwoGroups));
        CHECK(edited.has_value());
        const auto leads = [&](std::string_view from, std::string_view to) { return edited->Leads(edited->FindStep(from), edited->FindStep(to)); };
        CHECK(leads("s1", "d1") && leads("a", "d1") && !leads("d1", "s1") && leads("a", "a"));
        edited->RemoveStep(edited->FindStep("s1"));
        CHECK(edited->steps.size() == 9 && edited->FindStep("s1") < 0 && !leads("a", "d1") && leads("a", "s2"));
        return true;
    }

    // Une station, un donneur dont la mission est un fichier du dossier temporaire, un joueur.
    struct World
    {
        std::filesystem::path folder = std::filesystem::temp_directory_path() / "flux-missions";
        Simulation simulation;
        std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        Entity giver = NullEntity;
        Entity player = NullEntity;

        World() {
            std::filesystem::create_directories(folder);
            Project project;
            project.assetsDirectory = folder;
            simulation.SetProject(project);
            const Entity station = scene.CreateEntity("Station");
            scene.Add<ShipComponent>(station, ShipComponent{.maxSpeed = 0.0f, .fallsWithoutPilot = false});
            giver = scene.CreateEntity("Donneur", station);
            scene.Add<Game::MissionGiverComponent>(giver).mission = "essai.fluxmission";
            player = scene.CreateEntity("Joueur", station);
            scene.Add<CharacterComponent>(player);
            simulation.Start();
        }
        ~World() {
            simulation.Stop();
            Game::UnregisterSimulation(simulation);
            std::error_code ignored;
            std::filesystem::remove_all(folder, ignored);
        }

        void Write(std::string_view steps) const {
            std::ofstream(folder / "essai.fluxmission", std::ios::binary) << Wrap(steps);
        }
        void Step(int count = 1) {
            for (int i = 0; i < count; ++i) {
                simulation.Step(SimulationClock::StepSeconds);
            }
        }
        Game::MissionState& GetMissions() { return Game::GetPlayerState(scene, player).missions; }
        std::vector<Entity> GetGroup(std::string_view name) { return GetMissions().GetTracked()->FindGroup(name)->members; }
        int CountShips() { return static_cast<int>(scene.GetRegistry().view<const ShipComponent>().size()); }
    };

    bool Course() {
        World world;
        // Fichier absent ou abîmé : refusé avec un message, rien n'apparaît.
        CHECK(!Missions::Accept(world.simulation, world.player, world.giver) && !world.GetMissions().message.empty());
        world.Write(R"({"id": "x", "type": "start"})");
        CHECK(!Missions::Accept(world.simulation, world.player, world.giver) && !world.GetMissions().GetTracked());

        // Les deux groupes, dans n'importe quel ordre, puis la prime.
        world.Write(TwoGroups);
        CHECK(Missions::Accept(world.simulation, world.player, world.giver));
        CHECK(world.GetGroup("un").size() == 2 && world.GetGroup("deux").size() == 1);
        // Le même fichier chez un autre donneur : pas deux fois dans la liste.
        const Entity twin = world.scene.CreateEntity("Jumeau", world.scene.GetParent(world.giver));
        world.scene.Add<Game::MissionGiverComponent>(twin).mission = "essai.fluxmission";
        CHECK(!Missions::Accept(world.simulation, world.player, twin) && world.GetMissions().active.size() == 1);
        world.scene.DestroyEntity(world.GetGroup("deux")[0]);
        world.Step();
        CHECK(world.GetMissions().GetTracked() && Game::Wallet::GetCredits(world.scene, world.player) == 0);
        const std::optional<Math::WorldPosition> warp = Game::GetPlayerState(world.scene, world.player).navigation.objective;
        CHECK(warp && std::abs(Math::Length(Math::Delta(*warp, Math::WorldPosition{})) - 4000.0) < 1.0); // vers celui qui reste
        for (const Entity enemy : world.GetGroup("un")) {
            world.scene.DestroyEntity(enemy);
        }
        world.Step();
        CHECK(!world.GetMissions().GetTracked() && Game::Wallet::GetCredits(world.scene, world.player) == 1200);
        CHECK(!Game::GetPlayerState(world.scene, world.player).navigation.objective);

        // Trop tard : échec, les ennemis repartent, rien n'est payé.
        const int before = world.CountShips();
        CHECK(Missions::Accept(world.simulation, world.player, world.giver) && world.CountShips() == before + 3);
        world.Step(70);
        CHECK(!world.GetMissions().GetTracked() && world.CountShips() == before);
        CHECK(world.GetMissions().message.find("échouée") != std::string::npos);
        CHECK(Game::Wallet::GetCredits(world.scene, world.player) == 1200);

        // La première arrivée arrête l'autre branche : seule la minuterie courte paie.
        world.Write(R"({"id": "a", "type": "start", "next": {"done": ["court", "long"]}},
            {"id": "court", "type": "timer", "settings": {"seconds": 0.1}, "next": {"done": ["un"]}},
            {"id": "long", "type": "timer", "settings": {"seconds": 0.3}, "next": {"done": ["un"]}},
            {"id": "un", "type": "first", "next": {"done": ["paye"]}},
            {"id": "paye", "type": "pay", "settings": {"reward": 100}, "next": {"done": ["repos"]}},
            {"id": "repos", "type": "timer", "settings": {"seconds": 0.5}, "next": {"done": ["fin"]}},
            {"id": "fin", "type": "success"})");
        CHECK(Missions::Accept(world.simulation, world.player, world.giver));
        world.Step(12);
        CHECK(world.GetMissions().GetTracked());
        const Game::ActiveMission& mission = *world.GetMissions().GetTracked();
        CHECK(mission.steps[static_cast<std::size_t>(mission.graph->FindStep("long"))].status == Game::MissionStepState::Status::Stopped);
        world.Step(40);
        CHECK(!world.GetMissions().GetTracked() && Game::Wallet::GetCredits(world.scene, world.player) == 1300);
        return true;
    }

    // Les ennemis n'existent que si un joueur vient : en warp vers eux ou par ses propres moyens.
    bool Approach() {
        World world;
        world.Write(R"({"id": "a", "type": "start", "next": {"done": ["s"]}},
            {"id": "s", "type": "spawn", "settings": {"group": "loin", "count": 3, "distance": 500000}, "next": {"done": ["d"]}},
            {"id": "d", "type": "destroy", "settings": {"group": "loin"}, "next": {"done": ["fin"]}},
            {"id": "fin", "type": "success"})");
        Scene& scene = world.scene;
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Add<ShipComponent>(ship, ShipComponent{.fallsWithoutPilot = false});
        scene.Add<Game::WarpDriveComponent>(ship);
        scene.SetParent(world.player, ship);
        const int before = world.CountShips();
        const auto present = [&] { return world.CountShips() - before; };
        constexpr int Check = 20; // pas : un peu plus que GroupCheckInterval

        CHECK(Missions::Accept(world.simulation, world.player, world.giver));
        world.Step(Check);
        Game::MissionState& missions = world.GetMissions();
        const auto describe = [&] {
            const Game::ActiveMission& mission = *missions.GetTracked();
            const auto step = static_cast<std::size_t>(mission.graph->FindStep("d"));
            return mission.graph->steps[step].node->Describe(scene, mission, mission.steps[step], {});
        };
        // Personne : la mission continue, et son repère montre déjà le lieu.
        CHECK(present() == 0 && missions.GetTracked()->groups[0].away == 3);
        CHECK(describe() && describe()->text == "0/3 ennemis détruits" && std::abs(describe()->distance - 500000.0) < 1.0);

        // Warp lancé vers le lieu, puis annulé.
        const Math::WorldPosition area = missions.GetTracked()->groups[0].area;
        const auto check = [&] { // sans pas de simulation : le warp ferait partir le vaisseau
            Game::MissionRun run{.simulation = world.simulation, .player = world.player, .mission = missions.active[0]};
            return Missions::UpdateGroup(run, missions.active[0].groups[0]).value_or(false);
        };
        Game::WarpDriveComponent& warp = scene.Get<Game::WarpDriveComponent>(ship);
        warp.target = area;
        warp.stage = Game::WarpStage::Charging;
        CHECK(check() && present() == 3 && !check());
        // De loin, le repère reste sur la zone même si les ennemis bougent ; sur place, il montre le plus proche.
        const Entity patrol = missions.active[0].groups[0].members[0];
        scene.Get<TransformComponent>(patrol).position.z += 3000.0;
        const auto far = describe();
        CHECK(far && !far->enemy && far->marker && Math::Length(Math::Delta(*far->marker, area)) == 0.0
              && std::abs(far->distance - 500000.0) < 1.0);
        const auto near = missions.active[0].graph->steps[2].node->Describe(scene, missions.active[0], missions.active[0].steps[2],
                                                                           scene.GetWorldPosition(patrol));
        CHECK(near && near->enemy && near->distance < 1.0);
        scene.Get<Game::WarpDriveComponent>(ship).stage = Game::WarpStage::Off;
        CHECK(check() && present() == 0);

        // Sur place, sans warp : un détruit, puis tout le monde repart ; il en reste deux, et la sauvegarde le sait.
        const auto move = [&](double distance) {
            scene.Get<TransformComponent>(ship).position = {0.0, 0.0, -distance};
        };
        move(470000.0);
        world.Step(Check);
        CHECK(present() == 3);
        scene.DestroyEntity(world.GetGroup("loin")[0]);
        move(430000.0); // au-delà de AppearDistance, en deçà de VanishDistance : ils restent
        world.Step(Check);
        CHECK(present() == 2 && describe()->text == "1/3 ennemis détruits");
        move(0.0);
        world.Step(Check);
        CHECK(present() == 0 && missions.GetTracked()->groups[0].away == 2 && describe()->text == "1/3 ennemis détruits");
        const std::string saved = Missions::Save(scene, missions);
        world.GetMissions() = {};
        Missions::Load(world.simulation, world.player, saved);
        CHECK(missions.GetTracked() && missions.GetTracked()->groups[0].away == 2);
        move(500000.0);
        world.Step(Check);
        CHECK(present() == 2);
        for (const Entity enemy : world.GetGroup("loin")) {
            scene.DestroyEntity(enemy);
        }
        world.Step();
        CHECK(missions.active.empty() && missions.history.size() == 1);
        return true;
    }

    // Missions accomplies : gardées par la sauvegarde et envoyées au client ; ni les échecs ni les abandons.
    bool History() {
        World world;
        Game::MissionState& missions = world.GetMissions();
        world.Write(R"({"id": "a", "type": "start", "next": {"done": ["prime"]}},
            {"id": "prime", "type": "pay", "settings": {"reward": 700}, "next": {"done": ["fin"]}}, {"id": "fin", "type": "success"})");
        CHECK(Missions::Accept(world.simulation, world.player, world.giver) && missions.active.empty() && missions.history.size() == 1);
        const Game::CompletedMission done = missions.history.front();
        CHECK(done.title == "Essai" && done.giver == "Donneur" && done.paid == 700 && done.time > 0);

        const std::string saved = Missions::Save(world.scene, missions);
        const auto update = Missions::TakeUpdate(world.scene, missions);
        missions = {};
        Missions::Load(world.simulation, world.player, saved);
        CHECK(missions.history == std::vector{done});
        missions = {};
        CHECK(update && Missions::ReadUpdate(world.scene, world.player, *update) && missions.history == std::vector{done});
        // Abîmé : oublié, sans rien casser.
        missions = {};
        Missions::Load(world.simulation, world.player, R"({"missions": [], "history": [3]})");
        CHECK(missions.history.empty());

        for (std::size_t i = 0; i < Missions::MaxHistory + 5; ++i) {
            CHECK(Missions::Accept(world.simulation, world.player, world.giver));
        }
        CHECK(missions.history.size() == Missions::MaxHistory);
        world.Write(TwoGroups);
        CHECK(Missions::Accept(world.simulation, world.player, world.giver));
        Missions::AbandonAll(world.simulation, world.player);
        CHECK(missions.history.size() == Missions::MaxHistory && missions.history.back().paid == 700);
        return true;
    }

    bool Saves() {
        World world;
        world.Write(TwoGroups);
        CHECK(Missions::Accept(world.simulation, world.player, world.giver));
        world.scene.DestroyEntity(world.GetGroup("un")[0]);
        world.Step(10);
        const std::string saved = Missions::Save(world.scene, world.GetMissions());
        const auto reload = [&](std::string_view data) {
            world.GetMissions() = {};
            Missions::Load(world.simulation, world.player, data);
            return world.GetMissions().GetTracked() != nullptr;
        };
        CHECK(reload(saved));
        const Game::MissionGroup* group = world.GetMissions().GetTracked()->FindGroup("un");
        CHECK(group && group->total == 2 && group->members.size() == 1);
        CHECK(Missions::Save(world.scene, world.GetMissions()) == saved);
        CHECK(Game::GetPlayerState(world.scene, world.player).navigation.objective.has_value());

        // Textes abîmés : la mission est oubliée, sans rien casser.
        CHECK(!reload("{") && !reload("rien") && !reload(R"({"giver": 3})"));
        CHECK(!reload(R"({"giver": ")" + world.scene.GetId(world.giver).ToString() + R"(", "steps": {"a": 1}})"));
        // Étapes toutes renommées depuis : oubliée, ses ennemis repartent.
        world.Write(R"({"id": "z", "type": "start", "next": {"done": ["y"]}}, {"id": "y", "type": "success"})");
        const int before = world.CountShips();
        CHECK(!reload(saved) && world.CountShips() == before - 2);

        // Sauvegarde d'avant les graphes : le donneur et ses ennemis.
        world.scene.Get<Game::MissionGiverComponent>(world.giver).mission.clear();
        const Entity enemy = world.scene.CreateEntity("Pirate");
        CHECK(reload(world.scene.GetId(world.giver).ToString() + " " + world.scene.GetId(enemy).ToString()));
        CHECK(world.GetGroup("ennemis").size() == 1);
        world.Step();
        CHECK(world.GetMissions().GetTracked());
        world.scene.DestroyEntity(enemy);
        world.Step();
        CHECK(!world.GetMissions().GetTracked() && Game::Wallet::GetCredits(world.scene, world.player) == 5000);
        return true;
    }

    // Les missions du projet se lisent et peuvent se jouer.
    bool ProjectMissions() {
        int count = 0;
        for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(FLUX_GAME_ASSETS) / "Missions")) {
            if (entry.path().extension() != ".fluxmission") {
                continue;
            }
            std::ifstream file(entry.path(), std::ios::binary);
            const std::string text{std::istreambuf_iterator<char>(file), {}};
            const auto graph = Game::MissionFile::Parse(text);
            CHECK(graph.has_value() && Game::FindMissionProblems(*graph).empty());
            ++count;
        }
        CHECK(count > 0);
        return true;
    }

    // Demandes de la fenêtre et copie envoyée au client d'un serveur (la même scène joue les deux rôles).
    bool Network() {
        World world;
        world.Write(TwoGroups);
        world.Step();
        Game::MissionState& missions = world.GetMissions();
        CHECK(Missions::TakeUpdate(world.scene, missions).has_value()); // le premier envoi, même sans mission
        world.Step(3);
        CHECK(!Missions::TakeUpdate(world.scene, missions)); // rien de neuf : rien à envoyer

        // Fenêtre fermée : un client ne peut rien accepter.
        missions.request = Game::MissionRequest{Game::MissionRequest::Kind::Accept};
        world.Step();
        CHECK(!missions.GetTracked() && !missions.request);

        // Devant le donneur : la fenêtre s'ouvre, la mission s'accepte.
        const auto open = [&] {
            const auto offer = Missions::LoadGraph(world.simulation, world.giver);
            missions.window = world.giver;
            missions.offer = offer.value_or(nullptr);
            missions.changed = true;
        };
        open();
        const auto window = Missions::TakeUpdate(world.scene, missions);
        CHECK(window.has_value());
        missions = {};
        CHECK(Missions::ReadUpdate(world.scene, world.player, *window));
        CHECK(missions.window == world.giver && missions.offer && missions.offer->title == "Essai" && !missions.GetTracked());
        // Joué ici : la réponse de la fenêtre doit trouver le donneur encore ouvert au pas suivant.
        Missions::AnswerWindow(missions, {Game::MissionRequest::Kind::Accept}, false);
        world.Step();
        CHECK(missions.GetTracked() && missions.window == NullEntity);
        // Abandonner depuis la fenêtre la ferme aussi ; puis la mission se reprend.
        open();
        Missions::AnswerWindow(missions, {Game::MissionRequest::Kind::Abandon, missions.tracked}, false);
        world.Step();
        CHECK(missions.active.empty() && missions.window == NullEntity);
        open();
        Missions::AnswerWindow(missions, {Game::MissionRequest::Kind::Accept}, true); // client : fermée sans attendre le serveur
        CHECK(missions.request && missions.window == NullEntity);
        missions.request.reset();
        open();
        Missions::AnswerWindow(missions, {Game::MissionRequest::Kind::Accept}, false);
        world.Step();
        CHECK(missions.GetTracked() && missions.window == NullEntity);

        // Mission en cours : même graphe, mêmes étapes, mêmes ennemis chez le client.
        world.scene.DestroyEntity(world.GetGroup("un")[0]);
        const std::string saved = Missions::Save(world.scene, missions);
        const auto running = Missions::TakeUpdate(world.scene, missions);
        CHECK(running.has_value() && !Missions::TakeUpdate(world.scene, missions));
        const std::uint32_t id = missions.tracked;
        missions = {};
        missions.request = Game::MissionRequest{Game::MissionRequest::Kind::Abandon, id}; // demandé pendant que la copie arrivait : gardé
        CHECK(Missions::ReadUpdate(world.scene, world.player, *running));
        CHECK(missions.request && missions.GetTracked() && Missions::Save(world.scene, missions) == saved);
        const Game::ActiveMission& copy = *missions.GetTracked();
        const auto step = static_cast<std::size_t>(copy.graph->FindStep("d1"));
        const auto objective = copy.graph->steps[step].node->Describe(world.scene, copy, copy.steps[step], {});
        CHECK(objective && objective->text == "1/2 ennemis détruits" && objective->marker);

        // Textes abîmés : la copie d'avant reste.
        for (const std::string_view bad : {"", "{", "[]", R"({"tracked": 1, "missions": [{}]})", R"({"window": "x", "offer": "y"})", R"({"tracked": 1, "missions": 3})"}) {
            CHECK(!Missions::ReadUpdate(world.scene, world.player, bad) && missions.GetTracked());
        }

        // L'abandon demandé retire la mission et ses ennemis, et part au client.
        const int before = world.CountShips();
        CHECK(Missions::ReadUpdate(world.scene, world.player, *running));
        world.Step();
        CHECK(!missions.GetTracked() && world.CountShips() == before - 2);
        const auto ended = Missions::TakeUpdate(world.scene, missions);
        CHECK(ended && ended->find("graph") == std::string::npos);

        // Un message ne part qu'une fois.
        missions.message = "Bravo";
        missions.messageSeconds = Missions::MessageSeconds;
        const auto message = Missions::TakeUpdate(world.scene, missions);
        CHECK(message && message->find("Bravo") != std::string::npos && !Missions::TakeUpdate(world.scene, missions));
        return true;
    }

    // Sans fichier : un ennemi à détruire, à cette distance.
    Game::MissionGiverComponent MakeGiver(float distance) {
        Game::MissionGiverComponent giver;
        giver.enemyCount = 1;
        giver.distance = distance;
        return giver;
    }

    // Plusieurs missions à la fois, une suivie : le warp mène à la sienne, et la suivante prend sa place.
    bool Several() {
        World world;
        std::vector<Entity> givers{world.giver};
        for (std::size_t i = 1; i <= Missions::MaxActive; ++i) {
            const Entity giver = world.scene.CreateEntity("Donneur", world.scene.GetParent(world.giver));
            world.scene.Add<Game::MissionGiverComponent>(giver) = MakeGiver(1000.0f * static_cast<float>(i));
            givers.push_back(giver);
        }
        world.scene.Get<Game::MissionGiverComponent>(world.giver) = MakeGiver(9000.0f);
        const int before = world.CountShips();
        for (std::size_t i = 0; i < Missions::MaxActive; ++i) {
            CHECK(Missions::Accept(world.simulation, world.player, givers[i]));
        }
        Game::PlayerStateComponent& state = Game::GetPlayerState(world.scene, world.player);
        Game::MissionState& missions = state.missions;
        const auto warp = [&] { return state.navigation.objective ? Math::Length(Math::Delta(*state.navigation.objective, {})) : 0.0; };
        CHECK(missions.active.size() == Missions::MaxActive && missions.GetTracked()->giver == givers[0]);
        CHECK(std::abs(warp() - 9000.0) < 1.0);
        // La même deux fois, ou une de trop : refusées.
        CHECK(!Missions::Accept(world.simulation, world.player, givers[1]));
        CHECK(!Missions::Accept(world.simulation, world.player, givers.back()));
        CHECK(world.CountShips() == before + static_cast<int>(Missions::MaxActive));

        missions.request = Game::MissionRequest{Game::MissionRequest::Kind::Track, missions.active[2].id};
        world.Step();
        CHECK(missions.GetTracked()->giver == givers[2] && std::abs(warp() - 2000.0) < 1.0);

        // Sauvegarde et réseau gardent toutes les missions et la suivie.
        const std::string saved = Missions::Save(world.scene, missions);
        const auto update = Missions::TakeUpdate(world.scene, missions);
        CHECK(update.has_value());
        missions = {};
        CHECK(Missions::ReadUpdate(world.scene, world.player, *update) && Missions::Save(world.scene, missions) == saved);
        CHECK(missions.GetTracked() && missions.GetTracked()->giver == givers[2]);
        missions = {};
        Missions::Load(world.simulation, world.player, saved);
        CHECK(missions.active.size() == Missions::MaxActive && Missions::Save(world.scene, missions) == saved);

        // Finir une mission non suivie ne change pas la suivie ; finir la suivie passe à la première qui reste.
        world.scene.DestroyEntity(missions.FindFrom(givers[0])->groups[0].members[0]);
        world.Step();
        CHECK(missions.active.size() == 4 && missions.GetTracked()->giver == givers[2] && !missions.FindFrom(givers[0]));
        world.scene.DestroyEntity(missions.GetTracked()->groups[0].members[0]);
        world.Step();
        CHECK(missions.active.size() == 3 && missions.GetTracked()->giver == givers[1] && std::abs(warp() - 1000.0) < 1.0);
        // Un numéro inconnu (client malveillant ou en retard) ne fait rien.
        missions.request = Game::MissionRequest{Game::MissionRequest::Kind::Abandon, 999};
        world.Step();
        missions.request = Game::MissionRequest{Game::MissionRequest::Kind::Track, 999};
        world.Step();
        CHECK(missions.active.size() == 3 && missions.GetTracked()->giver == givers[1]);
        Missions::AbandonAll(world.simulation, world.player);
        CHECK(missions.active.empty() && missions.tracked == 0 && !state.navigation.objective && world.CountShips() == before);
        return true;
    }

    // Ce que montre le journal : étapes dans l'ordre de la partie, minuterie visible si elle a un texte.
    bool Journal() {
        const auto graph = Game::MissionFile::Parse(Wrap(R"({"id": "fin", "type": "success"},
            {"id": "delai", "type": "timer", "settings": {"seconds": 75, "text": "Renforts"}, "next": {"done": ["fin"]}},
            {"id": "cache", "type": "timer", "settings": {"seconds": 5}, "next": {"done": ["delai"]}},
            {"id": "a", "type": "start", "next": {"done": ["cache"]}})"));
        CHECK(graph.has_value());
        CHECK((graph->GetOrder() == std::vector<int>{3, 2, 1, 0}));
        Game::MissionStepState state;
        state.seconds = 10.5;
        const auto timer = graph->steps[1].node->Describe({}, {}, state, {});
        CHECK(timer && timer->text == "Renforts : 1:05" && !timer->marker);
        CHECK(graph->steps[1].node->Summarize(*graph) == "Renforts : 1:15");
        CHECK(!graph->steps[2].node->Describe({}, {}, state, {}) && graph->steps[2].node->Summarize(*graph).empty());
        return true;
    }
}

bool RunMissionGraphTests() {
    return Files() && Course() && Saves() && Approach() && History() && Network() && Several() && Journal() && ProjectMissions();
}
