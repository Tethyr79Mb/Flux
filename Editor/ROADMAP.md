# Feuille de route de l'éditeur (FluxEditor)

Éditeur de scènes et d'interfaces d'**Ars Solaris**, construit avec FluxUI (pas d'ImGui). Ce fichier dit où on en est
et ce qui vient ensuite. L'ordre des sections « Prochaines étapes » est une proposition : Bruno décide.

Légende : ✅ atteint · 🔧 à améliorer (fait, avec des limites connues, dites sur la ligne) · 🔨 commencé (en cours ou PR ouverte) · ⬜ à faire

## Où on en est

### Fenêtre et panneaux
- ✅ Panneaux ancrés en onglets avec glisser-déposer, panneaux flottants redimensionnables, disposition enregistrée.
- ✅ Thèmes : Sombre (gris neutres et accent bleu), Clair, Graphite, Ars Solaris, sur trois niveaux (fond, panneaux,
  champs) ; barre de titre Windows sombre sauf avec Clair.
- ✅ Police Inter (OFL) pour l'interface de l'éditeur ; densité Compacte (par défaut, texte 13 px, marges serrées) ou
  Confortable (Paramètres > Interface).
- 🔧 Taille de l'interface (Paramètres > Interface, 80 % à 200 %) : texte, marges, boutons et arrondis. À améliorer :
  les largeurs fixées par le code (panneaux à leur première ouverture, vignettes du Contenu) ne suivent pas.
- ✅ Barre de menus (Fichier, Édition…), dialogues Windows natifs, étoile dans le titre si la scène est modifiée.
- ✅ Menus du jeu : interfaces posées dans les scènes (plus de menu global du projet, qui s'ouvrait sur un écran titre) ;
  champ « Touche d'ouverture » des fenêtres ; « Ouvrir une fenêtre » vers une fenêtre d'une autre interface, par son nom.
- ✅ Barre d'outils : nouvelle scène, ouvrir, enregistrer, annuler / rétablir, Jouer et Pause au milieu, Paramètres à droite.
- 🔧 Paramètres : catégories à icônes à gauche (Graphiques, Son, Touches, Interface, Système), réglages en groupes
  titrés avec une aide sous chacun, préréglages Bas à Ultra, « Rétablir par défaut » par page, recherche des touches.
  Limites : V-Sync non enregistrée ; pas de seconde touche (où sont les boutons de la manette) ; pas d'aperçu du thème avant de le choisir.
- ✅ Console.
- 🔧 Vue seule en plein écran (F11, Fenêtre > Vue seule ; Échap ou F11 pour sortir) : la vue 3D ou le jeu (F5) sur
  tout l'écran, sans panneaux ni aides ; Alt+Entrée garde le plein écran avec les panneaux. Capture F12 en PNG sans
  les aides, dans `Captures/` du projet. Limites : capture à la taille de l'écran seulement (une capture haute
  résolution rendue hors écran viendra si besoin) ; un panneau flottant posé sur la vue est capturé hors vue seule.
- ✅ Version de l'éditeur dans le titre.
- ✅ Logo FluxEngine : icône du programme et de sa fenêtre (losange seul), écran d'accueil pendant le démarrage (code dans l'éditeur, `Editor/src/Platform`, depuis le 2026-12-10), en-tête du README.

### Scène
- ✅ Onglet « Scènes » : scènes en vignettes rangées en dossiers, objets regroupés par type avec icônes, glisser-déposer pour l'ordre et la hiérarchie (l'objet garde sa place dans le monde).
- ✅ Inspecteur généré depuis les composants (listes déroulantes, couleurs avec sélecteur Windows, choix de fichiers).
- ✅ Formes (morph targets) d'un modèle animé dans l'inspecteur (Modèle 3D) : un curseur par forme, « Tout remettre à zéro ».
- 🔧 Inspecteur en onglets à icônes, comme les Propriétés de Blender : une colonne à gauche (Objet, puis un onglet
  par composant, ou par groupe de réglages avec `.Group` : Relief, Sol, Climat, Océan, Atmosphère pour la planète),
  un seul onglet affiché, retenu d'une entité à l'autre. Limites : seule la planète a des groupes (le ciel en
  mériterait), les composants du jeu partagent la même icône, la colonne prend environ 40 pixels aux libellés.
- ✅ Barre d'outils « Texte » : poser un texte à l'écran, choisir sa police (dossier `Polices/` du projet, « Ajouter
  une police... » la copie), sa taille et sa couleur, montrées quand un texte est sélectionné (annulable).
- 🔧 Étiquette flottante (« Placer » > Interface, 2026-11-16) : un texte accroché à un objet, face à l'écran, de taille
  constante, dans la vue et dans le jeu ; un clic dessus sélectionne l'objet. Limites : toujours par-dessus la 3D
  (pas cachée par les objets devant), police de l'interface seulement.
- ✅ Panneau « Placer » : cube, personnage, vaisseaux (maquette, Chasseur), station (maquette, posée à l'horizontale, entrée face à la caméra), station orbitale (catégorie Espace, porte du joueur face à la caméra, avec le hangar du joueur derrière son champ bleu), cible (cube à points de vie), lumières, ciel, soleil, planète, son, interface…
- ✅ Objets du jeu dans « Placer » déclarés par le jeu (`Engine::GetEditorExtensions`, 2026-11-01) : chasseur, cible et stations sont dans GameModule ; l'éditeur ne connaît plus leurs composants.
- ✅ « Placer » en liste à icônes par catégories repliables, avec recherche ; modes du gizmo en pictogrammes dans la vue ; chemin cliquable dans Contenu.
- ✅ Bouton « Monde » de la barre de menus : fenêtre des réglages du monde de la scène (gravité, air, chute max), annulables ; l'objet Monde qui les garde n'est plus montré dans la scène ni dans Placer.
- ✅ Touche F : aller voir l'objet sélectionné (une planète ou un soleil à des millions de km). Soleil posé au centre de la scène ; planète posée en orbite quand la scène a un Soleil (la caméra va la voir), avec un liseré bleuté, des nuages et des arbres (Végétation).
- ✅ Grille au sol dans la vue 3D, comme Unreal et Godot : lignes du mètre, des 10 m et des 100 m qui s'effacent
  au loin, axes X (rouge) et Z (bleu), cachée derrière les objets ; bouton à côté des modes du gizmo et touche G,
  absente en mode Jouer. Limite : son état n'est pas gardé d'une session à l'autre.
- 🔧 Vue 3D : sélection au clic (un vaisseau se sélectionne en entier), contour, gizmo déplacer / tourner / échelle (W, E, R). À améliorer : un seul objet sélectionné à la fois, gizmo dans les axes du monde.
- 🔧 Annuler / refaire (Ctrl+Z, Ctrl+Y). À améliorer : un objet à la fois, l'étoile du titre reste après une annulation.
- ✅ Aimant des armes : une arme lâchée sur un emport dans l'onglet Scènes, ou déplacée au gizmo à moins de 1 m de
  lui, s'y fixe (enfant, à sa place exacte) ; refus expliqué si l'emport ne l'accepte pas (genre, taille, déjà occupé).
  Depuis le 2026-11-01, la règle (ce qui est arme, emport, et le refus) est déclarée par le jeu (`MountRule`).
- 🔧 Mode Jouer (F5), pause (F6), scène en lecture seule pendant le jeu. Le HUD du jeu (infos de vol, manche de la souris, missions, cibles) se dessine dans la vue. À améliorer : la scène est copiée en JSON, lent sur une grosse scène.
- ✅ Scène de démarrage du projet.

### Contenu (assets)
- 🔧 Explorateur de fichiers : arbre de dossiers, vignettes avec icônes Windows, nouveau dossier, renommer, déplacer (les références des scènes suivent), corbeille. À améliorer : pas d'aperçu des images et des modèles, `.gltf` refusé.
- ✅ Copie des assets à côté de l'exe, rechargement à chaud des images, modèles et textures du sol.
- 🔧 Panneau « Végétation » : régler un biome (zones du relief, altitude, température, humidité, forêts, espacement, taille des bosquets, espèces et
  leur part) ou une espèce d'arbre (variantes et leurs 3 modèles, taille, espacement, pente, teinte, couleur des cimes, plante du sous-bois, litière au pied, rayon et hauteur du tronc pour la collision), ouvert par
  un double-clic dans le Contenu ; clic droit « Nouveau biome... » / « Nouvelle espèce... ». Les planètes suivent en
  direct (une dizaine d'aperçus par seconde pendant un glisser), Ctrl+S enregistre, fermer sans enregistrer revient au
  fichier, Ctrl+Z / Ctrl+Y quand la souris est sur le panneau. Les espèces désignées par les biomes suivent un
  déplacement. À améliorer : un fichier ouvert à la fois ; clés inconnues du fichier perdues à l'enregistrement ; pas
  d'aperçu « où pousse ce biome » sur une carte ; pas de bouton « Modifier » à côté des biomes dans l'inspecteur.

### Interfaces du jeu
- ✅ Éditeur de `.fluxui` : écran à la résolution choisie, poignées, ancres, propriétés, fenêtres, boutons, liaisons (catégorie puis valeur), onglets, zones de défilement, listes déroulantes, champs de texte.

### Claude branché sur l'éditeur (MCP)
- 🔧 Serveur MCP local (`http://127.0.0.1:7777/mcp`, déclaré pour Claude Code dans `.mcp.json` à la racine du dépôt) :
  mesures du panneau Moteur, objets (lire, modifier, créer, dupliquer, supprimer, sélectionner, annuler), composants,
  caméra, panneau Placer, capture d'écran PNG, ouverture d'une scène (`open_scene`), vue de débogage des ombres
  (`debug_view`), mode Jouer (`play`), sièges (`sit` : aux commandes sans clavier), commandes du joueur tenues un temps donné (`input` : touches et manche) et état de vol d'un vaisseau (`ship_state`), interfaces `.fluxui` (lister, ouvrir, lire, ajouter, régler, déplacer,
  supprimer, enregistrer sur demande). Tout passe par l'historique ; seul `save_interface` écrit sur le disque.
  « Claude connecté » dans la barre d'état jusqu'à 2 min après sa dernière commande, allumé pendant qu'il agit.
  À améliorer : capture avec la grille et le gizmo, pas de réglages du rendu (V-Sync, FSR…) ni de relevé de mesures
  de 10 s, rien dans le jeu (Ars Solaris.exe), port réglable seulement par `FLUX_MCP_PORT`.
- ⬜ Prioritaire : captures avant/après sur le même cadrage, un réglage changé entre les deux.
- ⬜ Prioritaire : mesure sur 10 s (moyenne, pire image, temps par passe GPU).
- ⬜ Prioritaire : lire la console et les erreurs de validation Vulkan.
- ⬜ Recharger les shaders sans relancer l'éditeur.
- ⬜ Signets de caméra (retrouver un point de vue exact).

## Prochaines étapes

### Interface plus professionnelle (Bruno, 2026-12-16, plan en 6 étapes)
- ✅ Fondations : police, densité, couleurs des thèmes, barre de titre sombre.
- ✅ Icônes Lucide (ISC) d'un seul style, dans l'atlas de la police (MSDF, un appel de dessin), teintées par famille
  d'objets ; `Engine/tools/MakeIconFont.py` refait `Icons.ttf` quand une icône s'ajoute.
- ✅ Inspecteur : en-tête de l'objet (icône, nom, genre), filtre des réglages sur tous les composants, unités en
  grisé dans les champs (tirées du libellé « (m) »), menu ⋮ par composant (valeurs par défaut, copier, coller,
  revenir au prefab, retirer).
- ✅ Barre d'état : images/s (V-Sync signalée) et temps du GPU, en moyenne sur une demi-seconde.
- 🔧 Panneau Scène en vraie hiérarchie (nœud de la scène, racines dans l'ordre de la scène), filtre par type, marque
  des exemplaires de prefab, œil de visibilité ; scènes dans Contenu, ouvertes en onglets au-dessus de la vue (une
  seule chargée, l'onglet la remplace), retrouvés au lancement suivant avec la scène affichée. Limites : l'œil
  seulement sur les modèles et décalques (champ « Visible » enregistré, enfants non cachés).
- 🔧 Barre d'outils : sélecteur Scène / Interface / Modèle (dernier onglet de chaque sorte), « Recompiler le jeu »
  (cible GameModule compilée en arrière-plan dans l'environnement de Visual Studio, rechargée en gardant la scène,
  erreurs dans la console), « Code » (ouvre dans Visual Studio la définition du composant affiché par l'inspecteur),
  outils de texte contextuels. Limites : Windows + Visual Studio seulement ; un changement d'en-tête public du moteur
  demande de relancer l'éditeur.
- ✅ Contenu : chemin cliquable, mode liste (nom, type, taille, date de modification ; colonnes cachées si le
  panneau est étroit), vignettes plus petites dont Ctrl + molette change la taille, nom complet du fichier en
  info-bulle ; dossier, mode et taille retrouvés au lancement suivant (`FluxEditor.session.json`, par projet).
- 🔧 Aperçus dans Contenu : planche de vignettes partagée (256 cases de 128 pixels en une seule image d'interface,
  vignettes des matériaux comprises) ; images réduites en arrière-plan ; modèles, et matériaux sur une sphère, dessinés
  un par un dans le studio du visualiseur par une vue hors écran (`ModelThumbnails`) ; gardées dans
  `Cache/Vignettes/Contenu`. Limites : environ une seconde chacun la première fois ; vignette pas refaite quand seules
  les textures d'un modèle ou d'un matériau changent.
- ⬜ Plus tard : onglet Shaders (rechargement à chaud, erreurs, éditeur de texte).

### Confort d'édition
- ⬜ Dupliquer (Ctrl+D), copier / coller des objets de la scène.
- ⬜ Sélection multiple (clic + Maj, rectangle) ; l'annulation devra suivre plusieurs objets.
- ⬜ Gizmo dans les axes de l'objet (aujourd'hui : déplacement et rotation dans les axes du monde).
- ✅ Aimantation comme Unreal : déplacement sur la grille du monde (1 cm à 10 m), rotation par pas (5° à 90°), échelle par pas (0,0625 à 10), chacune activable avec son pas en haut de la vue ; Ctrl tenu l'inverse le temps d'un glissement.
- 🔧 Poser au sol (bouton dans la vue, touche Fin) : un objet posé depuis Placer ou glissé à l'horizontale descend sur ce qui est dessous, ou sur le plan de la grille sans planète. À améliorer : le dessus d'un modèle est celui de sa boîte (pas de sa forme), le relief des planètes n'est pas suivi, réglages oubliés à la fermeture.
- ⬜ Glisser un modèle ou un son du Contenu directement dans la vue 3D.

### Contenu
- ⬜ Aperçu des images et des modèles dans les vignettes.
- 🔨 Visualiseur de modèles, façon Static Mesh Editor (Bruno, 2026-12-06) : double-clic sur un .glb, onglet au-dessus de la vue avec sa propre scène (sol, ciel de studio ou celui de la scène, soleil réglable), caméra en orbite, panneau « Modèle » (triangles, sommets, taille), un .fluxmat par matériau (comme l'inspecteur, « Modifier » ouvre le panneau Matériau), vues du G-buffer, niveaux de détail (triangles, écart, niveau imposé), modèle de collision voisin à la place du modèle. À faire : vue des masques des couches, collision en fil de fer par-dessus le modèle, puis scène et modèle visibles en même temps (visualiseur en panneau ancrable, redessiné quand il change). L'aperçu a sa propre vue de rendu : la scène garde ses tuiles de planète et son anticrénelage.
- ⬜ Accepter les `.gltf` (pas seulement les `.glb`).
- ⬜ Annuler un déplacement de fichier qui remet aussi les anciens chemins dans les scènes.

### Prefabs
- 🔧 Créer un prefab depuis l'inspecteur, le placer depuis « Placer », l'ouvrir pour le modifier (double-clic dans
  Contenu) ; champs modifiés marqués, « Revenir au prefab », « Délier ». Prefab introuvable : exemplaire gardé vide,
  signalé dans l'inspecteur. À améliorer : pas encore « Appliquer au prefab ».
- ⬜ « Appliquer au prefab » : envoyer les modifications d'un exemplaire dans le prefab sans l'ouvrir.
- ⬜ Glisser un prefab du Contenu dans la vue.
- ⬜ Remplacer les vaisseaux codés en dur dans « Placer » par des prefabs.

### Son (Bruno, 2026-11-01)
- ⬜ Table de mixage : bus (Général, Effets, Musique, Voix, Interface), volume, muet, solo, effets ; la musique baisse sous les voix.
- ⬜ Création de sons (`.fluxsound`) : couches, variantes au hasard, réglages pilotés par le jeu, générateur de bruitages.
- ⬜ (Optionnel) Musique dynamique ; composition dans un logiciel externe (Reaper, LMMS).

### Animation (Bruno, 2026-11-22)
- 🔧 Graphe d'animation choisi dans l'inspecteur (champ « Graphe » de l'Animation, fichiers `.fluxanim`). À améliorer : le graphe s'écrit à la main dans son fichier.
- ⬜ Panneau du graphe d'animation : états et transitions en nœuds, aperçu du personnage, paramètres réglables pendant l'aperçu ; même widget de nœuds que le graphe de missions.

### Missions (Bruno, 2026-11-08 ; étape 2 du plan de `Engine/ROADMAP.md`)
- 🔧 Éditeur de missions en nœuds : `.fluxmission` ouvert d'un double-clic dans le Contenu (ou « Nouvelle mission »), dans un onglet au-dessus de la vue ; ajouter, relier, insérer sur un lien, déplacer, supprimer, annuler, Ctrl+S ; réglages de l'étape dans le panneau « Mission », défauts écrits sur l'étape et listés. Sortes d'étapes déclarées par le jeu (`EditorExtensions::AddGraphKind`), vue réutilisable pour d'autres graphes. Limites : groupes et lieux tapés à la main, ordre de mission sur une seule ligne, pas de copier-coller. Pendant Jouer, étapes en cours, faites et arrêtées marquées sur le graphe de la mission du joueur ; une mission finie ne montre plus rien.

## Plus tard
- ⬜ Mise à l'échelle DPI (écrans 125 %, 150 %).
- 🔧 Éditeur de matériaux (Bruno, 2026-11-18) : matériaux multicouches (`.fluxmat`, voir Engine/ROADMAP.md) créés dans le Contenu (« Nouveau matériau ») et réglés dans le panneau « Matériau » (couches, images, masque, teinte, répétitions, métal, rugosité, relief, bord ; annuler, Ctrl+S) ; branchés sur un matériau du glTF dans l'inspecteur du Modèle 3D (« Matériaux du modèle », liste voisine du modèle). Chaque réglage se voit sur les modèles au relâché, avant l'enregistrement. Limites : le modèle est relu en entier à chaque réglage (environ une seconde pour un vaisseau ; à remplacer par une simple réécriture de la table des couches quand seules les valeurs changent) ; pas d'aperçu sur une sphère ; branchement par modèle (tous ses objets), pas par objet ; un .fluxmat déplacé dans le Contenu n'est pas réécrit dans les listes des modèles ; pas de matériau à une seule couche qui remplace celui du glTF sans masque autrement que par une couche « Partout ». Case « Verre » (2026-12-16) : transmission, teinte, rugosité, indice, épaisseur et absorption à la place des réglages du glTF ; un `.fluxmat` peut n'avoir que le verre.
- 🔧 Bibliothèque de matériaux (Bruno, 2026-12-08) : panneau (Fenêtre > Bibliothèque de matériaux) des `.fluxmat` de `Materiaux/` en vignettes, rangés par sous-dossier, recherche, filtre par surface ; « Bibliothèque » à côté d'une partie dans « Matériaux du modèle » puis un clic pose le matériau ; double-clic : panneau Matériau. « Matériaux de l'objet » dans l'inspecteur du Modèle 3D : un `.fluxmat` par partie pour cet objet seul (bibliothèque comprise, Ctrl+Z l'annule). Champ « Surface » du matériau (métal, roche, terre, verre… ; pour les pas, impacts et frottement à venir). Vignettes : sphère qui porte le matériau, rendue hors écran (voir « Aperçus dans Contenu »).
- ⬜ Éditeur de terrain des planètes (réglages en direct avec aperçu).
- ⬜ Panneau du graphe de génération procédurale (Bruno, 2026-11-25, après celui des missions ; voir `Engine/ROADMAP.md`) : même widget de nœuds, aperçu en direct sur la planète.
- ⬜ Profileur dans l'éditeur, façon Unreal Insights (Bruno, 2026-11-25) : historique des temps CPU par fil et GPU par passe, image lente choisie et détaillée.
- ⬜ Éditeur de particules, façon Niagara (Bruno, 2026-11-25) : émetteurs et modules réglés avec aperçu en direct (réacteurs, explosions, brume des cascades, poussière d'atterrissage).
- ⬜ Séquenceur de cinématiques, façon Sequencer (Bruno, 2026-11-25) : pistes de caméras, objets, animations et sons sur une ligne de temps.
- ⬜ Peinture du terrain et de la végétation à la main, par-dessus le procédural, façon Foliage (Bruno, 2026-11-25) : seules les retouches sont enregistrées.
- ⬜ Modélisation rapide pour bloquer les niveaux, façon Modeling Mode (Bruno, 2026-11-25) : boîtes, cylindres, extrusions ; le modèle final reste fait dans Blender.

## Dettes et limites connues
- Le mode Jouer copie toute la scène en JSON : lent sur une grosse scène.
- L'étoile du titre reste après une annulation jusqu'à l'enregistrement.
- Les objets du jeu dans « Placer » codent en dur certains chemins (Modeles/Chasseur), dans `Game/Module/src/PlaceItems.cpp`.
