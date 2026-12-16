# Flux : moteur, éditeur et jeu Ars Solaris

Moteur de jeu 3D spatial (FluxEngine), son éditeur (FluxEditor) et le jeu **Ars Solaris** qui les utilise. Gameplay
visé : piloter un vaisseau depuis le cockpit, se poser sur des planètes sans chargement, marcher à bord et en sortir.
Vue technique d'ensemble : `ARCHITECTURE.md` ; planètes et relief : `PLANETOLOGY.md` ; histoire et factions : `SCENARIO.md`. Ce qui est fait et ce qui vient : `Engine/ROADMAP.md` et
`Editor/ROADMAP.md`. Tous sont à tenir à jour à chaque PR qui les concerne.

## Langue
- Tout en français : commentaires, messages de commit, descriptions de PR, textes de l'interface, journaux.
- Identifiants du code en anglais (`ShipComponent`, `GetWorldPosition`).
- Le propriétaire du projet, Bruno, débute avec Git : vocabulaire minimal, étapes de Visual Studio en français.

## Organisation du dépôt
- `Sim/` : FluxSim.dll (et libFluxSim.so sous Linux), la simulation sans rendu : Math, Scene, Physics, Animation,
  Assets (Model, Image), Planetology côté CPU, Core (Log, Uuid, JobSystem, Project, SimulationClock), Platform
  (Filesystem, SharedLibrary). Macro d'export `FLUX_SIM_API`. N'inclut jamais rien de `Engine/`.
- `Net/` : FluxNet.dll (libFluxNet.so), le réseau du client et du serveur (GameNetworkingSockets, privé), au-dessus de
  FluxSim, jamais du rendu ; interface publique petite et stable (`Flux/Net/`, `FLUX_NET_API`).
- `Engine/` : FluxEngine.dll, lie FluxSim. En-têtes publics dans `include/Flux/<Domaine>/`, code dans `src/<Domaine>/`
  (même forme dans `Sim/`, mêmes chemins d'inclusion `Flux/<Domaine>/…`), shaders Slang dans `shaders/`. Domaines :
  Audio, Core, Graphics, Input, Interface, Planetology (rendu des planètes), Platform (fenêtre…), Renderer (RHI + backend
  Vulkan), Scene (ScreenUi, Picking), UI (FluxUI).
- `Editor/` : FluxEditor.exe (panneaux dans `src/Panels`, documents dans `src/Document`, éditeur d'interfaces dans
  `src/Interface`, fenêtres Windows propres à l'éditeur dans `src/Platform`). Recharge à chaud la DLL du jeu.
- `Game/Sim/` : GameSim, le jeu qui se simule (FluxSim seule, aussi sous Linux) ; son état est un `SimState` par
  simulation, jamais global.
- `Game/Module/` : GameModule.dll (GameClient : touches, affichages, éditeur ; `FluxRegisterGame`) et le projet
  `Game.fluxproject` avec ses `assets/`.
- `Game/Client/` : « Ars Solaris.exe » (cible CMake `Game`).
- `Game/Server/` : ArsSolarisServer, le serveur sans rendu (GameSim seule, Windows et Linux).
- `Tests/` : FluxSimTests.exe (`Tests/Sim`, la simulation et le jeu simulé, aussi sous Linux) et FluxTests.exe (`Tests/src`, moteur et
  jeu) ; un fichier `*Tests.cpp` par domaine, fonctions `Run…Tests` appelées depuis le `main.cpp` de chacun.
- Git LFS (`.gitattributes`) : modèles, textures, sons et polices de `Game/Module/assets/`. Sources lourdes (`.blend`,
  textures 4K) hors du dépôt, sur le PC ou le OneDrive de Bruno. La CI ne télécharge pas les fichiers LFS.
- `cmake/` : sources trouvées automatiquement (`flux_add_sources`, pas de liste de fichiers à tenir), dépendances
  (FetchContent), shaders, en-têtes précompilés, avertissements, version.

## Compiler
- Windows seulement. Visual Studio + MSVC avec les préréglages `msvc-debug` et `msvc-release` (Ninja). Le SDK Vulkan
  fournit `slangc`.
- Après une mise à jour : Tirer puis Générer suffit. Ne jamais conseiller « Tout régénérer » ni « Supprimer le cache et
  reconfigurer » (tout recompiler, Jolt compris). Si une mise à jour casse la compilation incrémentale, chercher la
  dépendance CMake manquante.
- La CI GitHub compile Debug + Release sur chaque PR : avec MSVC tout le projet, FluxSimTests et FluxTests
  (`.github/workflows/msvc.yml`) ; avec GCC 14 sous Linux FluxSim, FluxSimTests et le
  serveur (`linux.yml`). Le build monolithique (`FLUX_MONOLITHIC`, préréglage `msvc-monolithic`, sans éditeur) est
  compilé par `monolithique.yml` sur les PR qui touchent au build et sur master.
- Juger les performances en Release seulement, jamais en Debug.

## Choix d'architecture (décidés, ne pas remettre en cause sans le demander)
- Vulkan 1.3 minimum (décision de Bruno du 2026-10-19), derrière une couche RHI (`include/Flux/Renderer/RHI`) ; C++23 ;
  volk, vk-bootstrap, VMA ; shaders Slang.
- Configurations (décision de Bruno du 2026-10-29) : chaque fonctionnalité est conçue d'abord pour la configuration
  recommandée (classe RTX 3060 / RX 6700 XT : mesh shaders, calcul asynchrone…), puis reçoit un repli pour la
  configuration minimum (GTX 1060 / RX 5700) : version allégée ou coupée, choisie seule au démarrage. Le minimum doit
  tourner, mais ne bride jamais les fonctionnalités ni le rendu de la configuration recommandée.
- Mondes géants : secteurs `int64` (1e9 m) + positions `double`, rendu relatif à la caméra, reverse-Z infini.
- Scène EnTT. Chaque composant s'enregistre une fois (`Sim/src/Scene/Registration/`, un fichier par domaine) : inspecteur et sauvegarde JSON en
  sont générés. Un champ retiré passe par `.RemovedField`, un champ remplacé par un autre de sens différent par
  `.ConvertedField` (conversion des anciennes scènes à la lecture).
- Interface maison FluxUI en mode immédiat (`if (ui.Button(...))`), partagée éditeur/jeu. Jamais d'ImGui.
- Physique Jolt, privée au moteur ; un monde physique par vaisseau.
- Ce qui concerne l'affichage est calculé par le GPU, pas par le CPU (tuiles de planète en compute shader). La
  collision des planètes reste sur le CPU en double.

## Règles à respecter
- Accès du jeu au moteur (décision de Bruno du 2026-12-16, façon Unreal) : le jeu se sert directement des en-têtes
  publics du moteur (`include/Flux/…` de Sim, Net, Engine) ; une classe utile au jeu passe de `src/` à `include/` avec
  `FLUX_API` (`FLUX_SIM_API` dans Sim), classe par classe, au lieu d'ajouter une porte étroite dans `Engine`. Restent
  privés : Vulkan (derrière le RHI) et Jolt (lié dans FluxSim, une 2e copie dans le jeu planterait : enrichir
  `PhysicsWorld`). La compatibilité de GameModule.dll est vérifiée seule (empreinte des en-têtes publics,
  `cmake/WriteInterfaceId.cmake`) : rien à incrémenter pour l'API.
- Changer les champs sauvegardés d'un composant : incrémenter `SceneFormatVersion`
  (`Sim/include/Flux/Core/SceneVersion.hpp`), une seule fois par PR.
- Relief des planètes en deux exemplaires : `Terrain::GetHeight` (C++) et `Height` dans `shaders/PlanetRelief.slang`.
  Toute modification va dans les deux ; `PlanetGpuTests` vérifie qu'ils restent égaux.
- Courbe de tons AgX en deux exemplaires : `shaders/ToneCurve.slang` et `ToneCurve.cpp` (couleur de fond des scènes
  sans ciel). Toute modification va dans les deux.
- Semis des arbres en deux exemplaires : `SowPlace` (`shaders/PlanetTrees.slang`, avec le climat et les biomes de
  `shaders/PlanetClimate.slang`) et `Planetology::SowPlain` (`TreeSowing.cpp`, collision) ; `VegetationGpuTests` les
  compare.
- Performances : pas d'allocation ni de copie par image dans le code chaud ; dire dans la PR ce qui coûte (appels de
  dessin un par un, parcours quadratiques) ; mesurer (panneau Moteur, timestamps GPU) avant d'optimiser.
- Feuilles de route (`Engine/ROADMAP.md`, `Editor/ROADMAP.md`) : chaque objectif porte son état (demande de Bruno) :
  ✅ atteint, 🔧 à améliorer (fait, limites dites sur la ligne), 🔨 commencé, ⬜ à faire. Mettre à jour à chaque PR.
- Commentaires : dire pourquoi, pas répéter le code ; garder la densité du code voisin.
- Structure modulaire, orientée objet suivant le besoin (décision de Bruno du 2026-10-19) : un module = une
  responsabilité, rangé dans son domaine ; les services du moteur sont des classes qui possèdent leurs ressources
  (RAII), avec leur détail caché (pimpl ou classe privée) et une interface courte. Exception voulue, l'ECS : les
  composants restent des données simples (pas de méthodes virtuelles ni d'héritage), la logique va dans des systèmes
  (`Weapons::Update`…). Le gameplay va dans le module du jeu, le moteur ne garde que les briques réutilisables.
- Ne jamais désactiver ni sauter un test pour obtenir une CI verte.
- Build monolithique de l'alpha (`Engine/ROADMAP.md`) : le code ne dépend pas d'être en DLL. Pas de chargement dynamique
  obligatoire hors module du jeu en développement, pas d'état global qui supposerait une copie par DLL.

## Façon de travailler avec Bruno
- Une PR par étape, depuis une branche `claude/<sujet>` partant de master à jour.
- Description de PR : un paragraphe « Avant : », un paragraphe « Après : », puis « Comment : ».
- Bruno teste dans Visual Studio (Git > Récupérer, choisir la branche, Git > Tirer, Générer). Quand il écrit
  « fusionne », Claude fusionne la PR sur GitHub (méthode merge). Ne pas lui demander de fusionner ni de pousser.
- Il veut un avis franc sur la qualité et les performances du code, et une question quand plusieurs choix existent.
- Avant de toucher à un fichier de scène ou d'asset de Bruno, regarder ce qu'il contient : ce sont ses réglages.

## Économie de tokens (demande de Bruno du 2026-10-23)
- Tâche de plusieurs fichiers ou à choix d'architecture : d'abord un plan court (fichiers touchés, étapes, choix à
  trancher) validé par Bruno, puis le code. Petite tâche (doc, fusion, question) : directement, avec un effort bas.
- Effort de réflexion normal par défaut ; Bruno demande un effort bas au cas par cas. Quand une tâche demande plus
  (bug difficile, architecture, shaders), Claude peut monter l'effort lui-même (accord de Bruno du 2026-10-23) et
  le dit en une ligne.
- Lire les fichiers par morceaux (recherche, plages de lignes), jamais un gros fichier en entier sans besoin.
- Contexte : `.claude/settings.json` résume la conversation à 400 000 tokens. Un sujet nouveau va dans un nouveau
  fil plutôt qu'à la suite d'un fil déjà long ; proposer à Bruno de compacter (`/compact`) ou d'ouvrir un fil quand
  le contexte n'est plus utile au sujet en cours.
