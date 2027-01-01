#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace Flux {
    // Pourquoi aucune file du GPU ne travaillait : ce que faisait le CPU s'il n'avait pas encore envoyé l'image, sinon ce que
    // l'image envoyée attendait.
    enum class GpuIdleCause : std::uint8_t {
        Update,  // CPU : jeu, interface, éditeur
        Prepare, // CPU : préparation du rendu
        Record,  // CPU : enregistrement des commandes et envoi
        Screen,  // image de la fenêtre pas encore libre (V-Sync), ou présentation
        Copies,  // copies vers la mémoire vidéo, niveaux des textures
        Queues,  // passage d'une file à l'autre
        Unknown,
    };
    inline constexpr std::size_t GpuIdleCauseCount = 7;
    inline constexpr std::array<const char*, GpuIdleCauseCount> GpuIdleCauseLabels{
        "CPU : mise à jour", "CPU : préparation", "CPU : commandes", "Écran (V-Sync)", "Copies", "Changement de file", "Cause inconnue"};

    // Arrêts du GPU de la fin d'une image à la fin de la suivante, en millisecondes ; négatifs si inconnus.
    struct GpuIdleTimes
    {
        double total = -1.0;
        std::array<double, GpuIdleCauseCount> causes{-1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0};
        // Pas un arrêt : la file graphique attend pendant que la file de calcul travaille.
        double graphicsWait = -1.0;
        double period = -1.0;     // d'une fin d'image à l'autre : total / period, part du temps à l'arrêt
        double clockError = -1.0; // écart possible entre les horloges du CPU et du GPU

        bool IsKnown() const { return total >= 0.0; }
        // La cause la plus longue.
        std::size_t GetMainCause() const {
            std::size_t main = 0;
            for (std::size_t i = 1; i < GpuIdleCauseCount; ++i) {
                main = causes[i] > causes[main] ? i : main;
            }
            return main;
        }
    };
}
