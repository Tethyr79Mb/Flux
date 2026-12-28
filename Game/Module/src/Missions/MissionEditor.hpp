#pragma once

namespace Flux {
    class EditorExtensions;
}

namespace Game {
    // Les missions (.fluxmission) dans l'éditeur de graphes : sortes d'étapes, liens permis, défauts.
    void RegisterMissionEditor(Flux::EditorExtensions& extensions);
}
