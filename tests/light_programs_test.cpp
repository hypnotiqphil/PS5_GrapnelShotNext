// The file of programs without their code (gpu/vk/light_programs.h), as a PC makes it and a console's start reads it: made-up
// records, the renderer's own zstd. light_programs_test <folder>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "../gpu/vk/light_programs.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

using Bytes = std::vector<uint8_t>;
static uint64_t state = 88172645463325252ull;
static uint64_t some() { return state ^= state << 13, state ^= state >> 7, state ^= state << 17; }

/// Much alike, as the records are: a common body with a few numbers of its own, of 300 bytes to 60 KB
static Bytes record(size_t i) {
    static const Bytes body = [] {
        Bytes b(60000);
        for (size_t k = 0; k < b.size(); k++) b[k] = (uint8_t)(k % 97 < 60 ? 0 : some() & 7);
        return b;
    }();
    Bytes r(body.begin(), body.begin() + (long)(i % 100 == 7 ? 50000 + i % 9999 : 300 + some() % 5000));
    for (int k = 0; k < 40; k++) r[some() % r.size()] = (uint8_t)some();
    return r;
}
static Bytes file_of(const std::string& path) {
    FILE* const f = std::fopen(path.c_str(), "rb");
    CHECK(f);
    Bytes b(20u << 20);
    b.resize(std::fread(b.data(), 1, b.size(), f));
    std::fclose(f);
    return b;
}
static void write_file(const std::string& path, const Bytes& b) {
    FILE* const f = std::fopen(path.c_str(), "wb");
    CHECK(f && (b.empty() || std::fwrite(b.data(), 1, b.size(), f) == b.size()));
    std::fclose(f);
}
static uint8_t* given = nullptr;
static size_t given_size = 0;

int main(int argc, char** argv) {
    using namespace light_programs;
    const std::string path = std::string(argc > 1 ? argv[1] : ".") + "/programs.light";
    constexpr uint64_t stamp = 0x210b33c2506bbfc5ull;
    const uint8_t uuid[kUuid] = "MESA-BLAKE3", other[kUuid] = "SOMEBODY-ELSE";
    constexpr size_t N = 1500, kOut = 1234;   // (kOut: a record that is not to be read from here)
    std::vector<Bytes> plain(N), picked;
    for (size_t i = 0; i < N; i++) plain[i] = record(i);
    for (size_t i = 0; i < 64; i++) picked.push_back(plain[i * N / 64]);
    const Bytes dict = dictionary(picked, 64u << 10);
    CHECK(!dict.empty() && dict.size() <= (64u << 10));
    ZSTD_CDict* const cdict = ZSTD_createCDict(dict.data(), dict.size(), 19);
    ZSTD_CCtx* const ctx = ZSTD_createCCtx();
    std::vector<Entry> index(N);
    std::vector<Bytes> frames(N);
    size_t whole = 0;
    int64_t at = 16;
    for (size_t i = 0; i < N; i++) {
        index[i].key = some() | 1, index[i].at = at;
        at += 16 + 200000 + (int64_t)(some() % 90000);   // (what the program cache has of it: past 4 GiB nothing changes)
        if (i > N / 2) index[i].at += 6ll << 30;
        if (i == kOut) continue;
        frames[i] = pack(ctx, cdict, plain[i]);
        CHECK(!frames[i].empty());
        index[i].plain = (uint32_t)plain[i].size(), whole += plain[i].size();
    }
    ZSTD_freeCCtx(ctx), ZSTD_freeCDict(cdict);

    File none;
    CHECK(none.open(path, stamp, uuid) && !none.size() && !none.names(0, index[0].key, index[0].at));
    write_file(path + ".new", {1, 2, 3});   // (what a run that ended while it wrote leaves: not looked at, and written over)
    CHECK(write(path, stamp, uuid, dict, index, frames));
    CHECK(!std::fopen((path + ".new").c_str(), "rb"));

    const auto right = [&](const File& f) {
        CHECK(f.size() == N);
        Bytes got;
        for (size_t i = 0; i < N; i++) {
            CHECK(f.names(i, index[i].key, index[i].at) && !f.names(i, index[i].key + 1, index[i].at) && !f.names(i, index[i].key, index[i].at + 1));
            CHECK(f.stored(i) == frames[i].size());
            if (i == kOut) CHECK(!f.read(i, got));
            else CHECK(f.read(i, got) && got == plain[i]);
        }
        CHECK(!f.names(N, index[0].key, index[0].at) && !f.read(N, got) && !f.stored(N));
    };
    File f;
    CHECK(!f.open(path, stamp, uuid));
    right(f);
    std::vector<std::thread> readers;
    for (int t = 0; t < 6; t++) readers.emplace_back([&] { right(f); });
    for (auto& t : readers) t.join();
    // the frames in room of the caller's: the same, and nothing of them in the heap
    File placed;
    CHECK(!placed.open(path, stamp, uuid, [](size_t n) { return given_size = n, given = (uint8_t*)std::malloc(n); }));
    CHECK(given && given_size == f.bytes());
    right(placed);

    // another program cache's, another driver's identifiers, another version, not one at all
    CHECK(File().open(path, stamp + 1, uuid) && File().open(path, stamp, other));
    const Bytes good = file_of(path);
    const auto refused = [&](const Bytes& b) {
        write_file(path, b);
        File x;
        const char* const why = x.open(path, stamp, uuid);
        CHECK(!why == (x.size() != 0));
        return why != nullptr;
    };
    for (const size_t k : {0, 4}) {
        Bytes b = good;
        b[k] ^= 1;
        CHECK(refused(b));
    }
    // cut short anywhere: the head, the dictionary, the index, the frames
    const size_t data = good.size() - f.bytes();
    for (const size_t n : {(size_t)0, (size_t)10, sizeof(Head), sizeof(Head) + dict.size() / 2, sizeof(Head) + dict.size(), data - 1, data, good.size() - 1})
        CHECK(refused(Bytes(good.begin(), good.begin() + (long)n)));
    // a byte of the head's numbers, the dictionary or the index changed on its way
    for (int k = 0; k < 200; k++) {
        Bytes b = good;
        const size_t where = k < 32 ? 32 + (size_t)k : sizeof(Head) + some() % (data - sizeof(Head));
        b[where] ^= (uint8_t)(1u << some() % 8);
        CHECK(refused(b));
    }
    // a byte of the frames: that record does not read, every other one does
    for (int k = 0; k < 60; k++) {
        Bytes b = good;
        b[data + some() % f.bytes()] ^= (uint8_t)(1u << some() % 8);
        write_file(path, b);
        File x;
        CHECK(!x.open(path, stamp, uuid));
        size_t bad = 0;
        Bytes got;
        for (size_t i = 0; i < N; i++)
            if (i != kOut) {
                if (!x.read(i, got)) bad++;
                else CHECK(got == plain[i]);
            }
        CHECK(bad <= 1);
    }
    std::printf("ok: %zu records, %zu KB as %zu KB\n", N, whole >> 10, good.size() >> 10);
    return 0;
}
