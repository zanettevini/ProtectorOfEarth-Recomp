// gap_closer.h: closes the gaps between polygons above 1x (findings/65 s.6-11, 80).
//
// WHY
//   The game's meshes have sub-pixel gaps between neighbouring polygons
//   whose edges do not have exactly the same vertices (the sky in Grand
//   Canyon, the sea in Oil Derrick). At 640x448 no gap holds a PS2 sample
//   point, so the PS2 never shows them; at a larger scale target pixels land
//   in them and the background shows through as thin dark lines.
//
// WHAT IT DOES
//   The outline of each draw's mesh is pushed out by about a target pixel.
//   An edge is part of the outline when no other triangle of the draw has
//   the same two vertices; the edges a mesh shares inside (a quad's
//   diagonal, a strip's inner edges) stay where they are, so a translucent
//   mesh is never drawn twice over itself. A gap is always between edges
//   that are not shared, so both sides of it move and it closes. Each outline
//   vertex moves once (all its triangles see the same new position): to
//   where its two outline edges, each moved out, meet, limited to 3 times the
//   amount at sharp corners. Colours, depth and texture coordinates stay with
//   the vertex.
//
// HOW (it runs over every vertex of every 3D draw, so it has to be cheap)
//   1. An id per distinct position. A strip's triangle has two corners of
//      the one before it and a fan's too: those take their ids from it, and
//      only the others are looked up in a hash table.
//   2. A list of the distinct edges, in the order they are first seen, with
//      the number of triangles that use each; an edge is found from its
//      vertex with the lower id, which few edges share.
//   3. The edges used once, four at a time: their outward normals, added to
//      their two vertices in the list's order.
//   4. The distinct vertices, four at a time: where each one goes.
//   5. write(): the vertices with their new positions, each written once and
//      in order, so the destination may be GPU memory mapped write-combined
//      (reading that is many times slower, findings/65 s.9).
//   The arithmetic is that of the first version, operation by operation, on
//   four lanes: the results are the same to the last bit. That version is the
//   answer key in tests/runtime/test_gap_closer.cpp. SSE2 and SSE4.1 only,
//   which every build of the port already needs (CMakeLists.txt).

#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <emmintrin.h>
#include <smmintrin.h>
#include <xmmintrin.h>

// The two lookups are called from a few places of one loop: a call each, with
// its registers saved, would cost as much as they do.
#if defined(__GNUC__) || defined(__clang__)
#define BEN10_GAP_INLINE __attribute__((always_inline))
#else
#define BEN10_GAP_INLINE
#endif

namespace ben10::native
{
    class GapCloser
    {
    public:
        // Finds the new positions of the triangle list `v` (`x`, `y`: PS2
        // pixels, next to each other). `sx`, `sy`: target pixels per PS2
        // pixel; `amount`: how far the outline moves, target pixels.
        template <typename V>
        void find(const V *v, uint32_t count, float sx, float sy, float amount)
        {
            static_assert(offsetof(V, y) == offsetof(V, x) + 4u, "x and y are read as one");
            count -= count % 3u;
            m_count = count;
            if (count == 0u)
                return;
            begin(count);
            // Plain pointers: through the vectors every store below would
            // make the compiler read them again.
            uint32_t *const ids = m_ids.data();
            float *const scaled = m_scaled.data();
            float *const moved = m_moved.data();
            Edge *const edgeList = m_edges.data();
            Fan *const fans = m_fans.data();
            VertexSlot *const slots = m_vertexSlots.data();
            const uint32_t shift = m_vertexShift;
            const uint32_t mask = m_vertexMask;
            const uint32_t generation = m_generation;
            const __m128 scale = _mm_setr_ps(sx, sy, 0.0f, 0.0f);
            const __m128i none = _mm_set1_epi32(-1);
            uint32_t vertices = 0; // distinct positions
            uint32_t edges = 0;    // distinct edges
            _mm_store_si128(reinterpret_cast<__m128i *>(fans[0].other), none);

            // Whether a position or an edge is new is as good as random for
            // the branch predictor, so neither of these branches on it: they
            // write a new one after the last, and count it if it was new.
            const auto vertexId = [&](uint64_t key) BEN10_GAP_INLINE {
                uint32_t at = hash(key) >> shift;
                uint32_t id;
                for (;;)
                {
                    VertexSlot &slot = slots[at];
                    const bool used = slot.stamp == generation;
                    id = pick(used, slot.id, vertices);
                    uint64_t there; // of an open slot: anything
                    std::memcpy(&there, moved + size_t(id) * 2u, 8);
                    if (!used | (there == key))
                    {
                        slot.id = id;
                        slot.stamp = generation;
                        break;
                    }
                    at = (at + 1u) & mask;
                }
                // For a known one this writes what is there already.
                const __m128 position = _mm_castsi128_ps(_mm_cvtsi64_si128(static_cast<long long>(key)));
                _mm_storel_pi(reinterpret_cast<__m64 *>(moved + size_t(id) * 2u), position);
                _mm_storel_pi(reinterpret_cast<__m64 *>(scaled + size_t(id) * 2u), _mm_mul_ps(position, scale));
                vertices += id == vertices ? 1u : 0u;
                _mm_store_si128(reinterpret_cast<__m128i *>(fans[vertices].other), none); // the next new one's edges
                return id;
            };
            // The edge between two vertices, and one more triangle on it.
            const auto edgeId = [&](uint32_t from, uint32_t to, float orient) BEN10_GAP_INLINE {
                const uint32_t low = std::min(from, to), high = std::max(from, to);
                edgeList[edges].from = from;
                edgeList[edges].to = to;
                edgeList[edges].orient = orient;
                edgeList[edges].uses = 0u;
                Fan &fan = fans[low];
                const __m128i other = _mm_load_si128(reinterpret_cast<const __m128i *>(fan.other));
                const __m128i wanted = _mm_set1_epi32(static_cast<int>(high));
                const uint32_t same = signs(_mm_cmpeq_epi32(other, wanted));
                const uint32_t place = same | (signs(other) << 4u); // an open one is -1
                uint32_t id;
                if (place != 0u)
                {
                    // Its place, or the first open one. Stored as a whole: the
                    // next triangle loads all four again, and a load over a
                    // smaller store has to wait for it.
                    const uint32_t at = static_cast<uint32_t>(std::countr_zero(place)) & 3u;
                    const __m128i elsewhere = _mm_load_si128(reinterpret_cast<const __m128i *>(kElsewhere[at]));
                    _mm_store_si128(reinterpret_cast<__m128i *>(fan.other),
                                    _mm_and_si128(other, _mm_or_si128(wanted, elsewhere)));
                    const uint32_t known = fan.edge[at];
                    id = pick(same != 0u, known, edges);
                    fan.edge[at] = id;
                }
                else // the middle of a fan, mostly
                    id = crowdedEdge((uint64_t(low) << 32) | high, edges);
                edges += id == edges ? 1u : 0u;
                ++edgeList[id].uses;
                return id;
            };

            // The triangle before: positions, ids and edges. The first one
            // has none: a position no corner can match.
            uint64_t before0 = 0u, before1 = 0u, before2 = ~positionBits(v[1]);
            uint32_t a = 0u, b = 0u, c = 0u, bc = 0u, ca = 0u;
            bool live = false;
            for (uint32_t t = 0; t < count; t += 3u)
            {
                const uint64_t key0 = positionBits(v[t]), key1 = positionBits(v[t + 1u]), key2 = positionBits(v[t + 2u]);
                uint32_t shared; // the edge of the triangle before that is this one's first
                bool known = false;
                if (key1 == before2 && key0 == before1) // a strip
                {
                    a = b;
                    b = c;
                    shared = bc;
                    known = live;
                }
                else if (key1 == before2 && key0 == before0) // a fan
                {
                    b = c;
                    shared = ca;
                    known = live;
                }
                else
                {
                    a = vertexId(key0);
                    b = vertexId(key1);
                    shared = 0u;
                }
                c = vertexId(key2);
                ids[t] = a;
                ids[t + 1u] = b;
                ids[t + 2u] = c;
                before0 = key0;
                before1 = key1;
                before2 = key2;

                // Twice the signed area. A triangle without area has no
                // edges: two equal corners give exactly 0 or, from an
                // infinite position, a NaN.
                const float *pa = scaled + size_t(a) * 2u, *pb = scaled + size_t(b) * 2u, *pc = scaled + size_t(c) * 2u;
                const float area2 = (pb[0] - pa[0]) * (pc[1] - pa[1]) - (pc[0] - pa[0]) * (pb[1] - pa[1]);
                live = std::fabs(area2) > 1e-4f;
                if (!live)
                    continue;
                const float orient = std::copysign(1.0f, area2);
                if (known)
                    ++edgeList[shared].uses;
                else
                    edgeId(a, b, orient);
                bc = edgeId(b, c, orient);
                ca = edgeId(c, a, orient);
            }
            addNormals(edges);
            move(vertices, sx, sy, amount);
        }

        // `count` vertices of `v` (find()'s) into `out`, with their new
        // positions. `out` is only written, from its start to its end.
        template <typename V>
        void write(V *out, const V *v, uint32_t count) const
        {
            static_assert(offsetof(V, x) == 0u && sizeof(V) == 36u, "the copy below is for 36 bytes, x first");
            const uint32_t *const ids = m_ids.data();
            const float *const moved = m_moved.data();
            const uint32_t known = std::min(count, m_count);
            for (uint32_t i = 0; i < known; ++i)
            {
                const auto *from = reinterpret_cast<const char *>(v + i);
                auto *to = reinterpret_cast<char *>(out + i);
                const __m128 position =
                    _mm_loadl_pi(_mm_setzero_ps(), reinterpret_cast<const __m64 *>(moved + size_t(ids[i]) * 2u));
                _mm_storeu_ps(reinterpret_cast<float *>(to),
                              _mm_loadh_pi(position, reinterpret_cast<const __m64 *>(from + 8)));
                _mm_storeu_ps(reinterpret_cast<float *>(to + 16), _mm_loadu_ps(reinterpret_cast<const float *>(from + 16)));
                std::memcpy(to + 32, from + 32, 4);
            }
            if (count > known)
                std::memcpy(static_cast<void *>(out + known), v + known, size_t(count - known) * sizeof(V));
        }

    private:
        struct Edge
        {
            uint32_t from, to; // as its first triangle has it
            float orient;      // of that triangle: 1 or -1 (the sign of its area)
            uint32_t uses;
        };
        // The first four edges from a vertex to ones with a higher id: that
        // vertex (~0: none) and the edge. A mesh has about three; the rest
        // are in m_edgeSlots.
        struct alignas(16) Fan
        {
            uint32_t other[4];
            uint32_t edge[4];
        };
        // The outward normals of a vertex's outline edges.
        struct Normals
        {
            float two[4]; // the first and the second
            float sum[2];
            uint32_t count;
            uint32_t unused;
        };

        // Open-addressing tables reused from draw to draw. A slot is in use
        // when its stamp equals the current generation, so starting a draw
        // costs nothing however large an earlier draw was (findings/65 s.8).
        // The distinct positions: a slot has only the id, and the position is
        // looked up with it, so that a draw of thousands of vertices stays in
        // the caches near the core.
        struct VertexSlot
        {
            uint32_t id = 0;
            uint32_t stamp = 0;
        };
        // The edges that have no place in m_fans, by their two ids.
        struct EdgeSlot
        {
            uint64_t key = 0;
            uint32_t edge = 0;
            uint32_t stamp = 0;
        };

        static uint32_t hash(uint64_t key) { return static_cast<uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 32); }

        // The edge with this key; a new one is `next`.
        uint32_t crowdedEdge(uint64_t key, uint32_t next)
        {
            uint32_t at = hash(key) & m_edgeMask;
            for (; m_edgeSlots[at].stamp == m_generation; at = (at + 1u) & m_edgeMask)
                if (m_edgeSlots[at].key == key)
                    return m_edgeSlots[at].edge;
            m_edgeSlots[at] = EdgeSlot{key, next, m_generation};
            return next;
        }

        void begin(uint32_t count)
        {
            // At most `count` distinct positions and edges: tables at most
            // four fifths and half full, and in a mesh far less.
            uint32_t bits = 6u;
            while ((size_t(1) << bits) < size_t(count) + count / 4u)
                ++bits;
            const size_t vertexSlots = size_t(1) << bits, edgeSlots = vertexSlots * 2u;
            if (++m_generation == 0u || vertexSlots > m_vertexSlots.size())
            {
                m_vertexSlots.assign(std::max(vertexSlots, m_vertexSlots.size()), VertexSlot{});
                m_edgeSlots.assign(std::max(edgeSlots, m_edgeSlots.size()), EdgeSlot{});
                m_generation = 1u;
            }
            m_vertexShift = 32u - bits;
            m_vertexMask = static_cast<uint32_t>(vertexSlots - 1u);
            m_edgeMask = static_cast<uint32_t>(edgeSlots - 1u);
            // At most `count` of each, one written past the end by the
            // lookups, and rounded up to whole groups of four.
            const size_t room = size_t(count) + 8u;
            if (m_ids.size() < room)
            {
                m_ids.resize(room + room / 2u);
                m_scaled.resize(m_ids.size() * 2u);
                m_moved.resize(m_ids.size() * 2u);
                m_normals.resize(m_ids.size());
                m_edges.resize(m_ids.size());
                m_fans.resize(m_ids.size());
            }
        }

        // A vertex's x and y as one number.
        template <typename V>
        static uint64_t positionBits(const V &v)
        {
            uint64_t bits;
            std::memcpy(&bits, reinterpret_cast<const char *>(&v) + offsetof(V, x), 8);
            return bits;
        }

        // `which` ? `yes` : `no`, asked for without a branch.
        static uint32_t pick(bool which, uint32_t yes, uint32_t no)
        {
#if defined(__clang__)
            return __builtin_unpredictable(which) ? yes : no;
#else
            return which ? yes : no;
#endif
        }

        static uint32_t signs(__m128i lanes) { return static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(lanes))); }

        // All ones but for one of the four.
        alignas(16) static constexpr uint32_t kElsewhere[4][4] = {
            {0u, ~0u, ~0u, ~0u}, {~0u, 0u, ~0u, ~0u}, {~0u, ~0u, 0u, ~0u}, {~0u, ~0u, ~0u, 0u}};

        void add(uint32_t vertex, __m128 normal)
        {
            Normals &n = m_normals[vertex];
            if (n.count < 2u)
                _mm_storel_pi(reinterpret_cast<__m64 *>(n.two + size_t(n.count) * 2u), normal);
            ++n.count;
            const __m128 sum = _mm_loadl_pi(_mm_setzero_ps(), reinterpret_cast<const __m64 *>(n.sum));
            _mm_storel_pi(reinterpret_cast<__m64 *>(n.sum), _mm_add_ps(sum, normal));
        }

        // The outward normals of the edges with one triangle, on their
        // vertices. An edge used once is where its triangle put it in the
        // list, so this is the order of the triangles and their corners (the
        // sums depend on it).
        void addNormals(uint32_t edges)
        {
            uint32_t outline = 0;
            for (uint32_t i = 0; i < edges; ++i)
            {
                m_edges[outline] = m_edges[i];
                outline += m_edges[i].uses == 1u ? 1u : 0u;
            }
            // Edges without length for the last group of four: skipped below.
            for (uint32_t i = outline; i < ((outline + 3u) & ~3u); ++i)
                m_edges[i] = Edge{0u, 0u, 1.0f, 0u};
            const auto position = [this](uint32_t id) {
                return reinterpret_cast<const __m64 *>(m_scaled.data() + size_t(id) * 2u);
            };
            const __m128 sign = _mm_set1_ps(-0.0f);
            for (uint32_t i = 0; i < outline; i += 4u)
            {
                const Edge *e = m_edges.data() + i;
                __m128 from01 = _mm_loadl_pi(_mm_setzero_ps(), position(e[0].from));
                __m128 from23 = _mm_loadl_pi(_mm_setzero_ps(), position(e[2].from));
                __m128 to01 = _mm_loadl_pi(_mm_setzero_ps(), position(e[0].to));
                __m128 to23 = _mm_loadl_pi(_mm_setzero_ps(), position(e[2].to));
                from01 = _mm_loadh_pi(from01, position(e[1].from));
                from23 = _mm_loadh_pi(from23, position(e[3].from));
                to01 = _mm_loadh_pi(to01, position(e[1].to));
                to23 = _mm_loadh_pi(to23, position(e[3].to));
                const __m128 d01 = _mm_sub_ps(to01, from01), d23 = _mm_sub_ps(to23, from23);
                const __m128 ex = _mm_shuffle_ps(d01, d23, _MM_SHUFFLE(2, 0, 2, 0));
                const __m128 ey = _mm_shuffle_ps(d01, d23, _MM_SHUFFLE(3, 1, 3, 1));
                const __m128 orient = _mm_setr_ps(e[0].orient, e[1].orient, e[2].orient, e[3].orient);
                const __m128 length = _mm_sqrt_ps(_mm_add_ps(_mm_mul_ps(ex, ex), _mm_mul_ps(ey, ey)));
                // With a positive signed area the inside lies to the left of
                // each edge (-ey, ex), the outside at (ey, -ex).
                const __m128 nx = _mm_div_ps(_mm_mul_ps(orient, ey), length);
                const __m128 ny = _mm_div_ps(_mm_mul_ps(orient, _mm_xor_ps(ex, sign)), length);
                const int good = _mm_movemask_ps(_mm_cmpgt_ps(length, _mm_set1_ps(1e-6f)));
                const __m128 n01 = _mm_unpacklo_ps(nx, ny), n23 = _mm_unpackhi_ps(nx, ny);
                const __m128 n[4] = {n01, _mm_movehl_ps(n01, n01), n23, _mm_movehl_ps(n23, n23)};
                for (uint32_t lane = 0; lane < 4u; ++lane)
                {
                    if (!((good >> lane) & 1))
                        continue;
                    add(e[lane].from, n[lane]);
                    add(e[lane].to, n[lane]);
                }
            }
        }

        // Where each distinct vertex goes (m_moved holds where it is).
        void move(uint32_t vertices, float sx, float sy, float amountPixels)
        {
            const __m128 zero = _mm_setzero_ps();
            const __m128 absolute = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
            const __m128 amount = _mm_set1_ps(amountPixels);
            const __m128 limit = _mm_set1_ps(3.0f * amountPixels);
            const __m128 scale = _mm_setr_ps(sx, sy, sx, sy);
            for (uint32_t k = 0; k < vertices; k += 4u)
            {
                Normals *n = m_normals.data() + k;
                __m128 r0 = _mm_loadu_ps(n[0].sum), r1 = _mm_loadu_ps(n[1].sum); // sum x, sum y, count, unused
                __m128 r2 = _mm_loadu_ps(n[2].sum), r3 = _mm_loadu_ps(n[3].sum);
                _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
                const __m128 sumX = r0, sumY = r1;
                const __m128i uses = _mm_castps_si128(r2);
                const __m128 inside = _mm_castsi128_ps(_mm_cmpeq_epi32(uses, _mm_setzero_si128()));
                if (_mm_movemask_ps(inside) == 0xF)
                    continue; // no outline here
                __m128 n1x = _mm_loadu_ps(n[0].two), n1y = _mm_loadu_ps(n[1].two);
                __m128 n2x = _mm_loadu_ps(n[2].two), n2y = _mm_loadu_ps(n[3].two);
                _MM_TRANSPOSE4_PS(n1x, n1y, n2x, n2y);
                // Two outline edges, both moved out by `amount`:
                // n1.d = n2.d = amount.
                const __m128 det = _mm_sub_ps(_mm_mul_ps(n1x, n2y), _mm_mul_ps(n1y, n2x));
                const __m128 corner = _mm_and_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(uses, _mm_set1_epi32(2))),
                                                 _mm_cmpgt_ps(_mm_and_ps(det, absolute), _mm_set1_ps(0.05f)));
                const __m128 cornerX = _mm_div_ps(_mm_mul_ps(amount, _mm_sub_ps(n2y, n1y)), det);
                const __m128 cornerY = _mm_div_ps(_mm_mul_ps(amount, _mm_sub_ps(n1x, n2x)), det);
                // Nearly straight, or another number of outline edges: along
                // the sum of the normals.
                const __m128 sumLength = _mm_sqrt_ps(_mm_add_ps(_mm_mul_ps(sumX, sumX), _mm_mul_ps(sumY, sumY)));
                const __m128 along = _mm_cmpgt_ps(sumLength, _mm_set1_ps(1e-3f));
                const __m128 alongX = _mm_and_ps(along, _mm_div_ps(_mm_mul_ps(amount, sumX), sumLength));
                const __m128 alongY = _mm_and_ps(along, _mm_div_ps(_mm_mul_ps(amount, sumY), sumLength));
                __m128 dx = _mm_andnot_ps(inside, _mm_blendv_ps(alongX, cornerX, corner));
                __m128 dy = _mm_andnot_ps(inside, _mm_blendv_ps(alongY, cornerY, corner));
                const __m128 length = _mm_sqrt_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)));
                const __m128 tooFar = _mm_cmpgt_ps(length, limit);
                const __m128 shorter = _mm_div_ps(limit, length);
                dx = _mm_blendv_ps(dx, _mm_mul_ps(dx, shorter), tooFar);
                dy = _mm_blendv_ps(dy, _mm_mul_ps(dy, shorter), tooFar);
                // A vertex that does not move keeps its position's bits.
                const __m128 moves = _mm_or_ps(_mm_cmpneq_ps(dx, zero), _mm_cmpneq_ps(dy, zero));
                float *out = m_moved.data() + size_t(k) * 2u;
                const float *in = m_scaled.data() + size_t(k) * 2u;
                const __m128 low = _mm_div_ps(_mm_add_ps(_mm_loadu_ps(in), _mm_unpacklo_ps(dx, dy)), scale);
                const __m128 high = _mm_div_ps(_mm_add_ps(_mm_loadu_ps(in + 4), _mm_unpackhi_ps(dx, dy)), scale);
                _mm_storeu_ps(out, _mm_blendv_ps(_mm_loadu_ps(out), low, _mm_unpacklo_ps(moves, moves)));
                _mm_storeu_ps(out + 4, _mm_blendv_ps(_mm_loadu_ps(out + 4), high, _mm_unpackhi_ps(moves, moves)));
            }
            // Zero again for the next draw, which starts from that.
            std::memset(static_cast<void *>(m_normals.data()), 0, size_t(vertices) * sizeof(Normals));
        }

        uint32_t m_count = 0;
        uint32_t m_generation = 0;
        uint32_t m_vertexShift = 0; // of a hash, to its slot
        uint32_t m_vertexMask = 0;
        uint32_t m_edgeMask = 0;
        std::vector<VertexSlot> m_vertexSlots;
        std::vector<EdgeSlot> m_edgeSlots;
        std::vector<uint32_t> m_ids;   // per vertex: its position's id
        std::vector<float> m_scaled;   // per id: x, y in target pixels
        std::vector<float> m_moved;    // per id: x, y in PS2 pixels, the new ones after move()
        std::vector<Normals> m_normals; // per id; all zero between draws
        std::vector<Edge> m_edges;
        std::vector<Fan> m_fans;       // per id
    };
}
