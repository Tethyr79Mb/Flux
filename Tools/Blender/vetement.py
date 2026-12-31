# Prépare un vêtement pour Ars Solaris : le fait suivre le squelette du personnage, le pose hors de la peau, calcule
# les zones du corps qu'il cache, vérifie le tout et l'exporte en .glb. Blender 5.2 sans interface :
#   blender -b --factory-startup --python vetement.py -- <personnage.glb> <vêtement.glb|.blend> <sortie.glb>
#           [--corps CC_Base_Body] [--marge 0.3] [--zones "Buste Ventre…"]
# Le vêtement est modélisé autour du personnage dans sa pose de repos, à la même échelle (n'importe quel nombre
# d'objets maillés ; un squelette éventuel est remplacé par celui du personnage). Étapes :
#  1. Les maillages du vêtement sont réunis en un objet (un appel de dessin par matériau, comme avant).
#  2. Tout sommet à moins de « marge » cm de la peau est repoussé à cette distance (sinon la peau traverse).
#  3. Skinning : les poids d'os sont recopiés depuis la peau la plus proche tournée du même côté (interpolés dans
#     son triangle), limités à 4 os par sommet et normalisés, comme le moteur les lit.
#  4. Zones cachées (BodyZones, même table que Sim/src/Animation/BodyZones.cpp) : une zone l'est si presque toute sa
#     peau est sous le vêtement. Écrites dans la propriété « fluxCovers » de l'objet, exportée dans les extras du nœud
#     glTF et lue par le moteur (champ « Zones du corps cachées » vide). --zones impose la liste.
#  5. Contrôles : os inconnus du personnage, sommets sans poids, triangles et matériaux.
# Le personnage n'est jamais exporté : seuls le squelette (pour le skinning) et le vêtement vont dans la sortie.
import sys
import argparse
import bpy
import bmesh
from mathutils import Vector
from mathutils.bvhtree import BVHTree

parser = argparse.ArgumentParser(prog="vetement.py")
parser.add_argument("personnage")
parser.add_argument("vetement")
parser.add_argument("sortie")
parser.add_argument("--corps", default="CC_Base_Body", help="nom du maillage de la peau dans le personnage")
parser.add_argument("--marge", type=float, default=0.3, help="distance minimale à la peau, en unités du maillage (cm)")
parser.add_argument("--zones", default=None, help="zones cachées imposées, séparées par des espaces")
args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])

ZONES = ["Tête", "Cou", "Buste", "Ventre", "Bassin", "BrasG", "BrasD", "AvantBrasG", "AvantBrasD",
         "MainG", "MainD", "CuisseG", "CuisseD", "JambeG", "JambeD", "PiedG", "PiedD"]
BONES = [("HeadTop", 0), ("Head", 0), ("Neck", 1), ("Spine2", 2), ("Spine1", 3), ("Spine", 3), ("Hips", 4),
         ("LeftShoulder", 5), ("LeftArm", 5), ("RightShoulder", 6), ("RightArm", 6),
         ("LeftForeArm", 7), ("RightForeArm", 8), ("LeftHand", 9), ("RightHand", 10),
         ("LeftUpLeg", 11), ("RightUpLeg", 12), ("LeftLeg", 13), ("RightLeg", 14),
         ("LeftFoot", 15), ("RightFoot", 16)]
COVERED = 0.93   # part de la peau d'une zone sous le vêtement pour la cacher ; le reste : creux (entrejambe,
                 # aisselles) où le tissu passe loin de la peau, jamais vus
REACH = 4.0      # distance maximale peau -> vêtement comptée comme « dessous » (cm)

def zone_of_bone(name):
    name = name.rsplit(":", 1)[-1]
    if name.startswith("LeftToe"):
        return 15
    if name.startswith("RightToe"):
        return 16
    for prefix, zone in BONES:
        if name.startswith(prefix):
            return zone
    return -1

def fail(message):
    print("ERREUR : " + message)
    sys.exit(1)

# --- Personnage ---
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=args.personnage)
armature = next((o for o in bpy.data.objects if o.type == 'ARMATURE'), None)
body = bpy.data.objects.get(args.corps)
if armature is None or body is None or body.type != 'MESH':
    fail(f"le personnage doit avoir un squelette et un maillage « {args.corps} »")
character = set(bpy.data.objects)

# --- Vêtement ---
if args.vetement.lower().endswith(".blend"):
    with bpy.data.libraries.load(args.vetement) as (source, target):
        target.objects = source.objects
    for o in target.objects:
        if o is not None:
            bpy.context.collection.objects.link(o)
else:
    bpy.ops.import_scene.gltf(filepath=args.vetement)
added = [o for o in bpy.data.objects if o not in character]
parts = [o for o in added if o.type == 'MESH']
if not parts:
    fail("aucun maillage dans le vêtement")
for o in parts:                                 # sort de son ancien squelette, à sa place dans le monde
    world = o.matrix_world.copy()
    o.parent = None
    o.matrix_world = world
    for modifier in list(o.modifiers):
        o.modifiers.remove(modifier)
for o in added:
    if o.type != 'MESH':
        bpy.data.objects.remove(o, do_unlink=True)

bpy.ops.object.select_all(action='DESELECT')
for o in parts:
    o.select_set(True)
bpy.context.view_layer.objects.active = parts[0]
if len(parts) > 1:
    bpy.ops.object.join()
garment = bpy.context.active_object
garment.vertex_groups.clear()
# Dans le repère du corps : mêmes unités que sa peau, transformations du vêtement appliquées.
to_body = body.matrix_world.inverted() @ garment.matrix_world
garment.data.transform(to_body)
garment.matrix_world = body.matrix_world.copy()

# --- 2. Hors de la peau ---
skin_bm = bmesh.new()
skin_bm.from_mesh(body.data)
skin_bm.normal_update()
skin = BVHTree.FromBMesh(skin_bm)
pushed = 0
for v in garment.data.vertices:
    location, normal, _, _ = skin.find_nearest(v.co)
    if location is None:
        continue
    height = (v.co - location).dot(normal)
    if height < args.marge:
        v.co = v.co + normal * (args.marge - height)
        pushed += 1

# --- 3. Poids d'os recopiés depuis la peau ---
# Peau la plus proche dont la face regarde du même côté que le tissu : en pose de repos, la main pend près de la cuisse
# et le bras près du buste ; sans ce filtre, la jambe du pantalon prendrait les os des doigts.
tri_bm = skin_bm.copy()
bmesh.ops.triangulate(tri_bm, faces=tri_bm.faces)
tri_bm.normal_update()
triangles_skin = [(tuple(v.index for v in f.verts), f.normal.copy()) for f in tri_bm.faces]
tri_skin = BVHTree.FromBMesh(tri_bm)
tri_bm.free()
body_weights = [{g.group: g.weight for g in v.groups} for v in body.data.vertices]
garment.data.update()
groups = {g.index: garment.vertex_groups.new(name=g.name) for g in body.vertex_groups}
facing_misses = 0
for v in garment.data.vertices:
    best = None
    for radius in (3.0, 8.0, 20.0):
        found = [(d, i, p) for p, _, i, d in tri_skin.find_nearest_range(v.co, radius)
                 if triangles_skin[i][1].dot(v.normal) > 0.3]
        if found:
            best = min(found)
            break
    if best is None:                            # aucune peau tournée du même côté : la plus proche
        location, _, index, distance = tri_skin.find_nearest(v.co)
        best = (distance, index, location)
        facing_misses += 1
    _, index, point = best
    corners = triangles_skin[index][0]
    a_, b_, c_ = (body.data.vertices[k].co for k in corners)
    # Coordonnées barycentriques du point de la peau dans son triangle.
    v0, v1, v2 = b_ - a_, c_ - a_, point - a_
    d00, d01, d11, d20, d21 = v0.dot(v0), v0.dot(v1), v1.dot(v1), v2.dot(v0), v2.dot(v1)
    denom = d00 * d11 - d01 * d01
    wb = (d11 * d20 - d01 * d21) / denom if denom else 0.0
    wc = (d00 * d21 - d01 * d20) / denom if denom else 0.0
    mixed = {}
    for corner, share in zip(corners, (1.0 - wb - wc, wb, wc)):
        for group, weight in body_weights[corner].items():
            mixed[group] = mixed.get(group, 0.0) + max(share, 0.0) * weight
    top = sorted(mixed.items(), key=lambda item: -item[1])[:4]   # 4 os par sommet, comme le moteur
    total_weight = sum(w for _, w in top)
    for group, weight in top:
        if total_weight > 0.0 and weight / total_weight >= 0.001:
            groups[group].add([v.index], weight / total_weight, 'REPLACE')
for group in list(garment.vertex_groups):     # groupes vides : inutile de les exporter
    if not any(g.group == group.index for v in garment.data.vertices for g in v.groups):
        garment.vertex_groups.remove(group)

# --- 4. Zones cachées ---
cover_bm = bmesh.new()
cover_bm.from_mesh(garment.data)
cover = BVHTree.FromBMesh(cover_bm)
cover_bm.free()
names = {g.index: g.name for g in body.vertex_groups}
total = [0] * len(ZONES)
under = [0] * len(ZONES)
for v in skin_bm.verts:
    weights = body.data.vertices[v.index].groups
    if not weights:
        continue
    zone = zone_of_bone(names[max(weights, key=lambda g: g.weight).group])
    if zone < 0:
        continue
    total[zone] += 1
    # Rayon le long de la normale, et quatre un peu penchés : une couture ou un creux du tissu ne compte pas comme
    # de la peau visible.
    side = v.normal.orthogonal().normalized()
    other = v.normal.cross(side)
    rays = [v.normal] + [(v.normal + d * 0.35).normalized() for d in (side, -side, other, -other)]
    if any(cover.ray_cast(v.co + v.normal * 0.01, ray, REACH)[0] is not None for ray in rays):
        under[zone] += 1
skin_bm.free()
if args.zones is not None:
    covers = " ".join(z for z in args.zones.split() if z in ZONES)
else:
    covers = " ".join(ZONES[z] for z in range(len(ZONES)) if total[z] and under[z] >= COVERED * total[z])
garment["fluxCovers"] = covers

# --- 5. Contrôles ---
bones = {b.name for b in armature.data.bones}
unknown = [g.name for g in garment.vertex_groups if g.name not in bones]
unweighted = sum(1 for v in garment.data.vertices if not v.groups)
triangles = sum(len(p.vertices) - 2 for p in garment.data.polygons)
print(f"VÊTEMENT {len(garment.data.vertices)} sommets, {triangles} triangles, "
      f"{len(garment.data.materials)} matériaux (appels de dessin), {pushed} sommets repoussés hors de la peau, "
      f"{facing_misses} sans peau tournée du même côté")
for z in range(len(ZONES)):
    if total[z]:
        print(f"  zone {ZONES[z]:<11} {100.0 * under[z] / total[z]:5.1f} % sous le vêtement")
print(f"ZONES CACHÉES « {covers} »")
if unknown:
    fail("os absents du personnage : " + ", ".join(unknown))
if unweighted:
    fail(f"{unweighted} sommets sans poids d'os")

# --- Export ---
garment.parent = armature
garment.matrix_parent_inverse = body.matrix_parent_inverse.copy()
garment.matrix_world = body.matrix_world.copy()
garment.modifiers.new("Squelette", 'ARMATURE').object = armature
for o in list(bpy.data.objects):
    if o not in (armature, garment):
        bpy.data.objects.remove(o, do_unlink=True)
bpy.ops.object.select_all(action='DESELECT')
garment.select_set(True)
armature.select_set(True)
bpy.ops.export_scene.gltf(filepath=args.sortie, export_format='GLB', export_yup=True, use_selection=True,
                          export_animations=False, export_skins=True, export_extras=True,
                          export_cameras=False, export_lights=False)
print("EXPORTÉ " + args.sortie)
