# Architecture de Flux

Vue technique d'ensemble du moteur (FluxEngine), de l'éditeur (FluxEditor) et du jeu Ars Solaris. Pour les règles de
travail, voir `CLAUDE.md` ; pour ce qui reste à faire, `Engine/ROADMAP.md` et `Editor/ROADMAP.md`.

## Les quatre exécutables

```
                 ┌──────────────────────────────┐
                 │         FluxSim.dll          │  scène, physique, planètes (CPU), modèles, journal
                 └──────────────────────────────┘     (aussi libFluxSim.so sous Linux : futur serveur)
                                ▲ lie
                 ┌──────────────┴───────────────┐
                 │        FluxEngine.dll        │  rendu, son, UI, fenêtre, entrées, Engine
                 └──────────────────────────────┘
                   ▲             ▲            ▲
                   │             │            │ lie
   ┌───────────────┴──┐   ┌──────┴──────┐  ┌──┴──────────────┐
   │ FluxEditor.exe   │   │ Ars Solaris │  │ FluxTests.exe   │
   │ panneaux, gizmo, │   │ lance le    │  │ tests de chaque │
   │ annuler, Jouer   │   │ projet      │  │ domaine         │
   └────────┬─────────┘   └──────┬──────┘  └─────────────────┘
            │ charge (copie,      │ charge
            │ rechargée à chaud)  │
            ▼                     ▼
          ┌──────────────────────────┐
          │     GameModule.dll       │  code du jeu : FluxRegisterGame / FluxUnregisterGame
          └──────────────────────────┘
```

- **FluxSim.dll** (`Sim/`) exporte ce qui porte `FLUX_SIM_API` : tout ce qu'un serveur sans rendu doit faire tourner.
  Jolt, cgltf, meshoptimizer, stb et nlohmann_json y restent privés ; EnTT est public (le jeu manipule la scène
  directement). Elle n'inclut jamais FluxEngine : la CI Linux la compile seule. Ses en-têtes internes partagés avec le
  rendu (semis des arbres, photométrie) sont visibles de FluxEngine par `Sim/src`.
  Le monde simulé y est une classe, `Simulation` (`Flux/Core/Simulation.hpp`) : scène, composants, physique,
  projectiles, pas fixe et systèmes du pas. `Engine` en possède une (`Engine::GetSimulation`) et la fait avancer ; le
  serveur en fait tourner une sans affichage.
- **FluxNet.dll** (`Net/`, aussi libFluxNet.so) : le réseau du client et du serveur, au-dessus de FluxSim, jamais du
  rendu. Interface courte (`Flux/Net/Server.hpp`, `Client.hpp`, `NetTypes.hpp`, `FLUX_NET_API`, détail en pimpl) ;
  GameNetworkingSockets (UDP chiffré, fiable ou non), protobuf et abseil y sont liés en statique, privés (chiffrement :
  BCrypt sous Windows, OpenSSL du système sous Linux). Une connexion n'existe pour le jeu qu'après une poignée de main
  où le client donne la version de FluxNet (`Net::ProtocolVersion`) et celle du protocole du jeu : le serveur refuse
  toute différence (`DisconnectReason::VersionMismatch`). Le premier octet de chaque message est son type : 0 est à
  FluxNet, 1 à 255 au jeu, sans octet ajouté. `Poll` rend les événements une fois par pas ; les messages reçus restent
  valables jusqu'au `Poll` suivant (lus sans copie).
- **FluxEngine.dll** (`Engine/`) exporte ce qui porte `FLUX_API` et lie FluxSim publiquement. Vulkan, FreeType,
  msdfgen, miniaudio et bc7enc restent privés : aucun en-tête public ne les expose.
- **Le code du jeu** est en deux bibliothèques statiques. `GameSim` (`Game/Sim/src`, FluxSim seule, compilée aussi
  sous Linux) est le jeu qui se simule : `Game::RegisterSimulation` enregistre ses composants, déclare ses actions
  (`CommandActions` de la `Simulation` : mêmes bits sur le client et le serveur) et ajoute ses systèmes au pas
  (`Simulation::AddSystem` : `Interaction` avant les sièges, `BeforePhysics` et `AfterPhysics` autour de la physique,
  `Reset` à chaque scène remplacée). Son état (navigation, mission en cours, armes du joueur, messages) est un
  `Game::SimState` par simulation, partagé par ses systèmes : aucun état global. Le moteur garde les briques
  (composants, `Projectiles::Update`), le jeu leur déroulement : missions (`Missions.cpp`, avec leur composant et leurs
  briques dans `MissionGiver.cpp`), IA de combat (`CombatAI.cpp`) et sa cible (`Combat.cpp`), amarrage et warp
  (`Docking.cpp`, `Warp.cpp`, touches L et J dans `Navigation.cpp`), armes, emports et points de vie (`Weapons.cpp`),
  armes du joueur (`PlayerWeapons.cpp`) et commandes du vaisseau (`Piloting.cpp`, données par
  `Simulation::SetPilotInput`). `GameClient` (`Game/Module/src`, avec FluxEngine) est ce que voit et touche le joueur :
  touches par défaut des actions (`Game.cpp`), ce qui suit l'image et non la simulation à l'étape `Frame` du moteur
  (après les pas et la caméra du joueur, avant le rendu), affichages à l'étape `Hud` (`FlightInfo.cpp`,
  `NavigationHud.cpp`, `MissionsHud.cpp`, `PlayerWeaponsHud.cpp`, qui lisent le `SimState` et ne changent la
  simulation que par les fonctions de GameSim), objets du panneau Placer de l'éditeur et aimant des armes
  (`PlaceItems.cpp`, `Engine::GetEditorExtensions`) : l'éditeur ne connaît pas les composants du jeu, ce qui évite qu'il
  lise une ancienne disposition après un rechargement à chaud.
- **GameModule.dll** lie GameClient et n'a que ses points d'entrée (`Game/Module/Dll`) ; FluxTests lie aussi GameClient
  (tests du jeu dans `Tests/src/Game`).
  L'éditeur charge une copie
  (`.hotreload/`) pour pouvoir recompiler la DLL pendant qu'il tourne. Le jeu a accès à tous les en-têtes publics du moteur ;
  leur empreinte (`EngineInterfaceId`, calculée par `cmake/WriteInterfaceId.cmake` à chaque compilation) est notée
  dans la DLL, et le moteur refuse une DLL compilée contre d'autres en-têtes (relancer l'éditeur).
- **Ars Solaris.exe** (cible CMake `Game`) n'a qu'un `main` d'une ligne : `Flux::GameStartup` (`Core/GameStartup.hpp`) lit le projet et les
  réglages du joueur (`GameSettings`, `Reglages.json` à côté de l'exe : fenêtre, plein écran, V-Sync, volume, panneau Moteur), crée
  le moteur avec, charge GameModule.dll (ou appelle le jeu lié dans l'exe, build monolithique), ouvre la scène de démarrage et lance `Engine::Run` ; à la fermeture, il relit
  ces réglages sur le moteur et réécrit le fichier (créé dès le premier lancement ; fermer la console arrête aussi la
  boucle proprement, `Platform::CatchConsoleClose`). Comme dans Unreal, le moteur possède la boucle et
  appelle le jeu (même boucle que le mode Jouer de l'éditeur, condition du rechargement à chaud).
- **ArsSolarisServer** (`Game/Server/`, Windows et Linux) : serveur sans rendu, qui ne lie que GameSim (statique) et
  FluxSim. `GameServer` charge le projet et une scène (`--projet`, `--scene`), enregistre le jeu simulé et avance la
  `Simulation` au rythme de `SimulationClock` (attente entre deux pas, `timeBeginPeriod(1)` sous Windows), jusqu'à
  Ctrl+C ou SIGTERM (`Platform::CatchConsoleClose`, dans FluxSim). `--pas N` simule N pas sans attendre ni réseau : la
  CI (ctest) le lance ainsi. Sinon il accueille les clients (FluxNet) sur le port UDP `--port` (27015 par défaut,
  `Game::DefaultServerPort`) ; la version du protocole du jeu est `Game::GameProtocolVersion` (`GameProtocol.hpp`,
  GameSim). « Ars Solaris.exe --serveur adresse[:port] » s'y connecte (`ServerConnection.cpp` de GameClient, qui lit
  la ligne de commande par `Platform::GetCommandLineArguments`) ; connexions, refus et déconnexions vont au journal des
  deux côtés. Réplication (`Flux/Scene/Replication.hpp`, FluxSim, sans réseau) : les champs marqués
  `ComponentBuilder::Replicated` forment un `Replication::Schema` dont l'empreinte est comparée à l'accueil ; le serveur
  prend un instantané tous les 2 pas (30 par seconde), l'écrit en binaire en ne gardant que ce qui a changé depuis le
  dernier instantané que le client a accusé (modèle de Quake 3), et envoie une fois en entier, en fiable, les entités
  créées pendant le jeu (`SceneSerializer::SaveEntity`). Le bouton « Rejoindre » d'une interface (fonction du jeu,
  `ServerConnection.cpp`) se connecte ; la `Simulation` du client est alors répliquée (`SetReplicated`) : `Step` ne
  simule plus et ne fait tourner que l'étape `Replication`, où le client charge la scène du serveur et y écrit l'état
  reçu, interpolé 100 ms en retard (`SnapshotReceiver`). Le client demande un personnage sous le nom tapé (`Join`) : le serveur l'instancie au point d'apparition (`SpawnPointComponent`, GameSim),
  répond par son identifiant (`PlayerEntity`) et le retire au départ ; le client envoie sa `PlayerCommand` à chaque
  pas (`Command`, non fiable, les 3 dernières répétées), que le serveur borne (`ReadCommand`) puis donne à
  `Simulation::SetPlayerCommand`. Pas de prédiction avant l'étape 7. Coupé, le monde reste figé derrière la fenêtre
  « Connexion perdue » ; « Quitter le serveur » rend la simulation au client et recharge la scène d'où il a rejoint.
- **Game.fluxproject** décrit le projet : nom, dossier `assets/`, scène de démarrage (les menus sont des interfaces des scènes). Les assets sont copiés à côté
  des exécutables (`bin/assets/`), serveur compris.
- Avec les préréglages de Visual Studio, exe, DLL, shaders et assets vont dans `Flux/bin/<préréglage>/` (le jeu prêt à
  lancer) ; `out/build/` garde les fichiers intermédiaires et `out/deps/` les dépendances téléchargées
  (`FLUX_OUTPUT_DIRECTORY`).

## Une image (`Engine::Run`)

1. Fenêtre : événements Win32, entrées clavier et souris.
2. FluxUI commence l'image (`UI::Context::BeginFrame`) ; la caméra suit le joueur ou vole librement (éditeur).
3. Si le jeu tourne et que la scène est prête : 0 à 4 pas fixes de 1/60 s (`SimulationClock`, le même que celui du
   futur serveur), selon le temps écoulé. Les touches enfoncées depuis le dernier pas sont retenues pour lui
   (`Input::Accumulate`) : une image sans pas n'en perd aucune, une image à deux pas ne la donne qu'au premier. Ce qui a
   bougé au dernier pas est ensuite dessiné entre sa place d'avant et d'après (`TransformInterpolation` écrit les places
   interpolées dans la scène pour l'image et remet l'état simulé avant le pas suivant). Chaque pas
   (`UpdateGameSystems`) :
   - commande du joueur (`PlayerCommand`, `SampleLocalCommand`) : les touches retenues, le manche et la vue, lus une
     seule fois ; les systèmes du moteur et du jeu ne lisent qu'elle (`Engine::GetPlayerCommand`), pour tourner tels
     quels sur un serveur qui recevra les commandes par le réseau (`IsActionDown` refusé pendant un pas) ;
   - changement de scène demandé, sauvegarde rapide, vue du cockpit ;
   - puis le pas de la simulation (`Simulation::Step`, sans rendu), décrit ci-dessous ; ensuite, le moteur tire les
     éclats d'impact des projectiles arrivés ;
   - systèmes du jeu à l'étape `Interaction` (ils peuvent prendre la touche Interagir : `ConsumeInteraction`) ;
   - sièges (`Seats::Update` : s'asseoir, se relever), puis vol des vaisseaux (`Ships::Update` : pilotage du
     vaisseau aux commandes avec les commandes du jeu, `Engine::SetPilotInput`, complétées du manche de la souris
     (pointeur virtuel de `PlayerCamera`, `Engine::GetSteerPointer` pour l'afficher) et de ce qui
     entoure le vaisseau ; moteurs des autres coupés) ;
   - physique (`PhysicsWorld::Update`, un pas) : personnages, objets simulés, vaisseaux, sol des planètes ;
   - projectiles, après la physique (les vaisseaux sont à leur place du pas) : ils avancent et touchent
     (`Projectiles::GuideMissiles`, `Update`) ;
   - systèmes du jeu à l'étape `AfterPhysics` : dégâts des projectiles arrivés (`Engine::GetProjectileHits`,
     `Game::Weapons::ApplyHits`), puis armes du joueur et des ennemis (`Game::Weapons::Update`, `CombatAI::Fire`), qui
     ajoutent leurs tirs à `Engine::GetProjectiles` ;
   - animation (`Animator::Update`), après la physique : paramètres des personnages posés, transitions des graphes
     suivies, animations pondérées écrites dans `AnimatorComponent::clips` (voir « Animation ») ;
   - puis la mise à jour du module du jeu.
4. Caméra suiveuse placée, son 3D (`AudioSystem::Update`), mise à jour de l'éditeur s'il y en a un, puis les orbites
   (`Orbits::Update` : objets placés autour du Soleil, aussi quand le jeu est arrêté).
5. Interface à l'écran : textes, images, interfaces `.fluxui`, affichage de pilotage, systèmes du jeu à l'étape `Hud`,
   version, panneau Moteur.
   Après une scène chargée en jeu, l'écran de chargement recouvre tout et le jeu attend (`Engine::IsLoading`) : la
   scène est quand même rendue, pour que les tuiles des planètes se calculent, jusqu'à ce que le rendu n'attende plus
   ni tuile, ni texture du sol, ni modèle pendant 10 images (`RenderTimings::planetPendingTiles`,
   `groundTexturesLoading`, `modelsLoading`). Son apparence est l'interface `.fluxui` du jeu (`loadingInterface` du
   projet), qui lit la valeur « Avancement du chargement ».
6. Rendu (`Renderer::BeginFrame` qui attend le GPU, `Render` qui prépare et enregistre l'image, `EndFrame` qui la
   présente), puis actions des interfaces, changement de scène et sauvegarde rapide (F8 / F9, `Engine::RunQuickSave`)
   en fin d'image.

`Engine` orchestre l'image ; le détail est dans des classes privées de `Engine/src/Core` qu'elle possède (pointeurs
vers des types seulement déclarés dans `Engine.hpp`, pour que les changer ne recompile ni l'éditeur ni le jeu) :
`PlayerCamera` (caméra qui suit le personnage, vue cockpit, vue extérieure), `QuickSave` (fichiers de la sauvegarde
rapide, données des systèmes du jeu), `InterfaceBindings` (valeurs liées, fonctions et actions des boutons),
`Notice`
(message court en haut de l'écran), `LoadingScreen` et `EnginePanel` (temps d'image et panneau
Moteur). Elles passent par l'interface publique d'`Engine` (`GetScene`, `GetPhysics`...) ou reçoivent ce qu'il leur
faut en argument.

`JobSystem` (`Core`) : fils de travail pour le travail court de chaque image, un par cœur moins un. Une file par fil,
vol de tâches entre fils, et le fil qui attend un lot (`Wait`) exécute des tâches au lieu de dormir. Aucune
allocation par tâche (case fixe de 48 octets, captures copiables seulement). Le travail long (lecture des modèles,
compression des textures) garde ses propres fils, pour ne jamais retenir une image. Jolt a encore son propre
groupe de fils. `Engine` possède le `JobSystem` (privé au moteur) et le donne au `Renderer`, qui s'en sert pour préparer les
entités (`MeshRenderer::ComputeEntity`) et enregistrer les passes.

## Rendu

Couches, de la plus haute à la plus basse :

```
Renderer           l'image : périphérique, interface, rythme des images, mesures (CPU, attentes) ; une liste de
│                  vues de rendu (RenderView : renderers, graphe, textures et historiques d'une scène vue par
│                  une caméra), la première compose la fenêtre
├─ RenderGraph     passes et étapes avec leurs lectures et écritures, vérifiées une fois (Compile) puis jouées à
│                  chaque image ; repère de plantage GPU et heure du GPU (panneau Moteur ouvert) par étape
│                  ; joué en deux temps : préparation et barrières prévues sur un fil (Prepare, PlanTextures),
│                  puis groupes de passes enregistrés en parallèle (CommandList::Fork, JobSystem)
│                  ; étapes des passes lourdes (scène, ombres) chacune dans une liste secondaire (BeginParallel)
├─ MeshRenderer    modèles, tuiles de planète, ombres, lumières, données par image
├─ PlanetRenderer  choix des tuiles du quadtree ; PlanetTileCompute : relief calculé par le GPU
├─ SkyRenderer     ciel (nébuleuse cuite une fois dans une texture cube), soleil, air de la planète proche
├─ EnvironmentRenderer reflets (cube HDR préfiltré GGX par niveau de rugosité) et lumière ambiante (cube
│                  d'irradiance) tirés du ciel par le GPU, refaits seulement quand le ciel change
├─ ReflectionProbes sondes de reflets fixes : la scène capturée en cube par MeshRenderer, préfiltrée comme le
│                  ciel, lue avec parallaxe de boîte ; refaite seulement quand elle ou l'éclairage change
├─ ExposureRenderer exposition automatique : histogramme de la lumière par le GPU, adaptation de l'œil par le CPU
├─ ThrusterRenderer flammes des réacteurs : volume lumineux calculé au pixel dans une boîte, mélange additif
├─ TracerRenderer  traçantes des projectiles : bandes face à la caméra, un seul appel de dessin, mélange additif
├─ OverlayRenderer FluxUI : texte MSDF, formes SDF, images
├─ WorldScreenRenderer écrans de la scène : interface dans une texture à mips, image émissive d'un rectangle
├─ ModelCache      modèles glTF chargés une fois (GpuModel), lus et rangés (PrepareModel) sur deux fils à part
│                  (ModelLoader), envoyés au GPU un par image ; géométrie dans des pages partagées (GeometryPage,
│                  RangeAllocator), images et matériaux en tables (groupe 2)
├─ OcclusionCulling entités cachées écartées par le GPU (Culling.slang, pyramide de profondeur)
└─ RHI             Device, Buffer, Texture, Sampler, BindGroup, Pipeline, CommandList (interfaces virtuelles)
   └─ Vulkan       seul backend aujourd'hui (volk, vk-bootstrap, VMA)
```

Le RHI a un en-tête par interface, rangé avec les en-têtes publics (`include/Flux/Renderer/RHI/Buffer.hpp`, `Texture.hpp`, `BindGroup.hpp`, `Pipeline.hpp`,
`CommandList.hpp`, `Upscaler.hpp`, `Device.hpp`) et ses énumérations et petits types valeur dans `RHITypes.hpp`, en
C++ pur ; `RHI.hpp` les inclut tous. Ses classes ne portent pas `FLUX_API` : seul le moteur s'en sert pour l'instant. Le
backend Vulkan, privé (`src/Renderer/RHI/Vulkan`, il inclut volk), a un fichier par bloc : `VulkanInstance` (instance, validation),
`VulkanSurface` (surface de la fenêtre), `VulkanAdapter` (choix du GPU et de ses fonctions facultatives),
`VulkanDevice` (device logique, files, allocateur, `ImmediateSubmit`), `VulkanSwapchain` (images, acquisition,
présentation), `VulkanFrames` (ressources de chaque image en vol), `VulkanCommandBatch` (command buffers d'une
soumission : la liste principale coupée à chaque `CommandList::Fork`, les listes parallèles entre ses morceaux, un pool
par command buffer pour qu'un fil remplisse chacun ; aussi les listes secondaires des passes de dessin
parallèles, prises sous verrou), `VulkanTimestamps` (heures du GPU),
`VulkanCrashMarkers` (diagnostic de plantage), `VulkanTransfer` (envois) ; puis une classe `Rhi*` par interface
(`VulkanRhiBuffer`, `VulkanRhiTexture`, `VulkanRhiBindGroup`, `VulkanRhiPipeline`, `VulkanRhiCommandList`,
`VulkanRhiDevice` : création des ressources, et `VulkanRhiDeviceFrames.cpp` : images et soumissions). Les conversions
entre types du RHI et de Vulkan sont toutes dans `VulkanTypes`.

Le graphe de rendu (`Renderer/RenderGraph`) est décrit une fois par vue dans `RenderView::BuildGraph` (`Renderer.cpp`) : calculs du GPU
(tuiles, arbres, objets cachés), tables de l'air, nébuleuse du ciel, ombres, G-buffer (modèles opaques, arbres, herbe, sol), litière et décalcomanies posées dessus, occlusion ambiante GTAO, ombres de contact, puis leur éclairage en compute, scène HDR (fond du ciel, océan), nuages en demi-résolution (pleine vus d'orbite)
(marche, historique, composition), transparents, masque réactif (en FSR), pyramide de profondeur, anticrénelage ou FSR
(mouvement complet puis agrandissement), bloom, image finale (scène, grille, interface). Chaque passe
déclare ce qu'elle lit et écrit : `Compile` refuse une lecture qui précède toute écriture de l'image (sauf ce qui est
gardé de l'image précédente ou rempli par le CPU). Le panneau Moteur affiche une ligne par passe et par étape, sans
liste à tenir à part.

Barrières des textures : chaque texture du RHI retient son dernier usage (rien, cible de couleur, cible de profondeur,
lue par les shaders) ; `CommandList::UseTextures` passe à un nouvel usage en une barrière pour tout le lot. Le graphe
l'appelle avant chaque passe pour les textures déclarées (`AddTexture`) : lues, ou écrites (couleur ou profondeur selon
le format), contenu jeté pour une texture de l'image. `BeginRenderPass`/`EndRenderPass` ne changent plus aucun layout,
sauf celui de l'image de la swapchain. Les textures internes d'une passe (niveaux du bloom, historique effacé à la
première image) sont préparées par la passe elle-même avec `UseTextures`. Les buffers gardent la barrière globale de
calcul (`ComputeBarrier`), qui ne vise que les lecteurs demandés (`ComputeReaders` : calculs, dessins, CPU ; le CPU
coûte une réécriture du L2 en mémoire). Barrières différées : la liste de commandes Vulkan garde textures et barrières
mémoire en attente et les envoie en un seul `vkCmdPipelineBarrier2` avant la commande suivante (passe, `Dispatch`,
copie) ou la fin du command buffer : la fin d'une passe et le début de la suivante ne vident les caches qu'une fois.

Textures de travail : l'image HDR de la scène, son mouvement, sa profondeur, l'historique de l'anticrénelage et la
profondeur de l'image finale sont créés par le graphe (`RenderGraph::CreateTexture`) à la taille de rendu (la scène :
la vue 3D, ou moins quand FSR l'agrandit), de la vue 3D (l'historique, que FSR écrit aussi) ou de la fenêtre, et
recréés quand elle change (`ResizeTextures`, qui dit s'il faut refaire les groupes : `PostRenderer::Bind`).
L'historique (`Lifetime::Previous`) a deux exemplaires : une passe lit le dernier écrit et écrit l'autre, qui devient le
dernier écrit, sans échange à la main. Seuls les niveaux du bloom restent créés par `PostRenderer` (leur nombre dépend
de la taille). Pas de partage de mémoire entre textures (aliasing) : presque toutes vivent de la scène à l'image finale,
seule celle du mouvement pourrait prêter la sienne au bloom, une dizaine de Mo en 1440p.

Les envois vers la mémoire vidéo (buffers remplis, textures et leurs mipmaps) n'attendent pas le GPU
(`Vk::Transfer`, `Renderer/RHI/Vulkan/VulkanTransfer`). Les copies partent sur la file de transfert dédiée quand la carte
en a une (moteur de copie des Radeon et des GeForce), sinon sur la file graphique par le même chemin
(`FLUX_TRANSFER_QUEUE=0` force ce repli). Les données passent par un anneau d'envoi de 64 Mo mappé en permanence ; un
envoi de plus de 32 Mo a son propre buffer, rendu dès sa copie finie. Un lot de copies part dès 32 Mo, ou avec
l'image suivante. Chaque file est un `Vk::Queue` (`VulkanQueue`) qui possède un sémaphore timeline et le signale à
chaque soumission ; la file graphique appartient à `Vk::Device`, celle de transfert à `Vk::Transfer`, et une file de
calcul asynchrone prendra la même forme. Ces timelines ordonnent les files : l'image attend les copies qui la précèdent, et une
copie dans un buffer déjà en service (`WriteBuffer`) attend les images déjà soumises (elles lisent peut-être ce
qu'elle réécrit). Le timeline graphique sert aussi d'attente des images en vol (`Vk::Frames` garde la
valeur de chaque image) : pas de fence. Les command buffers d'envoi et de `ImmediateSubmit` sont réutilisés par un
`Vk::CommandRecycler` dès que leur file a atteint leur valeur. Les pipelines reçoivent le SPIR-V directement
(`VK_KHR_maintenance5`, sans `VkShaderModule`) ; sans l'extension, un module temporaire (`FLUX_INLINE_SHADERS=0` force ce repli). Les buffers sont partagés entre les deux files (`VK_SHARING_MODE_CONCURRENT`) ; les images changent
de file par un transfert de propriété (partagées, elles perdraient leur compression DCC sur Radeon) et leurs mipmaps
sont calculés par la file graphique (le blit est interdit sur une file de transfert). Sans fenêtre (tests, calculs),
les envois sont soumis et attendus tout de suite, comme `RHI::Device::Submit`.

Les gros envois sont asynchrones (`BeginAsyncUploads` / `EndAsyncUploads`) : leurs copies forment un lot à part, que
la prochaine image n'attend pas. Leur partie graphique (prise des images, mipmaps) part avec la première soumission
qui suit la fin des copies, relevée sans attendre (`vkGetSemaphoreCounterValue`) ; le numéro rendu dit ensuite quand
les ressources peuvent servir (`IsUploadReady`). Les fils de lecture des modèles (`ModelLoader`) rangent eux-mêmes les
pixels dans une mémoire d'envoi (`CreateStagingBuffer`, sûre entre fils grâce à VMA), copiée telle quelle dans les
textures : le fil principal n'enregistre plus que les commandes. Ils compressent aussi les images en BC7 avec leurs
mips (`Assets/TextureCache`, fichiers gardés dans `bin/Cache/Modeles/` sous une empreinte des pixels). Une ressource remplacée (modèle rechargé, textures du
sol) est confiée à `RHI::Device::Retire`, appelée quand les images en vol et les copies en cours sont finies (marques
des deux sémaphores timeline), au début d'une image suivante : plus de `WaitIdle` au rechargement. Les places d'un
modèle dans les pages de géométrie et les tables ne sont rendues qu'à ce moment-là, si bien qu'une place neuve s'écrit
sans attendre les images en vol (`WriteBuffer(..., inUse = false)`).

Les modèles sont rangés au chargement (`PrepareModel`, `Assets/Model.cpp`) pour se dessiner en peu d'appels quelle
que soit la façon dont ils ont été modélisés : matériaux identiques (tout sauf le nom) réunis, une primitive par
matériau, et des primitives d'ombre qui réunissent tous les opaques sans seuil d'alpha d'une même sorte de faces (les
ombres n'ont pas besoin du matériau). Un modèle fixe de plus de 32 m est découpé en blocs de 16 m (`ModelClusterSize`,
selon le centre de chaque triangle), chacun avec sa boîte : `MeshRenderer` les écarte un par un du champ et des
cascades (`ClusterDraw`), une station n'est dessinée que là où on la voit.

Matériaux multicouches (`Assets/LayeredMaterial.hpp`) : la liste voisine d'un modèle (`Raie.materiaux.json`) branche
un fichier `.fluxmat` sur un matériau du glTF par son nom, avant `PrepareModel` (qui réunit les matériaux identiques et
perd les noms). Le fil de lecture (`ModelLoader`) assemble les images de chaque couche en deux (couleur et hauteur ;
normale, rugosité, métal) ; `ModelCache` range les couches dans leur table (groupe 2, `MaterialLayerData`) et relit le
modèle quand la liste, un `.fluxmat` ou une image change. Le shader les pose sur le matériau avant le G-buffer
(`ApplyMaterialLayers`, `Mesh.slang`) : le G-buffer et l'éclairage ne savent rien des couches.

Décalcomanies (`DecalComponent`, `DecalRenderer`, `Decal.slang`) : boîtes projetées après le G-buffer, toutes en un
appel. Une passe copie d'abord les normales et la sorte de matière (on ne lit pas une cible qu'on écrit, et des normales
en octaèdre ne se mélangent pas) ; la passe des boîtes mélange couleur, métal et rugosité (masque d'écriture sur ces
deux canaux) et réécrit les normales avec le relief. Leurs images vont dans la table des images des modèles.

Chaque primitive d'un modèle fixe est ensuite découpée en paquets de triangles voisins (`ModelMeshlet`, 64 sommets
et 124 triangles au plus, meshoptimizer), première étape du rendu des modèles piloté par le GPU. Un paquet porte sa
sphère et le cône de ses normales (écarté de dos si `dot(centre − caméra, axe) ≥ coupure × distance + rayon` ; coupure
2 pour les faces doubles : jamais). Ses triangles sont écrits deux fois : à la suite dans `ModelData::indices` (les
indices de la primitive sont rangés paquet par paquet, ses plages et celles des ombres ne changent pas), pour le chemin
par les sommets, et en indices locaux sur 8 bits vers `meshletVertices` (`meshletTriangles`, complété à 4 octets par
paquet), pour les mesh shaders. Un modèle animé n'est pas découpé : ses sommets bougent, sphères et cônes ne tiendraient
pas.

Quand le GPU a les mesh shaders, `ModelCache` envoie aussi les paquets dans la page de géométrie (`GpuMeshlet`, puis
leurs sommets en indices de la page et leurs triangles, 4 par mot de 32 bits), et `MeshRenderer` dessine les primitives
opaques des modèles fixes par `shaders/ModelMesh.slang` au lieu de `vertexMain` : le CPU écrit une tâche (`MeshTask`)
pour 32 paquets d'une primitive d'une entité, rangées par pipeline et par page (un `DrawMeshTasks` chacun, groupe 3 :
sommets et paquets de la page) ; chaque tâche teste ses paquets (champ, cône des normales si l'échelle est uniforme,
pyramide de profondeur de l'image précédente, `MeshCulling.slang` partagé avec le sol) et le mesh shader dessine les
restants avec `MovingOutput` et les mêmes programmes de pixel. Le GPU compte les paquets dessinés dans un buffer relu
sans remise à zéro (écart entre deux lectures). Sans mesh shaders, ou pour les ombres et les transparents, les modèles
restent dessinés primitive par primitive (lots indirects, test des entités cachées).

Ordre des passes dans une image (2 images en vol, `RHI::FramesInFlight`) :

1. Préparation sur le CPU : ciel et soleil (direction de la caméra vers le `SunComponent` s'il y en a un, sinon
   hauteur et direction réglées dans le Ciel), objets visibles (élimination hors champ), tuiles de planète choisies,
   transparents triés de loin à près. Un objet ni en vue ni dans une cascade d'ombre est écarté avant tout calcul (pose
   d'un personnage comprise). Les opaques et les ombres sont rangés en lots (même pipeline, même modèle, même
   primitive), et les lots du même pipeline et de la même page de géométrie partent ensemble dans un seul
   `DrawIndexedIndirect` (une commande par lot, le matériau de chaque objet lu par indice dans la table) ; les lots opaques passent dans l'ordre de leur objet
   le plus proche (ce qu'ils cachent échoue au test de profondeur avant d'être éclairé). Les transparents restent un
   appel par objet, dans leur ordre, en mélange prémultiplié ; un transparent lisse (rugosité 0,2 au plus) est un
   verre : ni couleur diffuse ni lumière peinte, seulement ses reflets entiers (diélectrique, 4 % de face ; vu de
   l'intérieur, sans le ciel ni l'ambiance), et le fond assombri de son alpha.
2. Calculs GPU : tuiles de planète manquantes (compute), ciel recuit s'il a changé, entités cachées écartées
   (`OcclusionCulling`, `Culling.slang`) : chaque entité des lots opaques et transparents (ou chaque bloc d'un grand
   modèle) est comparée, là où elle était à l'image précédente (`previousWorld`), à la pyramide de la profondeur de
   cette image ; ses commandes partent vides du CPU et le GPU n'y ajoute que les visibles. Pas de test au premier
   affichage ni après un saut de la caméra (`TemporalView::continuous`).
3. Ombres du soleil : 4 cascades dans une carte 4096² D32, profondeur seule sans programme de pixel (sauf seuil
   d'alpha) ; un objet fermé à une face n'y dessine que ses faces tournées vers le soleil, et un objet de moins de
   1,5 texel de rayon n'est pas dessiné dans la cascade.
   La carte d'une cascade couvre une sphère autour de sa tranche, derrière la caméra compris : `ShadowReceivers` n'y
   garde que les obstacles dont l'ombre, prolongée à l'opposé du soleil (300 m, `ShadowCasterDistance` ; pour un arbre,
   deux fois sa cime divisée par la hauteur du soleil), peut tomber dans la tranche du champ (champ un peu élargi pour
   les cascades gardées). Même test pour les objets, les tuiles et, sur le GPU, les arbres (`Vegetation.slang`).
   Les cascades 0 et 1 sont redessinées à chaque image, les deux lointaines une image sur deux, à tour de rôle
   (`MeshRenderer::ChooseShadowCascades`) : la carte gardée n'est pas effacée (`RenderPassDesc::loadDepth`, puis
   `CommandList::ClearDepth` sur les seules cascades redessinées) et sa matrice est recalée sur la caméra
   (`MoveShadowCascade`). Redessinée quand même si le soleil a tourné ou si la caméra a bougé de 10 % de son rayon.
   Relief au loin : 2 cascades de plus (caméra à 3 km, 3 à 40 km, `TerrainShadowCascadeEnds`) dans une seconde carte
   (2 x 4096 sur la configuration recommandée, 2 x 2048 sans mesh shaders), passe « ombres du relief », où seules les
   tuiles de planète sont dessinées, obstacles jusqu'à 30 km vers le soleil. Chaque carte est centrée sur la caméra (sphère
   de rayon la fin de sa tranche + 10 %), indépendante du regard : obstacles retenus quand leur ombre passe dans cette sphère, quel que soit le champ,
   et rien n'est redessiné quand la caméra tourne. Gardée tant que la caméra reste dans la marge et que le soleil a
   tourné de moins d'un quart de texel au bout des obstacles, rafraîchie toutes les 30 images ; jamais les deux cartes
   la même image sans nécessité (`MeshRenderer::ChooseTerrainCascades`). Les tuiles y sont dessinées avec un sommet sur
   2 à 16 (`BuildTileIndices(step)`) tant que l'écart reste sous 4 texels. `PlanetRenderer::Collect`
   ajoute les tuiles hors du champ dont l'ombre tombe dans une carte redessinée (`Tile::shadowOnly` : ni sol, ni
   plaines d'arbres, ni calcul en avance). `SunVisibility` (`Mesh.slang`) garde jusqu'à 200 m le plus sombre des cascades
   proches (obstacles à 300 m au plus) et du relief (montagne plus loin vers le soleil), puis le relief seul. La
   tranche du relief se choisit par la distance à la caméra, pas par la profondeur : l'ombre d'un point ne change pas
   quand la caméra tourne ; chaque tranche fondue dans la suivante sur son dernier dixième.
4. G-buffer puis éclairage (2026-11-14, sol et végétation le 2026-11-16) : les modèles opaques (`DrawOpaque`,
   `fragmentGBuffer` de `Mesh.slang`), puis les arbres et leurs imposteurs, l'herbe et le sol des planètes
   écrivent leur surface en 16 octets par pixel, à la taille de la vue 3D : couleur de base sRGB et sorte de matériau
   (alpha, 0 = rien d'écrit ; modèle, feuillage, brin ou imposteur), normales de la carte et de la face (octaèdre,
   RGBA16Unorm), et en RGBA8 selon la sorte : métal, rugosité, occlusion et reflet des non-métaux, ou les réglages du
   feuillage ; leur émissif et leur lumière de contour vont déjà dans l'image de la scène, leur mouvement dans sa cible.
   La passe « éclairage » (`LightingRenderer`, `Lighting.slang`, 8 x 8 pixels par groupe) refait la position depuis la
   profondeur et appelle les mêmes fonctions que le dessin direct (`LightSurface`, `AirTo`, `CloudShadow`) : l'air, l'ombre
   des nuages et les volumes intérieurs une fois par pixel visible, plus par sommet ni par carré de brins ; avec le ray tracing, elle
   écrit à part la lumière directe du soleil. Vue de contrôle du G-buffer : panneau Moteur et outil MCP `debug_view`.
   Entre les deux, l'occlusion ambiante GTAO (`AmbientOcclusionRenderer`, `AmbientOcclusion.slang`, 2026-11-18) : horizons
   cherchés dans la profondeur autour de chaque pixel (3 tranches de 3 pas en Haute, 2 de 3 sur un pixel sur quatre en
   Moyenne), bruit par image moyenné par l'anticrénelage, lissage 5 x 5 aux bords ; l'éclairage l'agrandit en suivant
   la profondeur et n'en assombrit que l'ambiante (ciel, sondes, intérieurs, air, rebond du sol), avec le multi-rebond
   de Jimenez et l'occlusion des reflets de Lagarde. Portée, force et fondu dans le Ciel ; qualité dans les options.
   Puis les ombres de contact du soleil (`ContactShadowRenderer`, `ContactShadows.slang`, 2026-11-30), sans ombres en
   rayons : 16 pas (8 en Moyenne) vers le soleil sur 0,3 m dans la profondeur de l'écran ; un pas caché, de moins que
   l'épaisseur supposée des objets, éteint le soleil du pixel (masque R8 multiplié comme l'ombre des nuages).
   Puis la scène, dans une image HDR (RGBA16Float, lumière linéaire) à la taille de la vue 3D avec sa propre profondeur
   (textures du graphe, lues par `PostRenderer`), reprise après l'éclairage (couleur et profondeur gardées) : fond du ciel puis soleil (`Sun.slang` : disque assombri au bord, halo, rayons en étoile
   ou trait horizontal selon `SunComponent::rays`, bien plus lumineux que le blanc), océans ; puis les nuages (voir plus bas), transparents,
   flammes des réacteurs (additives, sans tri). PBR métal/rugosité, lumières ponctuelles et spots, volumes intérieurs, atmosphère et océans dans `Mesh.slang`.
   Les matériaux opaques sans seuil d'alpha passent par `fragmentOpaque`, qui ne jette aucun pixel : le GPU teste la
   profondeur avant le programme et n'éclaire pas ce qu'un objet plus proche cache.
   Avec l'anticrénelage, la projection est décalée d'une fraction de pixel différente à chaque image (8 points de
   Halton, `TemporalView`), sauf le fond du ciel (étoiles d'un pixel) ; les opaques écrivent aussi leur mouvement
   propre (seconde cible RG16Float) : où le point était à l'image précédente moins où il serait resté immobile, nul
   pour le décor et pour un cockpit qui suit la caméra.
   Après la passe, sa profondeur est réduite en pyramide (chaque niveau garde la plus lointaine de 2 x 2 texels) pour
   le test des entités cachées de l'image suivante.
5. Mise à l'échelle (Paramètres > Graphiques, `Upscaling`) : en FSR, la scène de l'étape 4 est dessinée plus petite
   (67 % de chaque côté en Qualité, 50 % en Performance), avec autant de sous-pixels que FSR en demande (8 fois le
   rapport au carré). `Temporal.slang` (`fragmentMotion`) réunit le mouvement de la caméra et celui des objets en un
   mouvement complet. Les flammes, les traçantes et les nuages écrivent aussi un masque réactif (`ReactiveFormat`, R8) :
   là où l'image change sans que le mouvement le dise, FSR suit l'image du moment au lieu de les faire trembler ou
   traîner. Puis la DLL d'AMD (`Renderer/RHI/Vulkan/VulkanUpscaler`, derrière `RHI::Upscaler`) agrandit
   l'image à la taille de la vue dans l'historique, qu'elle écrit par ses compute shaders ; elle garde son propre
   historique et pose ses propres barrières. Sans DLL ou si le GPU la refuse : Natif, dit une fois dans le journal.
   En Natif, anticrénelage temporel (`Temporal.slang`, activé par défaut) : chaque pixel est retrouvé
   dans le résultat de l'image précédente (profondeur + caméra d'avant, plus le mouvement propre), ramené dans la boîte
   de couleurs de son voisinage 3 x 3 (YCoCg, moyenne ± écart type) puis mélangé à 10 % de l'image actuelle. Deux
   exemplaires de l'historique en alternance (le graphe les échange) ; rien de repris après un saut de caméra de plus de 100 km ou un changement de taille.
6. Bloom (`Post.slang`, méthode de Jimenez) : l'image anticrénelée réduite de moitié jusqu'à 6 fois (13 lectures,
   moyenne de Karis à la première), puis remontée en additionnant chaque niveau flou au niveau au-dessus ; sans seuil.
7. Passe principale vers la fenêtre : la scène mélangée à son bloom (Paramètres > Graphiques, 4 % par défaut), puis
   l'exposition et la courbe de tons AgX (`ToneCurve.slang`) ; dans l'éditeur, la grille au sol (`Grid.slang`, plan y = 0 : chaque pixel
   suit son rayon jusqu'au plan et relit la profondeur de la scène pour se cacher derrière les objets) ; l'interface
   (overlay) par-dessus. Le fond d'une scène sans ciel est
   effacé avec la couleur qui redonne exactement la couleur choisie après la courbe (`ToneCurve::InverseToneMap`).
   Exposition automatique (`ExposureRenderer`, si le Ciel la demande) : après les transparents, un histogramme de la
   luminance en log2 pondéré vers le centre (`Exposure.slang`, une lecture par bloc de 2 x 2 pixels), relu par le CPU
   deux images plus tard ; moyenne de la tranche 40-90 %, ramenée au gris moyen, bornée, puis adaptation de l'œil
   (`Exposure.cpp` ; plus lente vers le sombre).
   Pré-exposition : chaque shader qui écrit la scène multiplie sa lumière par l'exposition de l'image (`Radiance` dans
   `Mesh.slang`, `SkyData::sunColor.w`, constantes des flammes et traçantes), connue du CPU avant le dessin. La scène
   arrive déjà exposée (gris moyen vers 0,18), loin du plafond des 16 bits même avec des lumières physiques ; les
   historiques (anticrénelage, nuages, FSR) sont ramenés par le rapport à l'exposition de l'image précédente.
   Unités physiques (`Renderer/Photometry.hpp`) : les composants parlent en lux (soleil), lumens (lampes, réacteurs),
   cd/m² (fond du ciel, émissifs, ambiance des intérieurs) et EV100 (bornes de l'exposition) ; le CPU les convertit une
   fois dans l'unité des shaders (1 = 80 000 lux, l'échelle d'avant), qui garde la précision des textures 16 bits non
   pré-exposées (environnement, tables de l'atmosphère). Lampes en 1/d² (au moins 10 cm) avec le fondu de Karis à la
   portée. Les étoiles ont un éclat minimum à l'écran (sinon une station au soleil, sur laquelle l'exposition se règle,
   les effaçait) et s'effacent d'après la clarté de l'air à l'écran (ciel de jour, halo) ; image sans rien de
   mesurable : l'œil s'ouvre jusqu'à sa borne ; dans l'espace, le ciel (profondeur infinie) n'est pas mesuré, et une vue
   de ciel seul garde son exposition. Un Intérieur ajoute sa compensation et impose ses bornes d'EV100 (fondues hors de ses bords)
   quand la caméra y est : une station reste sombre au lieu d'être remontée au gris moyen. La lumière de contour, un effet,
   est divisée par la pré-exposition : la même à l'écran partout.

Shaders : `Engine/shaders/*.slang`, compilés en SPIR-V par CMake (`slangc`). Les données par image et par objet passent
par des buffers de stockage (`FrameData`, `DrawData`) ; leurs structures C++ et Slang doivent rester identiques
(`static_assert` sur les tailles). Teinte, émissif, métal et rugosité propres à l'objet sont dans son `DrawData`, le
matériau dans les push constants (`DrawParams`) : un lot dessine des objets de réglages différents. L'instance `i`
d'un lot de modèles lit l'indice de son `DrawData` dans le buffer `instances` (groupe 1, emplacement 6) ; une tuile de
planète donne directement le sien comme indice d'instance.

## Coordonnées et grands mondes

- Les entités racines portent un `SectorComponent` (cube de 1e9 m, indices `int64`) et une position `double` dans
  leur secteur ; leurs enfants ont une position `double` relative au parent.
- `Math::WorldPosition` = secteur + décalage ; `Math::Delta` donne l'écart entre deux positions sans perte.
- Le rendu se fait relatif à la caméra : le GPU ne voit que des `float` proches de zéro. Profondeur en reverse-Z avec
  un plan lointain infini.
- Le monde physique se recentre sur le joueur au-delà de 1 km (Jolt travaille en `float` autour de son ancre).

## Scène et composants

- `Scene` enveloppe un registre EnTT, avec hiérarchie (parent, enfants, ordre), noms et `Uuid` stables.
- Chaque composant est déclaré une fois dans `Sim/src/Scene/Registration/` (un fichier par domaine) : nom de sauvegarde, libellé, champs et bornes.
  L'inspecteur de l'éditeur et la sauvegarde JSON (`flux.scene`) en sont générés. Le jeu enregistre les siens de la
  même façon.
  `.Group(clé, libellé)` range les champs suivants dans un groupe, un onglet de l'inspecteur (sans effet sur le
  fichier) ; les icônes des onglets sont choisies par l'éditeur (`TabIcon` dans `SceneEditor.cpp`).
- Le mode Jouer de l'éditeur copie la scène (aller-retour JSON) et la remet à la fin.
- Chaque scène et chaque prefab notent la version du moteur qui les a écrits (`"engine"` = `SceneFormatVersion`, augmentée quand
  un composant change ses champs sauvegardés). Un
  fichier plus récent que le moteur, d'un format plus récent ou avec un champ inconnu (autre branche) est refusé
  avec « Scène non chargée car non compatible avec la version actuelle du moteur » et le détail, la scène en cours
  intacte ; dans le jeu, le message s'affiche dans une fenêtre. Un fichier plus ancien (ou sans ce numéro) est lu et
  converti (`.RemovedField`, `.ConvertedField` ; un champ devenu un autre composant, souvent du jeu :
  `ComponentRegistry::AddMovedField`, retiré avec ce composant au déchargement du jeu).
- Prefabs (`SceneSerializer`) : un `.prefab.json` est une racine et ses descendants. Dans une scène, un exemplaire
  (`PrefabInstanceComponent` sur sa racine, `PrefabLinkComponent` sur chaque pièce) est écrit comme sa racine, le
  chemin du prefab et, par pièce, les seuls champs qui en diffèrent (`overrides`, composants ajoutés ou retirés).
  Au chargement, les pièces sont refaites depuis le prefab puis les différences appliquées : ce qui change dans le
  prefab arrive partout, sauf là où un exemplaire l'a changé. Identifiant d'une pièce = celui du prefab mélangé à
  celui de l'exemplaire (`MemberId`, réversible). Lecture des prefabs par `Engine::GetPrefabReader` (textes gardés
  tant que le fichier ne change pas). Pas encore de prefab dans un prefab.

## Physique (Jolt)

- `PhysicsContext` (créé avec le moteur) : système Jolt, fils de travail, maillages de collision en cache. Un monde
  de moins de 128 corps actifs est calculé sur le fil principal (réveiller les fils coûtait plus que le calcul).
- `PhysicsWorld` (par scène lancée) : un monde Jolt pour la scène, plus un par vaisseau dans son propre repère. On
  marche dans un vaisseau qui vole parce que son intérieur est immobile dans son monde. Des copies cinématiques de
  son décor dans le monde extérieur permettent d'y monter.
- Vaisseaux à la racine : déplacés par `MoveShips` (lancers de leur enveloppe convexe contre le décor immobile du
  monde et les autres vaisseaux : leur coque et les copies de leur décor, donc les murs d'une station), avec
  stabilisateur d'atterrissage ; pas de corps dynamique. Sans pilote (« Tombe sans pilote », coché par défaut), un
  vaisseau qui a une collision tombe avec la gravité des planètes (rien dans l'espace, au-delà de deux rayons) ou,
  dans une scène sans planète, celle du monde ; freiné par l'air ; posé, il s'immobilise (freins serrés).
- Station : un vaisseau immobile (`ShipComponent` sans moteurs ni chute) ; sa gravité tient les personnages sur ses
  ponts. Ses quais (`DockComponent`, origine d'un vaisseau posé, sortie vers leur -z) servent au pilote automatique
  (`Docking`, après `Ships::Update`) : il règle la vitesse et la rotation du vaisseau le long d'un trajet calculé dans
  le repère du quai (par-dessus la station si on arrive de derrière, par-dessous si on est plus bas qu'elle ; point d'approche devant l'entrée, au-dessus du
  quai, demi-tour, descente), puis en fait un enfant de la station. La station devient son monde extérieur
  (`FindOuterGrid`) : les copies de sa coque y passent, et le personnage qui en descend passe dans la station
  (`TransferCharacters`). Un vaisseau garé sans pilote dans son hangar (dans la boîte de son enveloppe) tombe avec
  la gravité de son pont et se pose (`FindCarrierGravity`), même loin de toute planète.
  Un vaisseau immobile, sans pilote ni chute (une station), ne teste pas sa collision : son enveloppe englobe le
  hangar, et chaque test contre le maillage d'un chasseur racine garé dedans coûtait 26 ms par image.
- Warp (`Warp`, après `Docking::Update`) : pour les grandes distances. Destinations : stations (vaisseaux à quais),
  planètes, objectif de la mission en cours ; J vise celle à moins de 30° du nez. Le vaisseau charge 3 s en se
  tournant vers elle, puis sa vitesse est multipliée par e chaque seconde, bornée par la distance restante en une seconde : il ralentit en arrivant et sort à 4 km d'une station, 10 km au-dessus de
  l'atmosphère d'une planète. En vol (`WarpStage::Cruising`), `MoveShips` le déplace sans collision et
  `CollectProbes` ne demande pas de sol pour lui. Il ne s'arrête qu'à destination : une planète sur la ligne droite est
  contournée à 20 km au-dessus de son atmosphère, et près d'elle une image ne le porte pas plus loin que le quart de
  la distance qui l'en sépare.
- IA de combat (`CombatAI`, `CombatAIComponent`) : machine à états en C++ (choix de Bruno, pas de langage de script)
  sur les vaisseaux ennemis à la racine : patrouille autour du point de départ, attaque dans `detectionRange`
  (vise en avance, ralentit à `preferredRange`), rupture de côté quand il passe trop près ou, prudent, quand il est
  touché, fuite sous `fleeHealth`. `Steer` (avant la physique) règle vitesse et rotation comme le pilote automatique
  (`Steering.hpp`) ; `Fire` (après la physique) appelle `Weapons::Update` avec la cible verrouillée, une erreur de
  visée (`WeaponInput::aimOffset`) et des missiles espacés (`WeaponInput::missiles`). Le jeu les appelle
  (`Game/Module/src/Combat.cpp`, étapes `BeforePhysics` et `AfterPhysics`) avec pour cible le vaisseau du joueur.
- Missions : un PNJ porte `MissionGiverComponent` (« Donneur de missions ») ; F à sa portée ouvre sa fenêtre
  (systèmes du jeu, `Game/Module/src/Missions.cpp`). Une seule sorte : détruire un groupe d'ennemis, que
  `Missions::SpawnEnemies` fait apparaître à la racine, à `distance` devant la station (prefab du donneur, ou drones
  cubes armés), avec des points de vie et une IA de combat s'ils n'en ont pas. Le jeu garde la mission en cours, finie quand
  plus aucun ennemi n'existe, et la donne au warp comme objectif (`Engine::SetWarpObjective`) ; elle n'est pas
  enregistrée et s'efface au chargement d'une scène (étape `Reset`).
- Personnages : `CharacterVirtual` (capsule), gravité de la planète ou du vaisseau.
- Gravité et air hors planètes et vaisseaux : `WorldComponent` (« Monde », un par scène, comme les World Settings
  d'Unreal). L'air freine les objets simulés et la chute des personnages (dv/dt = -k·densité·|v|·v, k tiré de la
  vitesse de chute limite) et porte les vaisseaux ; dans l'atmosphère d'une planète, sa densité remplace celle du monde.
- Sol des planètes (`PlanetGround`) : tuiles de maillage au niveau de détail le plus fin, calculées sur le CPU en
  `double` autour des objets (sondes), sur 1 à 4 fils. Les arbres aussi : les plaines proches sont resemées par le CPU
  (`Planetology::SowPlain`, copie de `SowPlace` de `PlanetTrees.slang`), une capsule par tronc dans un corps par plaine.

## Animation

- Graphe d'animation (`.fluxanim`, `ParseAnimationGraph`) : paramètres (nombres) et couches. La première couche
  (états à la racine du fichier) anime tout le corps ; les suivantes (`"layers"`, 3 au plus) jouent par-dessus sur
  les os de leur masque (un os et ses descendants), pour leur part (`"weight"` : nombre ou paramètre, atteinte en
  `"fade"` secondes ; `"modelSpace"` : le premier os du masque garde son orientation du clip vue du modèle, quelles que
  soient les hanches du dessous). Chaque couche a ses états (une animation, ou plusieurs mélangées selon un paramètre, cycles
  calés en phase, ou un morceau d'animation : `"start"`, `"end"`) et ses transitions à conditions (`speed > 0.1`), essayées dans l'ordre du fichier, avec fondu. Le
  graphe du personnage est un asset du jeu (`Animations/Personnage.fluxanim`) ; le moteur ne pose que les paramètres
  d'un personnage (`AnimationParameters` : vitesse, allure, temps en l'air, siège), le jeu les siens
  (`Animator::SetParameter`). `"files"` ajoute aux animations du modèle celles d'autres fichiers du même squelette
  (une animation Mixamo par fichier, qui prend le nom de son fichier) : `RetargetAnimations` recâble leurs courbes sur les os du modèle par nom
  (préfixe `mixamorig:` ignoré), rotations par rapport au repos de chaque os vues de l'armature (axes propres des
  os indifférents), longueurs d'os gardées, hanches mises à l'échelle : une animation faite sur un autre personnage convient ; un modèle et un graphe donnent un `AnimationSet`, dont les indices sont ceux des
  clips.
- Simulation (FluxSim, aussi le serveur) : `AnimationLibrary` lit squelettes et graphes à la première demande
  (`Simulation::GetAnimations`, vidée à chaque `Start`) ; `Animator::Update` tient pour chaque couche une pile de 4
  fondus au plus (le plus récent prend sa part sur les autres : un fondu interrompu ne saute pas) et en tire jusqu'à
  32 animations pondérées, marquées de leur couche. Les sièges lisent la durée des états étiquetés `sitDown` et
  `standUp`.
- Objets accrochés à un os (`BoneAttachmentComponent`, `Attachments::Update` après l'animation, et à chaque image
  dans l'éditeur jeu arrêté) : la simulation calcule la pose du parent (`Animator::Pose`, seulement s'il porte un
  objet) et place l'enfant sur l'os, décalé dans le repère de l'os.
- Rendu : `MeshRenderer::Pose` échantillonne ces animations (celles des fichiers du graphe prises dans l'`AnimationSet`
  déjà lu par la simulation, `Renderer::SetAnimations`) (`PoseEvaluator::EvaluateLayers` : moyenne pondérée dans
  chaque couche, rotations en nlerp, puis chaque couche sur les os de son masque) et envoie les matrices des os au GPU.
- Formes (morph targets, shape keys de Blender) des modèles animés : lues par `LoadModelFile`, réunies par nom sur
  tous les maillages, écarts non nuls rangés par sommet (`ModelMorphs`). Poids de l'objet dans
  `ModelComponent::morphs` (« nom=poids » par ligne ; un vêtement prend d'abord ceux de son parent). `MorphTargets`
  (rendu) mélange les formes d'une entité par le GPU (`shaders/Morph.slang`, un fil par sommet) dans sa place d'un
  buffer d'écarts par image en vol, seulement quand ses poids changent ; les vertex shaders des modèles animés
  (`Morphed` dans `Mesh.slang`) les ajoutent avant les os.
- Création du personnage (jeu) : `CharacterCreation.cpp` (GameClient) lit les zones du visage (`FaceZoneComponent` de
  `Appearance.hpp`, enfants accrochés à l'os de la tête), ouvre la fenêtre de la zone cliquée et lie un curseur par
  forme (« Forme : <nom> »). L'apparence (texte de `ModelComponent::morphs`) va dans Joueur.json (`PlayerProfile`),
  puis dans le message Join ; le serveur la borne (`Appearance::Sanitize`) avant de la poser sur le personnage.

## Armes (`Game::Weapons`) et projectiles (`Projectiles`)

- Partage (2026-11-01) : les armes, emports et points de vie sont au jeu (`Game/Module/src/Weapons.cpp`) ; le moteur
  garde les projectiles (`Flux/Scene/Projectiles.hpp` : avancer, guider les missiles, toucher, éclats, traçantes) et
  donne au jeu ceux arrivés à l'image (`Engine::GetProjectileHits`). Les noms JSON (`hardpoint`, `weapon`, `health`)
  n'ont pas changé.
- Un emport (`HardpointComponent`) est une entité du vaisseau ; l'arme (`WeaponComponent`) est son enfant direct. Une
  arme d'un autre genre ou plus grande que l'emport ne tire pas (`Weapons::Fits`). L'aimant de l'éditeur
  (`Editor/src/Panels/Mounts.cpp`) suit la règle que le jeu déclare (`EditorExtensions::AddMountRule`).
- Tir par groupes : chaque arme a un groupe (`WeaponComponent::group`). Les actions « Groupe d'armes 1 » à « 10 »
  (touches 1 à 0, déclarées par le jeu, `Game/Module/src/PlayerWeapons.cpp`) verrouillent la cible visée et activent
  ou arrêtent le groupe ; le jeu dessine le verrou et ajoute « Tir auto » et les missiles aux infos de vol
  (`FlightInfo::SetExtra`) ; les
  canons d'un groupe actif tirent seuls dès que la cible est à leur portée, un lance-missiles lance un missile puis
  son groupe s'arrête (`Weapons::Update` retourne le groupe). Perdre la cible arrête tout.
- Visée : la cible verrouillée, en avance (sa vitesse moins celle du vaisseau, sur le temps de vol des obus) ; sans
  verrou, le point regardé à 700 m devant la caméra. Ramenée dans le cône de l'arme, à sa vitesse de pivotement ;
  seule la rotation locale de l'arme change (pas de roulis). Une arme ne tire que si la cible verrouillée est à sa
  portée : sans verrou, rien ne part.
- Projectiles : un `std::vector<Projectile>` gardé par le moteur (des centaines par seconde : pas des entités),
  réservé d'avance ; un projectile part de la bouche du canon avec la vitesse du vaisseau en plus de la sienne. Les
  traçantes (`TracerRenderer`) en sont tirées à chaque image, positions relatives à la caméra.
- Impacts : chaque projectile lance le segment qu'il parcourt dans l'image contre tous les mondes physiques
  (`PhysicsWorld::CastRay` ; corps du tireur ignorés). La cible est l'entité touchée ou son ancêtre le plus proche
  qui a un `HealthComponent` ; à 0, elle est détruite avec ses enfants, et la physique retire ses corps à sa
  prochaine mise à jour (système du jeu « Armes : dégâts »). Le personnage du joueur protège ce qui le porte (fin de partie à venir).
- Arme de poing (`Game::HandWeapons`, `HandWeaponComponent` sur le pistolet accroché à la main) : à pied, sortie
  et rangée (1), visée (clic droit), un coup par clic gauche, de la bouche du canon vers le point à 25 m au centre de
  la vue ; mêmes projectiles et dégâts. Le système pose `armed`, `aiming` et `fire` sur le graphe du personnage
  avant l'animation du pas, et cache l'arme rangée (`ModelComponent::visible`).
- Missiles : des `Projectile` marqués `missile`, avec une cible. Le verrouillage (`Weapons::FindLockTarget`) se
  fait à l'appui sur une touche de tir : la cible à points de vie la plus proche du centre de la vue, dans l'angle et
  la portée des armes montées (parcours de tous les `HealthComponent` : linéaire, peu nombreux). Il tient ensuite hors
  du viseur tant que la cible vit et reste à portée (`KeepsLock`, à chaque image). Un groupe actif en
  lance un, du lance-missiles de ce groupe qui a le moins tiré. En vol, `Projectiles::GuideMissiles` tourne
  la vitesse vers la cible (en avance sur un vaisseau qui vole, d'après `Ships::GetWorldVelocity`), sans
  dépasser le virage du missile ni changer sa vitesse. Le nombre tiré (`fired`) n'est pas enregistré : la copie de la scène du mode Jouer
  repart pleine.

## Planètes (Planetology)

Tout ce qui concerne les planètes est réuni dans le domaine Planetology, espace de noms `Flux::Planetology` :
`include/Flux/Planetology/` (`CubeSphere.hpp` : faces, tuiles, indices, sans relief ; `Planet.hpp` : relief `Terrain`
et tuiles déformées par lui ; `Atmosphere.hpp`) et `src/Planetology/` (choix des tuiles
`PlanetRenderer`, relief sur le GPU `PlanetTileCompute`, textures du sol `GroundTextures` (compressées en BC7 sur le
CPU par `Assets/TextureCompression`, gardées dans `bin/Cache`), données de l'atmosphère pour le GPU `AtmosphereGpu`, sol physique `PlanetGround`, arbres `VegetationRenderer`). Restent ailleurs : les composants
(`PlanetComponent`, `CloudsComponent`, `VegetationComponent` dans Scene, pour l'inspecteur et la sauvegarde), le dessin
du sol, de l'océan, des nuages et des arbres (`MeshRenderer` et `shaders/Mesh.slang`) et les shaders `PlanetTile.slang` (tuile du
cube-sphère, qui inclut `PlanetRelief.slang` et `PlanetTrees.slang`), `PlanetClimate.slang`, `Vegetation.slang` et `Atmosphere.slang`.

- Cube-sphère : 6 faces en quadtree, tuiles de 33×33 avec jupes, morphing CDLOD entre niveaux.
- Relief = une formule (`Terrain::GetHeight`), dupliquée dans `shaders/PlanetRelief.slang` pour le GPU. Les deux
  versions doivent rester égales (`PlanetGpuTests`) ; tout en float sur le GPU, la déformation au centre de la tuile
  venant du CPU en double (voir `PLANETOLOGY.md`). Pas de terrain stocké ni creusable. Couches de bruit de Perlin
  avec leur pente exacte : continents, zones de collines, chaînes de montagnes (bandes où un bruit lent passe par
  zéro), sommets, ravines, collines, détail. Les couches sont lues à un point déformé par la pente d'un bruit lent
  (côtes et chaînes tordues). Les sommets (`Terrain::Peaks`) sont placés un par maille d'un réseau 3D (27 mailles
  lues), chacun avec son profil et des versants de pentes différentes, unis par un maximum doux, leur pente calculée
  exactement. Les ravines (`Terrain::Gullies`, bruit d'érosion sur un réseau 3D de 27 cellules par octave) suivent la
  pente des sommets et se ramifient ; sur les collines et le détail, chaque octave est atténuée selon
  la pente réelle déjà sommée de sa couche (érosion analytique). Cratères (`Terrain::Craters`, composant
  `CraterComponent` sur l'entité de la planète, `ReliefShape::craters`) : un réseau 3D par taille, 8 mailles lues,
  ajoutés en mètres.
  Une octave ne dépend que des octaves plus grandes : une tuile grossière garde la forme de ses enfants.
  Sommets, ravines et collines suivent la largeur des montagnes en mètres (`PlanetComponent::mountainWidth`), pas le
  rayon : leurs fréquences sont multipliées par `Terrain::GetScale` et elles perdent leurs octaves `GetScaleShift`
  niveaux plus tôt (log2 arrondi au-dessus, le même entier pour le CPU et le GPU). Continents, zones, détail et
  déformations restent à l'échelle de la planète (détail plus fin = plaines trop raides pour se poser).
- Sol choisi au pixel dans `Mesh.slang` : climat (température, humidité), pentes, plages, neige ; 6 textures (dont « lune », facultative, pour les planètes sans zones) en
  tableaux (`GroundTextures`) plaquées en triplanaire, chaque projection en pavage hexagonal (rotation et décalage
  aléatoires par cellule, périodique sur `GroundPeriod` pour ne pas voir de raccord entre tuiles) ; couleurs unies si les textures manquent ou pendant leur
  décodage (sur d'autres fils, seulement si la scène a une planète). Coût borné par pixel : 2 matières, 2 projections
  et 2 cellules au plus (la plus faible des trois est retirée des autres, sans saut ; sous 5 % de poids, une cellule
  ou la deuxième matière n'est pas lue), 2 lectures par point (couleur + rugosité en alpha ; normales en rouge-vert +
  occlusion en bleu), couleur moyenne lue seulement au-delà de 600 m.
- Atmosphère et océan (tuiles sous le niveau de la mer redessinées en surface d'eau). Caméra dans l'air, deux tables
  de l'air sont refaites en début d'image (`SkyRenderer::Bake`, `skyTableFragment` et `airTableFragment` dans
  `Sky.slang`) : le ciel vu de la caméra (256 x 128, resserré près de l'horizon) et l'air jusqu'à ce qu'elle voit
  (64 x 64 regards sur le champ élargi, 64 distances). Elles gardent les sommes avant les fonctions de phase,
  appliquées à la lecture : le halo du soleil reste net. Le ciel, l'air de l'eau (par sommet), celui de ce qu'éclaire
  la passe « éclairage » et des nuages (par pixel), y lisent au lieu de marcher le long du regard ; vu de l'espace, ou pour un
  point hors de la table (derrière la caméra), la marche d'avant.
- Nuages (`CloudsComponent`, `Planetology/CloudRenderer`, `shaders/Clouds.slang`) : une couche épaisse entre deux
  sphères (base et sommet), sans maillage, marchée par le GPU dans trois passes du graphe placées après la scène
  opaque, qui coupent la passe « scène » en deux (le graphe garde ce qu'elle a écrit : `Pass::continued`, et
  `RenderPassDesc::loadColor` pour la reprendre) :
  1. « nuages », en demi-résolution, en pleine à plus de 30 km au-dessus des nuages (retour sous 20 km ; pas en
     qualité Basse) : vue d'orbite, la moitié les dessinait en escalier. Textures à la taille de rendu, la marche en
     remplit le coin utile (`CloudRenderer::GetMarchExtent`). Rayon à un autre point du pixel à chaque image (8 points
     de Halton) : l'historique en lisse les bords. 32 à 64 pas au plus le long du rayon dans la
     couche selon `CloudQuality` (réglage « Qualité des nuages », qui fixe aussi les 4 à 6 pas vers le soleil),
     resserrés près de l'entrée quand la caméra y est, allongés (x2 puis x3) après deux pas vides, départ décalé
     au hasard à chaque image. Densité : carte
     météo (`CloudWeather`, la couverture de toujours) x profil en hauteur (base plate, sommet plus haut pour un
     cumulus que pour un stratus) x forme lue dans le bruit 3D (`Planetology/CloudNoise`, `shaders/CloudNoise.slang` :
     forme 128³ Perlin-Worley et trois Worley, détail 32³ trois Worley, calculés une fois par le GPU avec leurs mips),
     bords rongés par le détail. Le mip suit la taille d'un pixel ; au loin, la forme devient sa moyenne (quand une masse
     ne fait plus que 1 ou 2 pixels) et le détail s'efface. Pas vers le soleil un demi-mip plus flous que la vue, sur
     une portée qui s'allonge soleil bas (5 fois au terminateur). Lumière : pas vers le soleil (ombre interne), trois
     ordres de diffusion multiple (Wrenninge), phase à deux lobes, « powder », intégration de Hillaire par pas.
     Sorties : lumière prémultipliée + opacité, et les distances (premier nuage, nuage moyen, fin du rayon).
  2. « historique des nuages » : l'image d'avant reprojetée à la distance du nuage moyen, ramenée dans la boîte
     3 x 3 des valeurs actuelles, mêlée à l'image actuelle : le grain des pas s'efface.
  3. « composition des nuages », en pleine résolution : les 4 pixels de la marche voisins, pondérés en
     bilinéaire et par la ressemblance de profondeur (bord d'une montagne), mélangés sur la scène ; un pixel plus
     proche que le premier nuage (moyenne des seuls voisins qui en voient un) n'en reçoit pas.
  Leur ombre (`CloudShadow`, Mesh.slang) lit la même carte météo et multiplie le soleil de tout ce qui est éclairé
  (objets, sol, végétation, eau), au pixel dans la passe « éclairage ».
  Le RHI y a gagné les textures 3D (`CreateVolumeTexture`), leur écriture par compute shader
  (`BindingType::StorageTexture`, `TextureAccess::Storage`) et `CommandList::GenerateMipmaps`.
- Sommets des tuiles compacts, 32 octets (`shaders/TileVertex.slang`, `TileVertex.hpp`) : position et glissement en
  16 bits dans la boîte de leur tuile (`TileBox`, écrite par le GPU avec les sommets, lue par `ReadTileBox` via la case
  rangée dans `DrawData::previousWorld`), normales en octaèdre ; les rubans des rivières gardent leurs positions en float.
- Sommets des tuiles rangés dans des pages de 256 cases (`PlanetTileCompute`) ; chaque passe (sol, eau, cascade
  d'ombres) dessine ses tuiles par bandes de distance (chacune deux fois plus loin que la précédente), puis par page :
  un `DrawIndexedIndirect` par page et par bande, de près à loin, pour que le relief proche cache le lointain avant
  son éclairage. Le panneau Moteur peut dessiner le sol sans ses pixels (« Sol et herbe sans pixels », brins compris) pour séparer leur coût
  de celui des sommets. L'indice de la tuile dans les `DrawData` est celui de
  l'instance (`SV_VulkanInstanceID`) ; les modèles passent, eux, par le buffer `instances`.
- Ray tracing quand le GPU a les ray queries (`VK_KHR_acceleration_structure` et `VK_KHR_ray_query`, choisi seul au
  démarrage, `FLUX_RAY_TRACING=0` pour l'ignorer ; `Device::HasRayTracing`). `ModelCache` crée la structure basse
  d'un modèle fixe (`GpuModel::bottomLevel`, ses `shadowPrimitives` lues dans la page de géométrie, créée avec
  `BufferUsage::AccelerationInput`) ; `RayTracingScene` (à `MeshRenderer`) la construit à la première image où le
  modèle est dans la scène, et refait à chaque image la structure haute (une instance par entité gardée, matrice
  relative à la caméra, indice de ses `DrawData`). Une structure haute et une mémoire de travail par image en vol.
  Passe « ray tracing » du graphe, avant les ombres. Avec elle, les shaders de la scène sont les variantes
  `MeshRays.slang` (de même `ModelMesh`, `PlanetMesh`, `PlanetMeshSmall`), qui déclarent la structure haute (liaison 19
  du groupe de l'image) : un module qui la déclare ne se charge pas sans ray queries. Leurs pixels opaques écrivent à
  part la lumière directe du soleil, hors de leur couleur (troisième cible de la passe de la scène, voilée par l'eau ; pour les modèles, écrite par la passe « éclairage ») ;
  `RayShadowRenderer` (`RayShadows.slang`) lance ensuite un rayon par pixel éclairé vers un point du disque du soleil,
  lisse le masque selon la largeur de la pénombre (lignes puis colonnes, profondeurs voisines éclairées seulement) et
  ajoute à l'image la lumière qui arrive (la retirer laissait des restes négatifs en demi-flottants). Transparents et
  eau lancent leur rayon dans leur shader. Les modèles fixes opaques tracés
  ne sont plus dessinés dans les cascades proches (`FrameData::shadowOptions.z`).
- Sol en mesh shaders quand le GPU a `VK_EXT_mesh_shader` (choisi seul au démarrage, `FLUX_MESH_SHADERS=0` pour
  comparer) : `PlanetMesh.slang`, module SPIR-V à part (un module qui déclare la capacité MeshShadingEXT ne se charge
  pas sur une carte sans). Le calcul des tuiles écrit aussi la boîte de chacun des 16 paquets de 8×8 carrés (jupes
  comprises, les deux formes du morphing). Une tâche par commande de dessin indirect (lue dans le même buffer) garde
  les paquets dans le champ et non cachés par la pyramide de profondeur de l'image précédente, puis un mesh shader de
  128 threads refait sommets et triangles du paquet avec la même fonction que le vertex shader (`PlanetVertex`). Si le
  pilote préfère des groupes plus petits (`maxPreferredMeshWorkGroupInvocations` sous 128), `PlanetMeshSmall.slang`
  dessine chaque paquet en deux moitiés de 8×4 à 64 threads.
  `ShaderStage::Vertex` couvre alors aussi tâche et maillage, pour que les layouts restent les mêmes sur les deux
  chemins.
- Arbres (`VegetationComponent`, `VegetationRenderer`), tout sur le GPU pour l'image (la collision refait le semis sur
  le CPU, voir `PlanetGround`). Les plaines sont
  les tuiles d'un niveau fixe (bord de 200 à 400 m) que `PlanetRenderer` visite en vue. Chacune est semée une fois
  (`computeTrees` dans `PlanetTrees.slang`, avec le même `Height` que le sol au détail le plus fin) : 64×64 places, le
  hasard tiré de la place sur la face (mêmes arbres à chaque passage), gardées selon les biomes de la planète
  (`VegetationLibrary` lit les `.biome.json` et `.espece.json`, décrits par `Flux/Planetology/Vegetation.hpp` qui les lit
  et les écrit pour l'éditeur, ou l'aperçu d'un réglage en cours, `SetVegetationPreview` ; `BiomeFit` dans `PlanetClimate.slang`, partagé avec
  le sol : zones du relief `Terrain::Zones`, altitude, climat ; chaque biome prend ce que les précédents laissent),
  leurs forêts et la pente de l'espèce tirée dans le biome. 256 plaines restent semées en mémoire vidéo. À chaque
  image, `Vegetation.slang` range les arbres des plaines en vue en listes (détaillé, simplifié, imposteur selon la
  distance ; ombres avec le modèle simplifié, une liste par cascade touchée) en comptant chaque espèce, donne à chaque
  espèce sa part de la liste (`computeFinalize`, qui écrit aussi les commandes) puis y range ses arbres
  (`computeScatter`) : un `DrawIndexedIndirect` par primitive de modèle, par espèce et par liste.
  `vertexTree` lit la place, la rotation et la teinte de chaque arbre et le balance au vent ; `fragmentTree` ne retourne pas les
  normales des feuilles (tournées vers l'extérieur de la couronne des deux côtés). Le feuillage (seuil d'alpha) passe
  d'abord en pré-passe de profondeur (`vertexTreeDepth` + `fragmentShadow`, couleur non écrite, profondeur un peu
  plus loin : deux programmes de sommets ne la donnent pas au bit près), puis `fragmentTree` l'éclaire en « plus
  proche ou égal » sans écrire la profondeur : les feuilles cachées sont écartées avant le programme, malgré son seuil
  d'alpha (gardé, sinon les parties transparentes des cartes seraient dessinées). Chaque pixel n'est éclairé qu'une
  fois au lieu d'une fois par couche de feuilles. Les feuilles sont éclairées sans reflet du soleil
  (`ShadeFoliage` : à contre-jour, le Fresnel rasant les blanchissait), un éclairage enveloppant (la lumière déborde un
  peu sur la face à l'ombre), et cette face reçoit une part du soleil qui les traverse
  (« Lumière enveloppante » 0,3 et « Lumière traversante » 0,4 du composant Végétation, passées par la `DrawData` neutre
  des arbres, `surface.zw`), rangés dans le G-buffer. L'air et l'ombre des nuages : passe « éclairage ». Modèles :
  `assets/Modeles/Arbre`, générés par `/mnt/project-files/Modeles/Arbre/tree.py` (Blender). Les plaines vont jusqu'à
  la portée du composant (5 km par défaut) : sous une tuile dessinée plus grossière, `PlanetRenderer::AddPlains` ajoute celles qu'elle couvre.
  Au loin, imposteurs octaédriques (`Renderer/TreeImpostors`) : le modèle détaillé est pris par le GPU sous 8×8 vues
  de la demi-sphère du haut (`vertexImpostorBake`, une instance par vue, passe « imposteurs des arbres », une espèce
  par image), dans deux atlas à mips rangés dans la table des images (couleur, normales du repère de l'arbre) ;
  `vertexImpostor` dessine un carré tourné vers la caméra sans tampon de sommets et projette le point sur les trois
  vues les plus proches, mélangées. Tous les arbres sont gardés ; ils rapetissent près de la portée, et
  `fragmentPlanet` peint la cime des forêts sur le sol (mêmes taches et climat, `ForestAt`, calculés par sommet) à
  partir de la moitié de la portée.

## Interface (FluxUI)

- Mode immédiat : `UI::Context` (panneaux ancrés, onglets, widgets, menus, arbres) produit une `UI::DrawList`
  dessinée par `OverlayRenderer`. Texte MSDF (police Arimo, atlas généré au démarrage), formes SDF.
- Polices du projet (`ScreenTextComponent::font`) : `Renderer::LoadFont` construit l'atlas sur un autre fil
  (`std::async`), puis lui donne sa texture et son groupe comme une image ; chaque texture garde ses constantes du
  shader (taille d'atlas, étendue de distance, mode). `DrawList::AddText(FontRef...)` : le texte passe dans une
  commande à part (un appel de dessin de plus par changement de police).
- Interfaces du jeu : fichiers `.fluxui` (`Flux::Interface`, mode retenu) éditées dans l'éditeur, chargées par
  `InterfaceLibrary`, liées aux valeurs du jeu (`BindInterfaceValue`, `BindInterfaceChoice` pour une liste déroulante)
  et aux fonctions C++ du module. Chaque valeur a sa catégorie dans l'éditeur (Graphismes, Son, Informations, Jeu,
  Touches). Une liste déroulante dépliée retient souris et Échap jusqu'au choix ou au clic ailleurs
  (`Interaction::openList`), et se dessine après tout le reste.

## Éditeur

- `main.cpp` crée le moteur sans panneau Moteur ni interface plein écran, puis branche sa propre mise à jour.
- En haut : barre de menus puis barre d'outils (`BeginToolBar`, boutons à pictogramme et info-bulles, groupe Texte de
  `TextTools` avec ses listes `OpenPopupMenu` et `MenuBarColorButton`) ; en bas, la barre d'état. `GetMenuBarHeight` compte les deux barres du haut.
- `SceneEditor` regroupe les panneaux : Scènes (hiérarchie), Inspecteur, Placer, Contenu, Caméra, Console, Paramètres.
  L'inspecteur d'une pièce de prefab marque « » » les champs qui diffèrent du prefab (FluxUI : `"libellé###clé"`
  garde le même widget quand le texte visible change).
- `SceneViewport` : vue 3D, sélection (`Picking`), gizmo, glisser-déposer.
- `SceneDocument` : fichier ouvert, annuler / refaire (état avant/après par objet), titre de la fenêtre.
- `Interface/` : éditeur des `.fluxui`.
- `ViewTabs` : onglets au-dessus de la vue (scène, interfaces, modèles). `ModelViewer` : un modèle par onglet, avec sa
  propre `Scene` (modèle, sol, ciel de studio `Engine/assets/editeur/Studio.png`) et sa caméra en orbite, dessinée par
  une vue de rendu à part (`Renderer::CreateView` / `DrawView`) dans une image posée sur la vue 3D.
- `Mcp/` : serveur MCP pour Claude Code (`McpServer` : JSON-RPC sur `Platform::LocalHttpServer`, 127.0.0.1 seulement ;
  `EditorTools` : les outils de la scène, `ModelTools` : le visualiseur de modèles, `InterfaceTools` : ceux des interfaces, appliqués au JSON du document
  affiché puis relus, un pas d'annulation par appel). Les requêtes sont lues par des fils réseau, les outils tournent sur le fil principal au
  début de l'image (avant les panneaux) ; un outil qui attend (capture d'écran, mesures) est rappelé à chaque image.
  Les modifications passent par `UndoHistory` : l'instantané JSON de l'objet est modifié puis remis comme un Annuler.
  La capture copie l'image de la swapchain dans un buffer Readback (`RHI::Device::RequestCapture`), relue quand le
  GPU a fini l'image.

## Fichiers

| Fichier | Rôle |
|---|---|
| `*.scene.json` | scène (`flux.scene` v2 : exemplaires de prefabs) |
| `*.prefab.json` | prefab (`flux.prefab`, même forme qu'une scène, une seule racine) |
| `*.fluxui` | interface du jeu (`flux.ui` v1) |
| `*.fluxanim` | graphe d'animation (`flux.anim` v1 : paramètres, couches, états, transitions) |
| `Game.fluxproject` | projet : nom, assets, scène de démarrage |
| `Touches.json` | touches réassignées (à côté de l'exe) |
| `Sauvegardes/<emplacement>.scene.json`, `.joueur.json`, `.depart.json` | parties sauvegardées (`GameSaves`, à côté de l'exe), une par emplacement nommé par le jeu ; `rapide` = sauvegarde rapide : la scène en cours, ouvrable dans l'éditeur, et le siège du joueur ; reprise au lancement du jeu (`Engine::ResumeQuickSave`), effacée par F7. `rapide.depart.json` est la scène d'où la partie était partie, telle qu'au chargement : si l'éditeur l'a modifiée depuis, sa version actuelle est chargée et fusionnée avec la partie (`SceneMerge::ApplyChanges`). `rapide.joueur.json` garde aussi l'état des systèmes du jeu (`Engine::AddGameSaveData` : la mission en cours, par identifiants) |
| `FluxEditor.layout.v3.json`, `FluxEditor.settings.json` | disposition et réglages de l'éditeur |

## Compilation

- CMake + Ninja, préréglages MSVC (`CMakePresets.json`) : Debug, Release, et « Release + débogage » (RelWithDebInfo)
  pour tester vite en gardant les points d'arrêt. Dépendances par FetchContent dans `out/deps/<préréglage>`. Jolt est
  compilé optimisé même en Debug.
- Build monolithique (`FLUX_MONOLITHIC`, préréglage « Release monolithique (sortie) ») : la version livrée. FluxSim,
  FluxNet, FluxEngine et les dépendances deviennent statiques, avec LTO ; Ars Solaris.exe lie GameClient et appelle
  `Game::Register` sans DLL (`GameModule::Link`), ArsSolarisServer est lui aussi un seul exe. Pas d'éditeur dans ce
  mode. Seule la DLL de FSR (AMD) reste à part. CI : `.github/workflows/monolithique.yml`.
- `cmake/FluxSources.cmake` trouve les sources tout seul ; `FluxPrecompiled.cmake` les en-têtes précompilés ;
  `FluxResources.cmake` les shaders ; `FluxVersion.cmake` la version affichée (numéro de `project()` + commit Git).
- Sous Linux, seule FluxSim est compilée (`FLUX_BUILD_ENGINE` à OFF) ; dossiers `Platform/Win32` et `Platform/Linux`
  choisis par `flux_add_sources`.
- CI : `.github/workflows/linux.yml` (GCC 14, Debug + Release, FluxSim et FluxSimTests) ;
  `.github/workflows/msvc.yml`, Debug + Release, FluxSimTests et FluxTests ; les tests GPU tournent sur lavapipe (GPU logiciel de
  Mesa, `FLUX_TESTS_GPU=1` : un GPU absent les fait échouer au lieu de les ignorer). Les deux longs (tuiles, arbres) ne
  tournent qu'en Release (`FLUX_TESTS_SKIP_HEAVY=1` en Debug). Un nouvel envoi sur une PR annule son run en cours.
- FreeType, msdfgen et stb_image (`cmake/stb`) sont compilés optimisés même en Debug : ils tournent au démarrage.
