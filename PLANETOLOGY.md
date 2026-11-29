# Planetology : créer une planète et son relief

Ce document explique comment Flux fabrique une planète. Il couvre ce qu'on règle dans l'éditeur, ce que fait le
moteur, le détail des montagnes, puis la démarche à suivre pour améliorer le relief. Il complète `ARCHITECTURE.md`
(vue d'ensemble) et `Engine/ROADMAP.md` (ce qui est fait). Le code est dans `Sim/include/Flux/Planetology/` et
`Sim/src/Planetology/` (relief, semis, collision : côté CPU), `Engine/src/Planetology/` (rendu), les shaders dans
`Engine/shaders/PlanetTile.slang` (relief, arbres) et `Engine/shaders/Mesh.slang` (sol, océan, ombre des nuages), `Engine/shaders/Clouds.slang` (nuages en volume).

## 1. Créer une planète dans l'éditeur

Une planète est une entité qui porte un composant **Planète**. D'autres composants peuvent s'y ajouter sur la même
entité. **Placer > Espace > Planète** la pose à trois rayons devant la caméra.

| Composant | Rôle |
|---|---|
| Planète | forme (rayon, relief, montagnes, graine), sol, climat, mer, gravité, atmosphère |
| Végétation | arbres semés par le GPU autour de la caméra ; leurs troncs ont une collision (semis refait par le CPU) ; herbe générée par le GPU à chaque image sur le sol proche (`Grass.slang`), là où le sol montre de l'herbe |
| Nuages | une couche de nuages en volume (cumulus, stratus) qui dérive et fait de l'ombre |
| Cratères | modificateur du relief : cratères de toutes tailles creusés dans le sol (lunes, planètes sans air) ; voir §3 |
| Orbite | place la planète autour de son étoile, ou une lune autour de sa planète (lune = planète enfant d'une planète : glissée dessus dans la hiérarchie, elle se met à 60 rayons d'elle, dans le plan de son équateur ; rien ne tourne en jeu) |

Ordre conseillé des réglages, du plus grand au plus fin :

1. **Rayon.** Il fixe la courbure vue de l'espace et la distance de l'horizon. 60 km fait une petite lune, 200 km est
   la taille des planètes de Star Citizen, 6 370 km celle de la Terre. Le coût de rendu change peu, grâce à l'arbre
   de tuiles.
2. **Largeur des montagnes.** Elle fixe l'écart entre deux grands sommets voisins, environ un sixième de la largeur (8 km
   pour 50 km par défaut). Elle ne dépend pas
   du rayon : une grande planète a plus de chaînes, pas des chaînes plus larges. Sur une planète trop petite pour
   cette largeur, les montagnes restent à la taille que permet le rayon.
   **Largeur des zones** : l'écart entre deux chaînes de montagnes (420 km par défaut, la taille naturelle à 200 km de
   rayon). Les zones de montagnes et de collines, les déformations et le détail des plaines la gardent quel que soit le
   rayon. Plus petite : chaînes plus serrées, plaines plus étroites (250 km : plaines de 21 km en moyenne au lieu de 31).
   **Largeur des continents** : leur taille (et celle des océans), 840 km par défaut (taille naturelle à 200 km de
   rayon). Plus petite : plus de continents, plus de côtes. Elle ne peut pas dépasser la taille que permet le rayon.
3. **Relief.** C'est la hauteur des plus hauts sommets au-dessus du niveau zéro (et la profondeur des creux). **La
   raideur dépend du rapport relief / largeur.** Repères :
   - 2000 à 3000 m pour 50 km : montagnes franches, versants de 20 à 30° ;
   - 4500 m pour 20 km : aiguilles, à éviter.
4. **Graine.** Une autre graine donne une autre planète avec les mêmes réglages.
5. **Mer.** `Niveau de la mer` est en % du relief, 0 % étant le niveau zéro. On voit le fond là où l'eau est peu
   profonde. Part d'océan : 54 % à 0 %, 25 % à -25 %, 17 % à -35 %, 12 % à -40 %.
6. **Forme du relief.** Des facteurs, 1 redonnant le relief d'origine : `Part des montagnes` (largeur des chaînes : 2
   double presque les terres en montagne), `Part des collines`, `Hauteur des collines`, `Densité des sommets` (chance
   qu'une maille porte un sommet, 0,85), `Rugosité des plaines` (garder bas pour se poser), `Rugosité des reliefs`,
   `Ravines`, `Érosion` (versants lisses, détail sur les crêtes) et `Déformation` (côtes découpées, chaînes tordues).
   Le composant `Érosion` (Ajouter un composant) creuse de vraies vallées là où l'eau se rassemble : `Force`, `Pluie`,
   `Profondeur des vallées` (part du relief), `Pente des versants`, `Mailles pour creuser` (plus haut : moins de petits
   vallons) et `Finesse de la carte`. Chaque changement refait la carte (quelques secondes, plus d'une minute à
   1 000 km de rayon), gardée ensuite dans `bin/Cache`.
7. **Climat.** La température baisse vers les pôles (axe y de la planète) et avec l'altitude (6,5 °C par km).
   L'humidité suit des bandes de latitude comme sur Terre (humide à l'équateur et vers 55°, sec vers 25-30° et aux
   pôles, bords ondulés), autour du réglage de la planète. Ils choisissent la matière du sol (herbe, terre, sable, neige), la roche
   prenant les pentes. La neige commence à `Neige à partir de` (% du relief) : baisser le relief la fait descendre.
8. **Atmosphère.** Densité (1 = Terre), hauteur et couleur du ciel. Elle règle aussi la vitesse permise au vaisseau :
   le mode voyage est bridé à mesure que l'air s'épaissit.
9. **Nuages, puis végétation.** Les biomes de la planète (8 au plus, dans l'ordre : le premier qui convient prend le
   sol) décident des forêts et des espèces : zone du relief (plaines, collines, montagnes et leurs piémonts),
   altitude, température, humidité. Jamais sur la plage, sous la neige ni sur une pente trop raide pour l'espèce.
   Chaque biome a aussi un sous-bois (jeunes arbres, buissons) : ses espèces, sa densité, sa taille.

## 2. Ce que fait le moteur

### La forme : un cube gonflé en sphère

Les six faces d'un cube sont projetées sur la sphère. La projection « tangente » égalise la taille des mailles (au
plus 20 % d'écart). Chaque face est un arbre de tuiles (quadtree) de 32 × 32 quads : une tuile proche de la caméra
est coupée en quatre enfants, jusqu'à environ 1,5 m entre deux sommets.

C'est du **CDLOD**. Chaque sommet glisse vers la forme de sa tuile parente à mesure qu'il s'éloigne, si bien que deux
niveaux de détail se fondent sans saut ni fente. Des jupes sous les bords cachent les petits écarts qui restent.

Une tuile qui manque est calculée par le GPU au début de l'image suivante. En attendant, le quart de sa parente qu'elle
couvre est dessiné à sa place, ce que permettent les indices rangés par quart (`BuildTileIndices`). Avant, c'était toute
la parente : quand la caméra tournait, une tuile au loin qui entrait dans le champ remettait pour une image du sol
grossier jusque sous les pieds, sans arbres, et le sol clignotait.

Une tuile cachée par la courbure n'est ni dessinée ni découpée. Le test prend l'horizon du sol le plus bas possible et
le point le plus haut de cette tuile, et non le plus haut sommet de la planète : près du sol, une plaine au loin est
écartée bien avant une montagne. Les tuiles sont aussi calculées en avance pour là où la caméra sera dans 2 secondes
(sa vitesse dans le repère de la planète, lissée). À pied, cela ne change rien. En vaisseau au ras du sol, les tuiles
sont prêtes quand il arrive. Elles ne sont dessinées qu'à leur distance réelle : avant, elles l'étaient tout de suite,
le glissement CDLOD ne cachait qu'un niveau, et le sol devant la caméra devenait plus fin en mouvement puis retombait
d'un coup à l'arrêt. Ces demandes sont triées avec les autres (les plus grossières d'abord) mais ne retiennent pas
l'écran de chargement.

Le réglage **Détail du sol** (`GroundDetail`, Paramètres de l'éditeur, `Reglages.json` du jeu, valeur « Détail du sol »
des interfaces) choisit la distance de coupe : une tuile est coupée en 4 à moins de 3 (Bas), 4 (Moyen), 5 (Élevé, par défaut) ou 6
(Ultra) fois son bord. Au plus loin, deux sommets voisins sont à environ 10, 7,5, 6 ou 5 pixels l'un de l'autre ;
le nombre de tuiles croît comme le carré du facteur.
Avec un océan, caméra au-dessus de la mer, l'horizon est celui de la mer : rien n'est plus bas que sa surface. L'eau,
le fond et les terres basses qui passent dessous ne sont plus gardés. Le fond vu au travers de l'eau ne le serait qu'en
rasant la surface, où elle reflète tout (fresnel de `fragmentOcean`).

**Vagues** (groupe Océan de Planète : vent, direction, étendue du vent, crêtes pointues, mer croisée) : simulées par le
GPU à chaque image (`OceanWavesGpu`, FFT de Tessendorf, 3 cascades de 250, 37 et 7,3 m qui se répètent), sur la mer la
plus proche de la caméra seulement. Elles se posent sur un plan tangent à la mer sous la caméra (`OceanWavePlane`) qui
la suit sans faire glisser l'eau. Les sommets de l'eau sont soulevés jusqu'à 4 km, chaque cascade lue au niveau de mip
que l'écart des sommets de la tuile peut suivre ; normales et écume au pixel jusqu'à 20 km ; au-delà, une rugosité.
Elles meurent sur les hauts-fonds (moins de 8 m d'eau). Limite : les tuiles de l'eau sont celles du sol, coupées selon la
distance au fond : par grand fond, leurs sommets sont trop écartés pour les petites cascades (seule la houle bouge).

### Le relief : une formule, en deux exemplaires

Le relief est une formule : la hauteur dans une direction donnée. Rien n'est stocké, et le terrain n'est pas creusable
(décision de Bruno du 2026-10-07). La formule existe deux fois :

- `Terrain::GetHeight` (`Planet.cpp`), en double précision, sert à la collision. Elle tourne sur le CPU, tuile par
  tuile, autour du joueur et des vaisseaux.
- `Height` (`PlanetTile.slang`), en float, sert à l'affichage. Un compute shader calcule chaque tuile, un groupe de
  256 threads par tuile. Le CPU prépare en double ce qui en demande (`PrepareTileGpu`) : le point de départ de chaque
  octave au centre de la tuile. Le GPU garde ainsi le millimètre, même sur une planète de la taille de la Terre.
- La déformation (`Warp`) vaut 0,06 radian, multipliée par la fréquence des sommets (environ 6 000 sur la Terre) : il
  lui faut 1e-10 radian, hors de portée du float sur sa valeur entière (1 à 2,5 m d'écart avec la collision dans les
  montagnes). `PrepareTileGpu` la calcule donc en double au centre de la tuile (`Terrain::GetWarpedPoints`) et range
  les points du centre déformés dans les octaves des couches déformées. Le GPU ne calcule que son changement depuis le
  centre (`WarpChange`), petit, avec des valeurs `Shifted` (valeur au départ + changement, jamais mélangés) ; quand le
  trajet change de maille du bruit, il passe par la face commune, où les deux mailles donnent la même pente.
- Plus de doubles sur le GPU (ils vont 16 à 32 fois moins vite que les floats sur les cartes de jeu). Écart avec la
  collision mesuré sur une Terre, aux sommets : du millimètre au centimètre sur les tuiles de moins de 2 km (comme
  avec les doubles), jusqu'à quelques 1e-5 de la taille sur les plus grandes (30 cm à 90 cm sur des tuiles de 20 à
  80 km, vues de plus de 20 km), contre quelques centimètres en double.

**Toute modification va dans les deux.** `PlanetGpuTests` vérifie qu'ils restent égaux, sur trois planètes : 60 km,
200 km et la Terre.

Le semis des arbres a lui aussi deux exemplaires : `SowPlace` et `SowUnderstory` (`PlanetTile.slang`, avec `ClimateAt`, `ForestNoise` et
`BiomeFit` de `PlanetClimate.slang`) pour l'image, et `Planetology::SowPlain` (`TreeSowing.cpp`) pour la collision des
troncs. Biome et espèce y sont tirés par bosquets (`GroveValue` : une valeur par cellule, aux bords ondulés), pas
arbre par arbre. Le sous-bois a sa propre grille (une place par case de 3 à 6 m), plus clairsemée hors des forêts,
et laisse libre le pied de chaque arbre possible. Les deux gardent la normale du sol de chaque arbre (celle du test de pente) : le
bas du modèle (racines) y est plaqué, et la litière (`Litter.slang`) peinte autour du pied suit le sol. Leur hasard est fait sur des entiers (`TreeHash`, `ClimateHash`), exact partout : un hasard en float
(`PlanetHash`, gardé pour l'aspect du sol et des nuages) change d'un pilote à l'autre. `VegetationGpuTests` vérifie
qu'ils donnent les mêmes arbres (0,5 % d'écart au plus, au ras d'un seuil, le relief du GPU étant en float).

Humidité du relief (`ReliefWetness`, `WetnessHeight` dans `PlanetTile.slang`) : la hauteur moyenne de quatre points à
300 m moins celle du point, sur le relief grossier, donne de -1 (crête) à 1 (fond de vallon). Elle est calculée sur une
petite grille par tuile (2x2 à 8x8 mailles, effacée sur les tuiles de plus de 5 à 10 km), puis interpolée : dans
chaque sommet (`uv.y`) pour le sol et l'herbe, et par plaine pour le semis. Elle ajoute de l'humidité au climat et des
forêts aux biomes. Le vrai écoulement de l'eau n'est pas calculable par formule (il dépend de tout l'amont).

Roche-mère (`Lithology`, `SoilDepth` dans `PlanetClimate.slang`) : des régions de 20 à 80 km aux bords ondulés,
granit (surtout dans les chaînes), calcaire, grès, basalte. Elles teintent la roche, le sable et un peu la terre
(`LithologyTint`). La profondeur de la terre vient de l'humidité du relief et de la roche ; mince, elle laisse voir la
roche dès les pentes douces et en affleurements, où l'herbe ne pousse pas. Les biomes peuvent en dépendre (préférence
pour chaque roche, profondeur de la terre) : `Lithology` et `SoilDepth` ont donc une copie en double dans
`TreeSowing.cpp` pour la collision des arbres. Toute modification va dans les deux.

Strates (`StrataCoordinate`, `RockStrata` dans `Mesh.slang`) : bancs horizontaux peints sur la roche, selon l'altitude
(celle du centre de la tuile en double, sinon 0,5 m de flou à 6 000 km du centre) plissée de quelques dizaines de mètres
sur 4 à 25 km. Trois rangs : bancs (Épaisseur des bancs), groupes de ~5, formations de ~25, chacun effacé avant d'être
plus fin que deux pixels. Selon la roche-mère : calcaire clair à joints sombres, grès ocre à crème, basalte en coulées
épaisses, granit presque nu. Couleur, rugosité et saillie des bancs durs ; rien sur la collision. Le relief n'a pas de
dessous : les couches ne se voient que là où il fait une coupe (pentes, falaises).

Talus (`GetGroundCover`, `SoilHorizonTint`) : entre l'herbe et la roche, une bande de terre nue d'autant plus large
que la terre est épaisse ; la roche n'y prend le dessus qu'après 45° (28° sur un sol mince). En descendant la pente :
humus sombre (plus sombre si humide), terre teintée par la roche-mère, puis altérite claire contre la roche. Une
teinte de l'image de terre, sans lecture de plus.

### Les couches de bruit

Chaque couche est une somme d'octaves de bruit de Perlin avec sa pente exacte. Chaque octave a une fréquence double
de la précédente et une amplitude plus faible (gain).

| Couche | Rôle | Octaves | Taille |
|---|---|---|---|
| Continents | terres et bassins | 0 à 4 | planète |
| Zone de montagnes | où passent les chaînes | 1 à 2 | zone |
| Zone de collines | où sont les collines | 2 à 4 | zone |
| Sommets | grands sommets, puis sommets secondaires (deux réseaux) | 2 à 3 | largeur des montagnes |
| Collines | bosses moyennes | 4 à 8 | largeur des montagnes |
| Détail | rochers, bosses fines (gain 0,58) | 6 à 21 | zone |
| Grande déformation | tord continents et zones | 0 à 2 | zone |
| Petite déformation | tord les collines | 3 à 5 | zone |
| Ravines | sillons dans le sens de la pente, en arbre | 3 à 6 | largeur des montagnes |
| Cratères (composant Cratères) | une taille de cratère par octave | 0 à 9 | rayon des plus grands |

Une tuile ne calcule que les octaves plus grandes que deux fois l'écart de ses sommets (`Terrain::GetOctaves`). Les
plus fines ne se verraient pas et coûteraient cher. Une octave ne dépend que des plus grandes, si bien qu'une tuile
grossière garde la forme de ses enfants. Les couches « à la largeur des montagnes » (sommets, ravines et collines) ont une fréquence multipliée par
`Terrain::GetScale` et perdent leurs octaves `GetScaleShift` niveaux plus tôt. Les couches « zone » suivent le rayon
jusqu'à ce que la largeur des zones les arrête (`GetZoneScale`, `GetZoneShift` ; la déformation pousse d'autant moins loin
en radians) : chaque chaîne reste large et porte de nombreux sommets, et les plaines ne s'étirent pas avec le rayon.

### La formule, pas à pas (`Terrain::GetHeight`)

1. **Déformation.** Le point lu est poussé le long de la pente d'un bruit lent. Les côtes se découpent et les chaînes
   s'allongent et serpentent, au lieu de faire des taches rondes.
2. **Continents.** `land` vaut 0 en mer et 1 sur terre, avec une transition douce.
3. **Zones.** Les chaînes de montagnes sont des bandes là où un bruit lent passe par zéro (`1 - |bruit|` au-dessus de
   0,75, pleine au-delà de 0,95), au cœur des continents. Les collines occupent une autre zone. Le reste est de la plaine.
4. **Montagnes et collines,** calculées seulement dans leur zone : une plaine ne paie ni les sommets ni les ravines.
5. **Détail fin.** Presque rien en plaine (1,2 % du relief), plus en collines (3 %) et en montagne (6,5 %).
6. **Somme.** Bassins vers -0,4, plaines vers 0,05 à 0,1, sommets jusqu'à 1, le tout multiplié par le relief.
7. **Cratères,** si la planète a le composant : leur hauteur en mètres s'ajoute (relief 0 : une lune faite de cratères).

## 3. Les montagnes en détail

Une chaîne de montagnes est faite de trois choses :

- **Un dos continu** le long de la bande : 20 % de sa hauteur (`ChainBase`). Les vallées entre les sommets sont
  donc des vallées d'altitude, et les sommets ne sortent pas d'une plaine.
- **Des sommets** (`Terrain::Peaks`). Une montagne est un pic à une certaine hauteur, avec des versants tout autour,
  de pentes différentes (définition de Bruno). Chaque maille d'un réseau 3D (environ largeur des montagnes / 2π)
  porte au plus un sommet (`PeakChance`), décalé au hasard. Seules comptent les mailles dont le sommet tombe près de la
  sphère (`PeakSlabInner`, `PeakSlabOuter`), pour que les sommets soient aussi serrés partout. Chaque sommet tire sa
  hauteur (`PeakLowest` à 1) et le rayon de son pied (`PeakRadius`). Le pied s'éloigne ou se rapproche selon la
  direction : un côté plus doux que l'autre (`PeakAsymmetry`), une forme allongée (`PeakElongation`) et quatre
  contreforts, des arêtes qui descendent du sommet (`PeakSpurs`, `PeakSpurSharpness`). Le profil d'un versant,
  concave en bas et à la pointe arrondie (`PeakShape`, `PeakTop`, `PeakTip`), va du sommet au pied. Les sommets voisins
  s'unissent par un maximum doux (`PeakBlend`) : un col arrondi entre eux. Un second réseau, deux fois plus fin, ajoute
  des sommets secondaires plus bas (`PeakSecondary`). La pente des sommets est calculée exactement, pour les ravines.
  Le pied reste à moins d'une maille : les 27 mailles autour du point suffisent.
- **Des ravines** (`Terrain::Gullies`, bruit d'érosion de Clay John et Fewes). Dans chaque cellule d'un réseau 3D, une
  onde `cos` varie le long de la perpendiculaire à la pente : elle fait des sillons dans le sens de la pente. Les 27
  cellules voisines se mélangent par un poids gaussien autour d'un point décalé au hasard. Chaque octave suit la pente
  totale, celle des sommets plus celle des ravines déjà posées (`GullyBranch`) : les petites ravines partent des
  grandes, en arbre. Rien sous 4,5° de pente (`GullyStartSlope`), plein vers 19° (`GullyFullSlope`) : les plaines
  restent lisses, et les sommets et cols, où la pente n'a pas de direction, ne tournent pas en tourbillons.

L'érosion analytique (méthode d'Inigo Quilez) reste sur les collines et le détail. Chaque octave est atténuée là où
la couche est déjà en pente, par un facteur `1 / (1 + force × pente²)`, la pente étant mesurée en mètres par mètre.

### Les cratères (`Terrain::Craters`)

Un réseau 3D par taille, chaque taille deux fois plus fine que la précédente : quatre fois plus de places par
surface, soit autant de cratères par taille que sur la Lune (nombre en 1 / diamètre²). Chaque maille porte au plus un
cratère (`Densité`, puis x `Part des petits` d'une taille à la suivante ; au-delà de 1, jusqu'à 4 réseaux décalés
superposés, chacun 8 mailles de plus à lire), placé au hasard, de rayon 0,09 à 0,18 maille
(`CraterRadius`). Comme pour les sommets, seules comptent les mailles dont le point tombe près de la sphère
(`CraterSlabInner`, `CraterSlabOuter`). Tout tient à moins d'une demi-maille du point : 8 mailles lues par taille.

Profil : cuvette en parabole (`Profondeur / diamètre`, 0,2 pour un cratère frais), rebord (`Rebord / diamètre`,
0,04), éjectas en 1 / x³ jusqu'à 2,5 rayons (`CraterReach`). Au-delà de `Fond plat et pic à partir de`, un fond plat
et un pic central apparaissent (pleins au double), et la profondeur croît comme la racine du rayon. `Usure` : chaque
cratère tire un âge ; les plus vieux perdent leur rebord et jusqu'à 80 % de leur creux (`CraterWorn`).

Les plus grands font au plus 12 % du rayon de la planète. Une taille n'est calculée que sur les tuiles dont les
sommets sont plus serrés que ses cratères (`CraterDetailShift`) ; sans composant, rien n'est calculé ni changé.

Les autres réglages sont des constantes en tête de `Planet.cpp`, recopiées dans `PlanetTile.slang` ; ceux de la forme
(ci-dessus) passent par `Terrain::ShapeConstants`, envoyés au GPU dans `TileGpuInputs::shape` :

| Constante | Effet |
|---|---|
| `ChainStart`, `ChainEnd` | largeur des bandes de chaînes (plus bas : chaînes plus larges) |
| `ChainBase` | hauteur du dos de la chaîne (trop haut : un plateau) |
| `PeakHeight`, `PeakLowest`, `PeakSecondary` | hauteur des sommets au-dessus du dos, du plus bas, des secondaires |
| `PeakRadius` | largeur du pied des sommets (plus large : versants plus doux) |
| `PeakAsymmetry`, `PeakElongation`, `PeakSpurs` | différences de pente autour d'un sommet, contreforts |
| `PeakShape`, `PeakTop`, `PeakTip` | profil d'un versant (concavité, sommet arrondi ou pointu) |
| `GullyAmplitude`, `GullyGain` | profondeur des ravines (première octave, puis d'une octave à la suivante) |
| `GullyStartSlope`, `GullyFullSlope` | pentes où les ravines commencent et sont pleines |
| `GullyBranch` | ramification des ravines (plus haut : plus de branches, mais plus de bruit) |
| `MountainWeight`, `HillWeight` | part du relief des montagnes et des collines |
| `ErosionHills`, `ErosionDetail` | force de l'érosion (plus haut : versants plus lisses) |
| `DetailMountains` | rugosité des sommets |
| `WarpLarge`, `WarpSmall` | force de la déformation |

Défauts déjà rencontrés :

- **Un mur avec des pics** (2026-10-19). Les zones restaient à l'échelle de la planète alors que les montagnes
  rapetissaient : chaque chaîne devenait un plateau de 1500 m aux bords raides, couvert de petits pics. Corrigé en
  mettant les zones à la largeur des montagnes.
- **Des racines d'arbre vues d'orbite** (2026-10-19, juste après). Les zones à la largeur des montagnes faisaient de
  minces bandes sinueuses. Corrigé en remettant les zones à l'échelle de la planète, mais plus larges et aux bords plus
  doux (`ChainStart` 0,75, `ChainEnd` 0,95), avec un dos plus bas (`ChainBase` 0,12) pour éviter le plateau.
- **Des plaines où l'on ne peut pas se poser** (2026-10-19). Le détail fin suivait aussi la largeur des montagnes :
  plus fin à la même hauteur, il était quatre fois plus raide, et aucune plaine ne restait sous 5° de pente. Le détail
  est revenu à l'échelle de la planète ; `PlanetTests` vérifie qu'une terre sur deux reste une plaine.
- **De très grandes plaines vides** (2026-11-15, vu par Bruno à 300 km de rayon contre 200 km). Les zones, la
  déformation et le détail suivaient le rayon : plaines de 30 km en moyenne à 200 km de rayon, 46 km à 300 km, 300 km
  sur une planète de 2000 km, et plus lisses. Ils suivent maintenant la largeur des zones, par défaut leur taille à
  200 km (35 à 38 km de plaine en moyenne jusqu'à 2000 km) ; une planète de 200 km ou moins ne change pas.
  `PlanetTests` le vérifie.
- **Des racines au lieu de montagnes** (2026-10-19, vu par Bruno au sol et d'orbite). Les crêtes `1 - |bruit|`
  suivent les lignes où le bruit de Perlin passe par zéro : des boucles fines, toutes de la même hauteur, avec du plat
  entre elles. Ni le « ridged multifractal » de Musgrave ni d'autres puissances n'y changeaient rien. Remplacées par
  des massifs (bruit au carré) et des ravines.
- **Des sillons parallèles** (en réglant les ravines). Une maille du réseau fait la longueur d'onde divisée par 2π :
  des ravines commencées à l'octave 5 faisaient 1 km au lieu de 6, en peigne. Elles commencent à l'octave 3.
- **Un réseau de crêtes reliées** (2026-10-19, vu par Bruno sur la version massifs et ravines). Les massifs, faits
  d'un bruit, n'avaient ni vrais sommets ni vallées : des crêtes reliées entre elles dans tous les sens. Remplacés par
  des sommets placés un par un (`Terrain::Peaks`), comparés en rendu Blender à l'image de Star Citizen de Bruno.
- **Des marches entre CPU et GPU** (en portant les sommets). Le plafond dur de l'allongement du pied et la pointe du
  sommet cassaient la pente : les ravines qui la suivent sautaient d'un côté à l'autre, et le float du GPU ne tombait
  pas du même côté que le double du CPU. Minimum doux (`PeakStretchSoftness`) et pointe arrondie (`PeakTip`).
- **Des aiguilles.** Le rapport relief / largeur était trop grand. Il faut baisser le relief ou élargir les montagnes.

## 4. Démarche pour améliorer le relief

Le relief se juge à l'œil, mais l'œil se trompe vite. On avance donc toujours ainsi :

1. **Des références.** Avant de coder, on choisit deux ou trois images de ce qu'on vise : Star Citizen, les Alpes vues
   d'avion, un désert de mesas. Elles vont dans `/mnt/project-files/Recherche/`.
2. **Des mesures.** On mesure l'existant avec un petit programme qui appelle `Terrain::GetHeight` :
   - un profil de hauteur sur 80 km à travers une chaîne ;
   - l'écart moyen entre deux sommets ;
   - la répartition des pentes ;
   - la part de plaines où un vaisseau peut se poser (par exemple, pente sous 10°).
   C'est ainsi qu'on a trouvé le mur : le profil ne descendait jamais sous 1200 m entre deux sommets de 2000 m.
3. **Une étape à la fois,** une PR par étape. Chaque PR :
   - change la formule dans les deux exemplaires ;
   - garde `PlanetGpuTests` vert ;
   - montre des rendus avant/après (orbite, montagne, plaine) ;
   - refait les mesures ;
   - mesure en Release (panneau Moteur : temps GPU des tuiles, temps CPU de la collision).
4. **Les règles qui restent vraies :**
   - le relief reste une formule, sans données stockées ;
   - chaque bruit ajouté coûte deux fois, sur le GPU pour l'affichage et sur le CPU pour la collision ;
   - les plaines doivent rester assez plates pour se poser et marcher.

## 5. Étapes du relief

Le plan d'origine est dans `/mnt/project-files/Recherche/relief-planetes-plan.md`.

- ✅ 1. Bruit avec sa pente exacte (fondation des étapes suivantes).
- ✅ 2. Érosion analytique.
- ✅ 3. Déformation du domaine : côtes découpées, chaînes allongées.
- 🔧 Largeur des montagnes et largeur des zones en mètres, indépendantes du rayon. Limites : quelques sommets un peu plats, et les tuiles
  lointaines ne sont pas plus fines alors que le terrain est plus raide.
- 🔧 4. Vraies montagnes : sommets placés un par un, aux versants de pentes différentes et aux contreforts, vallées
  d'altitude entre eux, ravines en arbre (bruit d'érosion). Limites : contreforts encore réguliers (quatre par
  sommet, en étoile vus de dessus) ; pas de rochers posés sur les versants ; le relief d'un point coûte environ 4 fois
  plus sur le CPU en montagne qu'avant le bruit d'érosion (collision des tuiles proches).
- ⬜ 5. Plateaux, terrasses et falaises (mesas, canyons). Une falaise restera une pente raide, pas un mur vertical.
- ⬜ 6. Vallées et rivières : faites par la carte d'érosion (étape 9), où l'eau descend toujours, plutôt que par formule.
- 🔧 7. Cratères, pour les lunes et les planètes sans air (composant « Cratères », réglable dans l'inspecteur).
  Limites : sol de la même couleur dedans et autour (ni fond sombre ni traînées claires d'éjectas) ; cratères qui se
  chevauchent additionnés (un récent ne remplace pas l'ancien) ; motif des petits répété tous les 256 mailles.
- ⬜ 8. Types de planète (demande de Bruno du 2026-11-07) : rocheuse, martienne, gelée, de lave ; plus tard lune,
  océanique. Un type règle le poids de chaque couche du relief (cratères et canyons pour la martienne, plaines de
  glace et crevasses pour la gelée, coulées et cônes pour la lave), les matières du sol, le climat, l'atmosphère et
  la surface liquide (eau, glace ou lave émissive). Les couches nouvelles vont dans `Terrain::GetHeight` et `Height`.
  Textures du sol propres à chaque planète (aujourd'hui, une seule matière « lune » commune à toutes les planètes sans zones, teintée) : un seul tableau
  avec les matières de toutes les planètes, chaque planète lit ses couches (~55 Mo par jeu de 5 en BC7 2048²).
- 🔨 9. Érosion hydraulique (choix de Bruno du 2026-11-24, revient sur « rien n'est stocké » du 2026-10-07 pour cette
  seule couche) : carte par planète (`ErosionMap`), une maille d'environ 1 km sur les 6 faces, calculée au chargement
  depuis la graine et gardée dans `bin/Cache` ; la formule garde le détail fin par-dessus. Calcul sur le CPU,
  déterministe (même carte sur le client et le serveur, quel que soit le nombre de fils) : creux remplis depuis la mer
  (lacs), plus forte pente, débit cumulé, creusement implicite selon la racine du débit (rien sous quelques mailles
  drainées : crêtes intactes), borné à une part du relief ; versants éboulés jusqu'à une pente donnée, seulement là où
  le creusement les a raidis (les montagnes gardent leurs pentes). Fait : la carte et ses tests ; ajoutée au relief
  (composant « Érosion », `Terrain::GetHeight` et `Height` du GPU). Les points de la carte sont les sommets des tuiles
  d'un niveau (coutures exactes entre les faces), interpolés en Catmull-Rom (bilinéaire contre les bords des faces) ; le
  CPU envoie à chaque tuile le creusement de ses 37 x 37 points (`TileGpuInputs::carve`, 15 µs par tuile), le GPU
  l'ajoute (bilinéaire pour les arbres). Carte calculée sur un fil à part : l'ancien relief reste affiché en attendant.
  Lits des rivières (`ErosionMap::GetRiver`, réglages « Rivières à partir de (km²) » et « Largeur des fleuves ») : un
  chenal sur les points dont le débit dépasse le seuil, tracé de point en point en Catmull-Rom (prolonge l'affluent le
  plus gros) avec un méandre doux tiré par point ; largeur selon la racine du débit (3 m à la largeur des fleuves, vers
  5 000 km²), creux de 0,5 à 4 m, talus, puis berges jusqu'à 3 largeurs + 20 m. Le lit creuse le relief (collision
  comprise), il est en sable avec des bancs de gravier, sans herbe ni arbre ; les berges sont humides et plus boisées
  (`RiverForest`). Le CPU envoie lit et berges des 37 x 37 points (`TileGpuInputs::river`), le GPU les range dans le
  sommet (`PackGround`). Coût : une lecture loin des rivières ; 25 µs de plus en moyenne par tuile fine (110 µs sur une
  rivière), 150 à 500 µs pour les tuiles grossières (un point par maille de la carte). À faire : l'eau des rivières et
  des lacs, puis les cascades. Coût de la carte (4 cœurs à
  2 GHz) : 0,5 s pour 200 km de rayon (256 mailles par face) ; 1 000 km : 28 s et 1,4 Go le temps du calcul à
  2 048 mailles (770 m, réglage par défaut), dont 13 s pour les hauteurs de départ (sur tous les cœurs) et 11 s pour
  le remplissage des creux (sur un seul fil) ; creusement et débit partagés entre les fils par bassin versant, chemins
  de l'eau refaits toutes les 8 passes. Limites : débit sans climat (pluie partout égale) ; l'eau suit une des 8
  directions (le tracé lissé des lits l'adoucit, les vallées gardent des bouts droits) ; vallées étroites (une à deux
  mailles) ; le fond du lit suit le détail fin du relief (il monte et descend : l'eau devra l'aplanir).
- ⬜ 10. Rochers et cailloux posés sur le sol en instancing, plutôt que des octaves toujours plus fines.
