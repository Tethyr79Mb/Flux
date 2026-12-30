#include "Graph/GraphSheet.hpp"

#include <utility>

namespace FluxEditor {
    using namespace Flux;

    std::expected<void, std::string> GraphSheet::Open(const GraphKind& kind, std::string_view text) {
        std::unique_ptr<GraphDocument> document = kind.create();
        if (auto read = document->Read(text); !read) {
            return read;
        }
        m_kind = &kind;
        m_document = std::move(document);
        // Mis en forme comme l'éditeur l'écrira : un fichier écrit à la main n'est pas « modifié » pour autant.
        m_saved = m_document->Write();
        m_steps.assign(1, m_saved);
        m_position = 0;
        m_changed = false;
        return {};
    }

    void GraphSheet::Commit() {
        if (!m_changed || !m_document) {
            return;
        }
        m_changed = false;
        std::string text = m_document->Write();
        if (text == m_steps[m_position]) {
            return; // valeur remise à l'identique
        }
        m_steps.resize(m_position + 1);
        m_steps.push_back(std::move(text));
        if (m_steps.size() > MaxSteps) {
            m_steps.erase(m_steps.begin());
        }
        m_position = m_steps.size() - 1;
    }

    bool GraphSheet::Show(std::size_t position) {
        if (!m_document->Read(m_steps[position])) {
            return false; // ne peut pas arriver : le texte vient de Write
        }
        m_position = position;
        return true;
    }

    bool GraphSheet::Undo() {
        if (!m_document) {
            return false;
        }
        Commit(); // une modification pas encore dans l'historique est annulée en premier
        return m_position > 0 && Show(m_position - 1);
    }

    bool GraphSheet::Redo() {
        if (!m_document) {
            return false;
        }
        Commit();
        return m_position + 1 < m_steps.size() && Show(m_position + 1);
    }

    std::string GraphSheet::GetText() {
        Commit();
        return m_steps[m_position];
    }

    void GraphSheet::Rebase() {
        const bool modified = IsModified();
        m_steps.assign(1, m_document->Write());
        m_position = 0;
        m_changed = false;
        if (!modified) {
            m_saved = m_steps.front();
        }
    }

    void GraphSheet::Release() {
        Commit();
        m_document.reset();
        m_kind = nullptr;
    }

    std::expected<void, std::string> GraphSheet::Restore(const GraphKind* kind) {
        if (!kind) {
            return std::unexpected("le jeu ne déclare plus cette sorte de graphe");
        }
        std::unique_ptr<GraphDocument> document = kind->create();
        if (auto read = document->Read(m_steps[m_position]); !read) {
            return read;
        }
        m_kind = kind;
        m_document = std::move(document);
        return {};
    }
}
