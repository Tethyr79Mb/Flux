#include "Flux/Planetology/TileErosion.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

namespace Flux::Planetology {
    namespace {
        constexpr double Gravity = 4.0;
        constexpr double MinCapacity = 0.01;

        std::uint64_t Mix(std::uint64_t value) {
            value += 0x9E3779B97F4A7C15ull;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }

        std::uint64_t Hash(std::uint64_t seed, std::int64_t a, std::int64_t b) {
            return Mix(Mix(seed ^ static_cast<std::uint64_t>(a) * 0x632BE59BD9B4E019ull)
                       ^ static_cast<std::uint64_t>(b) * 0x85157AF5ull);
        }

        // Tirages des gouttes : suite fixée par la graine de la fenêtre.
        class Random {
            public:
            explicit Random(std::uint64_t seed) : m_state(seed) {}
            double Next() {
                m_state = Mix(m_state);
                return static_cast<double>(m_state >> 11) * (1.0 / 9007199254740992.0);
            }

            private:
            std::uint64_t m_state;
        };

        double Smooth(double t) {
            t = std::clamp(t, 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        }

        // Bruit de gradient (Perlin) : gradients pris dans une table (pas de sin ni cos : même valeur partout).
        double GradientNoise(std::uint64_t seed, double x, double y) {
            static constexpr double Gradients[8][2] = {{1.0, 0.0}, {-1.0, 0.0}, {0.0, 1.0}, {0.0, -1.0},
                                                      {0.70710678118654752, 0.70710678118654752},
                                                      {-0.70710678118654752, 0.70710678118654752},
                                                      {0.70710678118654752, -0.70710678118654752},
                                                      {-0.70710678118654752, -0.70710678118654752}};
            const double fx = std::floor(x), fy = std::floor(y);
            const auto ix = static_cast<std::int64_t>(fx), iy = static_cast<std::int64_t>(fy);
            const double tx = x - fx, ty = y - fy;
            const auto corner = [&](std::int64_t cx, std::int64_t cy) {
                const double* g = Gradients[Hash(seed, cx, cy) & 7u];
                return g[0] * (tx - static_cast<double>(cx - ix)) + g[1] * (ty - static_cast<double>(cy - iy));
            };
            const auto fade = [](double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); };
            const double u = fade(tx), v = fade(ty);
            const double a = corner(ix, iy) + u * (corner(ix + 1, iy) - corner(ix, iy));
            const double b = corner(ix, iy + 1) + u * (corner(ix + 1, iy + 1) - corner(ix, iy + 1));
            return a + v * (b - a);
        }

        struct Brush
        {
            std::vector<std::int32_t> offsets; // en points de la grille (dy x taille + dx)
            std::vector<double> weights;       // somme 1
            std::int32_t reach = 0;
        };

        Brush MakeBrush(double radius, std::uint32_t size) {
            Brush brush;
            radius = std::max(radius, 0.5);
            brush.reach = static_cast<std::int32_t>(std::ceil(radius));
            double total = 0.0;
            for (std::int32_t dy = -brush.reach; dy <= brush.reach; ++dy) {
                for (std::int32_t dx = -brush.reach; dx <= brush.reach; ++dx) {
                    const double distance = std::sqrt(static_cast<double>(dx * dx + dy * dy));
                    if (distance < radius) {
                        brush.offsets.push_back(dy * static_cast<std::int32_t>(size) + dx);
                        brush.weights.push_back(radius - distance);
                        total += radius - distance;
                    }
                }
            }
            for (double& weight : brush.weights) {
                weight /= total;
            }
            return brush;
        }

        // Érosion par gouttes (à la manière de Hans Theobald Beyer, 2015) sur une grille carrée de hauteurs exprimées en
        // mailles : chaque goutte descend la pente, arrache du sol tant qu'elle peut en porter plus (pente, vitesse,
        // eau) et le dépose quand elle ralentit ou remonte. Ordre des gouttes fixé par la graine.
        void Erode(std::vector<double>& heights, std::uint32_t size, std::uint64_t dropCount, std::uint64_t seed,
                   const TileErosionSettings& settings) {
            const Brush brush = MakeBrush(settings.radius, size);
            const auto low = static_cast<double>(brush.reach);
            const double high = static_cast<double>(size) - 2.0 - low;
            if (high <= low + 1.0) {
                return;
            }
            const double inertia = std::clamp(settings.inertia, 0.0, 1.0);
            const double keep = 1.0 - std::clamp(settings.evaporation, 0.0, 1.0);
            const std::size_t stride = size;
            Random random(seed);
            for (std::uint64_t index = 0; index < dropCount; ++index) {
                double x = low + random.Next() * (high - low);
                double y = low + random.Next() * (high - low);
                double dirX = 0.0, dirY = 0.0, speed = 1.0, water = 1.0, sediment = 0.0;
                for (std::uint32_t step = 0; step < settings.life; ++step) {
                    const auto ix = static_cast<std::size_t>(x), iy = static_cast<std::size_t>(y);
                    const double fx = x - static_cast<double>(ix), fy = y - static_cast<double>(iy);
                    const std::size_t cell = iy * stride + ix;
                    const double h00 = heights[cell], h10 = heights[cell + 1];
                    const double h01 = heights[cell + stride], h11 = heights[cell + stride + 1];
                    const double gradX = (h10 - h00) * (1.0 - fy) + (h11 - h01) * fy;
                    const double gradY = (h01 - h00) * (1.0 - fx) + (h11 - h10) * fx;
                    const double height = h00 * (1.0 - fx) * (1.0 - fy) + h10 * fx * (1.0 - fy) + h01 * (1.0 - fx) * fy
                                        + h11 * fx * fy;
                    dirX = dirX * inertia - gradX * (1.0 - inertia);
                    dirY = dirY * inertia - gradY * (1.0 - inertia);
                    const double length = std::sqrt(dirX * dirX + dirY * dirY);
                    if (length < 1.0e-12) {
                        break; // à plat : la goutte s'arrête
                    }
                    dirX /= length;
                    dirY /= length;
                    x += dirX;
                    y += dirY;
                    if (x < low || x >= high || y < low || y >= high) {
                        break; // sortie de la grille : ses sédiments partent avec elle
                    }
                    const auto nx = static_cast<std::size_t>(x), ny = static_cast<std::size_t>(y);
                    const double gx = x - static_cast<double>(nx), gy = y - static_cast<double>(ny);
                    const std::size_t next = ny * stride + nx;
                    const double newHeight = heights[next] * (1.0 - gx) * (1.0 - gy) + heights[next + 1] * gx * (1.0 - gy)
                                           + heights[next + stride] * (1.0 - gx) * gy
                                           + heights[next + stride + 1] * gx * gy;
                    const double drop = newHeight - height;
                    const double capacity = std::max(-drop * speed * water * settings.capacity, MinCapacity);
                    if (drop > 0.0 || sediment > capacity) {
                        // Remonte (comble le creux qu'elle quitte) ou trop chargée : dépôt au point qu'elle quitte.
                        const double deposit = drop > 0.0 ? std::min(drop, sediment)
                                                          : (sediment - capacity) * settings.deposition;
                        sediment -= deposit;
                        heights[cell] += deposit * (1.0 - fx) * (1.0 - fy);
                        heights[cell + 1] += deposit * fx * (1.0 - fy);
                        heights[cell + stride] += deposit * (1.0 - fx) * fy;
                        heights[cell + stride + 1] += deposit * fx * fy;
                    } else {
                        // Jamais plus que la marche descendue, et aucun point plus bas que là où va la goutte : sans
                        // cela, les parois raides d'un creux creusent aussi son fond (pinceau large), le creux
                        // s'approfondit sans fin.
                        const double taken = std::min((capacity - sediment) * settings.erosion, -drop);
                        for (std::size_t k = 0; k < brush.offsets.size(); ++k) {
                            double& point =
                                heights[static_cast<std::size_t>(static_cast<std::int64_t>(cell) + brush.offsets[k])];
                            const double removed = std::min(taken * brush.weights[k], std::max(point - newHeight, 0.0));
                            point -= removed;
                            sediment += removed;
                        }
                    }
                    speed = std::sqrt(std::max(speed * speed - drop * Gravity, 0.0));
                    water *= keep;
                }
            }
        }

        std::uint64_t DropCount(double perCell, std::uint32_t size) {
            const double cells = static_cast<double>(size - 1) * static_cast<double>(size - 1);
            return static_cast<std::uint64_t>(std::max(perCell, 0.0) * cells + 0.5);
        }

        // Bruit de gradient qui se répète tous les `period` points du réseau (motifs raccordés sur eux-mêmes).
        double PeriodicNoise(std::uint64_t seed, double x, double y, std::int64_t period) {
            static constexpr double Gradients[4][2] = {{0.70710678118654752, 0.70710678118654752},
                                                      {-0.70710678118654752, 0.70710678118654752},
                                                      {0.70710678118654752, -0.70710678118654752},
                                                      {-0.70710678118654752, -0.70710678118654752}};
            const double fx = std::floor(x), fy = std::floor(y);
            const auto ix = static_cast<std::int64_t>(fx), iy = static_cast<std::int64_t>(fy);
            const double tx = x - fx, ty = y - fy;
            const auto wrap = [&](std::int64_t value) { return ((value % period) + period) % period; };
            const auto corner = [&](std::int64_t cx, std::int64_t cy) {
                const double* g = Gradients[Hash(seed, wrap(cx), wrap(cy)) & 3u];
                return g[0] * (tx - static_cast<double>(cx - ix)) + g[1] * (ty - static_cast<double>(cy - iy));
            };
            const auto fade = [](double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); };
            const double u = fade(tx), v = fade(ty);
            const double a = corner(ix, iy) + u * (corner(ix + 1, iy) - corner(ix, iy));
            const double b = corner(ix, iy + 1) + u * (corner(ix + 1, iy + 1) - corner(ix, iy + 1));
            return a + v * (b - a);
        }

        // Comme Erode, sur un tore de n x n mailles : hauteur = d[i mod n, j mod n] + slope x j (j sans modulo), d'où
        // un plan incliné qui descend vers -y ; une goutte qui sort d'un côté rentre de l'autre. Seul d change : le
        // motif se raccorde sur lui-même.
        void ErodeWrapped(std::vector<double>& d, std::uint32_t n, double slope, std::uint64_t dropCount,
                          std::uint64_t seed, const TileErosionSettings& settings) {
            struct Tap
            {
                std::int64_t dx, dy;
                double weight;
            };
            std::vector<Tap> brush;
            const double radius = std::max(settings.radius, 0.5);
            const auto reach = static_cast<std::int64_t>(std::ceil(radius));
            double total = 0.0;
            for (std::int64_t dy = -reach; dy <= reach; ++dy) {
                for (std::int64_t dx = -reach; dx <= reach; ++dx) {
                    const double distance = std::sqrt(static_cast<double>(dx * dx + dy * dy));
                    if (distance < radius) {
                        brush.push_back({dx, dy, radius - distance});
                        total += radius - distance;
                    }
                }
            }
            for (Tap& tap : brush) {
                tap.weight /= total;
            }
            const auto size = static_cast<std::int64_t>(n);
            const auto at = [&](std::int64_t i, std::int64_t j) -> double& {
                return d[static_cast<std::size_t>(((j % size) + size) % size * size + ((i % size) + size) % size)];
            };
            const auto height = [&](double x, double y) {
                const double fx = std::floor(x), fy = std::floor(y);
                const auto i = static_cast<std::int64_t>(fx), j = static_cast<std::int64_t>(fy);
                const double tx = x - fx, ty = y - fy;
                return at(i, j) * (1.0 - tx) * (1.0 - ty) + at(i + 1, j) * tx * (1.0 - ty) + at(i, j + 1) * (1.0 - tx) * ty
                     + at(i + 1, j + 1) * tx * ty + slope * y;
            };
            const double inertia = std::clamp(settings.inertia, 0.0, 1.0);
            const double keep = 1.0 - std::clamp(settings.evaporation, 0.0, 1.0);
            Random random(seed);
            for (std::uint64_t index = 0; index < dropCount; ++index) {
                double x = random.Next() * static_cast<double>(n);
                double y = random.Next() * static_cast<double>(n);
                double dirX = 0.0, dirY = 0.0, speed = 1.0, water = 1.0, sediment = 0.0;
                for (std::uint32_t step = 0; step < settings.life; ++step) {
                    const double fx = std::floor(x), fy = std::floor(y);
                    const auto i = static_cast<std::int64_t>(fx), j = static_cast<std::int64_t>(fy);
                    const double tx = x - fx, ty = y - fy;
                    const double h00 = at(i, j) + slope * fy, h10 = at(i + 1, j) + slope * fy;
                    const double h01 = at(i, j + 1) + slope * (fy + 1.0), h11 = at(i + 1, j + 1) + slope * (fy + 1.0);
                    const double gradX = (h10 - h00) * (1.0 - ty) + (h11 - h01) * ty;
                    const double gradY = (h01 - h00) * (1.0 - tx) + (h11 - h10) * tx;
                    const double current = height(x, y);
                    dirX = dirX * inertia - gradX * (1.0 - inertia);
                    dirY = dirY * inertia - gradY * (1.0 - inertia);
                    const double length = std::sqrt(dirX * dirX + dirY * dirY);
                    if (length < 1.0e-12) {
                        break;
                    }
                    dirX /= length;
                    dirY /= length;
                    x += dirX;
                    y += dirY;
                    const double next = height(x, y);
                    const double drop = next - current;
                    const double capacity = std::max(-drop * speed * water * settings.capacity, MinCapacity);
                    if (drop > 0.0 || sediment > capacity) {
                        const double deposit = drop > 0.0 ? std::min(drop, sediment)
                                                          : (sediment - capacity) * settings.deposition;
                        sediment -= deposit;
                        at(i, j) += deposit * (1.0 - tx) * (1.0 - ty);
                        at(i + 1, j) += deposit * tx * (1.0 - ty);
                        at(i, j + 1) += deposit * (1.0 - tx) * ty;
                        at(i + 1, j + 1) += deposit * tx * ty;
                    } else {
                        const double taken = std::min((capacity - sediment) * settings.erosion, -drop);
                        for (const Tap& tap : brush) {
                            double& point = at(i + tap.dx, j + tap.dy);
                            const double above = point + slope * (fy + static_cast<double>(tap.dy)) - next;
                            const double removed = std::min(taken * tap.weight, std::max(above, 0.0));
                            point -= removed;
                            sediment += removed;
                        }
                    }
                    speed = std::sqrt(std::max(speed * speed - drop * Gravity, 0.0));
                    water *= keep;
                }
            }
        }

        template <typename Work>
        void ForEach(std::uint32_t count, unsigned threads, const Work& work) {
            if (threads == 0) {
                threads = std::max(1u, std::thread::hardware_concurrency());
            }
            threads = std::min(threads, count);
            if (threads <= 1) {
                for (std::uint32_t i = 0; i < count; ++i) {
                    work(i);
                }
                return;
            }
            std::atomic<std::uint32_t> next = 0;
            std::vector<std::jthread> workers;
            workers.reserve(threads);
            for (unsigned t = 0; t < threads; ++t) {
                workers.emplace_back([&] {
                    for (std::uint32_t i = next++; i < count; i = next++) {
                        work(i);
                    }
                });
            }
        }
    }

    TileErosion::TileErosion(const TileErosionSettings& settings) : m_settings(settings) {
        m_settings.tiles = std::clamp(m_settings.tiles, 1u, 64u);
        m_settings.tileCells = std::clamp(m_settings.tileCells, 8u, 1024u);
        m_settings.cellSize = std::max(m_settings.cellSize, 0.01);
        m_settings.coarseCell = std::max(m_settings.coarseCell, m_settings.cellSize);
        m_settings.overlap = std::clamp(m_settings.overlap, 0.0, 1.0);
        m_settings.octaves = std::clamp(m_settings.octaves, 1u, 16u);
        m_settings.life = std::min(m_settings.life, 1024u);
        m_size = m_settings.tiles * m_settings.tileCells + 1;
        m_margin = static_cast<std::uint32_t>(m_settings.overlap * 0.5 * m_settings.tileCells + 0.5);

        // Grille grossière : déborde d'une tuile (plus une maille) autour de la surface, pour les fenêtres du bord.
        const double tile = m_settings.tileCells * m_settings.cellSize;
        m_coarseStep = m_settings.coarseCell;
        m_coarseOrigin = -tile - m_coarseStep;
        const double extent = (m_size - 1) * m_settings.cellSize + 2.0 * (tile + m_coarseStep);
        m_coarseSize = static_cast<std::uint32_t>(std::ceil(extent / m_coarseStep)) + 1;
        std::vector<double> heights(static_cast<std::size_t>(m_coarseSize) * m_coarseSize);
        for (std::uint32_t j = 0; j < m_coarseSize; ++j) {
            for (std::uint32_t i = 0; i < m_coarseSize; ++i) {
                heights[j * m_coarseSize + i] =
                    GetRaw(m_coarseOrigin + i * m_coarseStep, m_coarseOrigin + j * m_coarseStep) / m_coarseStep;
            }
        }
        std::vector<double> eroded = heights;
        Erode(eroded, m_coarseSize, DropCount(m_settings.coarseDrops, m_coarseSize), Hash(m_settings.seed, -1, -1),
              m_settings);
        m_coarseDelta.resize(heights.size());
        for (std::size_t k = 0; k < heights.size(); ++k) {
            m_coarseDelta[k] = (eroded[k] - heights[k]) * m_coarseStep;
        }
        // Adoucie (deux flous 1-2-1) : les gouttes laissent du détail à l'échelle de la maille, qui, interpolé, ferait
        // des carreaux ; la carte grossière ne doit donner que les grandes vallées, le détail vient des tuiles.
        std::vector<double> blurred(m_coarseDelta.size());
        const std::size_t n = m_coarseSize;
        for (int pass = 0; pass < 2; ++pass) {
            for (int axis = 0; axis < 2; ++axis) {
                const std::size_t step = axis == 0 ? 1 : n;
                for (std::size_t j = 0; j < n; ++j) {
                    for (std::size_t i = 0; i < n; ++i) {
                        const std::size_t k = j * n + i;
                        const std::size_t along = axis == 0 ? i : j;
                        const double before = along > 0 ? m_coarseDelta[k - step] : m_coarseDelta[k];
                        const double after = along + 1 < n ? m_coarseDelta[k + step] : m_coarseDelta[k];
                        blurred[k] = 0.25 * before + 0.5 * m_coarseDelta[k] + 0.25 * after;
                    }
                }
                m_coarseDelta.swap(blurred);
            }
        }
        BuildMotifs();
    }

    double TileErosion::GetRaw(double x, double y) const {
        // Octaves tournées l'une par rapport à l'autre (angle fixe), pour que la grille du bruit ne se voie pas.
        constexpr double Cos = 0.8, Sin = 0.6;
        const std::uint64_t seed = Mix(m_settings.seed);
        double frequency = 1.0 / std::max(m_settings.scale, 1.0);
        double amplitude = 1.0, total = 0.0, sum = 0.0, weight = 1.0;
        for (std::uint32_t octave = 0; octave < m_settings.octaves; ++octave) {
            const double n = GradientNoise(seed + octave, x * frequency, y * frequency);
            // Crêtes : 1 - |n| fait une arête vive là où n change de signe ; pondérées par l'octave précédente
            // (multifractale), elles restent vives sur les sommets et s'adoucissent dans les creux.
            const double ridge = 1.0 - 2.0 * std::abs(n);
            const double value = n + m_settings.ridges * (ridge * weight - n);
            weight = std::clamp(0.5 + 0.5 * ridge, 0.0, 1.0);
            total += value * amplitude;
            sum += amplitude;
            amplitude *= 0.45;
            frequency *= 2.0;
            const double rx = x * Cos - y * Sin;
            y = x * Sin + y * Cos;
            x = rx;
        }
        return m_settings.height * total / sum;
    }

    // Interpolation bicubique (Catmull-Rom) : en bilinéaire, la pente cassait à chaque maille et la grille de 32 m se
    // voyait sur les plateaux (ombrage, et masque du filtre qui suit la pente).
    double TileErosion::GetCoarse(double x, double y) const {
        const double u = std::clamp((x - m_coarseOrigin) / m_coarseStep, 0.0, m_coarseSize - 1.000001);
        const double v = std::clamp((y - m_coarseOrigin) / m_coarseStep, 0.0, m_coarseSize - 1.000001);
        const auto i = static_cast<std::int64_t>(u), j = static_cast<std::int64_t>(v);
        const double fx = u - static_cast<double>(i), fy = v - static_cast<double>(j);
        auto weights = [](double t, double* w) {
            const double t2 = t * t, t3 = t2 * t;
            w[0] = 0.5 * (-t3 + 2.0 * t2 - t);
            w[1] = 0.5 * (3.0 * t3 - 5.0 * t2 + 2.0);
            w[2] = 0.5 * (-3.0 * t3 + 4.0 * t2 + t);
            w[3] = 0.5 * (t3 - t2);
        };
        double wx[4], wy[4];
        weights(fx, wx);
        weights(fy, wy);
        const auto last = static_cast<std::int64_t>(m_coarseSize) - 1;
        double delta = 0.0;
        for (int b = 0; b < 4; ++b) {
            const auto row = static_cast<std::size_t>(std::clamp(j + b - 1, std::int64_t{0}, last)) * m_coarseSize;
            double line = 0.0;
            for (int a = 0; a < 4; ++a) {
                line += wx[a] * m_coarseDelta[row + static_cast<std::size_t>(std::clamp(i + a - 1, std::int64_t{0}, last))];
            }
            delta += wy[b] * line;
        }
        return GetRaw(x, y) + delta;
    }

    TileErosion::Window TileErosion::ErodeWindow(std::uint32_t tileX, std::uint32_t tileY) const {
        Window window;
        const auto margin = static_cast<std::int32_t>(m_margin);
        const auto cells = static_cast<std::int32_t>(m_settings.tileCells);
        window.originX = static_cast<std::int32_t>(tileX) * cells - margin;
        window.originY = static_cast<std::int32_t>(tileY) * cells - margin;
        window.size = m_settings.tileCells + 2 * m_margin + 1;
        const double cell = m_settings.cellSize;
        window.base.resize(static_cast<std::size_t>(window.size) * window.size);
        for (std::uint32_t j = 0; j < window.size; ++j) {
            for (std::uint32_t i = 0; i < window.size; ++i) {
                window.base[j * window.size + i] =
                    GetCoarse((window.originX + static_cast<std::int32_t>(i)) * cell,
                              (window.originY + static_cast<std::int32_t>(j)) * cell);
            }
        }
        window.heights.resize(window.base.size());
        for (std::size_t k = 0; k < window.base.size(); ++k) {
            window.heights[k] = window.base[k] / cell;
        }
        Erode(window.heights, window.size, DropCount(m_settings.drops, window.size),
              Hash(m_settings.seed, tileX, tileY), m_settings);
        for (double& height : window.heights) {
            height *= cell;
        }
        return window;
    }

    TileErosion::Window TileErosion::ErodeWhole() const {
        Window window;
        window.originX = -static_cast<std::int32_t>(m_margin);
        window.originY = window.originX;
        window.size = m_size + 2 * m_margin;
        const double cell = m_settings.cellSize;
        window.heights.resize(static_cast<std::size_t>(window.size) * window.size);
        for (std::uint32_t j = 0; j < window.size; ++j) {
            for (std::uint32_t i = 0; i < window.size; ++i) {
                window.heights[j * window.size + i] =
                    GetCoarse((window.originX + static_cast<std::int32_t>(i)) * cell,
                              (window.originY + static_cast<std::int32_t>(j)) * cell) / cell;
            }
        }
        Erode(window.heights, window.size, DropCount(m_settings.drops, window.size), Hash(m_settings.seed, -2, -2),
              m_settings);
        for (double& height : window.heights) {
            height *= cell;
        }
        return window;
    }

    // Poids de la fenêtre de la tuile `tile` en un point (sur un axe) : 1 dans la tuile, rampe adoucie de 0 à 1 sur la
    // bande de 2 x marge centrée sur son bord ; avec la rampe de la voisine, la somme fait 1 partout.
    double TileErosion::Weight(std::int32_t point, std::uint32_t tile) const {
        const double u = point - static_cast<double>(tile) * m_settings.tileCells;
        const double cells = m_settings.tileCells;
        if (m_margin == 0) {
            return u >= 0.0 && u <= cells ? 1.0 : 0.0;
        }
        const double band = 2.0 * m_margin;
        return Smooth((u + m_margin) / band) * Smooth((cells + m_margin - u) / band);
    }

    // TileSeam::Coarse : part de l'érosion gardée (sur un axe), 0 sur les bords de la tuile, 1 à une marge du bord.
    double TileErosion::Fade(std::int32_t point, std::uint32_t tile) const {
        const double u = point - static_cast<double>(tile) * m_settings.tileCells;
        if (u < 0.0 || u > m_settings.tileCells) {
            return -1.0; // hors de la tuile
        }
        if (m_margin == 0) {
            return 1.0;
        }
        return Smooth(std::min(u, m_settings.tileCells - u) / m_margin);
    }

    float TileErosion::Blend(std::int32_t i, std::int32_t j, const Window* const* windows, std::uint32_t firstX,
                             std::uint32_t firstY, std::uint32_t stride) const {
        const auto cells = static_cast<std::int32_t>(m_settings.tileCells);
        const auto tiles = static_cast<std::int32_t>(m_settings.tiles);
        const std::int32_t centerX = std::min(i / cells, tiles - 1), centerY = std::min(j / cells, tiles - 1);
        double sum = 0.0, total = 0.0;
        // Toujours dans le même ordre (de bas en haut, de gauche à droite) : une tuile seule et la surface entière
        // donnent le même arrondi.
        for (std::int32_t ty = std::max(centerY - 1, 0); ty <= std::min(centerY + 1, tiles - 1); ++ty) {
            for (std::int32_t tx = std::max(centerX - 1, 0); tx <= std::min(centerX + 1, tiles - 1); ++tx) {
                const auto ux = static_cast<std::uint32_t>(tx), uy = static_cast<std::uint32_t>(ty);
                double weight = 0.0;
                double value = 0.0;
                if (m_settings.seam == TileSeam::Overlap) {
                    weight = Weight(i, ux) * Weight(j, uy);
                    if (weight <= 0.0) {
                        continue;
                    }
                    const Window& window = *windows[(uy - firstY) * stride + (ux - firstX)];
                    value = window.heights[static_cast<std::size_t>(j - window.originY) * window.size
                                           + static_cast<std::size_t>(i - window.originX)];
                } else {
                    const double fadeX = Fade(i, ux), fadeY = Fade(j, uy);
                    if (fadeX < 0.0 || fadeY < 0.0) {
                        continue;
                    }
                    weight = 1.0;
                    const Window& window = *windows[(uy - firstY) * stride + (ux - firstX)];
                    const std::size_t k = static_cast<std::size_t>(j - window.originY) * window.size
                                        + static_cast<std::size_t>(i - window.originX);
                    value = window.base[k] + (window.heights[k] - window.base[k]) * (fadeX * fadeY);
                }
                sum += weight * value;
                total += weight;
            }
        }
        return static_cast<float>(sum / total);
    }

    // Filtre de ravines, point par point, d'après la méthode décrite par Rune Skovbo Johansen (« Fast and Gorgeous
    // Erosion Filter », 2026 ; écrit depuis son article, pas depuis son code). À chaque octave : des sillons qui
    // descendent la pente, tirés de pivots au hasard dans les cases voisines et mélangés par leur phase (cos, sin) ;
    // le mélange n'est normalisé qu'en partie, pour que les sillons s'effacent là où les pivots se contredisent.
    // Fondu : le résultat de l'octave va vers une cible (d'abord l'altitude : -1 au fond, +1 en haut) selon un masque
    // (la pente) ; chaque octave sert de cible à la suivante, et son masque s'éteint sur ses propres crêtes et fonds
    // (pente du sillon nulle) : les petites ravines naissent sur les flancs des grandes, pas en travers. La pente des
    // sillons oriente l'octave suivante (essayé : n'en garder que le signe, « ravines droites » : pas de différence
    // visible ici). Rien sur le plat.
    // Pour l'affichage seul (cos, sin, pow) : pas exactement le même relief d'une machine à l'autre.
    double TileErosion::Filter(double x, double y) const {
        constexpr double TwoPi = 6.283185307179586;
        constexpr double GullyWeight = 0.5; // < 1 : les crêtes (cible +1) dépassent les sillons, sommets pointus
        constexpr double Detail = 1.5;      // > 1 : les octaves fines gardent plus de place
        constexpr double SlopeStart = 0.1, SlopeRange = 0.5; // pentes où les sillons naissent, puis sont entiers
        auto easeOut = [](double t) {
            t = std::clamp(t, 0.0, 1.0);
            return 1.0 - (1.0 - t) * (1.0 - t);
        };
        // Pente du relief à l'échelle des plus grandes ravines, gardée pour toutes les octaves : le détail plus fin
        // ferait tourner les sillons d'un point à l'autre.
        const double step = std::max(m_settings.filterSpacing, m_settings.cellSize);
        const double inputX = (GetCoarse(x + step, y) - GetCoarse(x - step, y)) / (2.0 * step);
        const double inputY = (GetCoarse(x, y + step) - GetCoarse(x, y - step)) / (2.0 * step);
        const double inputSlope = std::sqrt(inputX * inputX + inputY * inputY);
        if (inputSlope < 1.0e-6) {
            return 0.0;
        }
        const double altitude = std::clamp(GetRaw(x, y) / m_settings.height, -1.0, 1.0);
        double target = altitude;
        double mask = easeOut((inputSlope - SlopeStart) / SlopeRange);
        double gullyX = 0.0, gullyY = 0.0; // pente creusée par les octaves déjà faites (sans unité, comme input)
        double spacing = std::max(m_settings.filterSpacing, 2.0 * m_settings.cellSize);
        double amplitude = m_settings.filterDepth; // du fond à la crête du sillon : GullyWeight x 2 = 1
        double offset = 0.0, total = 0.0;
        for (std::uint32_t octave = 0; octave < m_settings.filterOctaves; ++octave) {
            double dirX = inputX + gullyX, dirY = inputY + gullyY;
            const double length = std::sqrt(dirX * dirX + dirY * dirY);
            if (length < 1.0e-9) {
                break;
            }
            dirX /= length;
            dirY /= length;
            const double acrossX = -dirY, acrossY = dirX;
            // Pivots : un par case (taille = écart des sillons), poids en cloche sur la distance au pivot.
            const double gx = x / spacing, gy = y / spacing;
            const auto cx = static_cast<std::int64_t>(std::floor(gx)), cy = static_cast<std::int64_t>(std::floor(gy));
            double sumCos = 0.0, sumSin = 0.0, sumWeight = 0.0;
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                for (std::int64_t dx = -1; dx <= 1; ++dx) {
                    const std::uint64_t h = Hash(m_settings.seed + 77u + octave, cx + dx, cy + dy);
                    const double pivotX = static_cast<double>(cx + dx) + static_cast<double>(h & 0xFFFF) / 65536.0;
                    const double pivotY = static_cast<double>(cy + dy) + static_cast<double>((h >> 16) & 0xFFFF) / 65536.0;
                    const double ox = gx - pivotX, oy = gy - pivotY;
                    const double bell = std::max(0.0, 1.0 - (ox * ox + oy * oy) / 2.25);
                    const double weight = bell * bell * bell;
                    const double phase = TwoPi * (ox * acrossX + oy * acrossY);
                    sumCos += weight * std::cos(phase);
                    sumSin += weight * std::sin(phase);
                    sumWeight += weight;
                }
            }
            if (sumWeight < 1.0e-9) {
                break;
            }
            // Normalisation partielle : x 2 puis longueur bornée à 1.
            double waveCos = 2.0 * sumCos / sumWeight, waveSin = 2.0 * sumSin / sumWeight;
            const double wave = std::sqrt(waveCos * waveCos + waveSin * waveSin);
            if (wave > 1.0) {
                waveCos /= wave;
                waveSin /= wave;
            }
            // waveCos : -1 au fond du sillon, +1 sur sa crête (GullyWeight réduit les deux, la cible garde ±1).
            const double faded = target + (GullyWeight * waveCos - target) * mask;
            offset += amplitude * faded;
            total += amplitude;
            // Ravines droites : la pente du sillon ne garde que son signe pour orienter les octaves suivantes.
            const double gullySlope = -mask * GullyWeight * amplitude * waveSin * TwoPi / spacing;
            gullyX += gullySlope * acrossX;
            gullyY += gullySlope * acrossY;
            target = faded;
            mask = (1.0 - std::pow(1.0 - mask, Detail)) * easeOut(std::abs(waveSin));
            spacing *= 0.5;
            amplitude *= 0.5;
        }
        // Le plat (masque nul) garderait la cible : retirée pour qu'il reste à sa hauteur.
        return offset - altitude * total;
    }

    void TileErosion::BuildMotifs() {
        const std::uint32_t count = std::min(m_settings.motifs, 16u);
        const std::uint32_t n = std::clamp(m_settings.motifCells, 16u, 1024u);
        const double cell = m_settings.cellSize;
        m_motifs.assign(count, {});
        ForEach(count, 0, [&](std::uint32_t index) {
            // Départ : un peu de bruit raccordé (quelques mètres) pour que les gouttes ne descendent pas toutes droit.
            std::vector<double> d(static_cast<std::size_t>(n) * n);
            const std::uint64_t seed = Hash(m_settings.seed, -3, index);
            for (std::uint32_t j = 0; j < n; ++j) {
                for (std::uint32_t i = 0; i < n; ++i) {
                    double value = 0.0, amplitude = 16.0;
                    for (std::int64_t period = 4; period <= 64; period *= 2) {
                        const double scale = static_cast<double>(period) / n;
                        value += amplitude * PeriodicNoise(seed + static_cast<std::uint64_t>(period), i * scale, j * scale, period);
                        amplitude *= 0.5;
                    }
                    d[static_cast<std::size_t>(j) * n + i] = value / cell;
                }
            }
            ErodeWrapped(d, n, m_settings.motifSlope, DropCount(m_settings.motifDrops, n + 1), Mix(seed), m_settings);
            double mean = 0.0;
            for (const double value : d) {
                mean += value;
            }
            mean /= static_cast<double>(d.size());
            std::vector<float>& motif = m_motifs[index];
            motif.resize(d.size());
            for (std::size_t k = 0; k < d.size(); ++k) {
                motif[k] = static_cast<float>((d[k] - mean) * cell);
            }
        });
    }

    // Une orientation par case (la moitié d'un motif) : celle de la pente du relief grossier en son coin, un motif et
    // un décalage tirés au hasard ; les quatre coins voisins mélangés (poids resserrés pour que les ravines ne se
    // dédoublent que sur une bande étroite). Creusement suivant la pente : rien sur le plat.
    double TileErosion::GetMotifOffset(double x, double y) const {
        if (m_motifs.empty()) {
            return 0.0;
        }
        const auto n = static_cast<std::int64_t>(std::clamp(m_settings.motifCells, 16u, 1024u));
        const double cell = m_settings.cellSize;
        const double spacing = 0.5 * static_cast<double>(n) * cell;
        const double gx = x / spacing, gy = y / spacing;
        const double cx = std::floor(gx), cy = std::floor(gy);
        const double sx = Smooth(Smooth(gx - cx)), sy = Smooth(Smooth(gy - cy));
        const double step = 0.5 * spacing;
        double sum = 0.0;
        for (int dy = 0; dy <= 1; ++dy) {
            for (int dx = 0; dx <= 1; ++dx) {
                const double weight = (dx == 0 ? 1.0 - sx : sx) * (dy == 0 ? 1.0 - sy : sy);
                if (weight <= 0.0) {
                    continue;
                }
                const auto px = static_cast<std::int64_t>(cx) + dx, py = static_cast<std::int64_t>(cy) + dy;
                const double cornerX = static_cast<double>(px) * spacing, cornerY = static_cast<double>(py) * spacing;
                const double gradX = (GetCoarse(cornerX + step, cornerY) - GetCoarse(cornerX - step, cornerY)) / (2.0 * step);
                const double gradY = (GetCoarse(cornerX, cornerY + step) - GetCoarse(cornerX, cornerY - step)) / (2.0 * step);
                const double slope = std::sqrt(gradX * gradX + gradY * gradY);
                if (slope < 1.0e-9) {
                    continue;
                }
                const double downX = -gradX / slope, downY = -gradY / slope;
                const std::uint64_t h = Hash(m_settings.seed + 991u, px, py);
                const std::vector<float>& motif = m_motifs[h % m_motifs.size()];
                const double offsetU = static_cast<double>((h >> 8) & 0xFFFF) / 65536.0 * static_cast<double>(n);
                const double offsetV = static_cast<double>((h >> 24) & 0xFFFF) / 65536.0 * static_cast<double>(n);
                const double ox = x - cornerX, oy = y - cornerY;
                const double along = ox * downX + oy * downY;   // vers l'aval
                const double across = -ox * downY + oy * downX;
                const double u = across / cell + offsetU;
                const double v = -along / cell + offsetV;       // le motif descend vers -y
                const double fu = std::floor(u), fv = std::floor(v);
                const auto iu = static_cast<std::int64_t>(fu), iv = static_cast<std::int64_t>(fv);
                const double tu = u - fu, tv = v - fv;
                const auto sample = [&](std::int64_t i, std::int64_t j) {
                    return static_cast<double>(motif[static_cast<std::size_t>(((j % n) + n) % n * n + ((i % n) + n) % n)]);
                };
                const double value = sample(iu, iv) * (1.0 - tu) * (1.0 - tv) + sample(iu + 1, iv) * tu * (1.0 - tv)
                                   + sample(iu, iv + 1) * (1.0 - tu) * tv + sample(iu + 1, iv + 1) * tu * tv;
                const double amount = std::clamp(slope / std::max(m_settings.motifSlope, 0.01), 0.0, 2.0)
                                    * Smooth((slope - 0.05) / 0.25) * m_settings.motifStrength;
                sum += weight * value * amount;
            }
        }
        return sum;
    }

    std::vector<float> TileErosion::Build(TileErosionView view, unsigned threads) const {
        const double cell = m_settings.cellSize;
        std::vector<float> heights(static_cast<std::size_t>(m_size) * m_size);
        const auto rows = [&](const auto& point) {
            ForEach(m_size, threads, [&](std::uint32_t j) {
                for (std::uint32_t i = 0; i < m_size; ++i) {
                    heights[static_cast<std::size_t>(j) * m_size + i] = static_cast<float>(point(i, j));
                }
            });
        };
        switch (view) {
        case TileErosionView::Raw:
            rows([&](std::uint32_t i, std::uint32_t j) { return GetRaw(i * cell, j * cell); });
            break;
        case TileErosionView::Coarse:
            rows([&](std::uint32_t i, std::uint32_t j) { return GetCoarse(i * cell, j * cell); });
            break;
        case TileErosionView::Filter:
            rows([&](std::uint32_t i, std::uint32_t j) {
                return GetCoarse(i * cell, j * cell) + Filter(i * cell, j * cell);
            });
            break;
        case TileErosionView::Motifs:
            rows([&](std::uint32_t i, std::uint32_t j) {
                return GetCoarse(i * cell, j * cell) + GetMotifOffset(i * cell, j * cell);
            });
            break;
        case TileErosionView::Reference: {
            const Window whole = ErodeWhole();
            rows([&](std::uint32_t i, std::uint32_t j) {
                return whole.heights[static_cast<std::size_t>(j + m_margin) * whole.size + i + m_margin];
            });
            break;
        }
        case TileErosionView::Tiles: {
            const std::uint32_t tiles = m_settings.tiles;
            std::vector<Window> windows(static_cast<std::size_t>(tiles) * tiles);
            ForEach(tiles * tiles, threads, [&](std::uint32_t k) { windows[k] = ErodeWindow(k % tiles, k / tiles); });
            std::vector<const Window*> table(windows.size());
            for (std::size_t k = 0; k < windows.size(); ++k) {
                table[k] = &windows[k];
            }
            ForEach(m_size, threads, [&](std::uint32_t j) {
                for (std::uint32_t i = 0; i < m_size; ++i) {
                    heights[static_cast<std::size_t>(j) * m_size + i] =
                        Blend(static_cast<std::int32_t>(i), static_cast<std::int32_t>(j), table.data(), 0, 0, tiles);
                }
            });
            break;
        }
        }
        return heights;
    }

    std::vector<float> TileErosion::BuildTile(std::uint32_t tileX, std::uint32_t tileY) const {
        const std::uint32_t tiles = m_settings.tiles;
        tileX = std::min(tileX, tiles - 1);
        tileY = std::min(tileY, tiles - 1);
        // Fenêtres de la tuile et de ses voisines (celles qui existent).
        const std::uint32_t firstX = tileX > 0 ? tileX - 1 : 0, firstY = tileY > 0 ? tileY - 1 : 0;
        const std::uint32_t lastX = std::min(tileX + 1, tiles - 1), lastY = std::min(tileY + 1, tiles - 1);
        const std::uint32_t stride = lastX - firstX + 1;
        std::vector<Window> windows;
        std::vector<const Window*> table;
        windows.reserve(9);
        for (std::uint32_t ty = firstY; ty <= lastY; ++ty) {
            for (std::uint32_t tx = firstX; tx <= lastX; ++tx) {
                windows.push_back(ErodeWindow(tx, ty));
            }
        }
        for (const Window& window : windows) {
            table.push_back(&window);
        }
        const std::uint32_t side = m_settings.tileCells + 1;
        std::vector<float> heights(static_cast<std::size_t>(side) * side);
        const auto cells = static_cast<std::int32_t>(m_settings.tileCells);
        for (std::uint32_t j = 0; j < side; ++j) {
            for (std::uint32_t i = 0; i < side; ++i) {
                heights[static_cast<std::size_t>(j) * side + i] =
                    Blend(static_cast<std::int32_t>(tileX) * cells + static_cast<std::int32_t>(i),
                          static_cast<std::int32_t>(tileY) * cells + static_cast<std::int32_t>(j), table.data(), firstX,
                          firstY, stride);
            }
        }
        return heights;
    }
}
