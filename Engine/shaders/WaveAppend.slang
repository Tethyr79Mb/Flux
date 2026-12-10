// Ajout à un compteur commun, regroupé par sous-groupe (wave de 32 ou 64 fils) : un seul InterlockedAdd par compteur
// distinct dans le sous-groupe, au lieu d'un par fil, qui se suivaient sur la même adresse. Chaque fil reçoit sa place :
// la base rendue par l'atomique plus son rang parmi les fils du même compteur (WavePrefixCountBits). Les fils actifs
// seulement : utilisable dans une branche ou après un return. Le compilateur AMD regroupe déjà seul une adresse commune
// à tout le sous-groupe ; pas une adresse qui varie d'un fil à l'autre (liste, espèce, commande), le cas d'ici.
// Opérations de sous-groupe « ballot » : Vulkan 1.1 en calcul, présentes sur la configuration minimum (GTX 1060).
uint WaveAppend(RWStructuredBuffer<uint> counters, uint counter)
{
    // Un tour par compteur distinct : les fils du compteur du premier fil actif ajoutent ensemble puis sortent.
    for (;;) {
        if (counter == WaveReadLaneFirst(counter)) {
            const uint count = WaveActiveCountBits(true);
            uint base = 0;
            if (WaveIsFirstLane()) {
                InterlockedAdd(counters[counter], count, base);
            }
            return WaveReadLaneFirst(base) + WavePrefixCountBits(true);
        }
    }
    return 0;
}
