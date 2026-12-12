#include "trim.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

#undef min
#undef max

namespace {

using Bytes = std::vector<uint8_t>;
using u64 = uint64_t;
using i64 = int64_t;
using u32 = uint32_t;

struct Fail { std::wstring why; };
[[noreturn]] void Stop(const wchar_t* why) { throw Fail{ why }; }
[[noreturn]] void Broken() { Stop(L"파일 구조를 읽을 수 없습니다."); }

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    u64 size = 0;
    File() = default;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

struct Reader : File {
    Bytes buf;
    u64 bufAt = 0;

    explicit Reader(const std::wstring& path) {
        h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        LARGE_INTEGER s{};
        if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h, &s)) Stop(L"원본 파일을 열 수 없습니다.");
        size = static_cast<u64>(s.QuadPart);
    }

    void Direct(u64 at, uint8_t* p, size_t n) {
        if (at > size || n > size - at) Broken();
        LARGE_INTEGER m;
        m.QuadPart = static_cast<LONGLONG>(at);
        if (!SetFilePointerEx(h, m, nullptr, FILE_BEGIN)) Stop(L"원본 파일을 읽지 못했습니다.");
        while (n) {
            DWORD got = 0;
            if (!ReadFile(h, p, static_cast<DWORD>(std::min<size_t>(n, 1 << 24)), &got, nullptr) || !got) Stop(L"원본 파일을 읽지 못했습니다.");
            p += got;
            n -= got;
        }
    }

    // Small pieces come from a window of the file.
    void Read(u64 at, uint8_t* p, size_t n) {
        constexpr size_t kWindow = 1 << 15;
        if (n > kWindow / 2) return Direct(at, p, n);
        if (at > size || n > size - at) Broken();
        if (at < bufAt || at + n > bufAt + buf.size()) {
            buf.resize(static_cast<size_t>(std::min<u64>(kWindow, size - at)));
            bufAt = at;
            Direct(at, buf.data(), buf.size());
        }
        std::memcpy(p, buf.data() + (at - bufAt), n);
    }
};

struct Writer : File {
    explicit Writer(const std::wstring& path) {
        h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) Stop(L"그 위치에 파일을 만들 수 없습니다.");
    }
    void Write(const uint8_t* p, size_t n) {
        while (n) {
            DWORD put = 0;
            if (!WriteFile(h, p, static_cast<DWORD>(std::min<size_t>(n, 1 << 24)), &put, nullptr) || !put)
                Stop(GetLastError() == ERROR_DISK_FULL ? L"디스크 공간이 부족합니다." : L"파일을 쓰지 못했습니다.");
            p += put;
            n -= put;
            size += put;
        }
    }
    void Write(const Bytes& b) { Write(b.data(), b.size()); }
    void Patch(u64 at, const Bytes& b) {
        const u64 end = size;
        Seek(at);
        Write(b);
        size = end;
        Seek(end);
    }
    void Seek(u64 at) {
        LARGE_INTEGER m;
        m.QuadPart = static_cast<LONGLONG>(at);
        if (!SetFilePointerEx(h, m, nullptr, FILE_BEGIN)) Stop(L"파일을 쓰지 못했습니다.");
    }
};

// Big-endian numbers
u64 Get(const uint8_t* p, int n) {
    u64 v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}
void Set(uint8_t* p, u64 v, int n) {
    while (n--) {
        p[n] = static_cast<uint8_t>(v);
        v >>= 8;
    }
}
void Put(Bytes& b, u64 v, int n) {
    b.resize(b.size() + n);
    Set(b.data() + b.size() - n, v, n);
}

void CopyRange(Reader& in, Writer& out, u64 at, u64 n, Bytes& buf, trim::Job& job) {
    buf.resize(4 << 20);
    while (n) {
        if (job.cancel) Stop(L"");
        const size_t part = static_cast<size_t>(std::min<u64>(n, buf.size()));
        in.Direct(at, buf.data(), part);
        out.Write(buf.data(), part);
        at += part;
        n -= part;
    }
}

// ---------------------------------------------------------------------------
// MP4 / QuickTime
// ---------------------------------------------------------------------------
constexpr u32 CC(const char (&s)[5]) {
    return static_cast<u32>(static_cast<uint8_t>(s[0])) << 24 | static_cast<u32>(static_cast<uint8_t>(s[1])) << 16 |
           static_cast<u32>(static_cast<uint8_t>(s[2])) << 8 | static_cast<uint8_t>(s[3]);
}

struct Box {
    u32 type = 0;
    Bytes data;             // of a leaf
    std::vector<Box> kids;  // of a container

    Box* Find(u32 t) {
        for (Box& k : kids) if (k.type == t) return &k;
        return nullptr;
    }
    // There must be one, with at least `n` bytes if it is a leaf.
    Box& Need(u32 t, size_t n = 0) {
        Box* b = Find(t);
        if (!b || b->data.size() < n) Broken();
        return *b;
    }
};

bool IsContainer(u32 t) {
    return t == CC("moov") || t == CC("trak") || t == CC("mdia") || t == CC("minf") || t == CC("stbl") || t == CC("edts");
}

std::vector<Box> ParseBoxes(const uint8_t* p, size_t n, int depth = 0) {
    if (depth > 16) Broken();
    std::vector<Box> out;
    while (n >= 8) {
        u64 size = Get(p, 4);
        size_t head = 8;
        Box b;
        b.type = static_cast<u32>(Get(p + 4, 4));
        if (size == 1 && n >= 16) {
            size = Get(p + 8, 8);
            head = 16;
        } else if (size == 0) {
            size = n;
        }
        if (size < head || size > n) Broken();
        if (IsContainer(b.type)) b.kids = ParseBoxes(p + head, static_cast<size_t>(size) - head, depth + 1);
        else b.data.assign(p + head, p + size);
        out.push_back(std::move(b));
        p += size;
        n -= static_cast<size_t>(size);
    }
    return out;  // QuickTime may end a list with four zero bytes
}

void WriteBox(Bytes& out, const Box& b) {
    const size_t at = out.size();
    Put(out, 0, 4);
    Put(out, b.type, 4);
    out.insert(out.end(), b.data.begin(), b.data.end());
    for (const Box& k : b.kids) WriteBox(out, k);
    if (out.size() - at > 0xFFFFFFFFu) Stop(L"영상이 너무 깁니다.");
    Set(out.data() + at, out.size() - at, 4);
}

struct Sample {
    u64 index = 0, offset = 0;
    i64 dts = 0, pts = 0, shift = 0;  // shift = pts - dts
    u32 delta = 0, size = 0, entry = 1, chunk = 0;
    bool sync = true;
};

struct Chunk {
    u64 src = 0, bytes = 0, dst = 0;
    u32 samples = 0, entry = 1;
};

// A table of fixed-size records after `head` bytes, the last four of which are their count
struct Table {
    const uint8_t* p = nullptr;
    u64 count = 0;
    int record = 0;
    Table() = default;
    Table(const Box* b, size_t head, int rec) : record(rec) {
        if (!b) return;
        if (b->data.size() < head) Broken();
        count = Get(b->data.data() + head - 4, 4);
        p = b->data.data() + head;
        if (count * rec > b->data.size() - head) Broken();
    }
    u32 At(u64 i, int field = 0) const { return static_cast<u32>(Get(p + i * record + field * 4, 4)); }
};

bool IsPcm(u32 f) {
    for (const u32 t : { CC("sowt"), CC("twos"), CC("raw "), CC("NONE"), CC("in24"), CC("in32"), CC("fl32"), CC("fl64"), CC("lpcm"), CC("ulaw"), CC("alaw") })
        if (f == t) return true;
    return false;
}

using Runs = std::vector<std::pair<u32, u32>>;  // count, value

struct Track {
    Box* trak = nullptr;
    u32 handler = 0, scale = 0;
    double delay = 0;       // movie time at which the track begins, seconds
    i64 mediaStart = 0;     // media time shown then
    Table stts, ctts, stss, stsc, sizes, chunks;
    bool hasSync = false;   // else every sample is a key frame
    bool wide = false;      // 64-bit chunk offsets
    u32 fixedSize = 0;
    u64 total = 0;

    // The part to keep
    bool used = false;
    u64 first = 0, last = 0, count = 0;
    u32 skip = 0;  // of the first sample's duration
    i64 firstDts = 0, firstPts = 0, endPts = 0, length = 0;
    Runs outStts, outCtts;
    std::vector<u32> outSync, outSizes;
    std::vector<Chunk> outChunks;

    double Seconds(i64 media) const { return delay + static_cast<double>(media - mediaStart) / scale; }

    void Load(Box& t, u32 movieScale) {
        trak = &t;
        Box& mdia = t.Need(CC("mdia"));
        const Box& mdhd = mdia.Need(CC("mdhd"), 20);
        const bool v1 = mdhd.data[0] == 1;
        if (v1 && mdhd.data.size() < 32) Broken();
        scale = static_cast<u32>(Get(mdhd.data.data() + (v1 ? 20 : 12), 4));
        handler = static_cast<u32>(Get(mdia.Need(CC("hdlr"), 12).data.data() + 8, 4));
        if (!scale) Broken();

        Box& minf = mdia.Need(CC("minf"));
        Box& stbl = minf.Need(CC("stbl"));
        const Bytes& stsd = stbl.Need(CC("stsd"), 8).data;
        const u32 format = stsd.size() >= 16 ? static_cast<u32>(Get(stsd.data() + 12, 4)) : 0;
        if (format == CC("encv") || format == CC("enca") || format == CC("drmi") || format == CC("drms"))
            Stop(L"복사 방지된 영상은 자를 수 없습니다.");
        stts = Table(&stbl.Need(CC("stts")), 8, 8);
        ctts = Table(stbl.Find(CC("ctts")), 8, 8);
        hasSync = stbl.Find(CC("stss")) != nullptr;
        stss = Table(stbl.Find(CC("stss")), 8, 4);
        stsc = Table(&stbl.Need(CC("stsc")), 8, 12);
        wide = stbl.Find(CC("stco")) == nullptr;
        chunks = Table(&stbl.Need(wide ? CC("co64") : CC("stco")), 8, wide ? 8 : 4);
        const Box& stsz = stbl.Need(CC("stsz"), 12);
        fixedSize = static_cast<u32>(Get(stsz.data.data() + 4, 4));
        total = Get(stsz.data.data() + 8, 4);
        if (!fixedSize) sizes = Table(&stsz, 12, 4);
        if (handler == CC("soun") && fixedSize == 1) {  // QuickTime counts uncompressed sound this way
            if (!IsPcm(format) || stsd.size() < 44) Stop(L"이 영상의 소리 형식은 자를 수 없습니다.");
            const u64 version = Get(stsd.data() + 24, 2), channels = Get(stsd.data() + 32, 2);
            u64 bits = Get(stsd.data() + 34, 2);
            if (format == CC("ulaw") || format == CC("alaw")) bits = 8;  // files often give the decoded size, 16
            if (format == CC("in24")) bits = 24;
            if (format == CC("in32") || format == CC("fl32")) bits = 32;
            if (format == CC("fl64")) bits = 64;
            if (version == 1 && stsd.size() >= 60) fixedSize = static_cast<u32>(Get(stsd.data() + 52, 4));
            else fixedSize = version == 0 ? static_cast<u32>(channels * bits / 8) : 0;
            if (!fixedSize) Stop(L"이 영상의 소리 형식은 자를 수 없습니다.");
        }
        if (const Box* dinf = minf.Find(CC("dinf"))) {  // the media could be in other files
            for (const Box& k : ParseBoxes(dinf->data.data(), dinf->data.size())) {
                if (k.type != CC("dref") || k.data.size() < 8) continue;
                for (const Box& r : ParseBoxes(k.data.data() + 8, k.data.size() - 8))
                    if (r.data.size() >= 4 && !(r.data[3] & 1)) Stop(L"영상 데이터가 다른 파일에 있어 자를 수 없습니다.");
            }
        }
        LoadEdits(t, movieScale);
    }

    // Edit list: the start may be delayed and the first samples hidden. More than that is rare.
    void LoadEdits(Box& t, u32 movieScale) {
        Box* edts = t.Find(CC("edts"));
        const Box* elst = edts ? edts->Find(CC("elst")) : nullptr;
        if (!elst || elst->data.size() < 8) return;
        const int w = elst->data[0] == 1 ? 8 : 4;
        const Table e(elst, 8, w * 2 + 4);
        bool found = false;
        for (u64 i = 0; i < e.count; ++i) {
            const uint8_t* p = e.p + i * e.record;
            const i64 at = w == 8 ? static_cast<i64>(Get(p + w, w)) : static_cast<int32_t>(Get(p + w, w));
            if (at < 0) {
                if (!found) delay += static_cast<double>(Get(p, w)) / movieScale;
                continue;
            }
            if (found || Get(p + w * 2, 4) != 0x10000) Stop(L"속도나 순서가 편집된 영상은 자를 수 없습니다.");
            found = true;
            mediaStart = at;
        }
    }

    // Calls fn(sample) for each sample in the order of the file until it returns false.
    template <class F>
    void Walk(F fn) const {
        Sample s;
        u64 tRun = 0, cRun = 0, syncAt = 0, scRun = 0, tLeft = 0, cLeft = 0;
        if (!stsc.count) return;
        for (u64 c = 0; c < chunks.count && s.index < total; ++c) {
            while (scRun + 1 < stsc.count && stsc.At(scRun + 1) <= c + 1) ++scRun;
            const u32 n = stsc.At(scRun, 1);
            s.entry = stsc.At(scRun, 2);
            s.chunk = static_cast<u32>(c);
            s.offset = wide ? Get(chunks.p + c * 8, 8) : chunks.At(c);
            for (u32 i = 0; i < n && s.index < total; ++i) {
                while (!tLeft) {
                    if (tRun >= stts.count) return;
                    tLeft = stts.At(tRun);
                    s.delta = stts.At(tRun++, 1);
                }
                --tLeft;
                while (!cLeft && cRun < ctts.count) {
                    cLeft = ctts.At(cRun);
                    s.shift = static_cast<int32_t>(ctts.At(cRun++, 1));
                }
                if (cLeft) --cLeft;
                else s.shift = 0;
                s.pts = s.dts + s.shift;
                s.size = fixedSize ? fixedSize : sizes.At(s.index);
                while (syncAt < stss.count && stss.At(syncAt) < s.index + 1) ++syncAt;
                s.sync = !hasSync || (syncAt < stss.count && stss.At(syncAt) == s.index + 1);
                if (!fn(static_cast<const Sample&>(s))) return;
                s.offset += s.size;
                s.dts += s.delta;
                ++s.index;
            }
        }
    }

    // Begins with the last key frame shown at or before `t`.
    bool KeyFrame(double t) {
        bool found = false;
        Walk([&](const Sample& s) {
            if (!s.sync) return true;
            const bool before = Seconds(s.pts) <= t + 0.0005;
            if (found && !before) return false;
            first = s.index;
            firstDts = s.dts;
            firstPts = s.pts;
            found = true;
            return before;
        });
        return found;
    }

    // Subtitles, chapters, metadata. Not a time code, which counts from the start of its sample.
    bool IsText() const { return handler != CC("soun") && handler != CC("vide") && handler != CC("tmcd"); }

    void SampleAt(double t) {
        u32 delta = 0;
        Walk([&](const Sample& s) {
            if (s.index && Seconds(s.dts) > t) return false;
            first = s.index;
            firstDts = firstPts = s.dts;
            delta = s.delta;
            return true;
        });
        // A subtitle or a chapter can last for minutes: only what is left of it, so that the track begins with the others.
        if (!IsText()) return;
        const i64 gone = mediaStart + std::llround((t - delay) * scale) - firstDts;
        if (gone <= 0 || gone >= delta) return;
        skip = static_cast<u32>(gone);
        firstDts = firstPts = firstDts + gone;
    }

    void Select(double to) {
        Walk([&](const Sample& s) {
            if (s.index >= first && Seconds(s.pts) < to - 0.0005) {
                last = s.index;
                used = true;
            }
            return Seconds(s.dts) < to + 10;  // no picture is stored further from where it is shown
        });
        if (!used) return;
        const auto run = [](Runs& v, u32 value) {
            if (v.empty() || v.back().second != value) v.push_back({ 0, value });
            ++v.back().first;
        };
        endPts = std::numeric_limits<i64>::min();
        u32 chunk = 0, delta = 0;
        u64 next = 0;  // where the last kept sample ends in the file
        bool shifted = false;
        Walk([&](const Sample& s) {
            if (s.index < first) return true;
            if (s.index > last) return false;
            length += s.delta;
            if (hasSync && count && s.pts < firstPts) {  // shown before the key frame: needs pictures that are left out
                delta += s.delta;               // the one before lasts longer, so that the rest stays in place
                return true;
            }
            if (count++) run(outStts, delta);
            delta = s.delta - (count == 1 ? skip : 0);
            run(outCtts, static_cast<u32>(static_cast<int32_t>(s.shift)));
            shifted |= s.shift != 0;
            if (hasSync && s.sync) outSync.push_back(static_cast<u32>(count));
            if (!fixedSize) outSizes.push_back(s.size);
            if (outChunks.empty() || chunk != s.chunk || next != s.offset) {
                outChunks.emplace_back();
                outChunks.back().src = s.offset;
                outChunks.back().entry = s.entry;
            }
            chunk = s.chunk;
            next = s.offset + s.size;
            outChunks.back().bytes += s.size;
            ++outChunks.back().samples;
            endPts = std::max<i64>(endPts, s.pts + s.delta);
            return true;
        });
        run(outStts, delta);
        length -= skip;
        if (!shifted) outCtts.clear();
    }

    // Everything but the chunk offsets. Optional tables that describe single samples are left out.
    Box OutTable() const {
        Box& old = trak->Need(CC("mdia")).Need(CC("minf")).Need(CC("stbl"));
        Box out;
        out.type = CC("stbl");
        out.kids.push_back(old.Need(CC("stsd")));
        const auto leaf = [&](u32 type, u32 flags) -> Bytes& {
            out.kids.emplace_back();
            out.kids.back().type = type;
            Put(out.kids.back().data, flags, 4);
            return out.kids.back().data;
        };
        const auto runs = [&](u32 type, u32 flags, const Runs& v) {
            Bytes& d = leaf(type, flags);
            Put(d, v.size(), 4);
            for (const auto& r : v) {
                Put(d, r.first, 4);
                Put(d, r.second, 4);
            }
        };
        runs(CC("stts"), 0, outStts);
        if (!outCtts.empty()) runs(CC("ctts"), static_cast<u32>(Get(old.Need(CC("ctts"), 4).data.data(), 4)), outCtts);
        if (hasSync) {
            Bytes& d = leaf(CC("stss"), 0);
            Put(d, outSync.size(), 4);
            for (const u32 i : outSync) Put(d, i, 4);
        }
        Bytes& sc = leaf(CC("stsc"), 0);
        Put(sc, 0, 4);
        u32 n = 0;
        for (size_t i = 0; i < outChunks.size(); ++i) {
            const Chunk& c = outChunks[i];
            if (i && c.samples == outChunks[i - 1].samples && c.entry == outChunks[i - 1].entry) continue;
            Put(sc, i + 1, 4);
            Put(sc, c.samples, 4);
            Put(sc, c.entry, 4);
            ++n;
        }
        Set(sc.data() + 4, n, 4);
        Bytes& sz = leaf(CC("stsz"), 0);
        Put(sz, Get(old.Need(CC("stsz")).data.data() + 4, 4), 4);  // as it was: uncompressed QuickTime sound says 1
        Put(sz, count, 4);
        for (const u32 s : outSizes) Put(sz, s, 4);
        return out;
    }
};

// Adds quarter turns to a track's display matrix.
void TurnTrack(Bytes& tkhd, int turns) {
    uint8_t* p = tkhd.data() + (tkhd[0] == 1 ? 52 : 40);
    const auto num = [&](int i) { return static_cast<int32_t>(Get(p + i * 4, 4)) / 65536.0; };
    double a = num(0), b = num(1), c = num(3), d = num(4);
    for (int i = 0; i < turns; ++i) {  // clockwise with y pointing down: (x, y) -> (-y, x)
        std::swap(a, b);
        a = -a;
        std::swap(c, d);
        c = -c;
    }
    // Moved so that the picture begins at 0, 0 again
    const double w = static_cast<double>(Get(p + 36, 4)) / 65536, h = static_cast<double>(Get(p + 40, 4)) / 65536;
    const double x = -std::min({ 0.0, a * w, c * h, a * w + c * h }), y = -std::min({ 0.0, b * w, d * h, b * w + d * h });
    const auto set = [&](int i, double v) { Set(p + i * 4, static_cast<u32>(static_cast<int32_t>(std::llround(v * 65536))), 4); };
    set(0, a);
    set(1, b);
    set(3, c);
    set(4, d);
    set(6, x);
    set(7, y);
}

// Nero chapters ("chpl" in the user data) carry movie times of their own: 100 ns units, each with a name. Keeps those
// of the part, and the one it begins in.
void TrimChapters(Bytes& udta, double from, double to) {
    Bytes out;
    size_t at = 0;
    while (udta.size() - at >= 8) {
        const uint8_t* p = udta.data() + at;
        const u64 size = Get(p, 4);
        if (size < 8 || size > udta.size() - at) break;
        at += static_cast<size_t>(size);
        if (Get(p + 4, 4) != CC("chpl")) {
            out.insert(out.end(), p, p + size);
            continue;
        }
        const size_t head = size > 8 && p[8] ? 17 : 13;  // with the count in its last byte
        if (size < head) continue;
        Bytes list, open;
        u32 n = 0;
        u64 pos = head;
        for (int left = p[head - 1]; left && size - pos >= 9 && size - pos - 9 >= p[pos + 8]; --left) {
            const double time = static_cast<double>(Get(p + pos, 8)) / 1e7 - from;
            Bytes one;
            Put(one, static_cast<u64>(std::llround(std::clamp(time, 0.0, 1e9) * 1e7)), 8);
            one.insert(one.end(), p + pos + 8, p + pos + 9 + p[pos + 8]);
            pos += one.size();
            if (time <= 0) {
                open = std::move(one);
            } else if (time < to - from) {
                list.insert(list.end(), one.begin(), one.end());
                ++n;
            }
        }
        if (!open.empty()) ++n;
        if (!n) continue;
        const size_t box = out.size();
        out.insert(out.end(), p, p + head);
        out.insert(out.end(), open.begin(), open.end());
        out.insert(out.end(), list.begin(), list.end());
        Set(out.data() + box, out.size() - box, 4);
        out[box + head - 1] = static_cast<uint8_t>(n);
    }
    out.insert(out.end(), udta.begin() + at, udta.end());  // QuickTime may end the list with four zero bytes
    udta = std::move(out);
}

void TrimMp4(Reader& in, Writer& out, trim::Job& job) {
    const wchar_t* const kPieces = L"조각으로 나뉜(fragmented) MP4는 아직 자를 수 없습니다.";
    Bytes ftyp, raw;
    for (u64 at = 0; at + 8 <= in.size;) {
        uint8_t h[16];
        in.Read(at, h, 8);
        u64 size = Get(h, 4), head = 8;
        const u32 type = static_cast<u32>(Get(h + 4, 4));
        if (size == 1) {
            in.Read(at + 8, h + 8, 8);
            size = Get(h + 8, 8);
            head = 16;
        } else if (size == 0) {
            size = in.size - at;
        }
        if (size < head || size > in.size - at) {
            if (raw.empty()) Broken();
            break;  // a damaged end doesn't matter
        }
        if (type == CC("moof")) Stop(kPieces);
        if ((type == CC("ftyp") && ftyp.empty()) || (type == CC("moov") && raw.empty())) {
            if (size > (1u << 30)) Broken();
            Bytes& b = type == CC("ftyp") ? ftyp : raw;
            b.resize(static_cast<size_t>(size - (type == CC("ftyp") ? 0 : head)));
            in.Read(at + size - b.size(), b.data(), b.size());
        }
        at += size;
    }
    if (raw.empty()) Broken();
    Box moov;
    moov.type = CC("moov");
    moov.kids = ParseBoxes(raw.data(), raw.size());
    if (moov.Find(CC("mvex"))) Stop(kPieces);
    const Bytes& mvhd = moov.Need(CC("mvhd"), 96).data;
    const bool wideHead = mvhd[0] == 1;
    if (wideHead && mvhd.size() < 108) Broken();
    const u32 scale = static_cast<u32>(Get(mvhd.data() + (wideHead ? 20 : 12), 4));
    if (!scale) Broken();

    std::vector<Track> tracks;
    for (Box& k : moov.kids) {
        if (k.type != CC("trak")) continue;
        tracks.emplace_back();
        tracks.back().Load(k, scale);
    }
    Track* main = nullptr;  // not a cover picture
    for (Track& t : tracks)
        if (t.handler == CC("vide") && t.total && (!main || (main->total < 2 && t.total > 1))) main = &t;
    if (!main) Stop(L"영상 트랙을 찾을 수 없습니다.");
    // From the time Windows shows to the one the edit lists make of it
    const double shift = main->Seconds(0), to = job.to + shift;
    if (!main->KeyFrame(job.from + shift)) Stop(L"영상의 시작 지점을 찾을 수 없습니다.");
    // The new file begins with that key frame. Hiding what comes before the chosen start with an edit list would look
    // right in some players only: Windows would show it, and cut off as much at the end.
    const double from = main->Seconds(main->firstPts);
    // All tracks are stored from the same moment, so that players without support for edit lists stay in sync.
    const double lead = main->Seconds(main->firstDts);
    u64 bytes = 0;
    std::vector<Chunk*> order;
    for (Track& t : tracks) {
        if (job.cancel) Stop(L"");
        if (&t != main && !(t.handler == CC("vide") && t.KeyFrame(from))) t.SampleAt(t.IsText() ? from : lead);
        t.Select(to);
        for (Chunk& c : t.outChunks) {
            order.push_back(&c);
            bytes += c.bytes;
        }
    }
    if (!main->used) Stop(L"고른 구간에 영상이 없습니다.");
    std::stable_sort(order.begin(), order.end(), [](const Chunk* a, const Chunk* b) { return a->src < b->src; });
    u64 pos = 0;
    for (Chunk* c : order) {
        c->dst = pos;
        pos += c->bytes;
    }

    // The new header
    u64 movie = 0;
    Box head;
    head.type = CC("moov");
    std::vector<Track*> kept;
    size_t index = 0;
    for (Box& k : moov.kids) {
        if (k.type != CC("trak")) {
            head.kids.push_back(k);
            if (k.type == CC("udta")) TrimChapters(head.kids.back().data, from, to);
            continue;
        }
        Track& t = tracks[index++];
        if (!t.used) continue;
        const double begin = std::max(from, t.Seconds(t.firstPts)), end = std::min(to, t.Seconds(t.endPts));
        const u64 empty = static_cast<u64>(std::llround((begin - from) * scale));
        const u64 shown = static_cast<u64>(std::max<i64>(1, std::llround((end - begin) * scale)));
        const i64 media = std::max<i64>(0, t.mediaStart + std::llround((begin - t.delay) * t.scale) - t.firstDts);
        movie = std::max(movie, empty + shown);

        Box elst;
        elst.type = CC("elst");
        const int w = shown > 0xFFFFFFFFu || empty > 0xFFFFFFFFu || media > 0x7FFFFFFF ? 8 : 4;
        Put(elst.data, w == 8 ? 1u << 24 : 0u, 4);
        Put(elst.data, empty ? 2 : 1, 4);
        if (empty) {
            Put(elst.data, empty, w);
            Put(elst.data, ~0ull, w);
            Put(elst.data, 0x10000, 4);
        }
        Put(elst.data, shown, w);
        Put(elst.data, static_cast<u64>(media), w);
        Put(elst.data, 0x10000, 4);
        Box edts;
        edts.type = CC("edts");
        edts.kids.push_back(std::move(elst));

        Box trak;
        trak.type = CC("trak");
        for (const Box& c : k.kids) {
            if (c.type == CC("edts")) continue;
            trak.kids.push_back(c);
            if (c.type != CC("tkhd")) continue;
            Bytes& d = trak.kids.back().data;
            if (d.size() < 84 || (d[0] == 1 && d.size() < 96)) Broken();
            if (d[0] == 1) Set(d.data() + 28, empty + shown, 8);
            else Set(d.data() + 20, empty + shown, 4);
            if (t.handler == CC("vide") && job.turns) TurnTrack(d, job.turns);
            trak.kids.push_back(edts);
        }
        Box& mdia = trak.Need(CC("mdia"));
        Bytes& mdhd = mdia.Need(CC("mdhd")).data;
        if (mdhd[0] == 1) Set(mdhd.data() + 24, static_cast<u64>(t.length), 8);
        else Set(mdhd.data() + 16, static_cast<u64>(t.length), 4);
        mdia.Need(CC("minf")).Need(CC("stbl")) = t.OutTable();
        head.kids.push_back(std::move(trak));
        kept.push_back(&t);
    }
    Bytes& time = head.Need(CC("mvhd")).data;
    Set(time.data() + (wideHead ? 24 : 16), movie, wideHead ? 8 : 4);
    std::memset(time.data() + (wideHead ? 84 : 72), 0, 24);  // QuickTime's preview and selection times

    // The chunk offsets depend on the size of the header, which doesn't depend on their values.
    const bool wide = bytes + raw.size() * 2 + (1 << 20) > 0xFFFFFFFFu;
    u64 base = 0;
    Bytes header;
    for (int pass = 0; pass < 2; ++pass) {
        Box h = head;
        size_t n = 0;
        for (Box& k : h.kids) {
            if (k.type != CC("trak")) continue;
            const Track& t = *kept[n++];
            Box offsets;
            offsets.type = wide ? CC("co64") : CC("stco");
            Put(offsets.data, 0, 4);
            Put(offsets.data, t.outChunks.size(), 4);
            for (const Chunk& c : t.outChunks) Put(offsets.data, base + c.dst, wide ? 8 : 4);
            k.Need(CC("mdia")).Need(CC("minf")).Need(CC("stbl")).kids.push_back(std::move(offsets));
        }
        header = ftyp;
        WriteBox(header, h);
        Put(header, wide ? 1 : bytes + 8, 4);
        Put(header, CC("mdat"), 4);
        if (wide) Put(header, bytes + 16, 8);
        base = header.size();
    }
    out.Write(header);

    Bytes buf;
    u64 done = 0;
    for (size_t i = 0; i < order.size();) {  // neighbours in one go
        const u64 at = order[i]->src;
        u64 n = order[i]->bytes;
        for (++i; i < order.size() && order[i]->src == at + n && n < (16u << 20); ++i) n += order[i]->bytes;
        CopyRange(in, out, at, n, buf, job);
        done += n;
        job.percent = static_cast<int>(done * 100 / std::max<u64>(1, bytes));
    }
    job.start = from - shift;
}

// ---------------------------------------------------------------------------
// Matroska / WebM
// ---------------------------------------------------------------------------
constexpr u32 kEbml = 0x1A45DFA3, kSegment = 0x18538067, kSeekHead = 0x114D9B74, kInfo = 0x1549A966, kTracks = 0x1654AE6B,
              kCluster = 0x1F43B675, kCues = 0x1C53BB6B, kTags = 0x1254C367, kAttachments = 0x1941A469, kChapters = 0x1043A770,
              kTimestamp = 0xE7, kSimpleBlock = 0xA3, kBlockGroup = 0xA0, kBlock = 0xA1, kReference = 0xFB, kScale = 0x2AD7B1,
              kDuration = 0x4489, kBlockDuration = 0x9B;

bool IsTop(u32 id) {
    return id == kSeekHead || id == kInfo || id == kTracks || id == kCluster || id == kCues || id == kTags || id == kAttachments || id == kChapters;
}

struct El {
    u32 id = 0;
    u64 at = 0, data = 0, end = 0;  // start of the element, of its contents, and the end
    bool open = false;              // size unknown (live streams): ends where the next element of its level begins
};

El ReadEl(Reader& in, u64 at, u64 limit) {
    uint8_t b[12];
    const size_t n = static_cast<size_t>(std::min<u64>(sizeof(b), limit - at));
    if (n < 2) Broken();
    in.Read(at, b, n);
    size_t idLen = 1, szLen = 1;
    while (idLen <= 4 && !(b[0] & (0x80 >> (idLen - 1)))) ++idLen;
    if (idLen > 4 || idLen >= n) Broken();
    while (szLen <= 8 && !(b[idLen] & (0x80 >> (szLen - 1)))) ++szLen;
    if (szLen > 8 || idLen + szLen > n) Broken();
    El e;
    e.id = static_cast<u32>(Get(b, static_cast<int>(idLen)));
    e.at = at;
    e.data = at + idLen + szLen;
    const u64 mask = (1ull << (7 * szLen)) - 1, size = Get(b + idLen, static_cast<int>(szLen)) & mask;
    e.open = size == mask;
    e.end = e.open || size > limit - e.data ? limit : e.data + size;  // also a file that was cut off
    return e;
}

u64 ReadUint(Reader& in, const El& e) {
    uint8_t b[8];
    const u64 n = e.end - e.data;
    if (n > 8) Broken();
    in.Read(e.data, b, static_cast<size_t>(n));
    return Get(b, static_cast<int>(n));
}

void PutId(Bytes& b, u32 id) { Put(b, id, id > 0xFFFFFF ? 4 : id > 0xFFFF ? 3 : id > 0xFF ? 2 : 1); }
void PutSize(Bytes& b, u64 size) { Put(b, size | 1ull << 56, 8); }
void PutUint(Bytes& b, u32 id, u64 v) {
    PutId(b, id);
    Put(b, 0x88, 1);
    Put(b, v, 8);
}
void PutMaster(Bytes& b, u32 id, const Bytes& data) {
    PutId(b, id);
    PutSize(b, data.size());
    b.insert(b.end(), data.begin(), data.end());
}

struct MkvBlock {
    El el;
    u64 stamp = 0;  // where its 16-bit time is
    u64 track = 0;
    i64 time = 0, duration = 0;  // 0 if not given
    bool key = false;
};

// Calls fn(block) for each block of a cluster until it returns false. Returns where the cluster ends.
template <class F>
u64 WalkCluster(Reader& in, const El& cluster, i64& time, F fn) {
    bool more = true;
    time = 0;
    for (u64 at = cluster.data; at + 2 <= cluster.end;) {
        const El e = ReadEl(in, at, cluster.end);
        if (cluster.open && IsTop(e.id)) return at;
        at = e.end;
        if (e.id == kTimestamp) time = static_cast<i64>(ReadUint(in, e));
        if (!more || (e.id != kSimpleBlock && e.id != kBlockGroup)) continue;
        MkvBlock b;
        b.el = e;
        El data = e;
        if (e.id == kBlockGroup) {
            b.key = true;
            data.end = data.data;
            for (u64 p = e.data; p + 2 <= e.end;) {
                const El k = ReadEl(in, p, e.end);
                if (k.id == kBlock) data = k;
                if (k.id == kReference) b.key = false;
                if (k.id == kBlockDuration) b.duration = static_cast<i64>(std::min<u64>(ReadUint(in, k), 1ull << 40));
                p = k.end;
            }
        }
        uint8_t h[12];
        const size_t n = static_cast<size_t>(std::min<u64>(sizeof(h), data.end - data.data));
        if (n < 4) continue;
        in.Read(data.data, h, n);
        size_t len = 1;
        while (len <= 8 && !(h[0] & (0x80 >> (len - 1)))) ++len;
        if (len + 3 > n) continue;
        b.track = Get(h, static_cast<int>(len)) & ((1ull << (7 * len)) - 1);
        b.stamp = data.data + len;
        b.time = time + static_cast<int16_t>(Get(h + len, 2));
        if (e.id == kSimpleBlock) b.key = (h[len + 2] & 0x80) != 0;
        more = fn(static_cast<const MkvBlock&>(b));
        if (!more && !cluster.open) return cluster.end;
    }
    return cluster.end;
}

void TrimMkv(Reader& in, Writer& out, trim::Job& job) {
    const El ebml = ReadEl(in, 0, in.size);
    const El segment = ReadEl(in, ebml.end, in.size);
    if (ebml.id != kEbml || ebml.end > (1 << 16) || segment.id != kSegment) Broken();

    El info, tracks, attachments;
    u64 scale = 1000000, video = 0, firstCluster = 0;
    for (u64 at = segment.data; at + 2 <= segment.end;) {
        if (job.cancel) Stop(L"");
        const El e = ReadEl(in, at, segment.end);
        if (e.id == kInfo && !info.id) info = e;
        if (e.id == kTracks && !tracks.id) tracks = e;
        if (e.id == kAttachments) attachments = e;
        if (e.id == kCluster && !firstCluster) firstCluster = e.at;
        if (e.id == kCluster && e.open) break;  // a live recording: nothing but clusters follows
        at = e.end;
    }
    if (!info.id || !tracks.id || !firstCluster) Broken();
    Bytes newInfo;
    double oldDuration = 0;
    for (u64 at = info.data; at + 2 <= info.end;) {
        const El e = ReadEl(in, at, info.end);
        if (e.id == kScale) scale = ReadUint(in, e);
        if (e.id == kDuration && e.end - e.data == 4) {
            const u32 v = static_cast<u32>(ReadUint(in, e));
            float f = 0;
            std::memcpy(&f, &v, sizeof(f));
            oldDuration = f;
        } else if (e.id == kDuration && e.end - e.data == 8) {
            const u64 v = ReadUint(in, e);
            std::memcpy(&oldDuration, &v, sizeof(v));
        }
        // Not what belongs to the old file: checksum, duration, IDs and names of it and its neighbours
        bool keep = true;
        for (const u32 id : { 0xBFu, 0xECu, kDuration, 0x73A4u, 0x7384u, 0x3CB923u, 0x3C83ABu, 0x3EB923u, 0x3E83BBu, 0x4444u })
            if (e.id == id) keep = false;
        if (keep) {
            const size_t old = newInfo.size(), n = static_cast<size_t>(e.end - e.at);
            if (n > (1 << 20)) Broken();
            newInfo.resize(old + n);
            in.Read(e.at, newInfo.data() + old, n);
        }
        at = e.end;
    }
    if (!scale) Broken();
    std::vector<u64> subtitles;
    for (u64 at = tracks.data; at + 2 <= tracks.end;) {
        const El e = ReadEl(in, at, tracks.end);
        at = e.end;
        if (e.id != 0xAE) continue;
        u64 number = 0, type = 0;
        for (u64 p = e.data; p + 2 <= e.end;) {
            const El k = ReadEl(in, p, e.end);
            if (k.id == 0xD7) number = ReadUint(in, k);
            if (k.id == 0x83) type = ReadUint(in, k);
            p = k.end;
        }
        if (type == 1 && !video) video = number;
        if (type == 0x11) subtitles.push_back(number);
    }
    if (!video) Stop(L"영상 트랙을 찾을 수 없습니다.");

    const double unit = 1e9 / static_cast<double>(scale);
    const i64 from = std::llround(job.from * unit), to = std::llround(job.to * unit), margin = std::llround(5 * unit);

    // The clusters in turn, until fn(cluster, where the next one is) returns false
    const auto clusters = [&](u64 start, auto fn) {
        for (u64 at = start; at + 2 <= segment.end;) {
            if (job.cancel) Stop(L"");
            const El e = ReadEl(in, at, segment.end);
            at = e.end;
            if (e.id == kCluster && !fn(e, at)) return;
        }
    };

    // Subtitles that are still shown when the new file begins
    std::vector<MkvBlock> held;
    const auto isSubtitle = [&](const MkvBlock& b) { return std::find(subtitles.begin(), subtitles.end(), b.track) != subtitles.end(); };
    const auto hold = [&](const MkvBlock& b) {
        if (b.duration && isSubtitle(b) && (held.empty() || held.back().el.at < b.el.at)) held.push_back(b);
    };
    const auto release = [&](i64 time) {
        held.erase(std::remove_if(held.begin(), held.end(), [&](const MkvBlock& b) { return b.time + b.duration <= time; }), held.end());
    };

    // Last key frame at or before the start
    u64 keyCluster = 0, keyBlock = 0;
    i64 key = 0;
    clusters(firstCluster, [&](const El& c, u64& next) {
        i64 time = 0;
        bool go = true;
        next = WalkCluster(in, c, time, [&](const MkvBlock& b) {
            hold(b);
            if (b.track != video || !b.key) return true;
            if (keyCluster && b.time > from) {
                go = false;
                return false;
            }
            keyCluster = c.at;
            keyBlock = b.el.at;
            key = b.time;
            release(key);
            return true;
        });
        return go && (!keyCluster || time <= from);
    });
    if (!keyCluster) Stop(L"영상의 시작 지점을 찾을 수 없습니다.");
    // Last picture shown before the end: those stored before it may be shown later, but are needed to decode it.
    u64 lastVideo = 0;
    i64 endTime = key;
    bool beyond = false;  // the original goes on after the end
    clusters(keyCluster, [&](const El& c, u64& next) {
        i64 time = 0;
        next = WalkCluster(in, c, time, [&](const MkvBlock& b) {
            if (b.track == video && b.el.at >= keyBlock && b.time < to) lastVideo = b.el.at;
            if (b.time < key) hold(b);
            if (b.time >= to) beyond = true;
            else if (!isSubtitle(b)) endTime = std::max(endTime, b.time + b.duration);
            return true;
        });
        return time <= to + margin;
    });
    if (!lastVideo) Stop(L"고른 구간에 영상이 없습니다.");
    release(key);
    held.erase(std::remove_if(held.begin(), held.end(), [&](const MkvBlock& b) { return b.time >= key; }), held.end());

    // Header. The segment's size and the positions in the seek head are filled in at the end.
    Bytes head(static_cast<size_t>(ebml.end));
    in.Read(0, head.data(), head.size());
    PutId(head, kSegment);
    const u64 sizeAt = head.size();
    PutSize(head, 0);
    const u64 origin = head.size();
    std::vector<std::pair<u32, u64>> seek{ { kInfo, 0 }, { kTracks, 0 }, { kCues, 0 } };
    if (attachments.id) seek.push_back({ kAttachments, 0 });
    const auto seekHead = [&] {
        Bytes list, b;
        for (const auto& s : seek) {
            Bytes one;
            PutId(one, 0x53AB);
            Put(one, 0x84, 1);
            Put(one, s.first, 4);
            PutUint(one, 0x53AC, s.second);
            PutMaster(list, 0x4DBB, one);
        }
        PutMaster(b, kSeekHead, list);
        return b;
    };
    const Bytes blank = seekHead();
    head.insert(head.end(), blank.begin(), blank.end());
    seek[0].second = head.size() - origin;
    if (!beyond) {  // up to the end of the original, which says how long the last picture is shown
        if (oldDuration > static_cast<double>(endTime)) endTime = oldDuration < static_cast<double>(to) ? std::llround(oldDuration) : to;
        else endTime += std::llround(0.04 * unit);
    }
    const double duration = static_cast<double>((beyond ? to : std::min(to, endTime)) - key);
    u64 bits = 0;
    std::memcpy(&bits, &duration, sizeof(bits));
    PutId(newInfo, kDuration);
    Put(newInfo, 0x88, 1);
    Put(newInfo, bits, 8);
    PutMaster(head, kInfo, newInfo);
    out.Write(head);
    Bytes buf;
    const auto copyTop = [&](const El& e, size_t entry) {
        seek[entry].second = out.size - origin;
        Bytes h;
        PutId(h, e.id);
        PutSize(h, e.end - e.data);
        out.Write(h);
        CopyRange(in, out, e.data, e.end - e.data, buf, job);
    };
    copyTop(tracks, 1);
    if (attachments.id) copyTop(attachments, 3);

    Bytes cues, body;
    i64 base = 0, cueTime = -1;
    const auto flush = [&] {
        if (body.empty()) return;
        if (cueTime >= 0) {
            Bytes where, point;
            PutUint(where, 0xF7, video);
            PutUint(where, 0xF1, out.size - origin);
            PutUint(point, 0xB3, static_cast<u64>(cueTime));
            PutMaster(point, 0xB7, where);
            PutMaster(cues, 0xBB, point);
            cueTime = -1;
        }
        Bytes h, stamp;
        PutUint(stamp, kTimestamp, static_cast<u64>(base));
        PutId(h, kCluster);
        PutSize(h, stamp.size() + body.size());
        h.insert(h.end(), stamp.begin(), stamp.end());
        out.Write(h);
        out.Write(body);
        body.clear();
    };
    // A subtitle from before the key frame, shown from the beginning for what is left of its time
    const auto putHeld = [&](const MkvBlock& b) {
        Bytes group;
        for (u64 at = b.el.data; at + 2 <= b.el.end;) {
            const El k = ReadEl(in, at, b.el.end);
            at = k.end;
            if (k.id == kBlockDuration || k.id == 0xBF) continue;  // 0xBF: checksum
            const size_t old = group.size(), n = static_cast<size_t>(k.end - k.at);
            group.resize(old + n);
            in.Read(k.at, group.data() + old, n);
            if (k.id == kBlock) Set(group.data() + old + (b.stamp - k.at), static_cast<u64>(-base) & 0xFFFF, 2);
        }
        PutUint(group, kBlockDuration, static_cast<u64>(b.time + b.duration - key));
        PutMaster(body, kBlockGroup, group);
    };
    clusters(keyCluster, [&](const El& c, u64& next) {
        i64 time = 0;
        next = WalkCluster(in, c, time, [&](const MkvBlock& b) {
            if (job.cancel) Stop(L"");
            const bool mine = b.track == video;
            if (mine ? b.el.at < keyBlock || b.el.at > lastVideo : b.time < key || b.time >= to) return true;
            base = std::max<i64>(0, time - key);
            const i64 rel = b.time - key - base;
            if (rel < -32768 || rel > 32767 || base + rel < 0) return true;  // from before the key frame
            const size_t at = body.size(), n = static_cast<size_t>(b.el.end - b.el.at);
            body.resize(at + n);
            in.Read(b.el.at, body.data() + at, n);
            Set(body.data() + at + (b.stamp - b.el.at), static_cast<u64>(rel) & 0xFFFF, 2);
            if (mine && b.key && cueTime < 0) cueTime = b.time - key;
            if (b.el.at == keyBlock) {
                for (const MkvBlock& s : held) putHeld(s);
            }
            if (body.size() > (32u << 20)) flush();
            return true;
        });
        flush();
        job.percent = static_cast<int>(std::clamp<i64>((time - key) * 100 / std::max<i64>(1, to - key), 0, 100));
        return time <= to + margin;
    });
    seek[2].second = out.size - origin;
    Bytes tail;
    PutMaster(tail, kCues, cues);
    out.Write(tail);
    out.Patch(origin, seekHead());
    Bytes size;
    PutSize(size, out.size - origin);
    out.Patch(sizeAt, size);
    job.start = static_cast<double>(key) / unit;
    job.turnsIgnored = job.turns != 0;
}

bool SameFile(const File& f, const std::wstring& path) {
    File o;
    o.h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    BY_HANDLE_FILE_INFORMATION a{}, b{};
    return o.h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(f.h, &a) && GetFileInformationByHandle(o.h, &b) &&
           a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow;
}

}  // namespace

namespace trim {

bool Supported(const std::wstring& path) {
    const size_t dot = path.find_last_of(L".\\/");
    if (dot == std::wstring::npos) return false;
    for (const wchar_t* e : { L".mp4", L".m4v", L".mov", L".3gp", L".3g2", L".mkv", L".webm" })
        if (_wcsicmp(path.c_str() + dot, e) == 0) return true;
    return false;
}

void Run(Job& job) {
    // Never a file that is there already: it could be someone's download.
    std::wstring part = job.dst + L".part";
    for (int i = 2; GetFileAttributesW(part.c_str()) != INVALID_FILE_ATTRIBUTES; ++i) part = job.dst + L"." + std::to_wstring(i) + L".part";
    bool made = false;
    try {
        Reader in(job.src);
        if (SameFile(in, job.dst)) Stop(L"원본 파일에는 덮어쓸 수 없습니다. 다른 이름을 골라 주세요.");
        uint8_t h[4]{};
        in.Read(0, h, 4);
        {
            Writer out(part);
            made = true;
            if (Get(h, 4) == kEbml) TrimMkv(in, out, job);
            else TrimMp4(in, out, job);
        }
        if (job.cancel) Stop(L"");
        if (!MoveFileExW(part.c_str(), job.dst.c_str(), MOVEFILE_REPLACE_EXISTING))
            Stop(L"그 이름으로 저장할 수 없습니다. 파일이 사용 중일 수 있습니다.");
        job.percent = 100;
        job.ok = true;
        return;
    } catch (const Fail& f) {
        job.error = f.why;
    } catch (const std::bad_alloc&) {
        job.error = L"메모리가 부족합니다.";
    } catch (const std::length_error&) {
        job.error = L"파일 구조를 읽을 수 없습니다.";
    }
    if (made) DeleteFileW(part.c_str());
}

}  // namespace trim
