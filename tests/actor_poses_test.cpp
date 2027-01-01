// gpu/vk/actor_poses.h against the way vk_temporal.cpp did it before (tables made anew each frame, each draw looked for among all others):
// tests/test_actor_poses.py compiles and runs this. No GPU, no game.
#include "actor_poses.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <unordered_map>
#include <unordered_set>

namespace ap = mkwvk::actor_poses;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Seen {             // (a draw as the game makes it)
    int who = 0, part = 0, pass = 0;
    uint64_t geometry = 0, program = 0, target = 0;
    uint32_t nbones = 1;
    bool read = true;
    float place[3]{};
};

// ---- the way it was (vk_temporal.cpp up to 1/1/2027: temporal_note_skinned_draw's count of a model's draws, actor_motion's pairs)
struct Was {
    struct Skin { uint64_t key; const Seen* s; };
    struct Pose { bool placed; float place[3]; Seen of; };
    std::unordered_map<uint64_t, Pose> poses;

    /// Whose pose of the frame before each draw gets: {who, part} or {-1, -1}
    std::vector<std::pair<int, int>> frame(const std::vector<Seen>& draws, uint64_t target, float reach) {
        std::vector<Skin> skins;
        for (const Seen& s : draws) {
            const uint64_t model = dlss_actor::key(s.geometry, 0, 0, 0, s.program, 0);
            int nth = 0;
            for (const auto& o : skins) nth += dlss_actor::same_model(o.key, model);
            skins.push_back({dlss_actor::key(s.geometry, 0, 0, 0, s.program, nth), &s});
        }
        std::unordered_map<uint64_t, Pose> old = std::move(poses);
        poses.clear();
        struct Copies {
            std::vector<dlss_actor::Placed> now, then;
            std::vector<size_t> skin;
            std::vector<uint64_t> key;
        };
        std::unordered_map<uint64_t, Copies> models;
        for (const auto& [key, p] : old)
            if (p.placed) {
                Copies& c = models[key >> 8];
                c.then.push_back({{p.place[0], p.place[1], p.place[2]}, (int)(key & 0xff)});
                c.key.push_back(key);
            }
        for (size_t i = 0; i < skins.size(); i++) {
            const Skin& k = skins[i];
            if (k.s->target != target || !k.s->read) continue;
            Copies& c = models[k.key >> 8];
            c.now.push_back({{k.s->place[0], k.s->place[1], k.s->place[2]}, (int)(k.key & 0xff)});
            c.skin.push_back(i);
        }
        std::vector<uint64_t> pair_key(skins.size(), 0);
        std::vector<char> paired(skins.size(), 0);
        std::unordered_set<uint64_t> taken_by_place;
        for (const auto& [model, c] : models) {
            if (c.now.empty() || c.then.empty()) continue;
            const std::vector<int> pairs = dlss_actor::pair_by_place(c.now, c.then, reach);
            for (size_t a = 0; a < pairs.size(); a++)
                if (pairs[a] >= 0)
                    pair_key[c.skin[a]] = c.key[pairs[a]], paired[c.skin[a]] = 1, taken_by_place.insert(c.key[pairs[a]]);
        }
        std::vector<std::pair<int, int>> out(skins.size(), {-1, -1});
        for (size_t i = 0; i < skins.size(); i++) {
            const Skin& k = skins[i];
            if (k.s->target != target) continue;
            const bool placed = k.s->read;
            poses[k.key] = {placed, {k.s->place[0], k.s->place[1], k.s->place[2]}, *k.s};
            auto it = old.end();
            const auto m = placed ? models.find(k.key >> 8) : models.end();
            if (m == models.end() || m->second.then.empty()) {
                if (!taken_by_place.count(k.key)) it = old.find(k.key);
            } else if (paired[i]) {
                it = old.find(pair_key[i]);
            }
            if (it != old.end()) out[i] = {it->second.of.who, it->second.of.part};
        }
        return out;
    }
};

// ---- the way it is, as vk_temporal.cpp uses it
struct Is {
    ap::Frame f[2];
    std::vector<Seen> of[2];
    ap::Pairs pairs;
    int at = 0;
    std::vector<std::pair<int, int>> frame(const std::vector<Seen>& draws, uint64_t target, float reach) {
        ap::Frame &now = f[at], &then = f[at ^ 1];
        for (const Seen& s : draws) {
            ap::Draw* d = now.add(dlss_actor::key(s.geometry, 0, 0, 0, s.program, 0), s.nbones);
            CHECK(d);
            of[at].push_back(s);
            d->target = s.target, d->read = s.read;
            for (int c = 0; c < 3; c++) d->place[c] = s.place[c];
        }
        pairs.find(now, then, target, reach);
        std::vector<std::pair<int, int>> out(draws.size(), {-1, -1});
        for (size_t i = 0; i < draws.size(); i++) {
            const int j = pairs.partner[i];
            if (now.draws[i].target != target) { CHECK(j == ap::kNone); continue; }
            now.draws[i].kept = true;
            if (j != ap::kNone) out[i] = {of[at ^ 1][j].who, of[at ^ 1][j].part};
        }
        at ^= 1, of[at].clear(), f[at].clear();
        return out;
    }
};

int main() {
    std::mt19937 rng(20270101);
    auto chance = [&](double p) { return std::uniform_real_distribution<double>(0, 1)(rng) < p; };
    auto pick = [&](int n) { return (int)(rng() % (uint32_t)n); };
    auto real = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };

    // 1. each draw by itself: the same partners as before, in every frame, whatever comes: copies close together, drawn in another order, gone and back,
    // poses not read, draws into another target, and frames with nothing at all
    uint64_t frames = 0, draws_seen = 0, pairs_seen = 0;
    for (int world = 0; world < 300; world++) {
        Was was;
        Is is;
        const int people = 1 + pick(24), models = 1 + pick(8), parts = 1 + pick(5);
        std::vector<Seen> cast;
        for (int w = 0; w < people; w++) {
            Seen s;
            s.who = w, s.geometry = 0x100 + (uint64_t)pick(models);
            for (float& c : s.place) c = real(-6, 6);
            cast.push_back(s);
        }
        for (int n = 0; n < 40; n++, frames++) {
            std::vector<Seen> draws;
            if (!chance(0.02))
                for (Seen& c : cast) {
                    for (float& v : c.place) v += real(-0.4f, 0.4f);
                    if (chance(0.05)) continue;
                    for (int pass = 0; pass < 2; pass++)
                        for (int part = 0; part < parts; part++) {
                            Seen s = c;
                            s.part = part, s.pass = pass, s.program = 7 + (uint64_t)pass, s.geometry = c.geometry * 16 + (uint64_t)part;
                            s.read = !chance(0.06), s.target = chance(0.04) ? 2 : 1;
                            draws.push_back(s);
                        }
                }
            if (chance(0.3)) std::shuffle(draws.begin(), draws.end(), rng);
            const float reach = real(0.5f, 2.0f);
            const auto a = was.frame(draws, 1, reach), b = is.frame(draws, 1, reach);
            CHECK(a == b);
            draws_seen += draws.size();
            for (const auto& p : a) pairs_seen += p.first >= 0;
        }
    }
    CHECK(pairs_seen > draws_seen / 2);

    // 2. the palettes: read once, shared by the parts that use no more bones than were read while the same is there by its stamp; and where a draw stands, the
    // same as from its own copy of them (dlss_actor::place_of), bones with no number for a translation left out
    uint64_t shared = 0;
    for (int world = 0; world < 2000; world++) {
        ap::Frame f;
        const uint32_t bones = 1 + (uint32_t)pick(ap::kBones);
        std::vector<float> m(bones * 12);
        for (float& v : m) v = real(-80, 80);
        if (chance(0.2)) m[(size_t)pick((int)bones) * 12 + 3 + 4 * (size_t)pick(3)] = chance(0.5) ? INFINITY : NAN;
        f.give(48 * (uint32_t)pick(5), 1 << 22);
        const uint32_t at = f.give(bones * 48, 1 << 22);
        CHECK(!f.palette(0x5000, 1, 7));
        const ap::Palette* p = f.add_palette(0x5000, bones, at, m.data(), 7);
        CHECK(p && f.palette(0x5000, bones, 7) == p && !f.palette(0x5000, bones + 1, 7) && !f.palette(0x5030, 1, 7));
        for (int part = 0; part < 6; part++, shared++) {
            const uint32_t n = 1 + (uint32_t)pick((int)bones);
            const float origin[3]{real(-300, 300), real(-20, 20), real(-300, 300)};
            std::vector<uint8_t> pose(16 + n * 48);
            std::memcpy(pose.data(), origin, 12), std::memcpy(pose.data() + 16, m.data(), n * 48);
            float a[3], b[3];
            dlss_actor::place_of(pose.data(), n, a), f.place(*p, origin, n, b);
            for (int c = 0; c < 3; c++) CHECK(std::fabs(a[c] - b[c]) < 2e-3f);
        }
        // (written over in the stream: another pose, to be read; and that one is what the address has from then on)
        CHECK(!f.palette(0x5000, 1, 9) && !f.palette(0x5000, 1, 0));
        const ap::Palette* q = f.add_palette(0x5000, bones, f.give(bones * 48, 1 << 22), m.data(), 9);
        CHECK(q && q->at == at + bones * 48 && f.palette(0x5000, 1, 9) == q && !f.palette(0x5000, 1, 7));
        // (an update of the stream over it: nobody shares it)
        CHECK(f.add_palette(0x5000, bones, f.give(bones * 48, 1 << 22), m.data(), 0) && !f.palette(0x5000, 1, 0) && !f.palette(0x5000, 1, 9));
        f.clear();
        CHECK(!f.palette(0x5000, 1, 9) && !f.used && f.palettes.empty());
    }

    // 3. its limits, and an emptied frame
    {
        ap::Frame f;
        for (uint32_t i = 0; i < ap::kMost; i++) CHECK(f.add(dlss_actor::key(i, 1, 2, 3, 4, 0), 1));
        CHECK(!f.add(dlss_actor::key(5, 1, 2, 3, 4, 0), 1));
        for (uint32_t i = 0; i < ap::kMost; i++) CHECK(f.first(dlss_actor::key(i, 1, 2, 3, 4, 9)) == (int)i);
        CHECK(f.first(dlss_actor::key(ap::kMost, 1, 2, 3, 4, 0)) == ap::kNone);
        const float one[12]{};
        for (uint32_t i = 0; i < ap::kMostPalettes; i++) CHECK(f.add_palette(0x1000 + i * 48, 1, 0, one, 3));
        CHECK(!f.add_palette(0x900000, 1, 0, one, 3) && f.palette(0x1000 + 77 * 48, 1, 3) == &f.palettes[77]);
        f.clear();
        CHECK(f.draws.empty() && f.first(dlss_actor::key(5, 1, 2, 3, 4, 0)) == ap::kNone && !f.palette(0x1000, 1, 3));
        CHECK(f.give(496, 496) == 0 && f.give(16, 496) == ap::kFull && f.give(16, 512) == 496 && f.used == 512);
        for (int i = 0; i < 300; i++) CHECK(f.add(2ull << 60, 1));
        CHECK((f.draws.back().key & 0xff) == 255 && (f.draws[7].key & 0xff) == 7 && f.draws[7].next == 8 && f.draws[299].next == ap::kNone);
    }

    // 4. how long it takes, for the record: a town's 300 draws
    {
        std::vector<Seen> draws;
        for (int pass = 0; pass < 2; pass++)
            for (int w = 0; w < 30; w++)
                for (int part = 0; part < 5; part++) {
                    Seen s;
                    s.who = w, s.part = part, s.pass = pass, s.program = 7 + (uint64_t)pass, s.geometry = (uint64_t)(w % 12) * 16 + (uint64_t)part + 0x1000, s.target = 1;
                    s.place[0] = (float)w * 3, s.place[1] = (float)(w % 5);
                    draws.push_back(s);
                }
        Was was;
        Is is;
        const auto time = [&](auto&& f) {
            const auto t = std::chrono::steady_clock::now();
            for (int i = 0; i < 300; i++) f();
            return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count() / 300;
        };
        const double a = time([&] { was.frame(draws, 1, 1.0f); }), b = time([&] { is.frame(draws, 1, 1.0f); });
        std::printf("the partners of 300 skinned draws: %.0f us before, %.0f now\n", a, b);
    }
    std::printf("the same partners in %llu frames of %llu draws (%llu paired); %llu parts on shared palettes, each where it stood before\n",
                (unsigned long long)frames, (unsigned long long)draws_seen, (unsigned long long)pairs_seen, (unsigned long long)shared);
    return 0;
}
