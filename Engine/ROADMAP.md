# Feuille de route du moteur (FluxEngine)

Moteur 3D spatial du jeu **Ars Solaris** : Vulkan, C++23, Windows. Ce fichier dit où on en est et ce qui vient
ensuite. L'ordre des sections « Prochaines étapes » est une proposition : Bruno décide.

Légende : ✅ atteint · 🔧 à améliorer (fait, avec des limites connues, dites sur la ligne) · 🔨 commencé (en cours ou PR ouverte) · ⬜ à faire

## Où on en est

### Performances du rendu (demandé par Bruno le 2026-10-17)
- ✅ Ombres sans programme de pixel ni faces arrière, petits objets hors des cascades lointaines ; opaques sans
  `discard` (test de profondeur avant éclairage) ; objets ni en vue ni dans une ombre écartés (pose comprise) ; chaque
  carte ne reçoit que les objets, tuiles et arbres dont l'ombre peut tomber dans sa tranche du champ (derrière la
  caméra ou ombre hors champ : écartés ; 416 ombres d'arbres -> 158 sur une vue d'essai) ; heures GPU seulement panneau
  Moteur ouvert (fermé : le compteur d'images/s seul).
- 🔧 Cascades d'ombres lointaines (60 et 200 m) redessinées une image sur deux, à tour de rôle, la carte gardée recalée
  sur la caméra, et seulement si elle couvre encore la même tranche (2026-11-10 : tourner la caméra ne la gardait pas
  moins, des ombres apparaissaient et disparaissaient selon le regard) ; un point hors de sa carte lit la suivante.
  Limites : l'ombre lointaine d'un objet qui bouge a une image de retard ; en tournant, les deux sont refaites.
- 🔧 Sol des cascades proches allégé (2026-12-14) : un sommet sur 2 à 16 quand ses triangles font moins de 2 texels de la
  carte (cascade 200 m : 0,69 ms mesurés avant) ; case « Sol allégé dans les ombres » et tuiles/triangles par cascade au
  panneau Moteur et au relevé. Limites : sol toujours sans faces arrière retirées (jupes), tuile entière dès qu'elle touche la carte.
- 🔧 Objets opaques et ombres rangés en lots (pipeline, modèle, primitive) : les objets identiques en un seul appel
  indirect (instancing), teinte et réglages de chaque objet gardés. Les transparents restent un appel par objet.
- ⬜ Lumières en grappes : étape A4 du plan d'éclairage (section Rendu).
- 🔧 Enregistrement des commandes sur plusieurs fils (demande de Bruno, 2026-11-04), en 3 étapes :
  - ✅ 1. `JobSystem` : fils de travail (cœurs moins un), vol de tâches, attente qui aide, aucune allocation par tâche.
  - ✅ 2. Plusieurs listes primaires par image (choix de Bruno) : `CommandList::Fork` insère des listes à remplir sur d'autres fils, jouées dans l'ordre en une seule soumission ; un pool par command buffer, créé une fois. Aussi dans `Device::Submit`.
  - 🔧 3. Graphe de rendu enregistré en parallèle : préparation et barrières des textures prévues d'abord sur un fil, puis passes réparties en groupes de temps CPU égal (moyenne mesurée par passe), un groupe par liste de Fork, 8 listes au plus. Case « Enregistrement parallèle » et temps CPU par passe au panneau Moteur. Une passe ne se coupe qu'en étapes (3b) : la plus lourde (objets ou sol) fixe le temps.
  - ✅ 3b. Passes lourdes en command buffers secondaires : `CommandList::BeginParallelRenderPass` et `RenderGraph::PassBuilder::BeginParallel`, une liste secondaire par étape remplie par un fil. Scène (objets, arbres, sol, ciel, océan) et ombres (une étape par cascade).
  - 🔧 4. Préparation du rendu en parallèle : chaque entité dessinée (sphère, champ, matrices, contour) calculée par les fils en tranches de 64, poses et listes gardées sur un fil dans l'ordre ; traçantes préparées à côté. Temps par partie au panneau Moteur (« Préparation (CPU) ») et dans les mesures. Reste sur un fil : le parcours des tuiles du sol, les plaines d'arbres, les envois.
  - ✅ 5. Fils pris seulement quand le CPU limite l'image : quand il attend le GPU ou l'écran, tout sur un fil (les listes en plus coûtaient ~0,4 ms, 153 contre 163 images/s chez Bruno). Bascule avec deux seuils et 60 images d'attente ; état au panneau Moteur (« Fils »).
  - Plus tard : Jolt sur le `JobSystem` (il a aujourd'hui ses propres fils, cœurs moins un aussi).

### Chargement et rendu communs à tous les modèles (demandé par Bruno le 2026-10-17)
Station, vaisseau ou décor : le moteur s'adapte au modèle, sans fusion des pièces à la main.
- ✅ Préparation au chargement : matériaux identiques réunis, une primitive par matériau, ombres en un appel par
  modèle, grands modèles découpés en blocs de 16 m écartés un par un (champ, cascades).
- 🔨 Gros modèles par paquets de triangles (Bruno, 2026-10-23 : vaisseaux S ~150 000 triangles, M ~400 000, plus gros
  ensuite, tourelles comprises), en 4 étapes. Fait (étape 1) : chaque primitive d'un modèle fixe découpée au chargement
  en paquets de 64 sommets / 124 triangles (meshoptimizer), avec sphère et cône des normales, sur le fil de chargement
  (Chasseur : 50 ms en Release pour 68 000 triangles, contre 600 ms pour lire ses images ; pas de cache disque tant que
  ça reste petit, à revoir avec les paquets .pak). Fait (étape 2, mesh shaders) : sur une carte qui les a, les
  primitives opaques des modèles fixes sont dessinées paquet par paquet, le GPU écartant ceux hors du champ, tournés
  vers l'arrière ou cachés (pyramide de profondeur) ; compteur « Paquets des modèles » au panneau Moteur et dans le
  relevé. À faire : 2b) même tri en compute + sommets pour une carte sans mesh shaders (aujourd'hui modèle par modèle) ;
  2c) scène persistante sur le GPU (n'envoyer que ce qui bouge ; aujourd'hui les tâches sont refaites par le CPU à chaque
  image, une pour 32 paquets) ; 3) ombres par le même tri ; 4) détail continu façon Nanite (groupes de paquets
  simplifiés). Modèles animés et transparents pas découpés. Gain à mesurer en Release chez Bruno.
- 🔨 Rendu piloté par le GPU, commencé le 2026-10-17. Fait : géométrie de tous les modèles dans des pages partagées
  (modèles animés à part), images et matériaux dans deux tables lues par indice, lots du même pipeline et de la même
  page dessinés en un seul `DrawIndexedIndirect` (plusieurs commandes) ; entités et blocs cachés derrière d'autres
  écartés par un compute shader (pyramide de la profondeur de l'image précédente, case « Objets cachés écartés » et
  compteur au panneau Moteur) ; ajouts aux listes par un atomique par fil (le regroupement par sous-groupe, essayé le
  2026-12-13, faussait les places des arbres faute de reconvergence garantie sous Vulkan). L'élimination hors champ reste sur le CPU (par entité et par bloc, peu coûteuse ; elle
  évite aussi de calculer la pose des personnages hors champ). Reste : ce qu'un mur découvre apparaît une image plus
  tard (seconde passe à faire), les ombres ne profitent pas du test.
- 🔧 Chargement en arrière-plan : modèles lus et décodés sur deux fils, qui rangent aussi leurs images dans une
  mémoire d'envoi ; copies par une file de transfert dédiée quand la carte en a une (repli : la file graphique), depuis
  un anneau d'envoi de 64 Mo pour les petits envois ; mipmaps calculés par la file graphique. Les gros envois (modèles,
  textures du sol) sont asynchrones : aucune image ne les attend, le modèle apparaît quand ses copies sont finies. Un
  modèle ou un sol remplacé est détruit quand le GPU a fini de s'en servir (`Retire`), sans attendre le GPU. Limites :
  les textures du sol (45 Mo) sont encore recopiées dans la mémoire d'envoi par le fil principal, la file de transfert
  traite les lots dans l'ordre (un petit envoi attendu peut passer derrière un gros lot asynchrone de 32 Mo au plus),
  images à l'écran et ciel en panorama lus sur le fil principal, l'écran des images attend encore le GPU quand une
  image change.
- ⬜ Niveaux de détail par bloc générés au chargement, chargement selon la distance.
- ⬜ Physique : mondes des vaisseaux en parallèle (0,18 ms mesurées avec 30 ennemis : pas utile pour l'instant).
- 🔨 Calcul asynchrone : une seconde file du GPU calcule pendant que la première dessine. Le render graph y envoie les
  passes `Async`, coupe l'image en morceaux et fait attendre la première passe qui en dépend ; case « Calculs pendant le
  dessin » au panneau Moteur, tout reste sur une file quand la carte n'en a pas d'autre. Fait : structures du ray tracing
  pendant les ombres et le G-buffer, 0,4 à 0,5 ms de moins par image avec les reflets en rayons (RX 7700 XT, 1080p,
  Bulwark). Limites : buffers seulement (pas de texture), vue principale seulement. Reste : G-buffer avant les ombres
  pour calculer l'occlusion ambiante pendant celles-ci ; reflets (rayons et lissage) sortis de l'éclairage, à condition de
  leur trouver du dessin à recouvrir (ciel et nuages : moins de 0,3 ms mesurées) ; FSR (2,3 ms) pendant l'image suivante.

### Rendu
- 🔨 Limiteur d'images par seconde réglable par le joueur et réduction de la latence (image préparée au dernier moment
  avant l'affichage, VK_KHR_present_wait), après les ombres. Fait : nombre d'images de la swapchain au choix (2 ou 3,
  réglages et panneau Moteur).
- 🔨 Vulkan (volk, vk-bootstrap, VMA) derrière une couche RHI (`include/Flux/Renderer/RHI`) : un autre backend (DX12) reste
  possible. Manquent : une liste de commandes par fil (une seule aujourd'hui, sur le fil principal), plusieurs files
  exposées au renderer (la file de transfert reste cachée dans le backend), un cache de
  pipelines (`VkPipelineCache` enregistré sur disque), d'autres copies que `CopyBuffer` (buffer vers texture, texture
  vers texture). Jusqu'à 8 cibles de couleur par passe (`MaxColorTargets`, 2026-11-13). Ray tracing : structures
  d'accélération faites (2026-11-10), liaison aux shaders à faire.
  Fichiers rangés : un en-tête par interface, types communs dans `RHITypes.hpp`, un fichier par bloc Vulkan
  (instance, surface, choix du GPU, device, files, swapchain, images en vol, heures du GPU, diagnostic, envois).
- 🔧 Vulkan 1.4 sur les cartes qui l'ont (2026-11-29), 1.3 minimum sinon (`FLUX_VULKAN_14=0` force 1.3) ; version au panneau Moteur. Du cœur de 1.4 : maintenance5 et push descriptors ; à mesurer avant de les prendre : host image copy, maintenance6.
- 🔨 Ressources des passes données au moment de dessiner (`CommandList::PushResources`, 2026-12-22), sans groupe à créer ni à refaire : push descriptors, ou réserve de groupes sans eux (`FLUX_PUSH_DESCRIPTORS=0` la force). Faits : bloom, anticrénelage, mouvement, grille, image finale ; les autres passes quand on les retouche.
- ✅ Shaders Slang compilés par CMake : seuls les shaders qui incluent un fichier modifié sont recompilés (fichier de dépendances de slangc) ; `-g` coupé en Debug (`FLUX_SHADER_DEBUG_SYMBOLS=ON` pour RenderDoc).
- ✅ Caméra en reverse-Z, plan lointain infini, rendu relatif à la caméra (mondes géants).
- 🔧 Modèles glTF : matériaux PBR métal/rugosité, normales, occlusion, émissif, transparence triée ; fichiers compressés par gltfpack (EXT_meshopt_compression : la station passe de 34 à 5,1 Mo). À améliorer : transparents triés par objet (deux objets qui s'entrecroisent peuvent mal se superposer), `.gltf` non accepté, morph targets seulement sur les modèles animés, coordonnées de texture quantifiées (KHR_texture_transform) ignorées : compresser avec `-vtf`.
- 🔧 Images des modèles compressées en BC7 (Bruno, 2026-12-14) : couleurs, normales, métal-rugosité, occlusion, couches et masques avec tous leurs mips calculés sur le CPU (feuillage : couverture gardée), 4 fois moins de mémoire vidéo qu'en RGBA8. Compressées au premier chargement sur les fils de lecture (moitié des cœurs), puis relues dans `bin/Cache/Modeles/` (un fichier par contenu d'image). Aperçu d'un matériau dans l'éditeur non compressé. Cartes de normales sans hauteur en BC5 (rouge et vert gardés séparément, z recalculé dans `Mesh.slang`), plus fidèles qu'en BC7 à taille égale (étape 2). Limites : PNG encore décodé à chaque chargement (empreinte des pixels) ; vieux fichiers du cache jamais effacés ; normales avec hauteur (relief creusé) et données des couches restent en BC7.
- 🔧 Niveau de détail des modèles (2026-11-16) : chaque modèle fixe reçoit au chargement jusqu'à 4 niveaux simplifiés (meshoptimizer, moitié des triangles à chaque niveau, bords gardés : pas de fente entre pièces), mêmes sommets, chacun découpé en paquets (mesh shaders et repli). Niveau choisi selon l'écart à l'écran (réglage « Détail des modèles » : 4, 2, 1 ou 0,5 pixel), fondu tramé de 0,3 s lissé par l'anticrénelage temporel (seul un modèle en fondu passe par le pipeline à `discard`), sans fondu quand le niveau affiché est trop grossier de plus de 3 fois (caméra arrivée vite ou déplacée d'un coup) ou qu'un niveau plus fin est voulu pendant un fondu, ombres au niveau le plus léger sous un demi-texel de leur cascade. Par modèle : « Détail automatique » et « Priorité du détail ». La « Version lointaine » faite à la main reste possible. À améliorer : un seul niveau pour tout un grand modèle à blocs (une station vue de l'intérieur reste complète), le ray tracing garde le modèle complet, les transparents changent sans fondu, modèles animés pas simplifiés, niveaux refaits à chaque chargement (pas de cache disque), pas encore de compteur par niveau au panneau Moteur.
- 🔧 Ombres du soleil en 4 cascades, pénombre réaliste (PCSS, 2026-11-10 : nette au contact, élargie selon la distance de
  l'obstacle (jusqu'à 500 m) et la taille du soleil, même largeur quelle que soit la cascade, lue au besoin dans une plus
  grossière ; lectures tournées à chaque pixel, lissées par l'anticrénelage temporel ; 16 lectures
  sur la configuration recommandée, 8 sur le minimum ; plus d'escaliers sous un soleil rasant) ; lumières ponctuelles et spots (256 max, sans ombre). À améliorer : les lumières traversent les murs (pas d'ombre).
- 🔧 Ombres du relief au loin : 2 cascades de plus (jusqu'à 3 km, mêlée aux cascades proches dans les 200 premiers mètres, puis 3 à 40 km) dans leur propre carte, où seul le sol des planètes est dessiné (4096 texels chacune sur la configuration recommandée, 2048 sur le minimum) ; gardées tant que la caméra et le soleil ont peu bougé, refaites à tour de rôle toutes les 30 images (60 au minimum), jamais en tournant la caméra (obstacles retenus tout autour d'elle) ; tuiles dessinées avec un sommet sur 2 à 16 dans ces cartes ; tuiles hors du champ dessinées dans les cartes quand leur ombre y tombe (montagne derrière la caméra, soleil dans le dos), cascades proches comprises. Limites : rien au-delà de 40 km ; une montagne cachée derrière l'horizon ne fait pas d'ombre ; un texel de 21 m de 3 à 40 km.
- ⬜ Carte d'horizon du relief (choix de Bruno du 2026-11-01, après la carte lointaine) : ombre des montagnes jusqu'à l'horizon, vue de l'orbite, calculée par sommet dans le calcul des tuiles.
- 🔧 Ombres de contact du soleil (2026-11-30) : 16 pas (8 en Moyenne) dans la profondeur de l'écran, coupées avec les ombres en rayons ; longueur et épaisseur dans le Ciel, qualité dans les options. Limites : ce qui est hors de l'écran ou caché ne projette rien, épaisseur unique pour toute la scène, pas pour les lampes. Reste : cartes d'ombre proches en 4096 en qualité Élevé.
- 🔨 Ombres du soleil en ray tracing (Bruno, 2026-11-10), cartes d'ombre en repli (GPU sans ray tracing, relief, arbres).
  Plan : 1) fondations ; 2) ombres des objets en rayons (un rayon par pixel vers le disque du soleil, lissé par le TAA) ;
  3) débruitage si le TAA ne suffit pas ; 4) relief et arbres. Fait (étape 1) : détection au démarrage (ray queries,
  `FLUX_RAY_TRACING=0` pour l'ignorer), une structure basse par modèle fixe (triangles qui portent une ombre,
  construite à sa première apparition, 64 Mo de travail par image au plus), une structure haute par image (entités en
  vue ou dans une ombre, relatives à la caméra), passe « ray tracing » et compteurs dans le panneau Moteur. Fait
  (étape 2) : ombres des modèles fixes opaques en rayons, dans des passes à part (un rayon par pixel éclairé, lissage
  selon la pénombre, soleil ajouté selon ce qui arrive), retirés des cascades proches ; case « Ombres des objets en
  rayons » pour comparer, vue `debug_view ray_mask`. Limites : seuil d'alpha et modèles animés restent dans les cascades,
  structures non compactées (143 Mo pour la station).
- 🔨 Scènes de test du rendu (`assets/scenes/Rendu/`, 2026-11-10) et vue de débogage « Cartes d'ombre en couleur »
  (panneau Moteur). Fait : scène des ombres (poteaux fins, contact au sol, plans inclinés, abri, barreaux, repères de
  cascades, tour à 350 m) ; scène des matériaux (2026-11-13, primitive « Sphère » : rugosité 0 à 1 en plastique et en
  fer, albédos de 4 à 80 %, six métaux, lumière propre, cubes ; nom de chaque matière en étiquette flottante ; normale exacte de la sphère au pixel, sans facettes dans les reflets miroir). À faire : intérieur sombre, lumières locales. Corrigé
  sur la scène des ombres : pénombre selon la distance (PCSS), fondu entre cascades, décalage normal d'un demi-texel
  (pente du plan à la lecture) ; obstacles jusqu'à 3 km aplatis dans les cartes. Reste : 23 cm par texel de 60 à 200 m.
- 🔧 Ciel spatial généré ou panorama ; volumes « Intérieur » ; lumière de contour. Reflets et ambiante tirés du ciel par le GPU, en HDR, refaits seulement quand le ciel change (`EnvironmentRenderer`, 2026-11-02) : cube de 128 pixels préfiltré GGX (un niveau de mip par rugosité), lumière diffuse dans un cube d'irradiance ; plus de cube 8 bits calculé par le CPU ni de copie C++ du bruit du ciel. À améliorer : ciel seulement (ni la scène, ni l'air de la planète), pas de reflet net (128 pixels), intérieurs en couleur unie.
- 🔧 Exposition automatique et courbe de tons AgX (2026-11-02, à la place d'ACES ; contraste et saturation à mi-chemin entre AgX de base, qui délavait la planète, et « Punchy », trop proche d'ACES) : histogramme de luminance pondéré au centre calculé par le GPU, adaptation de l'œil réglable dans le Ciel (décalage, bornes, vitesse), exposition affichée dans le panneau Moteur ; pré-exposition (2026-11-03 : la scène écrite déjà exposée, prête pour des lumières physiques en 16 bits). À améliorer : réglages par défaut à ajuster à l'œil ; pas de mesure locale (zones claires et sombres à la fois, comme un cockpit face au soleil).
- 🔧 Unités physiques (2026-11-03) : soleil en lux, lampes et réacteurs en lumens (affaiblies en 1/d²), fond du ciel, émissifs et ambiance des intérieurs en cd/m², bornes de l'exposition en EV100 ; anciennes scènes converties (soleil, fond, émissifs, réacteurs, lampes x 2500 vers des lumens réalistes) ou remises aux valeurs réelles par défaut (intérieurs, bornes : choix de Bruno) ; lumière ambiante du ciel à l'échelle d'avant (débouche les ombres) ; étoiles et nébuleuses du fond avec un éclat minimum à l'écran (choix de Bruno : visibles près d'une station éclairée), effacées par la clarté de l'air à l'écran (ciel de jour, halo) quelle que soit la densité de l'atmosphère ; verres (transparents lisses) sans diffus, reflets seuls (diélectriques à 4 %, sans le ciel vus de l'intérieur), ombres des objets reçues. À améliorer (vus sur la scène des matériaux, 2026-11-14) : verre, voir sa ligne ; reflet de l'habitacle sur la verrière absent (sonde de reflets du vaisseau) ; valeurs de la station et des modèles à ajuster à l'œil ; le soleil ne dépend pas encore de la distance de l'Orbite.
- 🔨 Verre (Bruno, 2026-12-16), une PR par étape. Fait (1) : verre lu du glTF (Transmission, indice et volume du Principled BSDF de Blender) ou de la case « Verre » d'un `.fluxmat` (`Materiaux/Verres` : clair, ambre, fumé) ; fond teinté par mélange à deux sources : couleur de base, Fresnel selon l'indice, absorption dans l'épaisseur (plus forte en biais) ; deux verres superposés et les deux faces d'une bulle se composent justes, sans copie de l'image. Ancien transparent lisse : même chemin, teinté de sa couleur de base à pleine clarté, assombri de son alpha. Vu de l'intérieur (caméra dans la boîte du modèle, faces arrière), le verre ne colore plus la vue (2026-12-25, demande de Bruno : cockpit du Manta jauni) ; il reste teinté du dehors. Limites : image de Transmission non lue (facteur seul). À faire : (2) réfraction et verre dépoli (copie de l'image, flou selon la rugosité), (3) ombres colorées ou partielles (rayons ; repli des cascades à choisir), (4) reflets en rayons sur le verre, salissures et rayures.
- 🔧 Exposition propre aux intérieurs (2026-11-03, d'après une image de Star Citizen) : compensation (-1 stop par défaut) et bornes de l'œil (EV100 3 à 7, choix de Bruno : l'image bouge peu en regardant les lampes ou une porte au soleil) réglées dans l'Intérieur, pour garder une station sombre et contrastée au lieu de la remonter au gris moyen. La boîte d'un Intérieur compte en entier (sol et murs posés sur ses faces), le fondu se fait dehors. Dans l'espace, le ciel n'entre plus dans la mesure de la lumière (ses étoiles, à éclat minimum à l'écran, fermaient l'œil jusqu'à la borne). Dans l'espace (hors de l'air et des Intérieurs), l'œil reste réglé sur le soleil (2026-11-15, choix de Bruno) : pas plus de 3 stops sous le gris moyen au soleil (réglage du Ciel), le côté nuit d'une planète (sol et nuages : lumière du ciel la nuit abaissée de 12 à 2 %) reste sombre au lieu d'être remonté au plein jour par la lumière ambiante ; au sol, la nuit, l'œil s'habitue encore jusqu'à minEv100 (fondu sur la hauteur de l'air). À améliorer : valeur à régler à l'œil pièce par pièce ; un vaisseau à l'ombre de la planète est aussi sombre que son côté nuit.
- ✅ Tramage de la sortie 8 bits (2026-11-22) : bruit triangulaire d'un niveau en sRGB, neuf à chaque image, dans l'image finale ; plus de marches dans les dégradés lents (sol, parois, planète vue de l'espace). Noir et blanc purs gardés.
- ⬜ Étalonnage couleur par table (LUT 3D après la courbe de tons), réglable par scène.
- ⬜ Éclairage réaliste (plan du 2026-11-13 : https://claude.ai/artifact/JprtbD2cuivx7WQ3CnF6Tu ; repli GTX 1060 dans le plan) :
  - ✅ A1. RHI : jusqu'à 8 cibles de couleur par passe (`extraColorTargets`, `extraColors`), vérifié au choix du GPU.
  - 🔧 A2. G-buffer (2026-11-14, 16 octets par pixel : couleur de base et sorte de matériau, normales de la carte et de la face en octaèdre 16 bits, métal, rugosité, occlusion) et passe d'éclairage en compute pour les modèles opaques ; image identique avec et sans ray tracing, temps GPU égal (±0,03 ms). Limites : lampes encore parcourues une à une par pixel (grappes en A4) ; vue de contrôle passée par la courbe de tons.
  - ✅ A3. Sol, arbres (de près et imposteurs), herbe dans le G-buffer (2026-11-16, sortes de matière : modèle, feuillage, brin, imposteur) ; air, ombre des nuages et intérieurs dans la passe d'éclairage, une fois par pixel visible. Image identique à master (sol, forêt, orbite) et plus rapide sur la RX 7700 XT : au sol avec arbres 3,70 → 2,46 ms, forêt 1,71 → 1,44 ms, orbite 2,36 → 2,16 ms (arbres 1,72 → 0,69 ms). Océan et transparents restent en direct.
  - ⬜ A4. Lumières en grappes (16 × 9 × 24), transparents compris.
  - 🔧 A5. Occlusion ambiante GTAO et ombres de contact. Fait (2026-11-18) : GTAO (méthode XeGTAO) des pixels du G-buffer, pleine taille de rendu en Haute, un pixel sur quatre en Moyenne (configuration minimum), bruit moyenné par l'anticrénelage, lissage 5 x 5 aux bords ; n'assombrit que l'ambiante (multi-rebond, occlusion des reflets) ; portée (2 m par défaut), force et fondu dans le Ciel, qualité dans les options, vue « Occlusion ambiante » du panneau Moteur. Limites : pas de mips de la profondeur (rayon borné à 128 pixels à l'écran), océan et transparents sans occlusion, pas de normale courbée. Ombres de contact du soleil (2026-11-30) : 16 pas vers le soleil dans la profondeur de l'écran (8 en Moyenne), sans ombres en rayons, vue « Ombres de contact » du panneau Moteur.
  - 🔨 A6. Reflets de l'écran et sondes de reflets dans les vaisseaux et stations. Fait (2026-11-14) : sondes fixes (composant « Sonde de reflets », 4 au plus par image), capturées par le GPU en 256 pixels (objets opaques sur le ciel), préfiltrées comme le ciel, lues avec parallaxe de boîte et fondu vers le ciel, objets capturés au niveau de détail vu de la sonde (pas de la caméra) ; refaites quand elles bougent, quand le ciel ou le soleil change, à la fin d'un chargement ou à intervalle choisi. À faire : sol des planètes, arbres, eau et transparents absents des captures ; diffus tiré du niveau le plus flou (pas d'irradiance à part) ; capture d'un coup (pas étalée sur plusieurs images) ; pas de boîte dessinée dans l'éditeur ; reflets de l'écran.
  - 🔨 A6b. Reflets en ray tracing, la sonde en repli (choix de Bruno du 2026-12-06 : l'image figée de 256 pixels montre ses carrés sur un miroir proche). Fait : un rayon par pixel jusqu'à 0,6 de rugosité (fondu vers la sonde dès 0,45), tiré dans le lobe GGX (normales visibles), dans la structure des ombres ; point touché retrouvé par les tables des modèles (adresses des sommets et indices, pièces et matériaux), éclairé comme un pixel (soleil et son ombre, ciel ou sonde, lampes, émissif), mip choisi par cône de rayon ; rayon manqué : le ciel filtré. Lissage (16 voisins de même surface sur la largeur du flou du reflet) puis historique (repris sur l'image réfléchie pour les surfaces lisses, sur la surface pour les rugueuses, ramené dans la boîte des voisins, historique gardé seulement sur la même surface (profondeur et nombre d'images mêlées gardés par pixel, moyenne exacte les premières images) : le sol découvert derrière le personnage ne reprend plus son reflet, plus de silhouette granuleuse qui traîne ; sol découvert moyenné plus large, mêlé en valeurs comprimées contre les paillettes des rayons qui touchent une lampe), RayReflectionRenderer. Traînées et grain en mouvement (2026-12-21) : historique repris seulement sur la même profondeur, normale et rugosité (sinon sur la surface elle-même). Tables de 16 384 modèles et 262 144 pièces (la station remplissait les 65 536). L'occlusion ambiante de l'écran ne s'applique plus aux reflets tracés (2026-12-22 : son bruit y remettait du grain après le lissage, et le rayon sait déjà ce qui est caché). Face cachée des matériaux à une face traversée par les rayons (2026-12-22, piste de Bruno : le champ bleu de la porte, invisible du hangar, éclairait son sol). Cases « Reflets en rayons » au panneau Moteur (jeu) et dans Paramètres (éditeur). Sol des planètes proche (2026-12-22, à moins de 2 km) : sommets des tuiles recopiés en float sur le GPU, une structure par tuile (24 nouvelles par image au plus, 768 cases), vu des reflets seuls (pas des ombres) ; au point touché, matières du sol par leur couleur moyenne, sans images ni petit relief (`RayGround`). À faire : arbres, eau, transparents et personnages dans les rayons, cartes de normales et couches au point touché, reflets dans le verre, mesure du coût. À bord d'un vaisseau en vol (2026-12-30) : le mouvement propre des objets est lu, le cockpit garde son historique et un seul rayon par pixel (avant : tenu pour neuf, 4 rayons) ; sol des reflets construit par 6 tuiles par image au plus (avant 24, pics de 10 ms). Un pixel sur quatre tire son rayon dès 0,15 de rugosité (chacun son tour, le lissage prend ceux des voisins), un seul par pixel là où la surface vient d'apparaître (avant 4) : l'éclairage montait à 47 ms près de la Bulwark, toute en métal. Gain et grain à vérifier chez Bruno.
  - ⬜ A7. Ombres des lampes (atlas) et brouillard volumique (froxels).
  - 🔧 B1. Lumière renvoyée par la planète proche (ligne suivante).
  - ⬜ B2. Matières lues au point touché par un rayon.
  - ⬜ B3. Lumière indirecte par sondes DDGI en ray tracing, une grille par vaisseau ; repli GTX 1060 : sondes cuites dans l'éditeur (choix de Bruno du 2026-11-13).
- 🔧 Lumière renvoyée par la planète proche (remarque de Bruno du 2026-10-26). Fait (2026-12-13) : chaque planète ou lune de l'image (4 au plus) éclaire les faces tournées vers elle comme une sphère, selon sa taille apparente, sa part au jour vue d'ici et son albédo vu de l'espace (estimé depuis sol, mer, nuages et air, ou forcé dans l'inspecteur) ; au sol d'une planète à air, le rebond du sol plat d'avant, fondu vers l'albédo vu de l'espace jusqu'au haut de l'air ; éclipse : le soleil caché derrière une planète, pénombre comprise. Même code partout (quelques dizaines d'opérations par pixel, pas de repli). Limites : diffus seulement (pas de reflet de la planète sur les coques), croissant ramené à sa part moyenne (écart sous 6 %), pas d'ombre du vaisseau sur cette lueur.
- 🔧 Matériaux multicouches (remarque de Bruno du 2026-10-26), une PR par étape. Fait (1) : fichier `.fluxmat` (jusqu'à 4 couches répétées : couleur, normales, rugosité, métal, hauteur, teinte, répétition) branché sur un matériau du glTF par la liste voisine du modèle (`Raie.materiaux.json`) ; masque RGBA cuit dans Blender (un canal par couche) dans les UV du modèle ; bord des couches suivant leur relief ; relief des couches ajouté à celui du modèle ; mélange avant le G-buffer (disposition inchangée) ; couche absente du pixel sautée sans lecture ; couche « détail » (2026-12-24) qui nuance ce qui est dessous sans le remplacer, pour le grain vu de près (Bulwark, tourelles) ; images d'une couche assemblées en deux au chargement ; rechargement à chaud de la liste, des matériaux et des images ; filtrage anisotrope x16 des images des modèles. Limites : couches répétées sur les UV du modèle (échelle inégale si leur densité l'est ; pas de triplanaire). Fait (2) : panneau « Matériau » de l'éditeur et « Matériaux du modèle » dans l'inspecteur (Editor/ROADMAP.md), aperçu des réglages non enregistrés sur les modèles (`Engine::PreviewMaterial`, modèle relu). Fait (3) : décalcomanies (ligne suivante). Couches sans répétition visible (`rotation` : image tournée et décalée au hasard par case d'un pavage en triangles fondus, comme le sol des planètes ; 1 à 3 lectures au lieu d'une). Fait (4) : repli GTX 1060 (2 premières couches gardées sans mesh shaders, images des autres non chargées) ; masque d'usure de la Raie cuit dans Blender (`usure.png`, rouge : arêtes, vert : creux ; UV en miroir, donc usure symétrique) et `Raie-coque.fluxmat` (aluminium + métal usé sur les arêtes) sur sa coque. Saleté dans les creux (SurfaceImperfections008, vert du masque ; coupée sur la configuration minimum, 3e couche).
- 🔧 Décalcomanies (idée de Bruno du 2026-10-26) : composant « Décalcomanie » (enfant du vaisseau, boîte au gizmo, contour dans la vue) qui projette une image sur les modèles opaques de sa boîte, après le G-buffer : couleur (alpha : où), teinte, métal et rugosité, relief (normales) ; effacée sur les surfaces de biais ; toutes en un appel, les plus petites que 2 pixels écartées (repli GTX 1060 compris). Limites : peint tout objet opaque dans sa boîte (pas d'identifiant d'objet dans le G-buffer) ; deux décalcomanies superposées : le relief de la dernière remplace celui de l'autre ; images lues sur le fil du rendu à la première vue (à-coup) ; mips au bord des silhouettes (léger liseré possible).
- 🔨 Bibliothèque de matériaux (Bruno, 2026-12-08), une PR par étape. Fait (1) : images des couches communes à tous les modèles (clé : chemins et dates des fichiers) : une texture et une case de la table des images par matière, quel que soit le nombre de modèles ; un modèle dont les matières sont déjà sur le GPU ne les décode plus (aperçu de l'éditeur plus rapide quand seuls les réglages changent) ; image détruite quand plus aucun modèle ne la lit et que rien n'est en lecture. Fait (2) : panneau « Bibliothèque de matériaux » de l'éditeur (Editor/ROADMAP.md) et champ « surface » du `.fluxmat` (métal, roche, verre… : pas, impacts et frottement à venir). Fait (3) : matériaux par objet (`ModelComponent::materials`, un Manta en cuivre, un autre en aluminium) par-dessus la liste du modèle ; chaque combinaison est une variante du modèle sur le GPU (géométrie et structure de ray tracing copiées, images des couches partagées), le modèle tel quel affiché le temps de sa lecture. Fait (4) : premiers matériaux prêts (`Materiaux/Metaux`, `Sols`, `Divers` : cuivre, cuivre oxydé, peinture jaune usée, béton, roche, caoutchouc ; ambientCG CC0, 2K). À faire : bois, tissu, plastique ; géométrie partagée entre variantes si elles se multiplient (flottes).
- ⬜ Ciel plus fin (nébuleuse en 2048 ou 4096, compressée BC6H) réglable dans les détails des options graphiques (idée de Bruno).
- ✅ Élimination hors champ, opaques triés, mesure CPU et GPU (panneau Moteur en sections repliables : temps par passe du graphe de rendu, étapes, scène, mémoire) et de la mémoire (RAM du processus, mémoire vidéo). Graphiques (Bruno, 2027-01-01) : durée de l'image, CPU et GPU sur 10 s, valeurs au survol, et une barre par passe.
- ✅ Relevé des mesures dans un fichier (demande de Bruno du 2026-10-22) : bouton « Enregistrer les mesures (10 s) » du panneau Moteur, ou `FLUX_MESURES=secondes` dès la fin du chargement ; `Mesures/mesures-<date>.txt` à côté de l'exécutable avec réglages, caméra, durées d'image (médiane, 1 % les plus longues), CPU, passes et étapes du GPU (calculs détaillés : tuiles de planète, semis et tri des arbres, objets cachés) et compteurs de la scène (moyenne, min, max ; tuiles calculées et plaines semées à chaque image). À-coups : nombre d'images au double de la médiane, écart d'une image à la suivante, images par nombre de pas de simulation, et les 12 pires images détaillées (CPU par partie, pas, tuiles, semis). Pendant une partie, chaque à-coup est aussi écrit dans le journal (`Journaux/`, jeu et éditeur) avec ce qui a pris du temps et les passes du GPU en cause, et la cadence toutes les 30 s, avec les passes du GPU les plus longues (leurs heures demandées une image sur 16 et juste après un à-coup, pour ne pas ralentir le GPU).
- 🔧 Arrêts du GPU et leur cause (Bruno, 2027-01-01) : horloges du CPU et du GPU reliées (`VK_KHR_calibrated_timestamps`), début et fin de chaque morceau soumis aux files graphique et de calcul. Chaque arrêt est attribué au CPU (mise à jour, préparation, commandes), à l'écran (V-Sync), aux copies ou au passage d'une file à l'autre ; panneau Moteur, relevé des mesures, à-coups du journal et MCP. Limites : rien sur un GPU mal rempli pendant une passe ; arrêt avec des textures reçues compté en entier comme copie. ⬜ Frise CPU / GPU dans le panneau.
- ✅ Feuillage des arbres sans éclairage caché : pré-passe de profondeur (seuil d'alpha), puis éclairage de la seule feuille visible ; ombre des nuages au pixel dans la passe d'éclairage depuis A3 (avant par sommet, mesuré au profiler : 40 % de l'image avant). Feuilles sans reflet du soleil (blanches à contre-jour avant), lumière enveloppante et traversante réglables dans Végétation.
- 🔧 Bords du feuillage lissés (Bruno, 2026-12-21) : équivalent de l'alpha-to-coverage sans MSAA (le moteur n'en a pas) : alpha raidi sur un pixel autour du seuil (`AlphaCoverage`), couverture tramée à chaque image (`CoverageHidden`) et rendue en fondu par la TAA ou FSR ; feuillage de près, sa pré-passe, imposteurs et modèles à seuil. Aiguilles en traits continus au lieu de pointillés. Points blancs clignotants sur les cimes devant le ciel (ray tracing) corrigés le 2026-12-22. Limites : ombres et sondes gardent le seuil net ; sans anticrénelage, seuil fixe ; un léger grain possible au bord à grande vitesse (historique rejeté).
- 🔧 Sol des planètes allégé : sommets compacts de 32 octets au lieu de 60 (2026-12-13 : position et glissement en 16 bits dans la boîte de la tuile, normales en octaèdre ; pages 600 -> 320 Mo au plus), tuiles de près à loin (par bandes de distance), ombre des nuages et air au pixel dans la passe d'éclairage (A3), lectures sous 5 % de poids et couleur moyenne de près évitées. Mesh shaders quand la carte les a (voir « Fonctions selon le GPU »). À améliorer : coût des pixels encore à mesurer chez Bruno.
- ✅ Diagnostic de plantage GPU : étape bloquée et panne du pilote dans plantage-gpu.txt (repères AMD, VK_EXT_device_fault).
- ✅ Étapes de l'image nommées pour les outils de mesure (Radeon GPU Profiler, Nsight, RenderDoc), en Debug comme en Release (VK_EXT_debug_utils si présente).
- ✅ Calcul sur GPU (compute shaders dans le RHI).
- 🔧 Flammes des réacteurs (composant « Réacteur ») : torche qui brûle dans la tuyère et en dépasse à forte poussée
  (Bruno, 2026-12-24), volume calculé au pixel, lumière autour, couleur à part en warp ; à pleine poussée dans
  l'éditeur (jeu arrêté) pour les régler. Limites : pas d'air chaud qui déforme l'arrière-plan ; tuyère supposée droite.

### Planètes (Planetology)
- ✅ Code des planètes réuni dans le domaine Planetology (`Flux::Planetology`, dossiers `Planetology/`).
- ✅ Cube-sphère en quadtree, LOD sans popping (CDLOD), tuiles calculées par le GPU, tout en float (déformation au centre de la tuile calculée en double par le CPU, le GPU n'en calcule que le changement : sol affiché et collision au millimètre près du sol sur une planète comme la Terre, plus de doubles lents sur le GPU) ; une tuile pas encore calculée ne remplace que son quart de la parente (le sol ne clignote plus quand la caméra tourne). Horizon calculé pour chaque tuile (son point le plus haut) ; sol calculé en avance là où va la caméra (2 s de sa vitesse : rien ne change à pied, tuiles prêtes en vaisseau), sans être dessiné avant d'être assez près : le détail ne retombe plus à l'arrêt de la caméra ; et à moins de 500 m tout autour, hors du champ : en tournant, sol et herbe proches sont déjà fins. Découpe selon le relief (2026-12-06) : une tuile se coupe selon son écart mesuré à la parente (0,6 à 2 fois la distance de la découpe par la distance seule, même nombre de tuiles en moyenne) : plus de triangles sur les crêtes et les flancs, moins sur les plaines.
- ✅ Atterrissage depuis l'espace sans chargement ; collision du sol sur le CPU en double, autour des objets. Tuiles de collision construites sur 1 à 4 fils (un quart des cœurs), les plus proches d'abord, sans refaire une tuile en cours (environ 2,5 ms par tuile mesurées sur un Xeon à 2,1 GHz).
- ✅ Atmosphère (ciel vu du sol, brume, halo), océans avec vagues.
- 🔨 Vagues de l'océan par FFT (Tessendorf, plan en 3 PR, 2026-11-16) : 1) ✅ simulation sur le GPU (`OceanWavesGpu`, `shaders/OceanWaves.slang`) : spectre JONSWAP selon le vent (vitesse, direction, longueur de mer, dispersion) calculé par le CPU (`Planetology/OceanWaves`), 3 cascades de 256² (250, 37 et 7,3 m), déplacement, pentes et écume dans des textures avec leurs mips, mer qui se répète après 200 s (vitesses arrondies) ; vérifiée contre la somme directe des ondes (`OceanWavesGpuTests`). Pas encore affichée ni mesurée. 2) 🔧 affichage : sommets de l'eau soulevés jusqu'à 4 km (mip selon l'écart des sommets), normales et écume au pixel jusqu'à 20 km, plan tangent qui suit la caméra en double (`OceanWavePlane`), réglages dans Planète, vagues éteintes sur les hauts-fonds, jupes des tuiles remontées au bord (plus de traits le long des tuiles en eau peu profonde, 2026-12-16), dégradé de couleur selon le fond (couleur près du bord et profondeur du dégradé dans Planète) ; limites : une seule mer à la fois, tuiles de l'eau coupées selon la distance au fond (par grand fond, seule la houle soulève les sommets ; une grille de l'eau autour de la caméra serait la suite). Simulation sautée quand aucune tuile de cette mer n'est dans le champ à moins de 20 km (2026-12-06, 0,23 ms chez Bruno). 3) ⬜ lumière à travers les crêtes, hauteur des vagues lisible par le CPU (flottaison).
- 🔨 Vue sous la mer (plan en 3 PR, 2026-12-16) : 1) 🔧 volume : absorption par couleur et voile de la couleur de l'eau selon la distance, lumière du jour qui baisse avec la profondeur, surface vue d'en dessous (cône de Snell avec le ciel réfracté, réflexion totale au-delà), nuages coupés sous l'eau, jupes des tuiles levées au-dessus de la surface vue d'en dessous (plus de traits clairs), cachées par la surface sauf dans les fentes (plus de bandes striées), surface gardée quand le fond seul est hors du champ (plus de trous carrés, 2026-12-27), fond au-delà des tuiles de la couleur de l'eau (plus de bande noire) ; lumière de l'eau sommée le long du trajet (plus de noir vers un fond profond), soleil de la côte caché par la surface ; « Visibilité » et « Teinte sous l'eau » dans Planète. caméra sous l'eau à la vraie hauteur de la vague (calculée par le CPU). Limites : mer seulement (pas les lacs), vaisseaux au-dessus pas vus à travers la surface. 2) ⬜ caustiques, rayons de lumière. 3) ⬜ ligne de flottaison sur la caméra, particules, sol marin.
- 🔧 Soleil posé dans l'espace (composant « Soleil ») : lumière, ombres et disque viennent de sa position ; jour d'un côté de la planète, nuit de l'autre. Pas de cycle jour / nuit (ni la planète ni le soleil ne bougent). Disque et lumière de couleurs séparées ; dans l'air d'une planète, le ciel de l'espace n'éclaire plus de jour (l'atmosphère éclaire à sa place) et peu la nuit. Soleil fixe au centre de la scène, composant « Orbite » (distance, angle, inclinaison) pour ranger les planètes autour, comme dans EVE Online, et les lunes autour de leur planète (enfant de la planète, fixes et visitables). Lumière de contour sur les planètes sans air seulement (liseré selon la sphère, effacé sous 5 % du rayon) : avec air, l'atmosphère fait le halo. À améliorer : pas de cycle jour / nuit.
- ⬜ Taille du soleil selon la distance (Bruno, 2026-11-12) : aujourd'hui « Taille » est un angle fixe (disque et flou des ombres), le soleil ne grossit pas quand on s'en approche ; donner à l'étoile son rayon réel et en tirer l'angle selon la distance de la caméra.
- ✅ Ciel bleu de jour : étoiles, nébuleuse et galaxie effacées en douceur par la lumière de l'air (2026-12-09 : plus de ligne nette dans le ciel ni d'étoiles en plein jour).
- ✅ Biomes par climat et sol texturé (5 matières, plaquage triplanaire).
- ✅ Teinte de chaque texture du sol (herbe verdie par défaut : son image se confondait de loin avec la roche).
- ✅ Plage réglée en mètres au-dessus de la mer (elle suit le niveau de la mer).
- ✅ Sol sans répétition visible : pavage hexagonal (rotation et décalage aléatoires par cellule, mélange des 3 cellules voisines).
- 🔧 Sol net pendant la descente (2026-12-09) : images du sol à 4 échelles (x4 de l'une à l'autre, 4 à 256 m par défaut) fondues selon la distance, couleur moyenne au-delà de 8 km, variations de teinte sur 400 m et 3 km (sol et herbe), réglages dans le Sol de la planète ; fondus plus courts sans mesh shaders. Limites : pas de chargement anticipé des tuiles sous la trajectoire, couleur moyenne unie par matière au très loin.
- 🔧 Sol sans effet de camouflage (Bruno, 2026-12-25) : terre nue là où elle a une cause (terre mince, pente, sol sec),
  bords déchiquetés et fondus, plus de liseré sombre ; prairies grasses, paille ou rousses selon l'humidité et la région
  (force : « Variations de teinte du sol »). Reste : relief des plaines et des montagnes trop uniforme.
- 🔧 Sol moins cher à dessiner : 2 matières, 2 projections et 2 cellules au plus par pixel, 2 textures au lieu de 3. Textures compressées en BC7 (bc7enc) quand le GPU lit les formats BC : 4 fois moins de mémoire vidéo (220 -> 56 Mo), sans gain de vitesse mesuré sur une RX 7700 XT (les pixels du sol, 0,5 ms, coûtent par leurs calculs) ; compressées au premier chargement (quelques secondes, sur d'autres fils), puis relues dans `bin/Cache/sol-bc7.bin` tant que les images ne changent pas. Reste : au-delà de 2 km, couleur moyenne de la matière (le relief ne se lit plus de haut) ; la compression devrait se faire à la compilation avec les qualités de texture (1K, 2K, 4K), pas sur la machine du joueur.
- 🔧 Rotation du sol bornée par matière (`Textures/Sol/matieres.json` ; images rangées dans un sous-dossier par matière, `Textures/Sol/roche/`…) : neige ±10° (rides dans le même sens), roche, herbe, terre et sable libres. À améliorer : à la jonction de deux axes de projection, la direction des rides change un peu.
- ✅ Sol vu de haut : texture fondue vers sa couleur moyenne entre 600 m et 2 km (plus de motif régulier de points sombres, moins de lectures au loin).

### Monde, scène, physique
- ✅ Scène EnTT, secteurs int64 + positions double (échelle galaxie), sauvegarde JSON (`flux.scene`).
- ✅ Composants enregistrés une fois : inspecteur et sauvegarde générés.
- ✅ Composants séparés en 9 en-têtes par domaine (2026-12-26) : en changer un ne recompile que les fichiers qui s'en
  servent (planètes : 51 fichiers `.cpp` sur 303, contre 162 avant). Tout ce qui inclut `Ships.hpp` dépend encore des
  vaisseaux (103).
- 🔨 `MeshRenderer` et `Mesh.slang` découpés par sujet, image inchangée, une PR chacun. Fait : l'océan (2026-12-27,
  `OceanSurface`, `Ocean.slang`, `Underwater.slang`), le sol des planètes (2026-12-27, `PlanetGpu`, `PlanetTileDraws`,
  `PlanetVertex.slang`, `PlanetRock.slang`, `GroundCover.slang`, `PlanetGround.slang`), les arbres (2026-12-28,
  `TreeRenderer`, `Tree.slang`, `TreeImpostor.slang`). Reste : ombres.
- ✅ Chargement qui ne bloque jamais sur un fichier abîmé (Bruno, 2026-10-27) : composant illisible (valeur invalide)
  pas chargé mais gardé tel quel et réécrit ; champ inconnu (autre branche, moteur plus récent) : composant chargé
  quand même, le champ gardé et réécrit (2026-11-24) ; transformation lue champ par
  champ ; exemplaire dont le prefab est introuvable gardé vide avec ses différences ; entité sans parent mise à la
  racine ; un avertissement au journal pour chacun. Seul un fichier inutilisable (pas du JSON, format plus récent,
  identifiants en double, boucle) est refusé. Scène de démarrage absente ou refusée : éditeur et jeu démarrent sur une
  scène vide. Version du moteur notée dans chaque fichier enregistré.
- ✅ Physique Jolt : objets simulés, personnage (capsule, immobile sur les pentes jusqu'à 50°, glisse au-delà, accélère et freine selon son « Accélération » : un appui bref fait un petit pas, sans glisser), un monde physique par vaisseau (on marche à bord pendant qu'il vole).
- ✅ Vaisseaux : pilotage 6 axes avec inertie, souris en pointeur virtuel (manche : vitesse de rotation demandée, prise à l'accélération de chaque axe, réglable par vaisseau), tête du pilote en retard sur les virages, champ de vision réglable (86° horizontal en 16:9 par défaut, 60 à 120°, Hor+) et élargi en accélérant, vol atmosphérique, aide à plat éteinte par défaut (touche H : ailes à plat et assiette qui suit la courbure de la planète ; s'efface en orbite, au-delà de 10 km au-dessus de l'atmosphère), glissement vif pour esquiver (train rentré, ou en croisière sans train rentrant), doux pour se poser, mode voyage (ralenti à l'approche d'une planète, permis en haute atmosphère et bridé à mesure que l'air s'épaissit, vitesse rendue à sa sortie), sièges (sortie remontée sur le sol quand le relief passe au-dessus), atterrissage stabilisé, vaisseau laissé sur le nez ou une aile qui bascule sur ses roues et tient sur la pente (il glisse encore sur une paroi de plus de 60°).
- 🔧 HUD de vol (2026-12-07) : anneau autour du réticule (vitesse et croisière à gauche ; altitude au-dessus du sol en échelle logarithmique, ou mode voyage dans l'espace, à droite), cap, horizon et barreaux à ±10°, vecteur vitesse, aide d'atterrissage sous 150 m (pente du sol, coins posés sur le sol), touche K pour le masquer, réglage « Taille du HUD » (50 à 150 %, Reglages.json et Paramètres de l'éditeur). À améliorer : arcs sans anticrénelage, pas d'état du train ni de repère de l'aire d'atterrissage.
- ✅ Vue extérieure du vaisseau piloté (V, molette) : suit son cap sans son roulis (on le voit s'incliner), horizon redressé sur la verticale d'une planète ; dans l'espace, la caméra garde son dernier haut.
- 🔧 Animation squelettique : poses glTF (pas, linéaire, spline), mélange pondéré de plusieurs animations, os envoyés au GPU, objets accrochés à un os. À améliorer : pas d'événements d'animation, pose non interpolée entre deux pas de 60 Hz.
- 🔨 Graphe d'animation (Bruno, 2026-11-22), une PR par étape. Fait (1) : fichier `.fluxanim` (paramètres, états, transitions à conditions et fondu, mélange marche/course calé sur les pas, décalage de cycle par animation), évalué par la simulation (aussi le serveur, qui connaît maintenant squelettes et durées), fondus interrompus sans saut (pile de 4 fondus) ; règles du personnage dans `Animations/Personnage.fluxanim` du jeu, le moteur ne pose que vitesse, allure, temps en l'air et siège ; anciennes scènes converties à la lecture. Fait (2) : jusqu'à 3 couches par-dessus le corps (`"layers"`), chacune ses états et transitions, un masque d'os (l'os et ses descendants : haut du corps qui vise pendant que les jambes marchent) et une part (nombre ou paramètre, atteinte en douceur). Limites : le graphe s'écrit à la main (pas encore de panneau), squelette lu en entier au premier besoin (un à-coup au démarrage), couches en remplacement seulement (pas encore additives), un seul os par masque. Fait (3) : composant « Accroché à un os » (arme dans la main, casque) : l'objet suit l'os du modèle animé de son parent, décalé dans le repère de l'os, à chaque pas du jeu (aussi sur le serveur : la bouche du canon y sera connue) et dans l'éditeur sur la première image de l'animation ; la simulation ne calcule la pose que des parents qui portent un objet. Limites : nom de l'os tapé à la main (pas encore de liste), poses en série (une par personnage armé : à paralléliser quand il y en aura beaucoup, après mesure). Fait (4) : animations prises dans d'autres fichiers du même squelette (`"files"` du graphe, une animation Mixamo par fichier, os reconnus par leur nom, préfixe `mixamorig:` ignoré) : plus besoin de les fusionner à la main dans le glb. Animations faites sur un autre personnage (Y Bot de Mixamo) acceptées : chaque os tourne comme dans le fichier par rapport à son repos, vu du modèle (les axes propres des os et l'orientation de l'armature peuvent différer : Blender, assimp), longueurs d'os gardées, déplacement des hanches mis à l'échelle ; fichiers glb d'animations seules (« Without Skin ») acceptés. Même squelette avec des repos différents (clip en T, personnage en A) : chaque os prend la rotation du fichier vue du modèle. Limites : os de même nom attendus ; d'un squelette à un autre, même pose de repos attendue, pas d'IK pour recaler mains et pieds, fichier lu en entier et gardé en mémoire avec sa copie recâblée. Fait (5) : pistolet en jeu (module du jeu, « Arme de poing ») : 1 le sort ou le range, clic droit vise, chaque clic gauche tire un coup vers le centre de la vue (projectiles et dégâts des vaisseaux) ; couche « Pistolet » du haut du corps dans `Personnage.fluxanim` (tenir, viser, tirer, animations Mixamo hors dépôt) ; arme rangée non dessinée (case « Visible » du modèle) ; l'animation seule d'un fichier prend son nom (les exports Mixamo s'appellent tous « mixamo.com »). Couche « vue du modèle » (`"modelSpace"`) : le premier os du masque garde l'orientation du clip même quand les hanches du dessous regardent ailleurs (les clips Mixamo au pistolet tournent les hanches de 27 à 54° : sans cela, le bras traversait le buste). Morceau d'un clip par état (`"start"`, `"end"` en secondes) : Viser ne garde que la première 1,25 s de « Pistol Aim », sans toucher au fichier. Limites : les coups convergent à 25 m (pas de rayon vers ce que vise la caméra), rangée = cachée (pas encore d'étui), un second coup pendant l'animation de tir ne la relance pas, les autres joueurs ne voient pas encore l'arme sortie (paramètres non répliqués). Reste : 6) panneau du graphe dans l'éditeur ; plus tard IK des pieds et des mains, expressions du visage (animation des formes).
- ✅ Son 3D (miniaudio), actions d'entrée réassignables (Touches.json).
- 🔨 Manette Xbox (XInput, 2026-12-20). Fait (1) : classe `Gamepad` (Input), boutons en touches (Manette A…), sticks et gâchettes en axes (zone morte ronde) ; pilotage : stick gauche poussée et glissement (aussi la marche), stick droit le manche (réticule qui suit), A/B monter/descendre, LB/RB roulis, X frein, Y mode voyage, LT boost, RT et croix groupes d'armes 1 à 5, clic LS à plat, clic RS vue ; axes envoyés au serveur. Fait (2) : onglet « Manette » des options, à part de « Clavier et souris » : zones mortes, courbe et sensibilité du stick droit, inverser l'axe vertical, un bouton par action (3e case des actions, Touches.json version 2) ; à pied : stick droit pour la vue, A saut, clic LS course, Affichage interagir, Y arme, LT viser, RT tirer. Limites : une seule manette, pas de page Manette dans les Paramètres de l'éditeur. Reste : menus à la manette ; plus tard vibrations, HOTAS.
- 🔧 Sauvegarde rapide (F8 enregistre la partie, F9 la recharge, F7 l'efface ; reprise au lancement du jeu ; Jouer dans l'éditeur part toujours de la scène éditée) : toute la scène en cours, vitesses des vaisseaux et siège du joueur compris. Les systèmes du jeu y ajoutent leur état (`Engine::AddGameSaveData`) : la mission en cours est gardée. Scène modifiée dans l'éditeur depuis la sauvegarde : sa version actuelle est chargée, avec ce que la partie y avait changé (fusion à trois versions champ par champ, `SceneMerge` ; l'éditeur l'emporte sur un même champ). F8 dans le mode Jouer de l'éditeur garde aussi la scène éditée de départ : le jeu y fusionne ensuite les modifications. Le jeu a ses propres emplacements nommés (`Engine::GetGameSaves`, `GameSaves::RequestSave("partie")`, liste, effacement). À améliorer : ni le pilote automatique ni le warp en cours ; une sauvegarde d'avant la fusion, ou d'une scène jamais enregistrée, est reprise telle quelle (le jeu le dit, F7 l'efface).
- ✅ Composant « Monde » (comme les World Settings d'Unreal) : gravité et air hors planètes, freinage par l'air des objets et des personnages (aussi dans l'atmosphère des planètes).

### Interface (FluxUI)
- 🔧 Mode immédiat partagé éditeur/jeu, texte MSDF, formes SDF, thèmes, panneaux inclinés en perspective, souris comprise (`UI::Perspective`, `DrawList::ApplyPerspective`). À améliorer : pas de DPI (mise à l'échelle 100 % seulement), pas de crénage (écart propre à chaque paire de lettres), caractères limités au Latin-1 et à `Font::ExtraCodepoints`.
- 🔧 Textes du HUD à la taille de la vue (`HudView::GetTextScale`, 2 en 4K) et calés au pixel (`UI::TextSnap`). À améliorer : journal des missions et sa carte toujours à taille fixe.
- 🔨 Style « hologramme » des fenêtres du jeu (Bruno, 2026-12-29) : dans FluxUI, relief, coins coupés, sections, cartes, police de titre, style propre à une fenêtre (`PushStyle`) ; terminal de service et fenêtre des missions faits (`HoloStyle`), avec la carte hologramme de la mission (planète d'après son vrai relief, station, ennemis et portrait du donneur photographiés dans une vue à part) ; menu principal en tuiles inclinées (`MainMenuView`). Reste : flou de la scène derrière les fenêtres, HUD, menus `.fluxui`.
- 🔨 Menu du jeu à icônes (Bruno, 2026-12-29) : caché en jeu, F1 l'ouvre en bas de l'écran, une touche directe par fenêtre (C personnage, L missions, O options) ; curseur libre et clics retenus tant qu'une fenêtre est ouverte (`Engine::HoldCursor`). Reste, en gris : inventaire, vaisseau, carte, marché, alliance ; pas encore à la manette ; en 720p, une fenêtre ouverte recouvre une partie du menu.
- ✅ Interfaces du jeu en fichiers `.fluxui` : fenêtres, boutons à actions, liaisons de valeurs (rangées par catégorie), onglets (pages qui peuvent défiler), défilement, listes déroulantes (choix tapés ou donnés par la valeur liée, comme « Détail du sol »), champs de texte (le clavier ne va plus au jeu pendant la saisie ; liés à un texte du jeu, comme « Nom du joueur »).
- ✅ Textes et images à l'écran, changement de scène.
- 🔧 Polices du projet pour les textes à l'écran (`.ttf`, `.otf` du dossier `Polices/`), atlas MSDF construit sur un
  autre fil au premier usage, attendu par l'écran de chargement. À améliorer : 0,3 à 0,5 s de processeur par police
  à chaque lancement (pas de cache disque), pas relue si le fichier change, pas encore dans les
  interfaces `.fluxui`.

### Outillage
- ✅ Module du jeu en DLL rechargeable à chaud ; compatibilité vérifiée par l'empreinte des en-têtes publics du moteur (plus de numéro d'API à tenir).
- 🔨 Accès du jeu au moteur façon Unreal (Bruno, 2026-12-16) : empreinte automatique faite ; caméra du joueur (`PlayerCamera`), message à l'écran (`Notice`) et sauvegardes nommées (`GameSaves`) publics ; traits de débogage dans la scène (`Engine::GetDebugDraw` : lignes, flèches, boîtes, sphères, pour une image ou quelques secondes, dessinés avec les traçantes) ; étape `Frame` du jeu à chaque image (après les pas et la caméra, avant le rendu). À suivre : autres classes rendues publiques quand le jeu en a besoin.
- 🔧 Tests (FluxTests), CI MSVC Debug + Release, tests GPU sur GPU logiciel (lavapipe). Limites : lavapipe compile un gros shader au premier envoi de chaque pipeline (1 à 3 min selon la machine de GitHub) ; « tuiles de planète » crée encore 4 jeux de pipelines (5 min sur machine lente) ; les deux gros tests GPU ne tournent qu'en Release.
- 🔧 Journal et rapports de plantage (2026-12-24, `StartDiagnostics`) : jeu, éditeur et serveur écrivent leur journal dans `Journaux/`, à côté de l'exe ; un plantage du processeur y laisse un rapport (erreur, pile des appels, fin du journal) et un `.dmp` pour Visual Studio. Limites : en Release, noms de fonctions sans numéros de ligne ; mémoire jugée corrompue par Windows non vue ; pannes du GPU toujours dans `plantage-gpu.txt`.
- ✅ Debug utilisable : Jolt optimisé en Debug, préréglage « Release + débogage », petits mondes physiques sans fils.
- ⬜ Validation Vulkan à la demande dans les versions optimisées (Bruno, 2026-11-01, quand le jeu et le moteur seront
  plus avancés) : aujourd'hui elle n'est active qu'en Debug, ce qui rend le jeu lent (46 images/s au lieu de 250).
  Une variable `FLUX_VULKAN_VALIDATION=1` l'activerait en « Release + débogage » pour jouer vite tout en vérifiant.
- ✅ Version affichée dans le jeu : numéro + commit Git.
- ✅ Instructions AVX2 (processeur minimum : Intel Haswell 2013, AMD Ryzen 2017 ; Bruno, 2026-10-28) pour tout le projet, Jolt compris (il restait en SSE2 avec Ninja), sans FMA implicite (relief C++ identique au shader). Pas de SIMD écrit à la main : à envisager pour le bruit des tuiles de collision (`Terrain::GetHeight`, 4 points à la fois) seulement si une mesure le justifie (mesuré : 2,5 ms par tuile, -13 % avec la seule option AVX2).
- 🔧 Classe `Engine` allégée (demande de Bruno du 2026-10-25) : ses services sont des classes privées de `src/Core` qu'elle possède (caméra du joueur, sauvegarde rapide, liaisons des interfaces, environnement de vol et message court, écran de chargement, panneau Moteur) ; les changer ne recompile ni l'éditeur ni le jeu. À améliorer : `Engine::Run` et `UpdateGameSystems` restent longues (les infos de vol sont passées au jeu le 2026-11-01).

## Prochaines étapes

### Multijoueur (Bruno, 2026-11-08 ; plan : https://claude.ai/artifact/KpJC18BJG7EqMyQzbWAruu)
Pensé dès le départ pour un MMO : serveur qui fait autorité, un programme `ZoneServer` par zone (espace, sol, instance),
transfert d'autorité entre zones, shards, GameNetworkingSockets, PostgreSQL plus tard, serveur portable Linux.
- 🔨 1. Pas fixe de 60 Hz pour tout le jeu (`SimulationClock`), touches retenues jusqu'au pas, rendu interpolé entre les deux derniers pas. Limites : projectiles et animations non interpolés (à 60 pas par seconde).
- 🔧 2. Commandes de joueur (`PlayerCommand` : marche, manche, vue, un bit par action) remplies une fois par pas, seule lecture du clavier pendant un pas ; verrou et groupes d'armes rangés par joueur. Limites : l'écran de changement de scène lit encore le clavier.
- ✅ 3. `FluxSim` (simulation, sans Vulkan ni Win32) séparé de `FluxEngine` : FluxSim.dll dans `Sim/` (scène, physique, planètes côté CPU, modèles ; libFluxSim.so sous Linux), compilée par la CI Linux (GCC 14) avec ses tests (FluxSimTests).
- 🔧 4. `ArsSolarisServer` sans rendu (`Game/Server/`, Windows et Linux) : charge le projet et une scène, fait tourner le jeu simulé (`GameSim`, lié en statique) à 60 pas par seconde, bilan dans la console toutes les 10 s, arrêt propre par Ctrl+C ; la CI le lance 600 pas. Classe `Simulation` (FluxSim) sortie d'`Engine` ; code du jeu coupé en `GameSim` (état par simulation) et `GameClient` (touches, affichages, éditeur), bits des actions déclarés par la simulation. Limites : aucun joueur ni réseau (étapes 5 et 6).
- 🔧 5. Transport, session, vérification de version : module `FluxNet` (`Net/`, DLL, Windows et Linux) sur GameNetworkingSockets, `Net::Server` et `Net::Client`, poignée de main qui compare les versions de FluxNet et du protocole du jeu (`GameProtocolVersion`) ; `ArsSolarisServer` écoute le port 27015 (`--port`), « Ars Solaris.exe --serveur adresse[:port] » s'y connecte, connexions et refus au journal. Limites : adresse IP seulement (pas de nom de domaine), rien d'affiché à l'écran, pas de message du jeu avant l'étape 6 ; mise à jour roulante des serveurs plus tard, vers l'alpha.
- 🔧 6. Réplication des champs marqués dans `ComponentRegistry`, interpolation des autres, plusieurs joueurs, perte du serveur.
  - 🔧 6a. Instantanés du serveur vers le client : champs marqués `.Replicated()` (place des entités, vol des vaisseaux) ou `.Live()` (état du jeu jamais enregistré : siège, gaz), différences depuis le dernier instantané reçu, 30 par seconde ; entités créées pendant le jeu envoyées en entier ; le client avec `--serveur` charge la scène du serveur et l'affiche interpolée, 100 ms en retard. Limites : le joueur regardait seulement (joue depuis 6b-2, parents répliqués aussi), pas de limite de taille par envoi (étape 10).
  - 🔧 6b. Plusieurs joueurs. Fait (6b-1) : la simulation fait marcher, asseoir et piloter chaque personnage joué avec sa commande (`Simulation::GetPlayers`, `SetPlayerCommand`) ; missions, navigation et messages de chaque joueur sur son personnage (chacun sa mission, choix de Bruno) ; les ennemis visent le vaisseau de joueur le plus proche. Fait (6b-2) : `--joueur Nom` (comptes simples, sans sécurité) ; point d'apparition (`spawnPoint`, prefab du personnage) où le serveur crée le personnage à l'arrivée et le retire au départ, le joueur posé dans la scène retiré ; commandes du client à chaque pas (3 dernières répétées, bornées par le serveur) ; caméra sur son personnage ; animations des personnages déduites sur le client de leur mouvement (repos, marche, course, chute). Fait (2026-12-24) : siège et vol du vaisseau répliqués, un vaisseau piloté par joueur ; places physiques en double, un monde physique par groupe de joueurs (réunis à moins de 1 000 km, séparés au-delà de 2 000 km) ; sol fait avant l'arrivée d'un vaisseau téléporté ou sorti de warp. Limites : les régions sont calculées l'une après l'autre, pas de prédiction (~100 ms de retard sur ses propres gestes), warp, verrou et groupes d'armes pas affichés sur les clients, position de la vue crue sur parole.
  - 🔧 6b-3. Scène de sélection (`scenes/Selection.scene.json`, `Interfaces/Selection.fluxui`) : nom du joueur et adresse du serveur tapés à l'écran (gardés dans Joueur.json ; `--joueur` et `--serveur` les remplacent), bouton « Rejoindre ». Limites : un seul personnage (celui du point d'apparition), pas encore de choix ni d'aperçu.
  - 🔧 6c. Perte du serveur : le monde reste figé derrière la fenêtre « Connexion perdue » (`Interfaces/ConnexionPerdue.fluxui`, à poser dans les scènes de jeu) avec la raison ; OK ramène à la scène d'où l'on a rejoint, comme la fonction « Quitter le serveur ». Une coupure courte est tenue par la connexion (~10 s sans réponse). Limite : pas de reconnexion (le personnage est retiré par le serveur).
- ⬜ 7. Prédiction et réconciliation du vaisseau du joueur.
- ⬜ Persistance (Bruno, 2026-11-09) : personnages, vaisseaux et monde dans PostgreSQL, lus et écrits par le serveur seul (`libpq`) ; Docker (`docker-compose.yml`) en développement et en CI.
- ⬜ Comptes (Bruno, 2026-11-09) : jusque-là un nom au lancement (`--joueur`) ; avant l'ouverture aux joueurs, connexion par Steam (jeton vérifié par le serveur, aucun mot de passe chez nous).
- ⬜ 8. Solo et « Jouer » de l'éditeur par un serveur local intégré.
- ⬜ 9. Deux `ZoneServer`, transfert d'autorité, copies en lecture seule à la frontière.
- ⬜ 10. Envoi selon la distance, test de charge avec des bots.
- Planètes en réseau (Bruno, 2026-11-08) : relief et décor générés par le client depuis la graine, le serveur ne calcule que la collision autour des joueurs (CPU, double) ; la persistance ne garde que les différences (bases, objets, ressources). Relief CPU et GPU strictement égaux (`PlanetGpuTests` les compare déjà).

### Missions en graphe de nœuds (Bruno, 2026-11-08 ; lancé le 2026-12-28)
Référence : Subsumption de Star Citizen (éditeur visuel, logique en C++). Plan : https://claude.ai/artifact/Viv42qvSnei3rXwCih5WoN
- 🔧 1. Moteur du graphe : fichier `.fluxmission` (étapes reliées par leurs sorties), exécuté par la simulation du jeu ; objectifs (détruire, atteindre, se poser), actions (faire apparaître, message, payer), attendre toutes, la première, minuterie, réussite, échec ; champ « Mission (fichier) » du donneur, sans fichier ses réglages font un petit graphe ; sauvegarde rapide. Exemple : `Missions/Patrouille.fluxmission`.
- 🔧 2. Éditeur visuel du graphe dans FluxEditor (voir `Editor/ROADMAP.md`).
- 🔧 3. Réseau : chaque joueur d'un serveur accepte, abandonne et suit ses missions ; le serveur les joue et n'envoie que ses changements, au joueur concerné. Limites : missions perdues quand le joueur se déconnecte ; les messages brefs (warp, train) ne s'affichent toujours pas chez un client.
- 🔧 4. Suivi en jeu : cinq missions à la fois, une suivie (objectifs à gauche de l'écran, marques, warp) ; fenêtre des missions (L) avec ordre de mission, donneur, lieu, récompense, étapes faites, en cours et à venir, suivre, abandonner ; page des 50 dernières missions accomplies, gardée par la sauvegarde (pas par le serveur après une déconnexion) ; minuterie affichée si elle a un texte. À faire : étape active visible dans l'éditeur pendant Jouer. Limite : une étape d'une branche qui ne peut plus arriver reste « à venir ».
- ⬜ 5. Mission du convoi : escorter, protéger, parler à un PNJ.
- ⬜ Plus tard : missions de groupe ; scripts Luau en complément, pour les cas spéciaux.

### Graphe de génération procédurale (Bruno, 2026-11-25 ; plus tard, après le graphe de missions)
Référence : PCG d'Unreal. But : régler sans code le placement du décor des planètes, aujourd'hui écrit dans `SowPlace` et `SowPlain`.
- ⬜ Nœuds : points échantillonnés sur le terrain, filtres (pente, altitude, biome, distance à une rivière ou une route), placement (arbres, rochers, herbe, bâtiments).
- ⬜ Graphe traduit en réglages lus par le compute shader des tuiles et par la collision CPU, pour garder un seul résultat (`VegetationGpuTests`).
- ⬜ Régénération de la zone touchée quand le terrain change.

### Performances au sol (constaté : 150 images/s en Release face à l'océan)
- ✅ Démarrage : textures du sol décodées en parallèle sans bloquer le jeu, police et images optimisées en Debug.
- ✅ Air, climat et reflet du ciel sur l'océan calculés par sommet pour l'eau ; pour le sol, les arbres et l'herbe, une fois par pixel visible dans la passe d'éclairage (A3).
- 🔧 Ciel et air lus dans deux tables refaites à chaque image quand la caméra est dans l'air (Hillaire 2020), au lieu
  de 16 à 24 pas par sommet et par pixel ; écart mesuré sous 1,5 % de la marche d'avant. Limites : vu de l'espace,
  marche d'avant (l'air n'y couvre qu'un anneau).
- 🔧 Diffusion multiple de l'air (Hillaire 2020) : table 32 x 32 (hauteur, soleil) calculée sur le CPU quand l'air
  change (~35 ms sur un cœur, réparties sur les fils), lue par le ciel, l'air, le reflet dans l'eau et la lumière
  ambiante : horizon plus clair, crépuscule moins noir. Limites : sol supposé d'albédo 0,3 partout ; éclat recalé à
  l'œil (×2 au lieu de ×3) ; suite possible : volume d'air 32³ (perspective aérienne) au lieu des deux tables.
- ✅ Tuiles des planètes dessinées par appels indirects : un appel par page de 256 tuiles et par passe (sol, eau,
  chaque cascade d'ombres) au lieu d'un appel par tuile.
- ⬜ Perspective aérienne précalculée (texture 3D) pour l'air devant les modèles, si l'air par sommet ne suffit pas.
- 🔨 Océan : tuiles plus grossières et moins nombreuses. Fait : l'eau, le fond et les terres basses sous l'horizon de la mer ne sont plus gardés (scène d'essai à 1 300 m : 20 tuiles d'eau → 10, 313 tuiles → 291). Reste : tuiles d'eau plus grossières que celles du sol ; eau cachée derrière une montagne écartée par la pyramide de profondeur seulement avec les mesh shaders.
- ✅ Réglage « Qualité des nuages » (Bas, Moyen, Élevé par défaut : pas le long du rayon et vers le soleil), aux mêmes endroits que « Détail du sol ».
- ✅ Réglage « Détail des modèles » (Bas, Moyen, Élevé par défaut, Ultra : écart toléré de 4, 2, 1 ou 0,5 pixel avant un niveau simplifié), aux mêmes endroits que « Détail du sol » et dans les préréglages.
- 🔧 Réglage « Distance de la végétation » (Bas 50 %, Moyen 75 %, Élevé 100 % par défaut, Ultra 150 % de la portée de la planète), aux mêmes endroits que « Détail du sol » et dans les préréglages. Limite : au-delà de 512 plaines en vue, les plus lointaines restent sans arbres.
- 🔧 Réglage « Détail du sol » (Bas, Moyen, Élevé par défaut, Ultra : tuile coupée à 3, 4, 5 ou 6 fois son bord), dans les Paramètres de l'éditeur, les réglages du jeu et les listes déroulantes des interfaces. Limite : choisi à la main, pas encore selon la carte graphique ni la vitesse mesurée.

### Rendu
- 🔨 Plusieurs vues par image (Bruno, 2026-12-06, pour le visualiseur de modèles de l'éditeur, comme Unreal) : fait, vues de rendu (`RenderView`) : renderers, graphe, textures et historiques (TAA/FSR, exposition, nuages) propres à chaque vue, cache des modèles partagé ; vues de plus (`Renderer::CreateView`, `DrawView`) dessinées dans une image que l'interface affiche, seulement aux images où elles sont demandées ; image d'une vue lue par le CPU (`ReadViewImage`, `TakeViewImage` : vignettes des modèles). Limites : une vue de plus porte tous les renderers (planètes, végétation, nuages : mémoire vidéo et temps de création), ses étapes prennent les premiers repères de plantage, pas d'heures du GPU pour elle.
- 🔧 HDR + bloom (lueurs, soleil, réacteurs) ; soleil dans son propre shader (disque assombri au bord, halo, rayons en étoile ou long trait horizontal façon EVE Online, au choix du composant Soleil). Force réglable dans Paramètres > Graphiques de l'éditeur ; le jeu garde la force par défaut (réglage du jeu à venir).
- ⬜ Particules sur le GPU : armes, explosions, étincelles, fumée, flammes des réacteurs, brume des cascades, poussière à l'atterrissage ; effets décrits dans des fichiers édités dans l'éditeur (voir `Editor/ROADMAP.md`).
- 🔧 Anticrénelage temporel (TAA) : sous-pixels de Halton, reprojection par la profondeur, mouvement propre des objets (vaisseau, cockpit), voisinage en YCoCg ; grain des nuages qui change à chaque image et s'efface. Limites : le mouvement des os d'un personnage animé n'est pas compté (le voisinage rattrape), les nuages ont leur propre historique (demi-résolution) avant le TAA.
- 🔨 Mise à l'échelle FSR d'AMD (Bruno, 2026-10-25) : réglage « Mise à l'échelle » (Natif avec notre TAA, FSR Natif AA, Qualité par défaut, Équilibré, Performance, Ultra Performance) et netteté, dans les Paramètres de l'éditeur, `Reglages.json` et les listes des interfaces. La scène est dessinée à la taille de rendu puis agrandie par les DLL signées d'AMD (FSR SDK 2.4, téléchargées par CMake, chargées au démarrage ; absentes ou refusées : Natif). FSR 4.1 (apprentissage) sur Radeon RX 6000 et plus récentes, sinon repli FSR 3.1, choisi par la DLL ; version active au panneau Moteur (2026-12-14). Fait (étape 1) : taille de rendu séparée de la vue dans le graphe (nuages en demi-taille de rendu), mouvement complet (caméra + objets) pour FSR, sous-pixels selon le rapport. Étape 2 : masque réactif écrit par les nuages, les flammes et les traçantes (les nuages tremblaient en FSR). Textures lues avec le biais de mip conseillé par AMD (2026-12-25, `GetMipScale` : modèles, sol, décalcomanies, litière ; pas la mer, les imposteurs, les sondes ni les ombres ; part réglable au panneau Moteur, couleurs et reliefs à part, les lignes fines de la coque scintillant). Reste : transparents hors du masque (vitres : traînées possibles), mesures. Vue calculée à un multiple de 8, marge coupée (2026-12-30 : bas de l'image qui scintillait dans l'éditeur, dernière ligne et dernière colonne fausses). Pas de génération d'images (écran 60 Hz).
- ⬜ Ombres des lumières intérieures.
- ⬜ Champs d'astéroïdes (l'instancing des modèles est fait : reste à les générer et à les placer, comme les arbres).
- 🔨 Rendu vers texture (2026-12-11) : écrans du cockpit, interfaces dans le monde 3D. Fait (étape 1) : composant « Écran dans la scène » (rectangle en mètres, interface `.fluxui`, lignes de pixels, lumière du blanc en cd/m², rugosité de la vitre) ; l'interface dessinée dans une texture à mips par le pipeline de l'overlay, montrée comme image émissive d'un rectangle dessiné, éclairé et ombré comme un modèle ; valeurs liées des interfaces à jour ; seuls les écrans dans le champ sont redessinés ; premier écran de bord `Interfaces/Cockpit/EcranVol.fluxui` (valeurs liées « Vol : vitesse », « altitude », « vitesse verticale », « air », « mode », « voyage (0 à 1) » du module du jeu). Dessin du jeu dans un cadre d'une interface (`Engine::BindInterfaceDrawing`, 2026-12-22) : horizon artificiel et carte de navigation des trois écrans du Manta MK 7 (`CockpitScreens.cpp`). Limites : une passe par écran, rien de la souris (viser et cliquer : étape 3), face avant seulement, écran du visualiseur de modèles non dessiné. À faire : vue d'une caméra (rétroviseur, cible) allégée, 512² une image sur deux, 256² à 15 Hz sur la configuration minimum ; viser et cliquer les écrans.
- 🔧 Fonctions selon le GPU (décisions de Bruno du 2026-10-19 et du 2026-10-29) : chaque fonctionnalité est conçue pour la configuration recommandée (classe RTX 3060 / RX 6700 XT), puis reçoit un repli pour la configuration minimum (GTX 1060 / RX 5700). Le moteur détecte au démarrage ce que la carte sait faire et choisit le chemin, sans réglage à toucher (le panneau Moteur dit le chemin pris). Fait : sol des planètes en mesh shaders (VK_EXT_mesh_shader : RTX 20, RX 6000, Arc et plus récentes) : chaque tuile en 16 paquets de 8x8 carrés (groupes de 128 threads, ou moitiés de 8x4 à 64 threads quand le pilote préfère des groupes plus petits), le GPU écarte les paquets hors champ ou cachés derrière le relief (pyramide de profondeur de l'image précédente). Le chemin de base reste CDLOD + dessin indirect, qui tourne sur une GTX 1060 ou une RX 5700. À améliorer : gain à mesurer en Release chez Bruno ; sommets des bords de paquets calculés deux fois (environ 27 % de sommets en plus) ; un paquet qui réapparaît derrière une crête peut arriver une image en retard ; pas d'élimination des faces de dos par paquet (le sol fait face à la caméra, gain faible) ; modèles et arbres restent en vertex shaders.
- 🔨 Sous-bois des forêts (Bruno, 2026-11-22) : fait, second étage du semis (jeunes arbres retirés des biomes livrés le 2026-12-07, à remplacer par des buissons), fougères (espèces « plante » : leur taille, pas d'imposteur), pied des arbres plaqué sur la pente (normale du sol gardée au semis ; racines modélisées essayées puis retirées, 2026-11-29), litière (aiguilles, feuilles mortes) peinte sur le sol au pied des arbres de près en décalque projeté (`LitterRenderer`). Limites : litière sur la couleur seule (pas de relief ni de rugosité propres), effacée avant 200 m ; jamais sous l'herbe. À faire : buissons, rochers.
- 🔨 Écorces scannées (Bruno, 2026-11-23) : pin en écorce « Pine Bark » de Poly Haven (CC0) : couleur, normales, rugosité et occlusion en 1K. Relief creusé (parallax occlusion mapping, `ParallaxUv`) jusqu'à 25 m : hauteur dans l'alpha de la carte de normales (intégrée depuis les normales), profondeur dans les extras du matériau glTF (`parallaxDepth`). Limites : contour du tronc lisse, ombres sans le relief. Les autres arbres gardent leur écorce dessinée par le script.
- ✅ Feuillus variés (Bruno, 2026-12-04) : trois feuillus verts (Feuillu) et quatre d'automne, orangés et rouges (Feuillu-automne, gardés pour d'autres planètes : aucun biome livré ne les emploie depuis le 2026-12-07) (`tree.py`, palette et forme en arguments). Poids par variante (`weight`, panneau Végétation).
- ✅ Sapins refaits (Bruno, 2026-12-06) : tronc plus épais, couronne plus large ; Sapin-1 aux branches hautes, Sapin-2 aux branches presque jusqu'au sol.
- 🔧 Arbres moins semblables (Bruno, 2026-12-28) : chaque arbre a sa largeur (« Écart de largeur »), son inclinaison (« Inclinaison ») et deux écarts de couleur (clair ou sombre, froid ou roux), jusque dans l'imposteur, les ombres et la collision ; rien de plus en mémoire vidéo. Épicéas (3 formes) et sapins (2) refaits à partir du pack de LOLIPOP (CC-BY 4.0, `Coniferes/LICENCE.md`), agrandis et amincis, branches dégagées du sol. Limites : aiguilles trop grandes de près (arbres de 9 m agrandis 4 fois), pins toujours à deux silhouettes, branches basses sans collision, auteur à citer dans les crédits du jeu (pas encore d'écran).
- 🔧 Bois mort (Bruno, 2026-12-06) : épicéas et pins morts debout (cime cassée, branches nues, ≈ 5 % par le poids de leur variante, avec collision) ; au sol, dans le sous-bois de la taïga, de la pinède et de la plaine : troncs couchés (collision couchée qui suit la pente, `lying`), tas de branches (sans collision, `collision` par variante), souches (`bois_mort.py`). Limites : troncs couchés sur les pentes douces seulement (10°, le plaquage du bas des modèles s'arrête à 1,5 m), ils peuvent traverser un arbre voisin, écorce des morts non grisée.
- ⬜ Forêts jusqu'à l'horizon (Bruno, 2026-11-22) : arbres visibles à 6-8 km (imposteurs plus légers au loin), puis la couleur des forêts sur le sol.
- ⬜ Arbres en mesh shaders (Bruno, 2026-10-22, à voir après la mesure du sol) : modèles découpés en paquets à l'import (meshoptimizer), paquets cachés écartés par le GPU et détail choisi paquet par paquet (façon Nanite) au lieu des 3 niveaux fixes : plus de détail de près pour le même temps GPU, transitions moins visibles.
- 🔨 Ray tracing (Bruno, 2026-10-22 ; avancé au 2026-11-10 pour les ombres du soleil, voir plus haut) : facultatif et détecté au démarrage comme les mesh shaders (la configuration minimum n'en a pas). Reflets en rayons commencés (A6b, 2026-12-06) ; éclairage indirect plus tard.
- 🔧 Relief plus riche (plan en 10 étapes : `/mnt/project-files/Recherche/relief-planetes-plan.md`) : bruit avec sa pente exacte, érosion analytique (versants lisses, détail sur les crêtes), déformation du domaine (côtes découpées), chaînes de montagnes allongées au cœur des continents, vraies montagnes : sommets placés un par un, aux versants de pentes différentes, creusés de ravines en arbre (bruit d'érosion, affiné d'après Rune Skovbo Johansen : sillons qui s'effacent au lieu de se briser, ravines fines nées sur les flancs des grandes, réglage « Ravines : détail »), largeur des montagnes en mètres quel que soit le rayon (réglage « Largeur des montagnes »), zones de montagnes et de collines, déformations, détail et continents en mètres aussi (« Largeur des zones », « Largeur des continents » : les plaines ne s'étirent plus avec la planète) ; forme réglable par planète (part des montagnes et des collines, hauteur des collines, densité des sommets, rugosité, ravines, érosion, déformation) ; cratères pour les lunes et planètes sans air (composant « Cratères » : densité, tailles, profondeur, rebord, usure, fond plat et pic central des grands ; sol de même couleur dedans et autour) ; une forte déformation ou un relief bien plus raide grossissent l'écart entre le sol dessiné (floats du GPU) et la collision : 0,37 m sur une tuile de 5 km avec déformation x 1,7 et ravines x 1,8, plusieurs mètres sur une Terre (l'écart suit la taille des tuiles, plus petit de près). À améliorer : la raideur dépend du rapport relief / largeur (trop de relief = aiguilles) ; pas de vraies vallées ni de rivières ; une seule forme de terrain pour toutes les planètes (types de planète à faire, voir plus bas) ; contreforts encore réguliers, pas de rochers posés sur les versants. Ondulations des plaines (Bruno, 2026-12-16) : bruit doux de 3 octaves (6, 3 et 1,5 km par défaut, 120 m entre creux et bosses, pentes sous 30 %), effacé dans les montagnes (« Ondulations : hauteur », « Ondulations : largeur »). Paysages par région (Bruno, 2026-12-25) : hors des montagnes, plaines lisses, vallons, plateaux et buttes à falaises de grès se succèdent (« Paysages par région », 0 : aucun ; largeur des régions, hauteur et largeur des plateaux et des vallons) ; `Terrain::Zones` dit au jeu où l'on est. À améliorer : bords de falaise vus de près, montagnes encore toutes du même genre.
- 🔨 Vallées et rivières par érosion hydraulique (choix de Bruno du 2026-11-24) : carte d'environ 1 km par maille
  calculée au chargement depuis la graine, sur le CPU et déterministe, gardée dans `bin/Cache` (`ErosionMap`).
  Fait : la carte (lacs, débit, vallées creusées) et ses tests, dans le relief affiché et
  la collision (composant « Érosion ») ; lits des rivières (3 à 60 m, tracé lissé, sable et gravier, berges humides et
  boisées, sans arbre ni herbe dans le lit) ; lacs (creux remplis jusqu'à leur seuil, surface plate, 2 km² et 20 m de fond au moins,
  réglables ; chaque creux percé de 150 m à sa sortie (Lindsay 2016), entièrement s'il est sur une rivière (plus de lac posé sur son trajet), les plus grands restes gardés jusqu'à 3 % des terres, « Part des lacs » : presque plus de lacs sur Sol, carte +6 s au premier chargement ; dessinés par la passe de l'océan, vaguelettes sans houle) ; eau des rivières (niveau par maille qui ne
  remonte jamais vers l'aval, relevé tous les 115 m le long du tracé sur le sol lissé, entre bosses entaillées et
  creux remplis (10 m au plus), la carte creusée jusqu'à lui, les affluents redescendus dans ces gorges ; fond lisse du lit sous ce niveau, collision comprise ; surface
  plate en travers qui descend avec le cours, en ruban le long du tracé (8 km autour de la caméra, un appel, plus de mur d'eau entre deux sommets) ; plaine lissée autour du lit, remontée au niveau
  de l'eau là où le relief fin passait dessous : l'eau ne déborde plus du talus ; lit de 1,5 m de fond pour 20 m de large, jusqu'à 4 m pour un fleuve (« Largeur des ruisseaux », 20 m, à « Largeur des fleuves », 320 m au plus sur Sol), sable jusqu'au bord de l'eau, gués et trous d'eau au hasard le long du cours (largeur ±30 %, fond ±40 %), talus doux, galets et bord mouillé au bord de l'eau ; frange d'écume au bord de toute eau (mer, lacs, rivières) et sol mouillé au-dessus de la mer ; flancs de vallée à 35° au plus
  autour du lit, plus de tranchées aux parois verticales ; vallée (plaine, flancs, entaille jusqu'au niveau)
  dès les tuiles aux sommets à 256 m, lit et eau sur les tuiles fines ; berges au-dessus de l'eau des deux côtés, même à côté d'une rivière plus basse (plancher) ; ce que la rivière change au sol borné à -400 / +100 m,
  jupes de 400 m : plus de lit sec) ; dépôts (réglage « Dépôts ») : la matière arrachée se pose là où le courant
  faiblit (capacité = surface drainée x pente), cônes au pied des montagnes et fonds plats, détail fin du relief effacé
  sur 10 m de dépôt (formule, tuiles et arbres). Creusement, rivières et lacs de chaque tuile lus sur le CPU puis envoyés au GPU, réparti sur tous les fils (même en V-Sync, où le rendu reste sur un fil), tracés des rivières gardés par maille pour toute la tuile (jusqu'à 40 ms d'à-coup en vol rapide avant). À faire : lecture de la carte par le GPU (plus rien par tuile sur le CPU) ; couloir de la rivière (sol de la vallée donné par sa coupe, sans bornes) ; cascades (chutes là où le lit descend
  fort, brume) ; gravier et sable sur les dépôts (aujourd'hui la couleur suit l'humidité du relief) ; éboulis au pied des
  parois ; eau sans courant animé, ni collision ni nage ; pas d'eau des rivières vue de loin (lits sur les tuiles
  fines seulement) ; rive des lacs tracée par la carte (fond lisse sous l'eau, creux de la rive remontés juste
  au-dessus : plus de nappes sur les forêts, mais des rives plates par endroits) ; couleur de l'eau de la mer ; calcul encore long sur les grandes planètes (32 s la première fois pour 1 000 km de rayon, dont 3 s pour les lacs, sur
  4 cœurs à 2 GHz, le remplissage des creux reste sur un seul fil) ; lits seulement sur les tuiles aux sommets à
  64 m au plus (rien vu de loin ; 0,1 ms par tuile au plus, au lieu de 0,7 ms sur les grossières).
- ⬜ Érosion, rivières et lacs lus par le GPU (demande de Bruno du 2026-12-09) : carte en textures et tracés des rivières en buffer, lus par `PlanetTile.slang` ; plus rien par tuile sur le CPU (aujourd'hui `PrepareTileGpu`, 6 ms au pire par image en vol rapide, PR #409). La carte reste calculée sur le CPU au chargement, la collision aussi ; `PlanetGpuTests` compare les deux.
- 🔨 Érosion à la demande par tuile (expérience, 2026-12-05) : chaque tuile fine érode seule sa fenêtre par gouttes,
  depuis la graine (déterministe, rien de stocké), sur le relief grossier ; raccords par fenêtres qui se recouvrent
  (`TileErosion`, scène `Rendu/Erosion`, composant « Érosion par tuile (essai) », à comparer à une érosion d'un bloc et à
  un filtre de ravines sans simulation et à des motifs érodés une fois, posés tournés selon la pente ; herbe et roche selon la pente, textures du sol des planètes). Limites : sur une surface plate seulement ; environ 45 ms par tuile de 128 x 128
  mailles sur un fil ; une tuile seule demande les fenêtres de ses 8 voisines (cache à prévoir) ; ravines invisibles de
  loin, là où il n'y a pas de tuile fine ; filtre (méthode de Rune Skovbo Johansen) proche de la référence sur les flancs, mais sans les dépôts plats des vallées ; motifs = « texture plaquée ».
- 🔧 Arbres semés et triés par le GPU (`VegetationComponent`) : 3 niveaux de détail (détaillé, simplifié qui fait
  aussi les ombres, imposteur octaédrique au loin), vent, jusqu'à 5 km par défaut, puis la couleur des forêts sur le
  sol (visible de haut et de l'espace). Imposteurs (`TreeImpostors`) : le modèle détaillé de chaque espèce pris par le
  GPU sous 8×8 vues de la demi-sphère du haut à sa première apparition (atlas couleur et normales 1024², environ
  44 Mo par espèce, 256 pixels par vue), un carré par arbre qui mélange les trois vues les plus proches ; tous les arbres gardés jusqu'à la
  portée (plus d'éclaircissement au loin) ; jusqu'à 1 664 plaines en vue (512 avant : vue d'en haut, les plaines au bord de cette limite clignotaient, 2026-12-11) ; listes des imposteurs et des ombres des forêts éclaircies toujours des mêmes arbres si elles débordent. Ombres des forêts au loin (demande de Bruno du 2026-11-09) : une carte de
  plus en deux cartes centrées sur la caméra (rayon 1 km et portée, 4096² chacune, 2048 sur le minimum ; indépendantes
  du regard, choisies par la distance), refaite à chaque image avec
  les imposteurs vus du soleil, y compris ceux hors du champ dont l'ombre y tombe ; le sol et les arbres y prennent le
  plus sombre avec l'ombre du relief. Limites : texel de 0,5 m jusqu'à 1 km, environ 2,5 m au-delà (ombres floues). Jusqu'à 1 024 appels de dessin d'arbres par image (256 avant : avec les conifères coupés en blocs de 16 m, la cascade 60-200 m restait sans arbres, 2026-12-06). Semis réparti sur 16 groupes de threads par plaine (un seul groupe montait à 7,6 ms en vol
  au-dessus des forêts de montagne). Toutes les plaines à portée semées d'avance et gardées autour de la caméra et
  sur son trajet, en vue ou non (1 664 au plus, 416 Mo) : en tournant, les arbres sont déjà là ; arbres d'une plaine
  semée en vue (chargement) qui apparaissent un à un en 0,5 s ; budget de 4 plaines semées par image (environ 5 s pour
  tout semer au chargement) encore à régler sur mesure. Arbres en vue cachés (relief, autres arbres, objets) écartés par le GPU dans la pyramide de
  profondeur de l'image précédente, comme les objets ; leurs ombres restent (compteur « cachés » au panneau Moteur). Conifères générés (épicéa, sapin et pin, deux variantes chacun, `Modeles/Coniferes`) en plus
  du feuillu. Mips des textures à seuil d'alpha (feuillage) calculés au chargement en gardant la couverture (`BuildMipChain`,
  Castaño) : les feuilles ne s'évaporent plus à mi-distance (tronc seul avant). Limite : l'atlas des imposteurs garde des
  mips moyennés (seuil 0,5). Imposteurs dès 200 m par défaut (détaillé directement à l'imposteur), en fondu tramé
  sur 30 % de la distance (le modèle apparaît derrière l'imposteur qui s'efface) ; l'imposteur garde la profondeur de
  chaque vue et en lit l'ombre de l'arbre sur lui-même vers le soleil (comme le détaillé dans les cascades, au lieu
  d'une formule réglée à l'œil), avec une part de soleil gardée à contre-jour (la lumière traverse les aiguilles) ; limites : arbres dessinés deux fois dans la bande, profondeur sur 8 bits, imposteur
  sans occlusion du ciel (comme le détaillé), arbres de 200 m encore grands à l'écran (de meilleurs modèles simplifiés
  repousseraient l'imposteur) ; plan de la forêt façon Star Citizen en 4 étapes (`/mnt/project-files/Plans/arbres-realistes.md`).
  Biomes et espèces en fichiers (`Vegetation/Biomes/*.biome.json`, `Vegetation/Especes/*.espece.json`, relus à chaud,
  réglés dans le panneau Végétation de l'éditeur avec aperçu en direct, `Planetology::SetVegetationPreview`) :
  une planète liste jusqu'à 8 biomes, chacun avec ses conditions (plaines, collines, montagnes et piémonts, altitude,
  température, humidité), ses forêts et jusqu'à 4 espèces avec leur part ; le premier qui convient prend le sol.
  Livrés : marais, désert, montagne (épicéas et sapins), taïga, pinède, plaine (feuillus). Teinte propre à chaque
  arbre, couleur des forêts lointaines selon le biome. Tailles d'arbres adultes (2026-11-04) : épicéa 29-50 m, sapin
  28-46 m, pin 26-43 m, feuillu 20-33 m (le chasseur fait 21 m de long) ; à faire : conifères au tronc nu sur 40-50 %
  de la hauteur, comme les forêts de Star Citizen (branches presque jusqu'au sol aujourd'hui). Humidité en bandes de latitude comme sur Terre (déserts vers
  25-30°, taïga vers 55-65°, toundra au-delà). Espacement par espèce (m) et facteur par biome (demande de Bruno du
  2026-10-28) : une place sur k×k de la grille garde l'arbre, posé au hasard dans son bloc ; deux arbres d'une même
  espèce restent à 40 % de l'espacement au moins, et les places qu'aucun bloc ne garde sont écartées avant le relief.
  Biomes et espèces par bosquets (demande de Bruno du 2026-11-12) : taille réglable par biome (200 m par défaut),
  frontières des biomes en bosquets de la taille moyenne de ceux de la planète ; un arbre à moins d'un
  demi-espacement d'un bosquet d'une autre espèce est écarté (arbres d'espèces différentes à moins de 8 m : 85 fois
  moins qu'avant).
  Sous-bois (demande de Bruno du 2026-11-22) : second étage du semis, sur sa propre grille (une place par case, décalée
  au hasard), sans les blocs d'espacement des arbres, écarté du pied de chaque arbre possible, plus clairsemé hors
  des forêts (30 %) ; par biome, ses espèces (4 au plus), sa densité et sa taille ; mêmes fichiers d'espèces que les
  arbres (un jeune épicéa est l'épicéa à 0,2), avec collision. Visible jusqu'à 1 500 m (« Sous-bois visible
  jusqu'à »). Biomes livrés : jeunes arbres de leurs espèces (densité 0,05). Coût : places par plaine doublées
  (256 Ko, 147 Mo pour les 576 plaines), groupes du semis doublés quand un biome en a ; 32 variantes d'espèces par
  planète (16 avant le bois mort, 8 avant le sous-bois). Buissons : à venir (PR suivante).
  Humidité du relief (géologie, étape 1, demande de Bruno du 2026-11-13) : creux humides au sol épais, crêtes sèches
  (hauteur moyenne à 300 m autour moins celle du point, relief grossier), sur une grille de 2x2 à 8x8 mailles par
  tuile, rangée dans chaque sommet ; elle ajoute humidité et forêts au fond des vallons pour les arbres, le sol et
  l'herbe. Roche-mère (étape 2) : régions de 20 à 80 km par formule (granit dans les chaînes, calcaire et grès dans
  les plaines, basalte par taches) qui teintent la roche, le sable et la terre ; profondeur de la terre selon
  l'humidité du relief et la roche : roche dès les pentes douces et affleurements là où elle est mince, sans herbe.
  Couleurs fixes dans le code (réglables avec les types de planète). Condition « sol » des biomes (étape 3) :
  préférence pour chaque roche-mère et profondeur de la terre, dans le panneau Végétation (pinède sur grès et granit,
  plaine et marais sur sol épais). Strates de la roche (couches, 2026-11-22) : bancs, groupes et formations selon
  l'altitude plissée et la roche-mère, réglables dans l'inspecteur (force, épaisseur, plis) ; talus de terre entre
  l'herbe et la roche (humus, terre, altérite), roche seulement dans les fortes pentes sous une terre épaisse. Roche
  des montagnes (2026-12-06) : roche à nu dès « Roche à partir de » (28° par défaut, plus tôt sur les crêtes), étage
  rocheux au-dessus de « Étage rocheux à partir de » (roche dès 10° et éboulis, ni herbe ni arbres) ; pas d'arbre sur la
  roche des pentes (semis GPU et CPU) ; limite découpée par un bruit de 1 à 12 m ; image « Rock Face 03 » (Poly
  Haven, CC0, désaturée : la roche-mère donne la couleur) ; hauteur des images (`-hauteur`, alpha des normales) dans
  le mélange de deux matières : bosses de la roche devant, neige, herbe ou terre dans ses creux ; fissures presque
  verticales de 8 et 32 m (sombres, en creux de leur largeur), par zones, jusqu'à 2 km, lues sur les coordonnées du sol
  (précises au mm) ; relief des bancs et des fissures mêlé selon la part de roche (plus de fausse falaise à son bord). Éboulis (2026-12-16) :
  matière à part (« Rock Ground », Poly Haven, CC0), en taches de ~50 m sur la roche sous 40°, le haut des talus et l'étage
  rocheux ; pas encore de relief (cônes à 33° avec la carte à 250 m), ni de vrais couloirs. Litière et terre sèche
  (2026-12-19) : matières à part, litière (Ground023, ambientCG) partout où poussent les arbres (même part de forêt que
  le semis, l'herbe en brins s'y raréfie), terre sèche craquelée (Mud Cracked Dry 03, Poly Haven) par plaques de ~100 m
  sur le plat des régions sèches ; réglages « Litière sous les forêts » et « Terre sèche craquelée » (0 à 2). Falaises
  de grès (2026-12-25) : matière à part (« Cliff Side », Poly Haven, CC0, désaturée) sur les pentes de plus de 30° environ,
  sans éboulis ni terre,
  plaquée debout, ses bancs horizontaux et plissés comme les strates ; se répète tous les 4 m en hauteur. À venir :
  berges boueuses et galets des rivières, relief creusé (parallaxe) de la roche de près, hauteur des autres matières.
  À améliorer : pas de sécheresse au cœur des continents ni d'ombre de
  pluie derrière les montagnes ; espacement arrondi à la case du semis (environ 6 m), et quelques arbres d'espèces
  différentes encore proches au bord d'un biome ; semis du CPU (collision) 20 % plus long ; humidité du relief
  effacée sur les tuiles de plus de 5 à 10 km (vallons de 300 m invisibles de haut, pas encore de plus grande échelle),
  pas de vrai écoulement de l'eau (il faudrait une carte stockée) ; 32 variantes d'arbres au plus par planète ; imposteurs sans relief (pas de profondeur par
  pixel : ils ne se croisent pas exactement entre eux ni avec le sol), feuillage clairsemé qui s'amincit dans les
  petits mips (seuil d'alpha fixe) ; passage d'un niveau de détail à l'autre sans fondu ; arbres hors du champ sans ombre ; arbre
  découvert en passant une crête dessiné une image plus tard ; une seule planète à arbres à la fois ; au loin, l'arbre posé sur le relief fin peut flotter ou
  s'enfoncer un peu sur le sol plus grossier.
- 🔧 Collision des arbres : les plaines autour de ce qui peut les toucher (vaisseaux, personnages, objets simulés) sont
  resemées par le CPU en double (`Planetology/TreeSowing`, copie du semis du GPU, mêmes arbres à 0,5 % près, vérifié
  par `VegetationGpuTests`) sur les fils des tuiles de collision, une capsule Jolt par tronc (rayon et hauteur par
  espèce, panneau Végétation), un corps par plaine ; les 32 dernières plaines restent gardées (allers-retours sans
  refaire). Hasard du climat et des forêts haché sur des entiers (le même sur tous les GPU et le CPU ; les forêts ont
  changé de place). À améliorer : environ 20 ms de fil par plaine semée (mesuré sur un Xeon à 2,1 GHz, 600 arbres) ;
  troncs droits sans branches (un vaisseau passe dans les cimes) ; arbres qu'on ne peut ni couper ni planter (le jour
  venu : enregistrer seulement les changements, plaine + place, façon Minecraft, lus par les deux semis).
- 🔨 Types de planète (demande de Bruno du 2026-11-07) : rocheuse (celle d'aujourd'hui), martienne (sol rouge, air
  mince et poussiéreux, sans eau, cratères et canyons), gelée (glace et neige, mers gelées, crevasses), de lave
  (roche sombre, lave lumineuse dans les creux, fumées, air chargé). Un préréglage choisi dans l'inspecteur règle
  relief, matières du sol, climat et biomes, atmosphère et surface liquide (eau, glace, lave émissive) ; chaque
  réglage reste modifiable ensuite. Fait pour Mars (2026-12-20) : réglage « Climat
  sec » (ni ceintures de pluie, ni herbe, ni arbres ; sable même dans le froid) et « Neige sous (°C) » (calottes
  seulement aux pôles). Poussières de l'air réglables (quantité, couleur, hauteur, halo, halo bleu) : ciel ocre et
  coucher bleu de Mars. À faire : matières rouges, préréglage.
- ⬜ Canyons (demande de Bruno du 2026-10-21) : gorges creusées dans le relief, parois raides en strates, fond plat ou
  sinueux, sur les planètes sèches comme le long des rivières. À faire dans `Terrain::GetHeight` et `Height`
  (`PlanetRelief.slang`) ensemble ; les parois presque verticales demanderont plus de sommets ou une matière de falaise.
- 🔧 Fleurs dans l'herbe (choix de Bruno du 2026-11-22) : une part des brins (« Herbe : fleurs », 4 %) porte une tête
  colorée (blanc, jaune, mauve, rouge, bleu, orange), par taches de 2,5 m d'une même couleur, un tiers sans fleurs,
  plus au chaud (rien sous 2 °C) et sur les plages vertes ; aucun coût de mémoire, une sortie de sommet inchangée.
  Corolles de près (Bruno, 2026-11-24) : sous 8 m, en mesh shaders, la tête est une corolle de 4 à 6 pétales selon
  l'espèce (marguerite, bouton d'or, mauve, coquelicot, bleuet, souci), en coupe ou à plat, au cœur d'une autre couleur,
  sans test d'alpha. Limites : place d'un groupe de 32 brins bornée (256 sommets), 2 à 3 corolles par groupe, les
  autres fleurs gardent le losange ; la tête passe du losange à la corolle d'un coup à 8 m ; repli sans mesh shaders en
  losange. À faire : touffes de fleurs modélisées.
- 🔧 Herbe (`shaders/Grass.slang`, réglages dans `VegetationComponent`) : brins en courbe de Bézier générés par le GPU
  à chaque image sur les tuiles proches, là où le sol montre de l'herbe (`GetGroundCover`, partagé avec le sol), rien
  en mémoire. Mesh shaders : une tâche par tuile écarte ses 64 carrés de 4 x 4 mailles hors champ, cachés ou sans
  herbe, puis chaque brin hors champ avant la couverture du sol (herbe au bord de l'image : 0,32 → 0,07 ms), 3 à 1 segments
  selon la distance ; au loin il en reste une part, élargie pour couvrir autant de sol (200/m², triplée sur 10 m, toute jusqu'à 20 m, puis en
  distance^-1,5, élargie jusqu'à x8, fondue sur les 15 derniers % de la portée de 150 m : vue d'altitude, avant le 2026-12-09, elle disparaissait), sur les tuiles jusqu'à 320 m de côté, quarts de tuile et glissement vers la parente compris (avant : 80 m, l'herbe s'arrêtait vers 50 m). Brins plats, pliés en gouttière sur leur nervure (2026-12-28 ; avant, éclairés en dégradé comme des tiges rondes). Vraies touffes (24 rangs autour d'un pied, 25 % de brins seuls), plages, brins secs, pied sombre ; le sol prend
  sous l'herbe la couleur du pré à toute distance, avec le motif de l'image d'herbe (plus d'anneau de terre marron autour de la caméra, 2026-11-22). Vent par vagues, lumière translucide. Repli sans mesh shaders :
  par les sommets, 4 fois moins dense, 60 % de la portée. Air et ombre des nuages calculés une fois par paquet, ombre
  du soleil simple sur les brins (sans recherche d'obstacles, 4 lectures), 3 segments sous 8 m. Coût : 1,90 → 0,99 ms
  (RX 7700 XT, vue de l'éditeur 1070×636), puis 1,30 → 1,03 ms au pré par les carrés (vue 1159×649), dont 0,82 ms de brins (« Sol et herbe sans pixels »). Piste suivante si
  besoin : brins fabriqués une fois par tuile en compute et gardés en mémoire (seul le vent change). À améliorer :
  couverture du sol calculée par brin (à faire par paquet) ; un peu bleue à l'ombre ;
  pas d'ombre portée par l'herbe ; ne se couche pas sous les pas
  ni le souffle des réacteurs (étape 3) ; pas de réglage du joueur (étape 2) ; la couleur des brins est la moyenne de
  l'image d'herbe du sol (pas sa teinte locale) ; le mouvement du vent n'entre pas dans les vecteurs de mouvement (TAA).
- 🔨 Herbe instanciée (essai, idée de Bruno du 2026-12-30 ; `shaders/Lawn.slang`, composant « Pelouse instanciée
  (essai) ») : 8 carrés de touffes fabriqués une fois en compute et gardés en mémoire, choisis et placés à chaque image
  par un second compute (champ, 16 niveaux de détail), un dessin indirect ; 2 000 brins/m² en touffes de quatre sortes
  (fine, large, paille à épis, trèfle), vent jusqu'à 25 m. À plat (scène `Rendu/Pelouse`) ou sur les tuiles d'une planète à
  la place de son herbe (`Rendu/PelousePlanete` : une case par maille des tuiles les plus fines, pied sur le sol dessiné,
  couverture et teinte de la planète calculées par case) ; les autres planètes gardent la leur. Mesuré à plat (RX 7700 XT,
  Release, vue de 1070 × 621 avec FSR, brins complets jusqu'à 6 m) : 0,88 ms à 1,7 m de haut contre 2,13 ms pour l'herbe
  des planètes, 0,41 contre 1,63 ms à 30 m. Sur la planète (vue de 1920 × 1080
  avec FSR, à pied) : 1,3 ms à 150 m de portée et 2,9 ms à 300 m contre 2,2 ms ; carrés lointains allégés depuis, à
  remesurer. À faire : vérifier en mouvement. Limites : pas
  d'ombre portée, carrés cachés derrière un obstacle dessinés quand même, brin calculé à chaque sommet (pas de mesh
  shaders), pas de fleurs, une seule planète à la fois.
- ⬜ Rochers et buissons posés sur le sol par règles (pente, climat, distance aux arbres), semés par le GPU comme les
  arbres (ProtonScatter, Horizon Zero Dawn GDC 2017).
- ⬜ Mélange des matières par la hauteur des textures (displacement) plutôt qu'un fondu.
- ⬜ Texture virtuelle du sol (Proland, Far Cry) : le sol proche peint une fois dans un cache du GPU au lieu d'être
  recalculé à chaque pixel (le sol coûte surtout en calculs par pixel).
- ⬜ Vent des arbres hiérarchique (SpeedTree, Crysis) : tronc, branches et feuilles à leurs propres fréquences.
- ✅ Planète vue de l'espace : voile bleu de l'air allégé devant le sol (`spaceClarity`), terres plus chaudes, mer plus bleue et liseré clair des côtes (`spaceColors`), prés et forêts ravivés (`spaceVegetation`) ; rien ne change au sol. Limite : les biomes suivent surtout la latitude, en bandes visibles de loin.
- 🔧 Nuages : une couche épaisse par planète (`CloudsComponent`), en volume (64 pas en demi-résolution au plus, en pleine résolution vus d'orbite, allongés entre les nuages, reprojetés d'une image à l'autre avec un point du pixel différent à chaque image), cumulus et stratus, avec leur ombre au sol, éteints côté nuit. Coût mesuré chez Bruno (RX 7700 XT, 1080p, ciel plein écran) : 2,1 ms avant les pas allongés. Vus d'orbite : masses (tours de 2-3 km) gardées tant qu'elles font 2-3 pixels, ombre vers le soleil plus longue soleil bas. Carte météo par planète (`WeatherMap`, calculée une fois par le GPU) : régions couvertes et dégagées, étirées par les vents, dépressions, réglables dans l'inspecteur. Vus de leur hauteur ou de plus haut (en entier au-dessus de la couche du sol, fondu jusqu'aux deux tiers de leur altitude) : couche plus haute (« Relief vu de haut »), masses bombées de trois tailles empilées, nappe translucide, pas fins seulement dans les nuages ; au sol, inchangés. Limites : qualité choisie à la main ; relief vu de haut : 1,6 à 2,0 ms de plus (2027-01-01, même carte, vue de 1168 x 664), pas encore mesuré en plein écran ni dans la couche (96 pas en demi-résolution).
- 🔨 Nuages volumétriques (3 étapes) : 1) ✅ bruit 3D (forme Perlin-Worley 128³, détail Worley 32³) calculé une fois
  par le GPU, avec ses mips ; 2) ✅ rendu en demi-résolution avec reprojection, 64 pas, ombre interne
  vers le soleil, diffusion multiple, cumulus et stratus ; 3) ✅ pas allongés dans le vide (environ 45 % de
  calcul en moins) et réglage « Qualité des nuages » (Bas 32/4 pas, Moyen 48/5, Élevé 64/6).
- ✅ Texture de sable remplacée (Coast Sand 04, Poly Haven, CC0 : sable et débris de coquillages, désaturé pour la teinte de la roche-mère) ; neige moins bleue (le ciel la teinte), relief des normales x1,6 ; terre (Farm Soil) désaturée de moitié, moins rouge. Herbe remplacée (2026-12-19, Grass004, ambientCG, CC0) : pré dense, sans les taches beiges de l'ancienne image.
- ⬜ 2 ou 3 textures par matière, pour varier davantage le sol de près.

### Gameplay
- 🔨 Version jouable en solo (Bruno, 2026-12-16), une PR par étape : boucle « missions de combat payées » au départ de
  la station orbitale. Fait (1) : scène de partie `scenes/Partie.scene.json` (copie d'Espace), scène de démarrage du
  projet, donneur de missions dans le hangar près du point d'apparition. Fait (2) : crédits (composant « Portefeuille »
  du personnage, répliqué, gardé par la sauvegarde avec la scène), récompense du donneur versée à la mission accomplie,
  solde en haut à droite. Fait (3) : vaisseau du joueur à 0 point de vie remorqué sur un quai de la station (celui
  qu'il avait réservé, sinon le libre le plus proche) et réparé, 2 000 cr de remorquage, mission perdue ; points de vie
  max (« 0 : ceux du début ») et répliqués ; barre de coque du vaisseau piloté, barre de vie de la cible verrouillée. Aux commandes, repères des
  ennemis à moins de 6 km (triangle et distance, flèche hors de la vue).
  Fait (4) : pirates en vrais vaisseaux armés (`Prefabs/Pirate.prefab.json`, Chasseur rouge au Gatling) ; trois
  donneurs dans le hangar de Partie, un par sorte de mission (« Sorte » du donneur) : détruire un groupe,
  reconnaissance (atteindre un point devant la station), livraison (se poser sur la planète nommée, ici Sol ; le warp
  mène à 15 km au-dessus de ses montagnes). Fait (5) : terminal de service (composant « Terminal de service »,
  sur la console du fond du hangar de Partie) : F ouvre sa fenêtre ; réparer (5 cr par point de vie), réarmer les
  missiles (250 cr pièce), blindage (+100 points de vie max) et canons (+20 % de dégâts) en 3 niveaux chacun, pour le
  vaisseau garé à moins de 150 m ; niveaux gardés avec le vaisseau ; étiquettes flottantes sur les donneurs et le
  terminal. Fait (6) : menu principal (`scenes/Menu.scene.json`, scène de démarrage du projet ;
  tuiles hologramme de `MainMenu.cpp` dans le cadre de `Interfaces/MenuPrincipal.fluxui`, image du jeu en fond ; souris,
  flèches et Entrée, manette) : Continuer (la plus récente des sauvegardes automatique et rapide), Nouvelle
  partie (charge Partie ; l'ancienne reste jusqu'à la sauvegarde suivante), Options, Rejoindre un serveur, Quitter ; retour au menu depuis les options (partie sauvegardée) et l'écran du serveur ; sauvegarde automatique (emplacement
  « auto ») à chaque changement des crédits ; plus de reprise automatique au lancement ; le serveur charge Partie par
  défaut. Limites : le client en réseau sauvegarde aussi ce qu'il voit ; pas de liste des sauvegardes. À faire : (7) objectifs guidés de la première mission. Ensuite :
  départ dans la base de Sol quand elle sera posée sur la planète.
- 🔧 Gameplay hors du moteur (Bruno, 2026-10-19 : « pour les missions, le jeu pourrait s'en charger » ; audit : `/mnt/project-files/Recherche/audit-moteur-2026-10-19.md`). Fait : systèmes du jeu enregistrables à une étape de l'image (`Engine::AddGameSystem` : Interaction, BeforePhysics, AfterPhysics, Hud, Reset) ; missions, choix de la cible de l'IA de combat et commandes des armes du joueur (verrou, groupes, tir auto, leur affichage) dans GameModule.dll. Socle (2026-11-01) : code du jeu en bibliothèque `GameLogic` testée par FluxTests (2026-11-08 : coupée en `GameSim`, `Game/Sim/src`, et `GameClient` ; 2026-12-26 : fichiers rangés par domaine, `Combat`, `Navigation`, `Ship`, `Missions`, `Player`), objets du jeu dans Placer déclarés par le jeu (`Engine::GetEditorExtensions`). Missions sorties : `MissionGiverComponent` et ses briques (`Game/Module/src/MissionGiver.cpp`). IA de combat sortie (`Game/Module/src/CombatAI.cpp`, `Steering.hpp` devient une brique publique du moteur). Amarrage et warp sortis (`Game/Module/src/Docking.cpp`, `Warp.cpp`, `Navigation.cpp` pour les touches L et J et leur affichage) : `ShipComponent` ne garde que deux drapeaux génériques (`autopilot` : mené par le jeu ; `passThrough` : sans collision), la vitesse de warp devient le composant « Moteur de warp » du jeu, ajouté à la lecture des anciennes scènes (`ComponentRegistry::AddMovedField`). Armes sorties : emports, armes et points de vie au jeu (`Game/Module/src/Weapons.cpp`, dégâts dans un système du jeu, aimant de l'éditeur déclaré par le jeu), le moteur garde les projectiles et leurs traçantes (`Projectiles.hpp`). Commandes du vaisseau et infos de vol sorties (choix de Bruno : le modèle de vol `Ships::Update` reste une brique du moteur, comme le personnage) : `Game/Module/src/Piloting.cpp` lit les touches et les donne au moteur (`Engine::SetPilotInput`), `FlightInfo.cpp` dessine les infos de vol (`Engine::GetFlightState`) ; l'étape `Hud` du jeu tourne aussi en pause (temps arrêté). Reste à voir : `Seats`, la caméra du joueur (touche V) et le pimpl d'`Engine`.
- ✅ Prefabs : exemplaires qui suivent leur prefab, différences gardées champ par champ.
- ⬜ Prefab dans un prefab (station avec ses vaisseaux).
- 🔨 Base de départ sur Sol (Bruno, 2026-12-07) : kit modulaire (grille 2 m, étage 4 m, 41 pièces dans `Modeles/Base`, un prefab chacune dans `Prefabs/Base`) et scène d'essai `BaseSol.scene.json` (bâtiment en D de 40 x 24 m, hall de 8 m, plateforme, mur d'enceinte). Limites : couleurs sans textures, pièces non fusionnées (un appel de dessin par matériau et par pièce), tourelles fixes, intérieur et PNJ à faire, pas encore posée sur la planète.
- ⬜ Construction sur les planètes (Bruno, 2026-11-09), en deux temps : d'abord des bâtiments posés (entités répliquées, fondations qui suivent la pente, pose validée par le serveur, persistance PostgreSQL) ; plus tard le relief modifié (aplanir, creuser) par une couche de différences appliquée au CPU et au GPU, enregistrée et répliquée.
- ✅ Réglages enregistrés pour Ars Solaris.exe (`GameStartup`, `Reglages.json` : fenêtre, plein écran sans bordure (Alt+Entrée, F11), V-Sync, images de la swapchain (2 ou 3), anticrénelage, mise à l'échelle et netteté FSR, champ de vision, volume, panneau Moteur).
- ✅ Exe du jeu nommé « Ars Solaris.exe » (cible CMake `Game`) : les pilotes comme AMD Adrenalin le reconnaissent comme un jeu.
- ✅ Écran de chargement : la scène reste cachée et le jeu arrêté tant que le sol des planètes et ses textures ne sont pas prêts (30 s au plus).
- ✅ Écran de chargement : attend aussi les modèles de la scène ; son apparence est une interface `.fluxui` du jeu (`loadingInterface` du projet, valeur liée « Avancement du chargement »), le moteur ne garde que l'attente (2026-12-10).
- 🔧 Menu Options du jeu (`Interfaces/MenuOptions.fluxui`, entité « Interface à l'écran » des scènes qui en veulent, pas
  d'un écran titre) : plein écran, opaque, HUD et scène 3D non dessinés derrière, Échap l'ouvre et met le jeu en pause ;
  Graphiques, Son, Touches, Reprendre, Quitter. Ouvrable depuis une autre interface (bouton Options d'un menu principal).
- ✅ Fenêtres d'interface à « Touche d'ouverture » (une action des Touches : inventaire…), qui l'ouvre et la ferme.
  Limites : la liste des touches est écrite dans le fichier (une action ajoutée au jeu doit y être ajoutée) ; pas
  encore le plein écran ni le choix du GPU dans les réglages ; pas de préréglages Bas à Ultra comme dans l'éditeur.
- ⬜ Événements d'animation (bruits de pas).
- 🔨 Vêtements et équipement des personnages (demandé par Bruno le 2026-10-17). Fait : objets accrochés à un os
  (casque, arme en main, sac : « Accroché à un os »). Plan de 2026-12-14, une PR par étape (vêtements faits dans
  Blender sur le squelette du personnage, un objet par emplacement). Fait (1) : vêtement dans son propre fichier,
  enfant du personnage, case « Suit le squelette du parent » du modèle : il prend la pose du corps (os appariés par
  nom, préfixe `mixamorig:` ignoré ; ses os en plus restent au repos sous leur parent), une pose par corps à chaque
  image ; les axes propres des os peuvent différer (Blender les réoriente). Limites : même pose de repos que le corps
  attendue, corps et vêtements cherchés un à un (peu de personnages).
  À faire : (2) corps caché par zones sous le vêtement, (3) objets d'équipement et emplacements (aussi le serveur),
  (4) éditeur, (5) inventaire en jeu ; plus tard, tissu simulé (cape).
- 🔨 Création du personnage par formes (Bruno, 2026-12-21 : menu de création, visage d'abord). Fait (1) : morph
  targets des modèles animés (positions et normales), réunies par nom, poids par objet (« Formes » de l'inspecteur,
  un curseur par forme), mélangés par le GPU seulement quand un poids change ; un vêtement suit les formes du corps
  (mêmes noms). Limites : formes ignorées sur un modèle sans squelette, pas d'animation des poids (expressions), boîte
  et collision gardent la forme de repos. Fait (3) : 16 formes du visage faites par script Blender (personnage sous
  licence, hors dépôt). Fait (4) : scène CharacterCreation (bouton de la Sélection) : clic sur une zone du visage
  (nez, yeux, bouche, menton, joues, front, oreilles : sphères accrochées à l'os de la tête) pour ouvrir ses curseurs,
  caméra en orbite, aléatoire, apparence gardée dans Joueur.json, envoyée au serveur pour rejoindre (bornée par lui)
  et vue des autres joueurs. Limites : pas de glisser directement sur le visage, le solo ne prend pas encore
  l'apparence, une seule tête (sexe, cheveux, peau à venir). À faire : (2) échelle des os (taille, carrure).
- 🔨 Attributs du personnage (Bruno, 2026-12-24) : force, agilité, endurance, de 1 à 10 (5 : comme réglé, 4 % par point).
  Fait (1) : composant « Attributs » (sauvegardé, répliqué) ; hauteur du saut, course et accélération, durée de course
  avec une jauge de souffle. À faire : (2) points répartis à la création, puis progression à l'usage ; ensuite poids
  porté et corps à corps, maniement des armes, points de vie à pied. Limite : notes réglables dans l'inspecteur seulement.
- ✅ Armes des vaisseaux, étape 1 : composants « Emport » (genre, taille) et « Arme » (son enfant), tourelles qui
  pivotent vers le point regardé dans leur cône, tir par groupes d'armes sur les touches 1 à 0 (1 le nez, 2 les autocanons, 3 les missiles sur le Chasseur), projectiles en liste (pas
  des entités), traçantes dessinées par le GPU en un seul appel. Le Chasseur a 5 emports, avec leurs armes en
  modèles séparés qui pivotent (Gatling MK1 sous le nez, Autocanon MK1 sous les racines d'aile, lance-missiles).
- ✅ Armes, étape 2 : cibles et dégâts. Chaque projectile lance son segment de l'image contre tous les mondes
  physiques (`PhysicsWorld::CastRay`, le tireur ignoré) ; composant « Points de vie » sur la cible ou un ancêtre,
  détruite avec ses enfants à 0 (sauf si elle porte le joueur) ; éclat lumineux à l'impact ; Placer > Cible.
- 🔧 Tourelles orientables (`Turrets.cpp`, Placer > Tourelle double, montées sur la Bulwark) : socle et canons à part, à vitesse
  fixe ; elles suivent la cible verrouillée en avance, se lèvent par-dessus la coque (dégagement mesuré sur la collision) et ne
  tirent ni avant d'être alignées, ni si une partie du vaisseau est devant. Limites : seules celles du vaisseau piloté tournent,
  les canons n'ont pas de collision ; pas de poste de tireur.
- ✅ Armes, étape 3 : missiles guidés. Verrouillage de la cible au centre de la vue à l'appui sur une touche de tir, gardé hors du viseur tant qu'elle est à portée ; les tourelles visent la cible en avance ; touche du groupe pour l'activer ou le ranger, clic gauche tenu pour tirer (un clic, un missile), à vue sans cible (Bruno, 2026-12-28) (marque à quatre
  coins et distance à l'écran), un missile par appui sur la touche de son groupe, ailes à tour de rôle,
  4 missiles par lance-missiles (champ « Missiles emportés »), poursuite en avance sur un vaisseau qui vole,
  explosion plus grande à l'impact, missiles restants dans les infos de vol.
- ⬜ Armes, suite : dégâts de zone des missiles, leurres, alerte quand on est verrouillé,
  armes des PNJ.
- ⬜ Armes : sortir les armes dans fighter.py lui-même (aujourd'hui armes.py les retire du modèle déjà texturé, en
  couleurs unies), et un vrai modèle de lance-missiles.
- 🔧 Second chasseur « Manta » (Placer > Chasseur Manta, fichiers `Raie*.glb` : nom de code) : aile volante de 14 x 18,8 m, 53 000 triangles, 11 matériaux,
  textures 4096 calculées dans l'espace UV (scripts dans `Modeles/Chasseur2` des fichiers du projet), peinture diélectrique à rugosité variée (panneaux, traînées dans le sens du vent, saleté, suie des tuyères), éclats de métal nu aux joints, rivets ; verrière orange
  jusqu'au nez, cockpit praticable (passage de 65 cm à côté du siège), deux canons fixes, gouvernes séparées de l'aile
  par un vrai interstice, tuyères à lèvres en dents de scie, siège éjectable, levier du train (pièce à part, `Raie-levier-train.glb`), marquages en décalque (nom MANTA, série, sauvetage, ne pas marcher). Train rentrant (G, 2026-12-22, `LandingGear.cpp`) : levier et collision des roues suivis, bloqué au sol, sorti seul à l'amarrage ou posé sur le ventre ; un Manta posé avant est à reposer. Variante MK 7 (tuyères rectangulaires, trois écrans, peinture anthracite à liserés bleus). À faire : braquer les gouvernes (pièces à part dans `Raie.glb`, fusionnées pour l'instant),
  ouvrir les volets des tuyères avec la poussée et ouvrir la verrière (pivot de `Raie-verriere-mobile.glb`
  autour de sa charnière) depuis le jeu ; collision concave du cockpit pour y marcher (enveloppe convexe aujourd'hui) ; détail de près (une texture unique sur 18 m : matériaux multicouches à faire), occlusion non cuite.
- 🔧 Frégate « Bulwark » (Placer > Frégate Bulwark) : 36 x 28 m, pilote et équipier côte à côte, atelier, cabine et sas
  praticables, collision concave (9 000 triangles), version lointaine (11 000), 4 tourelles, 3 réacteurs ; 290 000 triangles,
  coque et intérieur en deux modèles. On monte à bord par l'ascenseur du sas, à l'arrière
  (F ; une Bulwark posée avant est à reposer). À faire : pattes rentrantes, vrais écrans, pièces destructibles, marquages et bords de panneaux nets de près (décalcomanies).
  Scène à essayer : `scenes/DemoBulwark.scene.json` (monter à bord, décoller, combattre trois Mantas).
- 🔧 Ascenseurs (`Lift.cpp`) réutilisables (vaisseau, station, bâtiment) : F sur la plateforme ou à côté, arrêt au premier
  contact du sol, attente si quelqu'un est dessous, trappes et câbles ; sous un vaisseau, ne descend que posé ou amarré et
  sans pilote, remonte seul sinon. Collision « Mobile » du moteur : tout décor déplacé par le jeu porte les personnages.
  Limites : le sol est cherché en 5 points (une petite pierre entre eux est ignorée), pas de son.
- ✅ Vaisseau sans pilote soumis à la gravité près d'une planète ou dans son atmosphère, pas dans l'espace (« Tombe
  sans pilote », décochable pour une station). Posé, il repose vraiment sur ses roues (2026-12-22 : il s'enfonçait de 28 cm pour le Manta).
- ✅ Station, étape 1 : maquette en cubes (Placer > Station) : hangar de 140 x 30 x 100 m ouvert sur l'espace avec
  4 quais, couloir, deux boutiques (comptoir, place du marchand) et une salle de 4 terminaux ; gravité à bord, immobile.
- 🔧 Station, étape 2 : amarrage par pilote automatique (action « Pilote automatique », P : le quai libre le plus proche
  à moins de 5 km est réservé, le vaisseau y est conduit et posé, puis devient enfant de la station ; on se lève et on
  marche dans la station ; P amarré : il ressort par l'entrée et rend la main ; P en route : coupé). Composant « Quai ». À améliorer : trajet en ligne droite (voir Pilote automatique plus bas).
- ✅ Vaisseau posé à la main dans le hangar d'une station (2026-12-29) : il en redevient l'enfant, comme amarré ; le
  personnage qui en sort se tient sur le pont, même près d'une planète.
- ✅ Collision vaisseau contre vaisseau et contre station : un vaisseau à la racine bute sur la coque et le décor des
  autres (copies cinématiques dans le monde) comme sur le décor immobile.
- ⬜ Pilote automatique : chercher un trajet libre (aujourd'hui par-dessus ou par-dessous la station, en ligne droite :
  il reste bloqué contre un obstacle sur son chemin), éviter les autres vaisseaux.
- 🔧 Missions (trois sortes : détruire un groupe, reconnaissance, livraison sur une planète) : un PNJ de la station (Placer > Station, boutique 1) donne une mission « détruire un groupe
  d'ennemis » (F pour parler, Accepter / Refuser / Abandonner) ; groupe à 500 km par défaut, marqueur et distance à
  l'écran, « Mission accomplie » et récompense en crédits quand tout est détruit ; mission en cours gardée par la
  sauvegarde rapide. À améliorer : une mission par donneur, pas de liste.
- ✅ Warp pour les grandes distances (J vers la destination visée : station, planète, objectif de mission ; le mode
  voyage, Tab, reste un déplacement accéléré).
- ⬜ Rétrofusées vers l'avant (demande de Bruno) : freinage net, flammes visibles à l'avant, et dérive en virage
  corrigée plus fort (aujourd'hui les propulseurs latéraux ne tiennent que ShipComponent::acceleration).
- 🔧 IA de combat des ennemis (composant « IA de combat ») : patrouille, attaque, rupture, fuite ; tir avec les armes
  du vaisseau. Missions sans prefab : drones cubes armés. À améliorer : pas de factions ni de formations (voir plus bas).
- ⬜ IA : factions (qui attaque qui), escortes, formations, appels de renforts ; arbres de comportement si besoin.
- 🔧 Mort du joueur : son vaisseau tombé à 0 est remorqué à la station (`Rescue.cpp`). À faire : mort à pied, épave visible.
- ⬜ Missions : autres sortes (sur les planètes et dans l'espace), par le graphe de nœuds (voir plus haut).
- ⬜ Station, étape 3 : trafic de vaisseaux PNJ qui viennent s'amarrer aux quais libres, puis repartent.
- ⬜ Station, étape 4 : marchands derrière les comptoirs et terminaux qui ouvrent une fenêtre ; vrai modèle Blender.
- 🔨 Station orbitale (vrai modèle Blender, `Modeles/Station`, demande de Bruno du 2026-10-26) : tour de 4 km, anneau haut
  de 1,6 km au symbole de Flux doré, double anneau bas, 48 portes de hangar aux halos bleus. L'intérieur
  (hangar XL d'un vaisseau à la fois, console pour en changer, cabine du joueur, promenade
  des marchands et des PNJ de mission) est fait de pièces de la station, derrière la porte du joueur.
  Fait : extérieur dans le jeu (Placer > Station orbitale), peinture blanche lisse, modules des anneaux fondus dans la coque, 850 000
  triangles, version lointaine de 110 000, collision simplifiée. Détails et décalcomanies à ajouter au cas par cas (choix de Bruno). Hangar du
  joueur dans la station, derrière le sas de sa porte, sans chargement (choix de Bruno du 2026-10-27) : on voit l'espace
  depuis le hangar ; le champ bleu se traverse, opaque du dehors. L conduit le vaisseau sur la plateforme et l'en fait
  ressortir, même garé ailleurs sur le sol. La partie commencera dans la cabine du joueur. À faire : cabine, promenade,
  console ; plus tard, charger ces pièces en arrière-plan à l'approche (comme Star Citizen) ; trajet du pilote
  automatique en ligne droite (peut buter sur la tour en arrivant de derrière).
- ⬜ Vol sous un surplomb, entrée dans un hangar étroit (enveloppe convexe du vaisseau aujourd'hui).
- ⬜ Interdire de se lever en vol hors gravité (chute sans fin).
- ⬜ GameMode (règles de partie : personnage du joueur, point d'apparition, interface, victoire), quand il y aura des règles à y mettre.

## Optimisations (pas urgentes ; Bruno, 2026-11-24)
- ⬜ Sommets des modèles compressés : 32 octets aujourd'hui (`ModelVertex` en `float`), viser 16 à 20 (normale en
  octaèdre 2×16 bits, UV en demi-flottants) et poids des os sur 4 octets au lieu de 16. Mesurer le gain d'abord (Release).
- ⬜ Identifiant réseau compact : un numéro court par connexion au lieu de l'`Uuid` de 8 octets écrit pour chaque entité
  changée dans chaque instantané. Avant d'avoir beaucoup de joueurs.
- ⬜ Conversion degrés-radians en une constante de `Math` (réécrite dans 18 fichiers).

## Plus tard
- ⬜ Mises à jour, gérées par le moteur : manifeste de version (liste des fichiers et de leurs empreintes) publié en HTTPS, seuls les fichiers
  changés téléchargés puis vérifiés, retour à la version précédente en cas d'échec. Le Launcher s'en sert ; Ars Solaris.exe
  vérifie au démarrage qu'il est à jour.
- ⬜ Launcher (paramètres, bouton Jouer), par-dessus les mises à jour du moteur.
- ⬜ Protection contre la triche (Bruno, 2026-11-09) : le serveur décide déjà de tout (un fichier modifié ne change que ce que voit le tricheur). Plus tard : assets en paquets `.pak` dont l'empreinte est vérifiée au lancement (manifeste ci-dessus), envoi limité à ce qui est près du joueur (étape 10 du multijoueur), anti-triche (Easy Anti-Cheat ou équivalent) vers la bêta.
- 🔧 Version alpha livrée (Bruno, 2026-11-08) : option CMake `FLUX_MONOLITHIC` (préréglage « Release monolithique »), FluxSim,
  FluxNet, FluxEngine et le jeu liés statiquement avec LTO, un exe pour le client et un pour le serveur ; CI `monolithique.yml`.
  Le développement garde les DLL (module du jeu rechargé à chaud). Limites : DLL de FSR (AMD) à part, pas encore d'installateur
  ni de dossier de sortie rangé. Références : Unreal (liaison modulaire ou monolithique, publié), Star Citizen (un seul
  StarCitizen.exe livré).
- 🔨 Render graph (demande de Bruno, 2026-10-22), en 4 étapes :
  - ✅ 1. Squelette : passes et étapes déclarées avec leurs lectures et écritures, ordre vérifié, mesures GPU du panneau Moteur par passe et par étape.
  - ✅ 2. Barrières des textures calculées par le graphe : usage retenu par texture, une barrière par lot avant chaque passe, plus de transitions devinées dans `BeginRenderPass`/`EndRenderPass`. Barrières différées (Bruno, 2026-11-13) : textures, barrière de calcul et copies regroupées en un seul `vkCmdPipelineBarrier2` avant la commande suivante ; `ComputeBarrier` ne vise que ses lecteurs (calculs, dessins, CPU). Restent séparées les vraies dépendances en chaîne (niveaux du bloom et de la pyramide de profondeur, étapes du semis et du tri des arbres).
  - 🔧 3. Textures de travail créées et redimensionnées par le graphe (HDR, mouvement, profondeurs, historique à deux exemplaires échangés par le graphe). Limites : niveaux du bloom encore créés par `PostRenderer` ; pas de partage de mémoire (aliasing), une dizaine de Mo à gagner seulement aujourd'hui (seul le mouvement ne vit pas jusqu'à l'image finale).
  - ⬜ 4. Passes sans lecteur sautées ; rendu vers texture (écrans du cockpit).
  - Calcul asynchrone (seconde file) : ligne à part, plus haut (« Chargement et rendu communs »).
- ✅ Image du Renderer découpée (demande de Bruno, 2026-10-27) : `BeginFrame` (attente du GPU), `Render` (vue, anticrénelage, préparation des renderers, graphe), `EndFrame` (présentation), appelés à la suite après les mises à jour de la scène. Pas de fil de rendu séparé (comme CryEngine) tant que les mesures ne montrent pas le CPU limitant.
- ⬜ Bus de mixage dans `AudioSystem` (graphe de miniaudio), base de la table de mixage de l'éditeur.
- ⬜ Brouhaha de nombreux vaisseaux proches (Bruno, 2026-12-26) : n'entendre que les quelques moteurs les plus proches
  (fondu quand la liste change), volume total plafonné, vaisseau du joueur, voix et alertes au-dessus. À faire avec la
  première scène à fort trafic. Déjà fait : moteurs à l'arrêt et boucles trop loin mis en pause.
- ⬜ Crédits et `LICENCES-TIERCES.txt` générés à côté du jeu (avant toute distribution).
- ⬜ Backend DX12.
- ⬜ Navmesh des PNJ à pied (Bruno, 2026-11-25) : sur les planètes (autour des lieux, refait quand le décor change) et à bord (un par vaisseau ou station, dans son repère, comme son monde physique). Référence : Recast/Detour.
- ⬜ Cinématiques (Bruno, 2026-11-25) : lecture d'une séquence (caméras, objets, animations, sons sur une ligne de temps), en jeu et dans l'éditeur.

## Dettes et limites connues
- Un processeur sans AVX2 s'arrête net au lancement, sans message (à ajouter avec la configuration de distribution).
- Les lumières sont parcourues pixel par pixel, sans tuiles (lent au-delà de quelques dizaines).
- Hors des sondes de reflets, les reflets viennent seulement du ciel ; dedans, d'une capture fixe (objets qui bougent absents ou figés).
- L'atlas de police est régénéré au démarrage.
- Le mode Jouer copie la scène en JSON (lent sur une grosse scène).
- Pas de DPI : l'interface suppose une mise à l'échelle Windows de 100 %.
- Les textures du sol pèsent 45 Mo dans le dépôt (2K, 5 matières).
