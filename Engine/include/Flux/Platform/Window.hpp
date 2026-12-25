#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Vector2.hpp"
#include "Flux/Platform/Input.hpp"

#include <memory>
#include <string_view>

namespace Flux {
    struct GamepadSettings;

    // Aucun header système ici : le HWND vit dans Impl (Win32Window.cpp).
    class FLUX_API Window {
        public:
        Window();
        ~Window();

        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;
        Window(Window&&) noexcept;
        Window& operator=(Window&&) noexcept;

        // maximized : la fenêtre occupe tout l'écran (bureau) dès l'ouverture, barre des tâches exceptée.
        // fullscreen : plein écran dès l'ouverture (voir SetFullscreen) ; size et maximized servent en le quittant.
        bool Create(std::string_view title, Math::Vector2i size, bool maximized = false, bool fullscreen = false);
        void Destroy();

        // Traite les messages en attente et met à jour GetInput().
        void HandleEvents();
        // Bloque jusqu'au prochain événement puis le traite (fenêtre réduite, par exemple).
        void WaitEvents();
        bool IsOpen() const;
        // Clic sur la croix (ou Alt+F4) : la fenêtre ne se ferme pas d'elle-même, le programme décide.
        // Retourne true une seule fois par demande.
        bool ConsumeCloseRequest();

        void SetTitle(std::string_view title);
        // Barre de titre et cadre de Windows en sombre (Windows 10 20H1 et plus ; sans effet ailleurs) : une barre
        // blanche au-dessus d'une interface sombre attire l'œil.
        void SetDarkTitleBar(bool dark);
        void SetSize(Math::Vector2i size);
        Math::Vector2i GetSize() const;
        // Taille de la zone de dessin quand la fenêtre n'est pas agrandie (la dernière connue si elle l'est), et
        // l'état agrandi : de quoi la rouvrir pareil (réglages du jeu).
        Math::Vector2i GetRestoredSize() const;
        // En plein écran : l'état d'avant, celui que retrouvera la fenêtre en le quittant.
        bool IsMaximized() const;

        // Plein écran sans bordure : fenêtre sans cadre qui couvre tout l'écran où elle se trouve, barre des tâches
        // comprise. Pas de mode exclusif : Alt+Tab immédiat, sans écran noir. En sortir rend la place d'avant.
        void SetFullscreen(bool fullscreen);
        bool IsFullscreen() const;

        const Input& GetInput() const;
        // Réglages de la manette lue avec le clavier (zones mortes, courbe, sensibilité).
        void SetGamepadSettings(const GamepadSettings& settings);
        bool HasFocus() const;

        // Curseur caché et immobilisé (vol libre de la caméra) ; libéré automatiquement si la fenêtre perd le focus.
        void SetCursorLocked(bool locked);
        bool IsCursorLocked() const;
        // Forme du curseur au-dessus de la fenêtre (gardée jusqu'au prochain appel).
        void SetMouseCursor(MouseCursor cursor);

        // HWND sous Windows, pour vkCreateWin32SurfaceKHR.
        void* GetNativeHandle() const;

        private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
