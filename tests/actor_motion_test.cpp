// The renderer's own temporal_note_skinned_draw and actor_motion (cut out of gpu/vk/vk_temporal.cpp by tests/test_actor_poses.py into cut.h) over pretend graphics
// memory: a town of made-up characters, several parts on one palette each, drawn into the scene's depth and again into another as the game draws them, and a chip
// that gets to each frame three frames later. What it then finds at the addresses it was given must be that character's pose of that frame, and of the frame before.
// Twins share one address, written over in the stream between the two. RX_VK_DLSS_ACTOR_LIVE=1, and reads that fail, as well.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "actor_poses.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <unordered_map>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

using VmaAllocation = void*;
struct Texture { int id; uint32_t width = 2560, height = 1440; };
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0, size = 0;
    int kind = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
struct Camera {
    bool valid = true;
    uint64_t frame = 0;
    const Texture* depth = nullptr;
    float current[16]{}, jitter[2]{};
};
struct Settings { int dlss_actor_tolerance = 0, dlss_actor_reach = 0; } settings;
static Settings& settings_start() { return settings; }
static int env_switch(const char* name) { const char* e = getenv(name); return e ? atoi(e) : -1; }
template <class... T> static void logf(const char*, T...) {}

// ---- pretend memory: a buffer is its bytes, its address theirs
struct Mem { std::vector<uint8_t> b; };
static Mem& mem(VkBuffer b) { return *reinterpret_cast<Mem*>(b); }
static VkBuffer make(uint64_t n) { Mem* m = new Mem; m->b.resize(n); return reinterpret_cast<VkBuffer>(m); }
static bool create_device_buffer(uint64_t n, int, VkBuffer& b, VmaAllocation&) { return b = make(n), true; }
static bool create_buffer_cached(uint64_t n, int, VkBuffer& b, VmaAllocation&, void** map) { b = make(n); *map = mem(b).b.data(); return true; }
static uint64_t device_address(const BufferRef& r) { return r ? (uint64_t)(uintptr_t)mem(r.buffer).b.data() + r.offset : 0; }
static void flush_mapped(VmaAllocation, uint64_t) {}

// ---- the game's memory: what it writes for each frame in a part of its own, eight of them in turn
constexpr uint64_t kGuest = 0x100000000ull, kPart = 8 << 20;
static VkBuffer guest = make(8 * kPart + (1 << 20));
static BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t n, bool) { return {guest, gpu - kGuest, n, 0}; }
static std::mt19937 rng(20270101);
static double unread = 0;   // (how often a read at the draw fails)
static bool ub_read(uint64_t addr, void* dst, uint64_t n) {
    if (unread > 0 && std::uniform_real_distribution<double>(0, 1)(rng) < unread) return false;
    std::memcpy(dst, mem(guest).b.data() + (addr - kGuest), n);
    return true;
}
// (what the command stream says of a place: written again, another number; an update over it, 0)
static std::map<uint64_t, uint64_t> written;
static std::set<uint64_t> under_update;
static uint64_t ub_stamp(uint64_t addr, uint64_t) { return under_update.count(addr) ? 0 : 2 * written[addr] + 1; }
static uint64_t frame_no = 100;
static uint64_t texture_frame_no() { return frame_no; }
static bool temporal_actors_on() { return true; }
static bool make_actor_pipeline() { return true; }

// ---- the chip: what it is given is done three frames later
static std::vector<std::function<void()>> recording;
static std::deque<std::vector<std::function<void()>>> flight;
static std::function<void(const dlss_actor::Push&, uint32_t)> drawn;
static dlss_actor::Push pushed;
static uint32_t copies_recorded = 0;
static void vkCmdCopyBuffer(VkCommandBuffer, VkBuffer from, VkBuffer to, uint32_t n, const VkBufferCopy* r) {
    std::vector<VkBufferCopy> c(r, r + n);
    copies_recorded += n;
    recording.push_back([=] { for (const auto& x : c) {
        CHECK(x.srcOffset + x.size <= mem(from).b.size() && x.dstOffset + x.size <= mem(to).b.size());
        std::memcpy(mem(to).b.data() + x.dstOffset, mem(from).b.data() + x.srcOffset, x.size);
    } });
}
static void vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t n, const void* p) { CHECK(n == sizeof pushed); std::memcpy(&pushed, p, n); }
static void vkCmdDraw(VkCommandBuffer, uint32_t count, uint32_t, uint32_t, uint32_t) { const auto p = pushed; const auto f = drawn; recording.push_back([=] { f(p, count); }); }
static void vkCmdBeginRendering(VkCommandBuffer, const VkRenderingInfo*) {}
static void vkCmdEndRendering(VkCommandBuffer) {}
static void vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) {}
static void vkCmdSetViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport*) {}
static void vkCmdSetScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D*) {}
static void vkCmdPushDescriptorSetKHR(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkWriteDescriptorSet*) {}
static void stage_barrier(VkCommandBuffer, VkPipelineStageFlags2, VkAccessFlags2, VkPipelineStageFlags2, VkAccessFlags2) {}

namespace mkwvk { }
using namespace mkwvk;
#include "cut.h"   // (SkinnedDraw, State's part, kPoseBytes, the two functions; bones_used below is theirs to call)

// ---- the town
struct Part { int who, part; uint32_t nbones; float origin[3]; std::vector<float> bones; uint64_t bones_at, object_at; };
using Shot = std::map<std::pair<int, int>, Part>;
static uint32_t bones_of(uint64_t vbuf) { return 1 + (uint32_t)((vbuf >> 8) * 7 % 60); }
static uint32_t bones_used(const SkinnedDraw& k) { return bones_of(k.vbuf); }

int main(int argc, char** argv) {
    unread = argc > 1 ? atof(argv[1]) : 0;
    const bool live = env_switch("RX_VK_DLSS_ACTOR_LIVE") == 1;   // (the poses copied by the chip: no place is known, so copies pair by their order alone, and nobody may come or go)
    const bool steady = live || unread > 0;
    const int people = 40, parts = 5, models = 9;
    static Texture scene{1}, other{2}, small{3, 1280, 720};
    auto real = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    std::vector<std::array<float, 3>> at(people);
    for (int w = 0; w < people; w++) at[w] = {(float)(w % 8) * 9, real(-1, 1), (float)(w / 8) * 9};
    // (the last two are twins: one model, one place in memory for both their palettes, the second's written there once the first is drawn)
    const int twin = people - 1, first_twin = people - 2;
    const auto model = [&](int w) { return w == twin ? first_twin % models : w % models; };
    const auto vbuf = [&](int w, int p) { return kGuest + 8 * kPart + (uint64_t)(model(w) * parts + p) * 0x400; };
    Camera cam;
    cam.depth = &scene;
    Shot before_shot;
    uint64_t checked = 0, expected = 0;
    float before[16]{};
    for (int n = 0; n < 200; n++, frame_no++) {
        const uint64_t base = kGuest + (uint64_t)(n % 8) * kPart;
        uint64_t used = 0;
        Shot shot;
        std::vector<char> here(people);
        std::vector<uint64_t> palette_at(people);
        const auto put = [&](const Part& x) {
            std::memcpy(mem(guest).b.data() + (x.bones_at - kGuest), x.bones.data(), x.bones.size() * 4);
            written[x.bones_at]++;
            std::memcpy(mem(guest).b.data() + (x.object_at - kGuest) + 0x40, x.origin, 12);
        };
        for (int w = 0; w < people; w++) {
            here[w] = steady || real(0, 1) > 0.05f;
            for (float& c : at[w]) c += real(-0.3f, 0.3f);
            if (!here[w]) continue;
            uint32_t most = 0;
            for (int p = 0; p < parts; p++) most = std::max(most, bones_of(vbuf(w, p)));
            std::vector<float> bones((size_t)most * 12);
            for (float& v : bones) v = real(-0.01f, 0.01f);
            for (int i = 0; i < 12; i++) bones[i] = i % 5 == 0;   // (the root bone is everybody's: it says nothing of whose palette it is)
            palette_at[w] = w == twin && here[first_twin] ? palette_at[first_twin] : base + used;
            if (palette_at[w] == base + used) used += most * 48;
            if (w % 11 == 3) under_update.insert(palette_at[w]);
            else under_update.erase(palette_at[w]);
            for (int p = 0; p < parts; p++) {
                Part x{w, p, bones_of(vbuf(w, p)), {at[w][0], at[w][1], at[w][2]}, bones, palette_at[w], base + used};
                used = (used + 0x50 + 255) & ~255ull;
                CHECK(used < kPart);
                shot[{w, p}] = x;
                if (w != twin) put(x);
            }
        }
        // (the characters' depth, a part of each at a time as the game sorts them; once the camera is known, the same into another target for their colour)
        const auto draw = [&](const Part& x, int pass) {
            SkinnedDraw k;
            k.depth = pass ? &other : &scene;
            k.vbuf = vbuf(x.who, x.part), k.vsize = 0x400, k.stride = 32, k.ibuf = k.vbuf + 0x200, k.itype = 1, k.count = 30 + x.part;
            k.sets = 1, k.weights[0] = 12, k.joints[0] = 16;
            k.bones = x.bones_at, k.bones_size = x.bones.size() * 4, k.object = x.object_at, k.object_size = 0x50, k.program = 11 + (uint64_t)pass;
            temporal_note_skinned_draw(k);
        };
        State& s = st();
        // (in some frames a smaller picture had a camera first: the scene's characters, drawn before the scene's camera is known, count all the same)
        if (n % 3 == 1) s.cam_depth = &small, s.cam_taken = camera_word(frame_no, 1280 * 720);
        for (int pass = 0; pass < 2; pass++) {
            for (int p = 0; p < parts; p++)
                for (int w = 0; w < twin; w++)
                    if (here[w]) draw(shot[{w, p}], pass);
            if (!pass) {
                const size_t noted = s.skins.size();
                s.cam_depth = &scene, s.cam_taken = camera_word(frame_no, 2560 * 1440);
                CHECK(noted == s.skins.size() && s.actors[s.actors_at].palettes.size() <= (live ? 0u : (size_t)people + 4 * parts) + (unread > 0 ? 1000 : 0));
            }
            if (here[twin])
                for (int p = 0; p < parts; p++) {
                    if (!p) for (int q = 0; q < parts; q++) put(shot[{twin, q}]);
                    draw(shot[{twin, p}], pass);
                }
            if (here[first_twin]) for (int q = 0; q < parts; q++) put(shot[{first_twin, q}]);   // (and back for the other pass)
        }
        // (by the chip the poses come from memory as it is at the upscale: twins are beyond that way, as they always were)
        const auto known = [&, here](int w) { return !(steady && w >= first_twin); };
        // (the frame before's poses are the ones it had: a cut in the middle of the run has none)
        const bool history = n != 90;
        auto found = std::make_shared<std::map<std::pair<int, int>, int>>();
        const auto town = std::make_shared<Shot>(shot), town_before = std::make_shared<Shot>(before_shot);
        drawn = [=, &checked](const dlss_actor::Push& p, uint32_t count) {
            const uint64_t guest_at = (uint64_t)(uintptr_t)mem(guest).b.data();
            const uint64_t v = p.vertices - guest_at + kGuest;
            CHECK(p.origins[0] % 16 == 0 && p.bones[0] % 16 == 0);
            float origin[3];
            std::memcpy(origin, (const void*)(uintptr_t)p.origins[0], 12);
            const Part* mine = nullptr;   // (who it is: nobody else stands there)
            for (const auto& [who, x] : *town)
                if (!std::memcmp(origin, x.origin, 12) && vbuf(x.who, x.part) == v) mine = &x;
            CHECK(mine);
            checked++;
            (*found)[{mine->who, mine->part}]++;
            if (!known(mine->who)) return;
            CHECK(!std::memcmp((const void*)(uintptr_t)p.bones[0], mine->bones.data(), mine->nbones * 48));
            CHECK(p.nbones == mine->nbones && count == 30u + (uint32_t)mine->part && p.stride == 8);
            const auto was = town_before->find({mine->who, mine->part});
            CHECK(was != town_before->end());
            CHECK(!std::memcmp((const void*)(uintptr_t)p.origins[1], was->second.origin, 12));
            CHECK(!std::memcmp((const void*)(uintptr_t)p.bones[1], was->second.bones.data(), mine->nbones * 48));
        };
        copies_recorded = 0;
        cam.frame = frame_no;
        const int got = actor_motion(VK_NULL_HANDLE, cam, before, 2560, 1440, VK_NULL_HANDLE, history, frame_no - 1);
        int both = 0;
        for (const auto& [who, x] : shot) both += history && before_shot.count(who);
        CHECK(got == both || (unread > 0 && got > both / 2 && got < both));   // (a pose not read at its draw has no place, and may find nobody to pair with)
        if (!steady) CHECK(copies_recorded == 1);   // (every pose in one go)
        expected += (uint64_t)got;
        recording.push_back([=] { CHECK((int)found->size() == got); });   // (each of them had its motion, none another's)
        flight.push_back(std::move(recording)), recording.clear();
        if (flight.size() > 3) {
            for (auto& f : flight.front()) f();
            flight.pop_front();
        }
        before_shot = shot;
    }
    for (auto& r : flight) for (auto& f : r) f();
    CHECK(checked == expected && checked > 20000);
    std::printf("%llu characters' parts drawn into the motion, each with its own two poses\n", (unsigned long long)checked);
    return 0;
}
