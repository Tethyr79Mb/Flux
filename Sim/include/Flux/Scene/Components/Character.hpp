// Composants : les personnages et leurs animations.
#pragma once

#include "Flux/Math/Quaternion.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Scene/Components/Core.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace Flux {
    // Étape d'un personnage qui s'assoit (SeatComponent) : les animations « s'asseoir » et « se lever » se jouent
    // en entier avant qu'il soit assis ou debout.
    enum class SeatState : std::uint8_t {
        Standing,
        SittingDown,
        Seated,
        StandingUp,
    };

    // Personnage qui marche (Jolt CharacterVirtual) : une capsule debout dont le bas est l'origine de l'entité,
    // comme les pieds d'un modèle glTF. Doit être une racine ou un enfant direct d'un vaisseau (ShipComponent).
    // Le joueur le dirige au clavier pendant le jeu
    // (ZQSD, Maj pour courir, Espace pour sauter, F pour s'asseoir) et la caméra le suit.
    struct CharacterComponent
    {
        float radius = 0.3f;
        float height = 1.8f;     // taille totale
        float walkSpeed = 2.0f;  // m/s
        float runSpeed = 5.0f;
        float jumpSpeed = 4.5f;  // m/s vers le haut au départ du saut (environ 1 m de haut)
        // m/s², pour démarrer et s'arrêter : sans elle, un appui bref le déplace à pleine vitesse pendant que
        // l'animation n'a pas eu le temps de passer à la marche (il glisse).
        float acceleration = 10.0f;
        bool player = true;      // dirigé par le joueur ; sinon, immobile (soumis à la gravité seulement)
        float groundSpeed = 0.0f; // vitesse horizontale mesurée pendant le jeu, m/s ; 0 en l'air (non enregistrée)
        float airTime = 0.0f;     // secondes passées en l'air (saut, chute) pendant le jeu ; 0 au sol (non enregistrée)
        // Vitesse à laquelle ce qui le porte le monte (ascenseur), m/s ; 0 en l'air et sur un sol immobile, même en
        // courant dans une pente (non enregistrée, répliquée : les clients n'ont pas la physique).
        float carrySpeed = 0.0f;
        // Posés par le jeu à chaque pas (non enregistrés) : ils multiplient les vitesses réglées, sans les changer.
        float runFactor = 1.0f;
        float jumpFactor = 1.0f;
        float accelerationFactor = 1.0f;
        bool canRun = true; // faux : il marche même si on lui demande de courir
        // Siège occupé pendant le jeu (non enregistrés) : tant qu'il en a un, le personnage y est posé, sans physique.
        Entity seat = NullEntity;
        SeatState seatState = SeatState::Standing;
        float seatTime = 0.0f; // secondes depuis le début de l'étape en cours
    };

    // Un fondu en cours dans une couche d'un animateur : un état de son graphe, son cycle et sa part dans la pose.
    struct AnimatorFade
    {
        std::int16_t state = -1; // dans la couche du graphe ; -1 : l'animation de l'animateur (sans graphe)
        float phase = 0.0f;      // avancée de son cycle, de 0 à 1 (au-delà pour une animation bouclée)
        float rate = 0.0f;       // cycles par seconde au dernier pas : gardée pendant qu'elle s'efface
        float blend = 0.0f;      // valeur du paramètre de mélange au dernier pas, gardée de même
        float fade = 1.0f;       // fondu d'entrée, de 0 à 1 : part prise sur les fondus d'avant
        float fadeRate = 0.0f;   // avancée du fondu par seconde (1 / durée de la transition)
    };

    // Lecture d'une couche du graphe (corps entier, haut du corps…) : ses fondus en cours, du plus ancien au plus
    // récent, et sa part sur les couches d'avant.
    struct AnimatorLayer
    {
        static constexpr std::size_t MaxFades = 4; // au-delà, le plus ancien est lâché

        std::array<AnimatorFade, MaxFades> fades{};
        std::uint8_t fadeCount = 0;
        float weight = 1.0f;         // part atteinte, de 0 à 1, en route vers celle du graphe
        std::int16_t maskNode = -1;  // os de son masque dans ModelSkeleton::nodes ; -1 : tout le corps
        bool modelSpace = false;     // Graph::Layer::modelSpace
    };

    // Animation d'un modèle et sa part dans sa couche, calculée par la simulation (Animator::Update) et appliquée au
    // rendu.
    struct AnimationClipWeight
    {
        std::int16_t animation = -1; // indice dans ModelSkeleton::animations
        std::uint8_t layer = 0;      // couche de l'animateur
        bool loop = true;
        float time = 0.0f; // secondes
        float weight = 0.0f;
    };

    // Joue les animations du modèle de l'entité (ModelComponent) pendant le jeu ; dans l'éditeur, le modèle montre
    // la première image de son animation. Avec un graphe (.fluxanim), l'animation suit les états et les transitions
    // du graphe, selon ses paramètres : ceux d'un personnage (vitesse, allure, temps en l'air, siège :
    // AnimationParameters) sont posés par le moteur, les autres par le jeu. Sans graphe, l'animation choisie tourne.
    // Graphe du personnage du jeu, donné aux animateurs des anciennes scènes (sept animations nommées, avant les graphes).
    inline constexpr std::string_view DefaultCharacterGraph = "Animations/Personnage.fluxanim";

    struct AnimatorComponent
    {
        static constexpr std::size_t MaxLayers = 4;  // AnimationGraph::MaxLayers
        static constexpr std::size_t MaxClips = 32;  // deux animations mélangées par fondu

        std::string graph{};     // fichier .fluxanim ; vide : seulement animation
        std::string animation{}; // sans graphe : nom dans le fichier du modèle (vide : la première)
        float speed = 1.0f;      // vitesse de lecture (2 : deux fois plus vite)
        bool loop = true;        // sans graphe : sinon, s'arrête sur sa dernière image

        // Pendant le jeu (non enregistré), sans graphe : de 0 (début) à 1 (fin), l'animation montre ce moment au lieu
        // d'avancer seule (pièce menée par le jeu : train, volets). Négatif : elle avance.
        float position = -1.0f;

        // Lecture en cours (non enregistrée), couche par couche.
        std::array<AnimatorLayer, MaxLayers> layers{};
        std::uint8_t layerCount = 0;
        std::array<float, 16> parameters{}; // valeurs des paramètres du graphe (AnimationGraph::MaxParameters)
        bool started = false;               // paramètres et premiers états posés
        // Sortie pour le rendu : animations pondérées, de somme 1 dans chaque couche, vide avant le premier pas.
        std::array<AnimationClipWeight, MaxClips> clips{};
        std::uint8_t clipCount = 0;
    };

    // Accroche l'entité à un os du modèle animé de son parent (arme dans la main, casque sur la tête) : à chaque pas
    // du jeu, et dans l'éditeur sur la première image de l'animation, sa position et sa rotation suivent l'os, décalées
    // de position et rotation dans le repère de l'os. Son échelle reste la sienne.
    struct BoneAttachmentComponent
    {
        std::string bone{}; // nom du nœud dans le fichier du modèle du parent
        Math::Vector3f position;
        Math::Quaternionf rotation;
    };
}
