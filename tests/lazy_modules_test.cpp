// The console's packed shader modules (gpu/vk/vk_progcache.cpp "Lazy shader modules", cut from the source by
// tests/test_lazy_modules.py) on a stand-in driver that keeps every module it made and stops the test at a handle it did not
// make: a stand-in must never reach it. The packing is the renderer's own zstd.
//   lazy_modules_test on | off | nothing
#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <cerrno>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../gpu/vk/compat/longshot_env.h"
#include "../gpu/vk/pack_store.h"
#include "../gpu/vk/light_programs.h"
#include "zstd.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)
#define VKAPI_ATTR
#define VKAPI_CALL
#define VK_NULL_HANDLE nullptr
#define VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT 32u
constexpr uint32_t VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT = 0x100, VK_PIPELINE_CREATE_LIBRARY_BIT_KHR = 0x800;

using VkDevice = struct VkDevice_T*;
using VkShaderModule = struct VkShaderModule_T*;
using VkPipelineCache = struct VkPipelineCache_T*;
using VkPipeline = struct VkPipeline_T*;
struct VkAllocationCallbacks;
enum VkResult { VK_SUCCESS = 0, VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_UNKNOWN = -13, VK_PIPELINE_COMPILE_REQUIRED = 1000297000 };
enum VkStructureType { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO = 16, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT = 1000462002 };
struct VkPipelineShaderStageModuleIdentifierCreateInfoEXT {
    VkStructureType sType{};
    const void* pNext = nullptr;
    uint32_t identifierSize = 0;
    const uint8_t* pIdentifier = nullptr;
};
struct VkShaderModuleCreateInfo {
    VkStructureType sType{};
    size_t codeSize = 0;
    const uint32_t* pCode = nullptr;
};
struct VkPipelineShaderStageCreateInfo {
    const void* pNext = nullptr;
    int stage = 0;
    VkShaderModule module = nullptr;
    const char* pName = nullptr;
};
struct VkGraphicsPipelineCreateInfo {
    uint32_t flags = 0, stageCount = 0;
    const VkPipelineShaderStageCreateInfo* pStages = nullptr;
    int layout = 0;
};
struct VkComputePipelineCreateInfo {
    uint32_t flags = 0;
    VkPipelineShaderStageCreateInfo stage;
    int layout = 0;
};
using PFN_vkCreateShaderModule = VkResult (*)(VkDevice, const VkShaderModuleCreateInfo*, const VkAllocationCallbacks*, VkShaderModule*);
using PFN_vkDestroyShaderModule = void (*)(VkDevice, VkShaderModule, const VkAllocationCallbacks*);
using PFN_vkCreateGraphicsPipelines = VkResult (*)(VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo*,
                                                   const VkAllocationCallbacks*, VkPipeline*);
using PFN_vkCreateComputePipelines = VkResult (*)(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*,
                                                  const VkAllocationCallbacks*, VkPipeline*);

// ---- the driver ----
std::mutex drv_mu;
std::map<VkShaderModule, std::vector<uint32_t>> drv_modules;   // (alive)
struct Built {
    uint32_t flags;
    int layout;
    std::vector<std::vector<uint32_t>> code;
};
std::vector<Built> drv_built;
uintptr_t drv_next = 0x1000;
int drv_made = 0, drv_refuse_module_after = -1;
// (its cache: the code it has finished pipelines of, by the modules' identifiers; here their first word again and again)
std::map<std::vector<uint8_t>, std::vector<uint32_t>> drv_cache;
int drv_by_id = 0;   // (the pipelines asked for by identifiers alone)
std::vector<uint8_t> id_of(const std::vector<uint32_t>& code) {
    std::vector<uint8_t> id(32);
    uint64_t h = 14695981039346656037ull;
    for (const uint32_t w : code) h = (h ^ w) * 1099511628211ull;
    for (int i = 0; i < 32; i++) id[(size_t)i] = (uint8_t)(h >> (i % 8 * 8)) ^ (uint8_t)i;
    return id;
}
VkResult drv_answer = VK_SUCCESS;
VkResult drv_create_module(VkDevice, const VkShaderModuleCreateInfo* ci, const VkAllocationCallbacks*, VkShaderModule* out) {
    std::lock_guard lk(drv_mu);
    CHECK(ci->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO && ci->codeSize % 4 == 0 && ci->pCode);
    if (drv_refuse_module_after == 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (drv_refuse_module_after > 0) drv_refuse_module_after--;
    *out = reinterpret_cast<VkShaderModule>(drv_next += 16);
    drv_modules[*out].assign(ci->pCode, ci->pCode + ci->codeSize / 4);
    drv_made++;
    return VK_SUCCESS;
}
void drv_destroy_module(VkDevice, VkShaderModule m, const VkAllocationCallbacks*) {
    std::lock_guard lk(drv_mu);
    if (m) CHECK(drv_modules.erase(m) == 1);
}
std::vector<uint32_t> drv_code(VkShaderModule m) {   // (drv_mu held) a handle it did not make: a crash in a real one
    const auto it = drv_modules.find(m);
    CHECK(it != drv_modules.end());
    return it->second;
}
/// Stages with no module: each has to name one by its identifier, and the call may not ask for a compile. Null: such a call's answer is
/// that there is nothing of it in the cache
bool drv_named(const VkPipelineShaderStageCreateInfo* st, uint32_t n, uint32_t flags, Built& b, bool* cold) {
    if (!n || st[0].module) return false;
    drv_by_id++, *cold = false;
    CHECK(flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
    for (uint32_t k = 0; k < n; k++) {
        const auto* id = (const VkPipelineShaderStageModuleIdentifierCreateInfoEXT*)st[k].pNext;
        CHECK(!st[k].module && id && id->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT && id->identifierSize == 32);
        CHECK(id->pNext == (const void*)(uintptr_t)st[k].stage);   // (what the stage had there, still there: the test's own mark)
        const auto it = drv_cache.find(std::vector<uint8_t>(id->pIdentifier, id->pIdentifier + 32));
        if (it == drv_cache.end()) *cold = true;
        else b.code.push_back(it->second);
    }
    return true;
}
VkResult drv_graphics(VkDevice, VkPipelineCache, uint32_t n, const VkGraphicsPipelineCreateInfo* ci, const VkAllocationCallbacks*,
                      VkPipeline* out) {
    std::lock_guard lk(drv_mu);
    bool cold = false;
    if (Built b{ci[0].flags, ci[0].layout, {}}; n == 1 && drv_named(ci[0].pStages, ci[0].stageCount, ci[0].flags, b, &cold)) {
        if (cold) return *out = nullptr, VK_PIPELINE_COMPILE_REQUIRED;
        drv_built.push_back(std::move(b));
        return *out = reinterpret_cast<VkPipeline>(drv_built.size()), VK_SUCCESS;
    }
    for (uint32_t i = 0; i < n; i++) {
        Built b{ci[i].flags, ci[i].layout, {}};
        for (uint32_t k = 0; k < ci[i].stageCount; k++) b.code.push_back(drv_code(ci[i].pStages[k].module));
        drv_built.push_back(std::move(b));
        out[i] = drv_answer == VK_SUCCESS ? reinterpret_cast<VkPipeline>(drv_built.size()) : nullptr;
    }
    return drv_answer;
}
VkResult drv_compute(VkDevice, VkPipelineCache, uint32_t n, const VkComputePipelineCreateInfo* ci, const VkAllocationCallbacks*,
                     VkPipeline* out) {
    std::lock_guard lk(drv_mu);
    bool cold = false;
    if (Built b{ci[0].flags, ci[0].layout, {}}; n == 1 && drv_named(&ci[0].stage, 1, ci[0].flags, b, &cold)) {
        if (cold) return *out = nullptr, VK_PIPELINE_COMPILE_REQUIRED;
        drv_built.push_back(std::move(b));
        return *out = reinterpret_cast<VkPipeline>(drv_built.size()), VK_SUCCESS;
    }
    for (uint32_t i = 0; i < n; i++) {
        drv_built.push_back({ci[i].flags, ci[i].layout, {drv_code(ci[i].stage.module)}});
        out[i] = drv_answer == VK_SUCCESS ? reinterpret_cast<VkPipeline>(drv_built.size()) : nullptr;
    }
    return drv_answer;
}
size_t drv_alive() {
    std::lock_guard lk(drv_mu);
    return drv_modules.size();
}

namespace vkx {
PFN_vkCreateShaderModule vkCreateShaderModule = drv_create_module;
PFN_vkDestroyShaderModule vkDestroyShaderModule = drv_destroy_module;
PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines = drv_graphics;
PFN_vkCreateComputePipelines vkCreateComputePipelines = drv_compute;
}

namespace mkwvk {
using vkx::vkDestroyShaderModule;   // (as the renderer calls it: the loaded pointers)
struct {
    VkDevice device = nullptr;
    struct {
        bool pipelineCreationCacheControl = true;
    } vk13;
} dev;
std::string disk_path;
#include "light_counts.inc"
std::string told;
template <class... A> void logf(const char* f, A... a) {
    char line[2048];
    if constexpr (sizeof...(a) == 0) snprintf(line, sizeof line, "%s", f);
    else snprintf(line, sizeof line, f, a...);
    told += line, told += "\n";
}
struct PackedSpirv;
struct Stage {   // (vk_shader.h's, as far as this goes)
    VkShaderModule module = nullptr;
    std::shared_ptr<const PackedSpirv> packed;
};
uint64_t faulted = 0;
bool driver_faulted_program(uint64_t key) { return key == faulted; }
VkShaderModule make_module(const std::vector<uint32_t>& spirv, uint64_t key, bool*) {
    if (driver_faulted_program(key) || spirv.empty()) return nullptr;
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, spirv.size() * 4, spirv.data()};
    VkShaderModule m = nullptr;
    vkx::vkCreateShaderModule(dev.device, &ci, nullptr, &m);
    return m;
}
bool drop_loaded_modules_on() { return true; }
int64_t program_cache_remade() { return 0; }
#include "lazy_modules.inc"

bool tagged(VkShaderModule m) { return ((uintptr_t)m & 1) != 0; }
std::vector<uint32_t> spirv(uint32_t seed, size_t words) {   // (as SPIR-V packs: small numbers, much the same)
    std::vector<uint32_t> v(words);
    for (size_t i = 0; i < words; i++) v[i] = (uint32_t)(i % 17) << 16 | ((seed * 2654435761u + (uint32_t)i / 5) & 0x3FF);
    v[0] = 0x07230203;
    return v;
}
VkPipelineShaderStageCreateInfo stage_of(const Stage& st, int which) {
    VkPipelineShaderStageCreateInfo si;
    si.stage = which, si.module = st.module, si.pName = "main";
    return si;
}
VkPipeline build(const std::vector<VkPipelineShaderStageCreateInfo>& st, VkResult* r = nullptr) {
    VkGraphicsPipelineCreateInfo ci;
    ci.flags = 7, ci.layout = 42, ci.stageCount = (uint32_t)st.size(), ci.pStages = st.data();
    VkPipeline out = reinterpret_cast<VkPipeline>(99);
    const VkResult got = vkx::vkCreateGraphicsPipelines(dev.device, nullptr, 1, &ci, nullptr, &out);
    if (r) *r = got;
    return out;
}
}   // namespace mkwvk

namespace mkwvk {
/// A stage whose code is left where the program cache has it, as program_from_light makes them
void far_stage(Stage& st, const std::vector<uint32_t>& code, int64_t at) {
    auto far = std::make_shared<PackedSpirv>();
    far->words = code.size(), far->key = 5, far->far_at = at, far->id_n = 32;
    const auto id = id_of(code);
    std::copy(id.begin(), id.end(), far->id);
    st.module = reinterpret_cast<VkShaderModule>((uintptr_t)far.get() | 1);
    st.packed = std::move(far);
}
VkResult build_as(const std::vector<VkPipelineShaderStageCreateInfo>& st, uint32_t flags, VkPipeline* out) {
    VkGraphicsPipelineCreateInfo ci;
    ci.flags = flags, ci.layout = 42, ci.stageCount = (uint32_t)st.size(), ci.pStages = st.data();
    *out = reinterpret_cast<VkPipeline>(99);
    return vkx::vkCreateGraphicsPipelines(dev.device, nullptr, 1, &ci, nullptr, out);
}
/// (Grapnel Shot Next) Programs read without their code: a pipeline that the driver's cache has is made by the modules' identifiers, with
/// nothing read and no module made; one it has not is told to a caller who only asks, and made of the code, read then, for one who wants it
void without_code() {
    const std::vector<uint32_t> vs = spirv(11, 20000), fs = spirv(12, 9000), cs = spirv(13, 30000);
    constexpr uint32_t ask = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, lib = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    disk_path = "far.bin";
    FILE* const f = std::fopen(disk_path.c_str(), "wb");
    CHECK(f && std::fwrite("something before it", 1, 19, f) == 19);
    const auto add = [&](const std::vector<uint32_t>& c) {
        const long at = std::ftell(f);
        CHECK(std::fwrite(c.data(), 4, c.size(), f) == c.size());
        return (int64_t)at;
    };
    Stage v, p, c;
    far_stage(v, vs, add(vs)), far_stage(p, fs, add(fs)), far_stage(c, cs, add(cs));
    CHECK(std::fclose(f) == 0);
    std::vector<VkPipelineShaderStageCreateInfo> st{stage_of(v, 1), stage_of(p, 2)};
    for (auto& s : st) s.pNext = (const void*)(uintptr_t)s.stage;
    const int made = drv_made;
    VkPipeline out;
    // in no cache, and only the caches are asked: told so, nothing read
    CHECK(build_as(st, 7 | ask, &out) == VK_PIPELINE_COMPILE_REQUIRED && !out && light_code_n == 0 && drv_made == made && light_cold == 1);
    // in no cache, and wanted: its code read, the call the caller's own
    CHECK(build_as(st, 7, &out) == VK_SUCCESS && out && light_code_n == 2 && drv_made == made + 2 && drv_alive() == 0);
    CHECK(drv_built.back().code[0] == vs && drv_built.back().code[1] == fs && drv_built.back().flags == 7 && drv_built.back().layout == 42);
    CHECK(light_code_bytes == (int64_t)(vs.size() + fs.size()) * 4 && light_pipes == 0);
    // one of the two is known: not the pipeline, all the same
    drv_cache[id_of(vs)] = vs;
    CHECK(build_as(st, 7 | ask, &out) == VK_PIPELINE_COMPILE_REQUIRED && !out && light_code_n == 2);
    // both: made, for either caller, and nothing read
    drv_cache[id_of(fs)] = fs;
    for (const uint32_t flags : {7u, 7u | ask}) {
        const int by = drv_by_id;
        CHECK(build_as(st, flags, &out) == VK_SUCCESS && out && drv_by_id == by + 1 && drv_built.back().layout == 42);
        CHECK(drv_built.back().code[0] == vs && drv_built.back().code[1] == fs && light_code_n == 2 && drv_made == made + 2);
    }
    CHECK(light_pipes == 2 && st[0].module == v.module && st[1].module == p.module && st[0].pNext == (const void*)1);
    // a pipeline library, or a driver that cannot be asked without a compile: of the code, as before
    const int by = drv_by_id;
    CHECK(build_as(st, 7 | lib, &out) == VK_SUCCESS && drv_built.back().flags == (7 | lib) && light_code_n == 4 && drv_by_id == by);
    dev.vk13.pipelineCreationCacheControl = false;
    CHECK(build_as(st, 7, &out) == VK_SUCCESS && light_code_n == 6 && drv_by_id == by);
    dev.vk13.pipelineCreationCacheControl = true;
    // beside a stage that has its code here: both are made modules of
    Stage near;
    near.module = stage_module(near, fs, 5);
    CHECK(build({stage_of(v, 1), stage_of(near, 2)}) && drv_built.back().code[0] == vs && drv_built.back().code[1] == fs && drv_by_id == by);
    // a compute program's
    VkComputePipelineCreateInfo ci;
    ci.stage = stage_of(c, 4), ci.stage.pNext = (const void*)4, ci.layout = 9, ci.flags = ask;
    const int64_t read = light_code_n;
    CHECK(vkx::vkCreateComputePipelines(dev.device, nullptr, 1, &ci, nullptr, &out) == VK_PIPELINE_COMPILE_REQUIRED && !out && light_code_n == read);
    ci.flags = 0;
    CHECK(vkx::vkCreateComputePipelines(dev.device, nullptr, 1, &ci, nullptr, &out) == VK_SUCCESS && out && light_code_n == read + 1);
    CHECK(drv_built.back().code[0] == cs && drv_built.back().flags == 0 && drv_built.back().layout == 9 && drv_alive() == 0);
    drv_cache[id_of(cs)] = cs;
    CHECK(vkx::vkCreateComputePipelines(dev.device, nullptr, 1, &ci, nullptr, &out) == VK_SUCCESS && out && light_code_n == read + 1);
    // several at once, with and without a cache's answer
    drv_cache.erase(id_of(fs));
    std::vector<std::thread> builders;
    for (int t = 0; t < 4; t++)
        builders.emplace_back([&] {
            for (int i = 0; i < 25; i++) {
                VkPipeline mine;
                CHECK(build_as(st, 7, &mine) == VK_SUCCESS && mine);
            }
        });
    for (auto& t : builders) t.join();
    CHECK(drv_alive() == 0 && light_code_failed == 0 && light_code_n == read + 1 + 200);
    // a code that is not there: no pipeline, and the driver is not given half of one
    Stage lost;
    far_stage(lost, spirv(14, 500), 1 << 30);
    const size_t asked = drv_built.size();
    CHECK(build_as({stage_of(lost, 0)}, 7, &out) == VK_ERROR_OUT_OF_HOST_MEMORY && !out && light_code_failed == 1 && drv_built.size() == asked);
    // let go: a stand-in is nothing of the driver's, and there is nothing to give back
    const std::weak_ptr<const PackedSpirv> had = v.packed;
    stage_module_drop(v);
    CHECK(!v.module && !v.packed && drv_alive() == 0);
    vkDestroyShaderModule(dev.device, c.module, nullptr);
    light = new light_programs::File;
    told.clear();
    lazy_modules_report();
    CHECK(told.find("vk: programs without their code: ") != std::string::npos);
    std::printf("without their code: %d pipelines by identifiers alone, %lld stages read\n", (int)light_pipes, (long long)light_code_n);
}
}   // namespace mkwvk

int main(int argc, char** argv) {
    using namespace mkwvk;
    const std::string mode = argc > 1 ? argv[1] : "";
    const std::vector<uint32_t> vs = spirv(1, 30000), fs = spirv(2, 12000), cs = spirv(3, 50000);
    // before the install (the original tree never called it: the driver was given stand-ins): the driver's own modules
    {
        Stage st;
        st.module = stage_module(st, vs, 1);
        CHECK(st.module && !tagged(st.module) && !st.packed && drv_alive() == 1);
        stage_module_drop(st);
        CHECK(!st.module && drv_alive() == 0);
    }
    lazy_modules_install();
    if (mode != "on") {   // (off by its switch, or not asked for on a PC: as before)
        Stage st;
        st.module = stage_module(st, vs, 1);
        CHECK(st.module && !tagged(st.module) && !st.packed && drv_alive() == 1);
        CHECK(build({stage_of(st, 1)}) && drv_built.back().code[0] == vs && drv_alive() == 1);
        stage_module_drop(st);
        CHECK(!st.module && drv_alive() == 0 && !lazy_modules_on());
        told.clear();
        lazy_modules_report();
        CHECK(told.empty());
        std::printf("off\n");
        return 0;
    }
    CHECK(lazy_modules_on() && told.find("vk: lazy shader modules (Longshot Oberon's)") != std::string::npos);
    lazy_modules_install();   // (once: a second one would put the wrappers over themselves)
    drv_made = 0;
    // a stage read from the cache: packed, nothing asked of the driver
    Stage v, f, c;
    v.module = stage_module(v, vs, 1), f.module = stage_module(f, fs, 1), c.module = stage_module(c, cs, 2);
    CHECK(tagged(v.module) && tagged(f.module) && tagged(c.module) && v.packed && f.packed && c.packed);
    CHECK(drv_made == 0 && drv_alive() == 0);
    CHECK(v.packed->words == vs.size() && v.packed->stored < vs.size() * 4 / 2);
    // (in the heap at its exact size, or in the store, RX_VK_PACK_FLEX=1, and then not in the heap)
    const bool flex = getenv("RX_VK_PACK_FLEX") && !strcmp(getenv("RX_VK_PACK_FLEX"), "1");
    CHECK((packs() != nullptr) == flex);
    if (flex) CHECK(v.packed->own.empty() && v.packed->own.capacity() == 0 && packs()->stats().used >= v.packed->stored + f.packed->stored + c.packed->stored);
    else CHECK(v.packed->own.capacity() == v.packed->stored && v.packed->z == v.packed->own.data());
    // a graphics pipeline of two stand-ins: the driver sees modules of their code, gone when the call is over; the caller's are as
    // they were
    {
        std::vector<VkPipelineShaderStageCreateInfo> st{stage_of(v, 1), stage_of(f, 2)};
        CHECK(build(st) && drv_built.back().code[0] == vs && drv_built.back().code[1] == fs);
        CHECK(drv_built.back().flags == 7 && drv_built.back().layout == 42);
        CHECK(st[0].module == v.module && st[1].module == f.module && drv_alive() == 0 && drv_made == 2);
    }
    // one of a stand-in and a module of the driver's (a program translated here): the driver's stays
    Stage own;
    own.module = make_module(fs, 3, nullptr);
    CHECK(build({stage_of(v, 1), stage_of(own, 2)}) && drv_built.back().code[1] == fs && drv_alive() == 1);
    // two compute pipelines in a call, and the answer "not in a cache": handed on, the modules gone all the same
    {
        VkComputePipelineCreateInfo ci[2];
        ci[0].stage = stage_of(c, 4), ci[1].stage = stage_of(own, 4), ci[0].layout = 5, ci[1].layout = 6;
        VkPipeline out[2]{};
        CHECK(vkx::vkCreateComputePipelines(dev.device, nullptr, 2, ci, nullptr, out) == VK_SUCCESS && out[0] && out[1]);
        CHECK(drv_built[drv_built.size() - 2].code[0] == cs && drv_built.back().code[0] == fs && drv_built.back().layout == 6);
        CHECK(ci[0].stage.module == c.module && drv_alive() == 1);
        drv_answer = VK_PIPELINE_COMPILE_REQUIRED;
        CHECK(vkx::vkCreateComputePipelines(dev.device, nullptr, 1, ci, nullptr, out) == VK_PIPELINE_COMPILE_REQUIRED && !out[0]);
        VkResult r;
        CHECK(!build({stage_of(v, 1), stage_of(f, 2)}, &r) && r == VK_PIPELINE_COMPILE_REQUIRED && drv_alive() == 1);
        drv_answer = VK_SUCCESS;
    }
    // no module to be had for the second stage: the first one's goes, the pipeline is null, the driver was not asked
    {
        const size_t asked = drv_built.size();
        drv_refuse_module_after = 1;
        VkResult r;
        CHECK(!build({stage_of(v, 1), stage_of(f, 2)}, &r) && r == VK_ERROR_OUT_OF_HOST_MEMORY);
        VkComputePipelineCreateInfo ci;
        ci.stage = stage_of(c, 4);
        VkPipeline out = reinterpret_cast<VkPipeline>(99);
        CHECK(vkx::vkCreateComputePipelines(dev.device, nullptr, 1, &ci, nullptr, &out) == VK_ERROR_OUT_OF_HOST_MEMORY && !out);
        CHECK(drv_built.size() == asked && drv_alive() == 1);
        drv_refuse_module_after = -1;
    }
    // a program the driver faulted on, and no code: no module, packed or not, as before
    {
        Stage st;
        faulted = 77;
        CHECK(!stage_module(st, vs, 77) && !stage_module(st, {}, 1) && !st.packed && drv_alive() == 1);
        faulted = 0;
    }
    // the driver's module destroyed by the renderer's call, a stand-in left alone by it (its packing goes with its stage)
    vkDestroyShaderModule(dev.device, own.module, nullptr);
    vkDestroyShaderModule(dev.device, c.module, nullptr);
    vkDestroyShaderModule(dev.device, nullptr, nullptr);
    CHECK(drv_alive() == 0 && c.packed);
    // let go while builds that took the stand-in are still to make their modules: each makes its own from the packing, which is
    // freed only kPackedGrace later (a second here); the address is no other stage's meanwhile
    {
        const std::vector<VkPipelineShaderStageCreateInfo> held{stage_of(v, 1), stage_of(f, 2)};
        const std::weak_ptr<const PackedSpirv> packing = v.packed;
        const auto let_go = std::chrono::steady_clock::now();
        stage_module_drop(v);
        CHECK(!v.module && !v.packed && !packing.expired());
        std::vector<std::thread> builders;
        for (int t = 0; t < 4; t++)
            builders.emplace_back([&] {
                for (int i = 0; i < 20; i++) CHECK(build(held));
            });
        for (auto& t : builders) t.join();
        CHECK(std::chrono::steady_clock::now() - let_go < std::chrono::milliseconds(900));   // (else the next check says nothing)
        lazy_modules_report();
        CHECK(!packing.expired() && drv_alive() == 0);
        std::this_thread::sleep_until(let_go + std::chrono::milliseconds(1050));
        told.clear();
        lazy_modules_report();
        CHECK(packing.expired() && told.find("vk: lazy shader modules: 3 stages read packed") != std::string::npos);
        CHECK(told.find(" 1 packings freed") != std::string::npos);
        // made again for a new state, as program_cache_complete_graphics does
        v.module = stage_module(v, vs, 1);
        CHECK(tagged(v.module) && build({stage_of(v, 1), stage_of(f, 2)}) && drv_built.back().code[0] == vs);
    }
    std::printf("on: %zu KB of SPIR-V as %zu KB; %d modules made for %zu builds, none left\n", (vs.size() + fs.size() + cs.size()) * 4 / 1024,
                (v.packed->stored + f.packed->stored + c.packed->stored) / 1024, drv_made, drv_built.size());
    CHECK((told.find("vk: the packings' own memory") != std::string::npos) == flex);
    if (flex) {   // (all of them let go: the store is whole again)
        v.packed.reset(), f.packed.reset(), c.packed.reset();
        const auto m = packs()->stats();
        CHECK(m.used == 0 && m.held == pack_store::kRegion && m.pieces == 1 && m.largest == m.held);
        std::printf("the packings had memory of their own, and all of it came back\n");
    }
    without_code();
    return 0;
}
