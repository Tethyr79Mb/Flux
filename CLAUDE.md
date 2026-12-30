# Flux : moteur, éditeur et jeu Ars Solaris

Moteur de jeu 3D spatial (FluxEngine), son éditeur (FluxEditor) et le jeu **Ars Solaris** : piloter un vaisseau depuis
le cockpit, se poser sur des planètes sans chargement, marcher à bord et en sortir. Avancement : `Engine/ROADMAP.md` et
`Editor/ROADMAP.md`. Pas d'autre document long à entretenir dans le dépôt (Bruno, 2026-12-22).

## Langue
- Tout en français : commentaires, commits, PR, interface, journaux. Identifiants du code en anglais.
- Bruno, le propriétaire, débute avec Git : vocabulaire minimal, étapes de Visual Studio en français.

## Organisation
- `Sim/` : FluxSim, la simulation sans rendu (aussi sous Linux). N'inclut jamais rien de `Engine/`.
- `Net/` : FluxNet, le réseau, au-dessus de FluxSim, jamais du rendu ; interface publique petite et stable.
- `Engine/` : FluxEngine, rendu, audio, entrées, FluxUI ; shaders Slang dans `shaders/`.
- `Editor/` : FluxEditor.exe.
- `Game/Sim/` : le jeu simulé (FluxSim seule, aussi sous Linux) ; état dans un `SimState` par simulation, jamais global.
  Rangé par domaine (`Combat`, `Navigation`, `Ship`, `Missions`, `Player`), comme `Game/Module/src` et `Tests/src/Game` ;
  à la racine, seulement ce qui sert à tous. Inclure avec le dossier : `"Combat/Weapons.hpp"`.
- `Game/Module/` : GameModule.dll (touches, affichages) et le projet avec ses `assets/`. `Game/Client/` : le jeu.
  `Game/Server/` : le serveur sans rendu.
- `Tests/` : FluxSimTests (`Tests/Sim`, aussi sous Linux) et FluxTests (`Tests/src`), un `*Tests.cpp` par domaine.
- En-têtes publics dans `include/Flux/<Domaine>/`, code dans `src/<Domaine>/`. CMake trouve les sources seul.
- Git LFS pour les assets ; la CI ne les télécharge pas. Sources lourdes (`.blend`, textures 4K) hors du dépôt.

## Compiler
- Windows, Visual Studio + MSVC, préréglages `msvc-debug` et `msvc-release`.
- Après une mise à jour : Tirer puis Générer suffit. Ne jamais conseiller « Tout régénérer » ni « Supprimer le cache et
  reconfigurer ». Si la compilation incrémentale casse, chercher la dépendance CMake manquante.
- CI sur chaque PR : MSVC Debug + Release avec les tests ; GCC 14 sous Linux pour FluxSim, FluxSimTests et le serveur.
- Performances jugées en Release seulement.

## Choix d'architecture (décidés, ne pas remettre en cause sans le demander)
- C++23, Vulkan 1.3 minimum derrière une couche RHI, shaders Slang.
- Concevoir d'abord pour la configuration recommandée (RTX 3060 / RX 6700 XT), puis un repli choisi seul au démarrage
  pour la minimum (GTX 1060 / RX 5700), qui ne bride jamais la recommandée.
- Mondes géants : secteurs `int64` (1e9 m) + positions `double`, rendu relatif à la caméra, reverse-Z infini.
- Scène EnTT : composants = données simples, logique dans des systèmes. Chacun s'enregistre une fois
  (`Sim/src/Scene/Registration/`). Champ retiré : `.RemovedField` ; remplacé par un sens différent : `.ConvertedField`.
  Un en-tête par domaine dans `Sim/include/Flux/Scene/Components/` : n'inclure que ceux dont le fichier se sert, et de
  préférence dans le `.cpp`.
- Interface maison FluxUI en mode immédiat, jamais d'ImGui. Physique Jolt, un monde physique par vaisseau.
- L'affichage est calculé par le GPU ; la collision des planètes reste sur le CPU en double.
- Un module = une responsabilité ; services du moteur en classes RAII à interface courte, détail caché. Le gameplay va
  dans le jeu, le moteur ne garde que les briques réutilisables.
- Alpha en un seul exécutable (`FLUX_MONOLITHIC`) : pas de DLL obligatoire hors module du jeu en développement, pas
  d'état global qui supposerait une copie par DLL.

## Règles à respecter
- Le jeu se sert directement des en-têtes publics du moteur ; une classe utile au jeu passe de `src/` à `include/` avec
  `FLUX_API` (`FLUX_SIM_API` dans Sim). Restent privés : Vulkan (derrière le RHI) et Jolt (enrichir `PhysicsWorld` : une
  2e copie dans le jeu planterait). Compatibilité de GameModule.dll vérifiée seule, rien à incrémenter.
- Champs sauvegardés d'un composant changés : incrémenter `SceneFormatVersion`
  (`Sim/include/Flux/Core/SceneVersion.hpp`), une seule fois par PR.
- Code en deux exemplaires, à modifier ensemble :
  - relief : `Terrain::GetHeight` et `Height` (`shaders/PlanetRelief.slang`), comparés par `PlanetGpuTests` ;
  - tons AgX : `shaders/ToneCurve.slang` et `ToneCurve.cpp` ;
  - semis des arbres : `SowPlace` (`shaders/PlanetTrees.slang`, `PlanetClimate.slang`) et `Planetology::SowPlain`
    (`TreeSowing.cpp`), comparés par `VegetationGpuTests`.
- Pas d'allocation ni de copie par image dans le code chaud ; dire dans la PR ce qui coûte ; mesurer avant d'optimiser.
- Feuille de route concernée mise à jour à chaque PR, en bref : ✅ atteint, 🔧 à améliorer (limites dites), 🔨 commencé,
  ⬜ à faire.
- Commentaires : dire pourquoi, pas répéter le code.
- Ne jamais désactiver ni sauter un test pour obtenir une CI verte.

## Travailler avec Bruno
- Une PR par étape, branche `claude/<sujet>` depuis master à jour. Description : « Avant : », « Après : », « Comment : ».
- Bruno teste dans Visual Studio (Git > Récupérer, choisir la branche, Git > Tirer, Générer). Quand il écrit
  « fusionne », Claude fusionne sur GitHub (méthode merge). Ne pas lui demander de fusionner ni de pousser.
- Avis franc sur la qualité et les performances, et une question quand plusieurs choix existent.
- Avant de toucher à une scène ou un asset de Bruno, regarder ce qu'il contient : ce sont ses réglages.

## Économie de tokens
- Tâche de plusieurs fichiers ou à choix d'architecture : plan court validé par Bruno, puis le code. Petite tâche :
  directement, effort bas. Claude peut monter l'effort lui-même si la tâche le demande, en le disant en une ligne.
- Lire les fichiers par morceaux, jamais un gros fichier en entier sans besoin.
- Un sujet nouveau va dans un nouveau fil ; proposer `/compact` quand le contexte ne sert plus.
