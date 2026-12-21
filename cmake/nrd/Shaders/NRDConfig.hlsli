// Options de NRD, lues par ses sources C++ et par ses shaders (son CMakeLists, que nous n'utilisons pas, écrit ce
// fichier). Normales en 10 bits par axe et rugosité linéaire, comme il le conseille ; coupé, ce que les reflets
// n'utilisent pas. Lectures par groupes de 2 x 2 (QUAD) coupées : le moteur active les dérivées de calcul en ligne.
#define NRD_NORMAL_ENCODING 2
#define NRD_ROUGHNESS_ENCODING 1
#define NRD_SUPPORTS_VIEWPORT_OFFSET 0
#define NRD_SUPPORTS_CHECKERBOARD 0
#define NRD_SUPPORTS_HISTORY_CONFIDENCE 0
#define NRD_SUPPORTS_DISOCCLUSION_THRESHOLD_MIX 0
#define NRD_SUPPORTS_ANTIFIREFLY 1
#define NRD_SUPPORTS_QUAD_INTRINSICS 0
#define REBLUR_PERFORMANCE_MODE 0
