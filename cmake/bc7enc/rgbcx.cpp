// Implémentation de rgbcx (en-tête seul de bc7enc) : compression BC5 des cartes de normales des modèles. L'en-tête se
// sert de memcpy et fabs sans les inclure.
#include <cmath>
#include <cstring>

#define RGBCX_IMPLEMENTATION
#include <rgbcx.h>
