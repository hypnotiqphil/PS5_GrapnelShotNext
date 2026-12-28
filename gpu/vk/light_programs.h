// SPDX-License-Identifier: GPL-3.0-or-later
// (Grapnel Shot Next, 2026-12-28) The kept programs without their code, in a small file beside the program cache.
//
// Why. The PS5's disk gives a title about 90 MB a second (its 96 MB start image: 1.1 s with nothing else reading), and the programs a
// save's loading makes were read whole, 200 KB each: 995 MB by the first picture, beside the game's own files. A small read then
// waits behind the large ones, 8 to 17 ms, now and then 75; about 100 programs were still in the queue when the first picture came,
// and the thread drawing it read them itself: 0.7 to 1.4 s of a picture of 1.6 to 2.9 s. Nearly all of those bytes are SPIR-V
// that nobody looks at: the driver's cache has the finished pipelines, and knows a module by the hash of its words
// (VK_EXT_shader_module_identifier).
//
// So this file has of every record of the program cache what is not code: its head, each stage's c1 and descriptors as they lie
// there, and for the code its place in the program cache, its driver's identifier and the three counts taken from it (vk_shader.h
// Stage). A PC makes it from the finished program cache (vk_progcache.cpp program_cache_light_make); a start that finds it reads a
// program's code only for a pipeline that the driver has to compile. A record it does not name, or that does not read, is read
// whole from the program cache, as before; a program cache written on with new programs keeps it good for the old ones.
//
// The file: a head, a dictionary (sampled records: they are much alike), the index, then one zstd frame a record, in the program
// cache's order. Good for one program cache (its stamp, and each record's key and place) and one kind of identifier.
// Nothing of Vulkan here: tests/test_light_programs.py runs it alone.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "zstd.h"

namespace light_programs {

constexpr uint32_t kMagic = 0x504C4E47, kVersion = 1;   // ("GNLP")
constexpr size_t kUuid = 16;
constexpr uint32_t kMostPlain = 32u << 20;   // (a record's bytes unpacked: the largest of the game has 60 KB)

struct Head {
    uint32_t magic = kMagic, version = kVersion;
    uint64_t stamp = 0;
    uint8_t uuid[kUuid]{};   // (whose identifiers these are: shaderModuleIdentifierAlgorithmUUID)
    uint64_t records = 0, dict = 0, data = 0;   // (how many; the dictionary's and the frames' bytes)
    uint64_t sum = 0;                           // (of the dictionary and the index)
};
static_assert(sizeof(Head) == 64);
struct Entry {
    uint64_t key = 0;
    int64_t at = 0;   // (the record's place in the program cache: DiskRecord::at)
    uint32_t stored = 0, plain = 0;
};
static_assert(sizeof(Entry) == 24);

inline uint64_t sum_of(const void* d, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
    const uint8_t* p = (const uint8_t*)d;
    for (; n >= 8; n -= 8, p += 8) {
        uint64_t w;
        std::memcpy(&w, p, 8);
        h = (h ^ w) * 0x100000001b3ull, h ^= h >> 29;
    }
    for (; n; n--) h = (h ^ *p++) * 0x100000001b3ull;
    return h;
}

class File {
public:
    File() = default;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() {
        if (dict_) ZSTD_freeDDict(dict_);
    }
    /// The file read whole. nullptr: it is good; else why not, in words for the log. `place` gives the frames' room (none: the heap)
    const char* open(const std::string& path, uint64_t stamp, const uint8_t uuid[kUuid], uint8_t* (*place)(size_t) = nullptr) {
        FILE* const f = std::fopen(path.c_str(), "rb");
        if (!f) return "there is none";
        const char* const why = read(f, stamp, uuid, place);
        std::fclose(f);
        if (why) index_.clear(), at_.clear();
        return why;
    }
    size_t size() const { return index_.size(); }
    uint64_t bytes() const { return at_.empty() ? 0 : at_.back(); }
    uint32_t stored(size_t n) const { return n < index_.size() ? index_[n].stored : 0; }
    /// Whether record n is the program cache's record of key at at
    bool names(size_t n, uint64_t key, int64_t at) const { return n < index_.size() && index_[n].key == key && index_[n].at == at; }
    /// Record n unpacked into out. False: it does not read
    bool read(size_t n, std::vector<uint8_t>& out) const {
        if (n >= index_.size() || !index_[n].stored) return false;   // (stored 0: a record that is not to be read so)
        out.resize(index_[n].plain);
        struct Free {
            void operator()(ZSTD_DCtx* c) const { ZSTD_freeDCtx(c); }
        };
        thread_local std::unique_ptr<ZSTD_DCtx, Free> ctx(ZSTD_createDCtx());
        if (!ctx) return false;
        const size_t got = ZSTD_decompress_usingDDict(ctx.get(), out.data(), out.size(), data_ + at_[n], index_[n].stored, dict_);
        return !ZSTD_isError(got) && got == out.size();
    }

private:
    const char* read(FILE* f, uint64_t stamp, const uint8_t uuid[kUuid], uint8_t* (*place)(size_t)) {
        Head h;
        if (std::fread(&h, 1, sizeof h, f) != sizeof h || h.magic != kMagic) return "it is not one";
        if (h.version != kVersion) return "it is of another version";
        if (h.stamp != stamp) return "it belongs to another program cache";
        if (std::memcmp(h.uuid, uuid, kUuid)) return "its identifiers are another driver's";
        if (!h.records || h.records > (1u << 24) || h.dict > kMostPlain || h.data > (4ull << 30)) return "its head is damaged";
        std::vector<uint8_t> dict((size_t)h.dict);
        index_.resize((size_t)h.records);
        if ((h.dict && std::fread(dict.data(), 1, dict.size(), f) != dict.size()) ||
            std::fread(index_.data(), sizeof(Entry), index_.size(), f) != index_.size())
            return "it is cut short";
        if (sum_of(index_.data(), index_.size() * sizeof(Entry), sum_of(dict.data(), dict.size())) != h.sum) return "its index is damaged";
        at_.resize(index_.size() + 1);
        for (size_t i = 0; i < index_.size(); i++) {
            if (index_[i].plain > kMostPlain) return "its index is damaged";
            at_[i + 1] = at_[i] + index_[i].stored;
        }
        if (at_.back() != h.data) return "its index is damaged";
        if (uint8_t* const room = place ? place((size_t)h.data) : nullptr) data_ = room;
        else own_.resize((size_t)h.data), data_ = own_.data();
        if (std::fread(const_cast<uint8_t*>(data_), 1, (size_t)h.data, f) != h.data) return "it is cut short";
        dict_ = ZSTD_createDDict(dict.data(), dict.size());
        return dict_ ? nullptr : "no memory for its dictionary";
    }
    std::vector<Entry> index_;
    std::vector<uint64_t> at_;   // (each frame's place in the data, and the end)
    std::vector<uint8_t> own_;
    const uint8_t* data_ = nullptr;
    ZSTD_DDict* dict_ = nullptr;
};

/// The dictionary: evenly picked records one after the other, as many as fit. (Its bytes are taken as they are: zstd's trainer
/// is not in every build of it)
inline std::vector<uint8_t> dictionary(const std::vector<std::vector<uint8_t>>& picked, size_t most = 256u << 10) {
    std::vector<uint8_t> d;
    for (const auto& p : picked) {
        if (d.size() + p.size() > most) continue;
        d.insert(d.end(), p.begin(), p.end());
    }
    return d;
}

/// One record packed (each thread with a context of its own), with a checksum of what it holds: a frame damaged on its way to the
/// console does not read, and its record is read whole. Empty: it did not pack
inline std::vector<uint8_t> pack(ZSTD_CCtx* ctx, const ZSTD_CDict* dict, const std::vector<uint8_t>& plain) {
    std::vector<uint8_t> out(ZSTD_compressBound(plain.size()));
    ZSTD_CCtx_reset(ctx, ZSTD_reset_session_and_parameters);
    if (ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_checksumFlag, 1)) || ZSTD_isError(ZSTD_CCtx_refCDict(ctx, dict))) return {};
    const size_t n = ZSTD_compress2(ctx, out.data(), out.size(), plain.data(), plain.size());
    if (ZSTD_isError(n)) return {};
    out.resize(n);
    out.shrink_to_fit();
    return out;
}

/// The whole file, under a name of its own first: a start finds a whole one or none
inline bool write(const std::string& path, uint64_t stamp, const uint8_t uuid[kUuid], const std::vector<uint8_t>& dict,
                  std::vector<Entry>& index, const std::vector<std::vector<uint8_t>>& frames) {
    Head h;
    h.stamp = stamp, h.records = index.size(), h.dict = dict.size();
    std::memcpy(h.uuid, uuid, kUuid);
    for (size_t i = 0; i < index.size(); i++) index[i].stored = (uint32_t)frames[i].size(), h.data += frames[i].size();
    h.sum = sum_of(index.data(), index.size() * sizeof(Entry), sum_of(dict.data(), dict.size()));
    const std::string fresh = path + ".new";
    FILE* const f = std::fopen(fresh.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(&h, 1, sizeof h, f) == sizeof h && std::fwrite(dict.data(), 1, dict.size(), f) == dict.size() &&
              std::fwrite(index.data(), sizeof(Entry), index.size(), f) == index.size();
    for (const auto& p : frames) ok = ok && std::fwrite(p.data(), 1, p.size(), f) == p.size();
    ok = std::fclose(f) == 0 && ok;
    std::remove(path.c_str());
    ok = ok && std::rename(fresh.c_str(), path.c_str()) == 0;
    if (!ok) std::remove(fresh.c_str());
    return ok;
}

}   // namespace light_programs
