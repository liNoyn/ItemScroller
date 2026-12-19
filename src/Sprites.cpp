#include "Sprites.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <string>

#include <windows.h>

#include <wincodec.h>

namespace item_scroller::sprites {
namespace {

using Bytes = std::vector<uint8_t>;

// ---- raw deflate (RFC 1951), after zlib's puff.c ----
struct Inflate {
    Bytes const& in;
    Bytes&       out;
    size_t       pos = 0;
    uint32_t     buf = 0;
    int          cnt = 0;
    bool         bad = false;

    int bits(int n) {
        while (cnt < n) {
            if (pos >= in.size()) {
                bad = true;
                return 0;
            }
            buf |= static_cast<uint32_t>(in[pos++]) << cnt;
            cnt += 8;
        }
        int v = static_cast<int>(buf & ((1u << n) - 1));
        buf >>= n;
        cnt -= n;
        return v;
    }

    struct Huff {
        int count[16]{};
        int symbol[320]{};
        void build(int const* len, int n) {
            std::fill(std::begin(count), std::end(count), 0);
            for (int i = 0; i < n; ++i) ++count[len[i]];
            count[0] = 0;
            int offs[16]{};
            for (int i = 1; i < 16; ++i) offs[i] = offs[i - 1] + count[i - 1];
            for (int i = 0; i < n; ++i) {
                if (len[i]) symbol[offs[len[i]]++] = i;
            }
        }
    };
    int decode(Huff const& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16 && !bad; ++len) {
            code |= bits(1);
            int const n = h.count[len];
            if (code - first < n) return h.symbol[index + code - first];
            index += n;
            first  = (first + n) << 1;
            code <<= 1;
        }
        bad = true;
        return 0;
    }

    void codes(Huff const& lit, Huff const& dist) {
        static int const lbase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static int const lext[]  = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static int const dbase[] = {1,   2,   3,   4,    5,    7,    9,    13,   17,   25,   33,   49,    65,    97,    129,
                                    193, 257, 385, 513,  769,  1025, 1537, 2049, 3073, 4097, 6145, 8193,  12289, 16385, 24577};
        static int const dext[]  = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        while (!bad) {
            int s = decode(lit);
            if (s == 256) return;
            if (s < 256) {
                out.push_back(static_cast<uint8_t>(s));
            } else {
                s -= 257;
                if (s >= 29) break;
                int const len = lbase[s] + bits(lext[s]);
                int const d   = decode(dist);
                if (d >= 30) break;
                size_t const back = static_cast<size_t>(dbase[d] + bits(dext[d]));
                if (back > out.size()) break;
                for (int i = 0; i < len; ++i) out.push_back(out[out.size() - back]);
            }
            if (out.size() > (1u << 22)) break; // images are small
        }
        bad = true;
    }

    bool run() {
        for (;;) {
            int const last = bits(1), type = bits(2);
            if (type == 0) { // stored
                buf = 0;
                cnt = 0;
                if (pos + 4 > in.size()) return false;
                size_t const n = in[pos] | (in[pos + 1] << 8);
                pos += 4;
                if (pos + n > in.size()) return false;
                out.insert(out.end(), in.begin() + static_cast<ptrdiff_t>(pos), in.begin() + static_cast<ptrdiff_t>(pos + n));
                pos += n;
            } else if (type == 1 || type == 2) {
                Huff lit, dist;
                int  len[320]{};
                if (type == 1) { // fixed codes
                    for (int i = 0; i < 288; ++i) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                    lit.build(len, 288);
                    for (int i = 0; i < 30; ++i) len[i] = 5;
                    dist.build(len, 30);
                } else {
                    static int const order[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                    int const        nlit = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
                    if (nlit > 288 || ndist > 30) return false;
                    int cl[19]{};
                    for (int i = 0; i < ncode; ++i) cl[order[i]] = bits(3);
                    Huff code;
                    code.build(cl, 19);
                    for (int i = 0; i < nlit + ndist && !bad;) {
                        int const s = decode(code);
                        if (s < 16) {
                            len[i++] = s;
                            continue;
                        }
                        int value = 0, n = 0;
                        if (s == 16) {
                            if (i == 0) return false;
                            value = len[i - 1];
                            n     = 3 + bits(2);
                        } else {
                            n = s == 17 ? 3 + bits(3) : 11 + bits(7);
                        }
                        if (i + n > nlit + ndist) return false;
                        while (n-- > 0) len[i++] = value;
                    }
                    lit.build(len, nlit);
                    dist.build(len + nlit, ndist);
                }
                codes(lit, dist);
            } else {
                return false;
            }
            if (bad) return false;
            if (last) return true;
        }
    }
};

// ---- just enough of the zip format to take single files out of a jar ----
uint32_t u16(uint8_t const* p) { return p[0] | (p[1] << 8); }
uint32_t u32(uint8_t const* p) { return u16(p) | (u16(p + 2) << 16); }

struct Zip {
    std::ifstream file;
    Bytes         directory;

    explicit Zip(std::filesystem::path const& path) : file(path, std::ios::binary) {
        if (!file) return;
        file.seekg(0, std::ios::end);
        auto const size = static_cast<uint64_t>(file.tellg());
        auto const tail = std::min<uint64_t>(size, 65557);
        Bytes      end  = read(size - tail, tail);
        for (size_t i = end.size() >= 22 ? end.size() - 21 : 0; i-- > 0;) {
            if (u32(&end[i]) != 0x06054b50) continue;
            uint32_t const len = u32(&end[i + 12]), at = u32(&end[i + 16]);
            if (static_cast<uint64_t>(at) + len <= size) directory = read(at, len);
            return;
        }
    }
    Bytes read(uint64_t at, uint64_t n) {
        Bytes b(static_cast<size_t>(n));
        file.clear();
        file.seekg(static_cast<std::streamoff>(at));
        file.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(n));
        if (!file) b.clear();
        return b;
    }
    std::optional<Bytes> entry(std::string const& name) {
        for (size_t p = 0; p + 46 <= directory.size() && u32(&directory[p]) == 0x02014b50;) {
            uint32_t const method = u16(&directory[p + 10]), packed = u32(&directory[p + 20]);
            uint32_t const nameLen = u16(&directory[p + 28]), extra = u16(&directory[p + 30]), comment = u16(&directory[p + 32]);
            uint32_t const local = u32(&directory[p + 42]);
            if (p + 46 + nameLen > directory.size()) break;
            if (std::string_view(reinterpret_cast<char const*>(&directory[p + 46]), nameLen) == name) {
                if (packed > (1u << 20)) return std::nullopt;
                Bytes head = read(local, 30);
                if (head.size() < 30 || u32(head.data()) != 0x04034b50) return std::nullopt;
                Bytes data = read(static_cast<uint64_t>(local) + 30 + u16(&head[26]) + u16(&head[28]), packed);
                if (data.size() != packed) return std::nullopt;
                if (method == 0) return data;
                if (method != 8) return std::nullopt;
                Bytes out;
                if (!Inflate{data, out}.run()) return std::nullopt;
                return out;
            }
            p += 46 + nameLen + extra + comment;
        }
        return std::nullopt;
    }
};

// ---- PNG -> RGBA8 with the Windows Imaging Component; copied to (x, y) ----
bool blit(IWICImagingFactory* wic, Bytes& png, Atlas& atlas, int x, int y, int width, int height) {
    IWICStream*            stream  = nullptr;
    IWICBitmapDecoder*     decoder = nullptr;
    IWICBitmapFrameDecode* frame   = nullptr;
    IWICFormatConverter*   conv    = nullptr;
    bool                   ok      = false;
    UINT                   w = 0, h = 0;
    if (!png.empty() && SUCCEEDED(wic->CreateStream(&stream))
        && SUCCEEDED(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size())))
        && SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder))
        && SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv))
        && SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))
        && SUCCEEDED(conv->GetSize(&w, &h)) && static_cast<int>(w) == width && static_cast<int>(h) == height) {
        std::vector<uint32_t> px(static_cast<size_t>(w) * h);
        if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(px.size() * 4), reinterpret_cast<BYTE*>(px.data())))) {
            for (int row = 0; row < height; ++row) {
                std::memcpy(&atlas.pixels[static_cast<size_t>(y + row) * kWidth + x], &px[static_cast<size_t>(row) * width], width * 4u);
            }
            ok = true;
        }
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    return ok;
}

// The three buttons out of the newest jar of a Java Edition installation.
void loadButtons(IWICImagingFactory* wic, Atlas& atlas) {
    wchar_t const* appdata = _wgetenv(L"APPDATA");
    if (!appdata) return;
    std::error_code                                                                  ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> jars;
    for (std::filesystem::directory_iterator it(std::filesystem::path(appdata) / ".minecraft" / "versions", ec), end; !ec && it != end; it.increment(ec)) {
        auto jar = it->path() / (it->path().filename().native() + L".jar");
        auto t   = std::filesystem::last_write_time(jar, ec);
        if (!ec) jars.emplace_back(t, jar);
        ec.clear();
    }
    std::sort(jars.begin(), jars.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
    static char const* const names[] = {"button", "button_highlighted", "button_disabled"};
    static int const         rows[]  = {kButtonV, kHoverV, kDisabledV};
    for (auto const& [t, jar] : jars) {
        Zip  zip(jar);
        bool all = true;
        for (int i = 0; i < 3 && all; ++i) {
            auto png = zip.entry("assets/minecraft/textures/gui/sprites/widget/" + std::string(names[i]) + ".png");
            all      = png && blit(wic, *png, atlas, 0, rows[i], kButtonW, kButtonH);
        }
        if (all) {
            atlas.buttons = true;
            return;
        }
    }
}

} // namespace

Atlas load(std::filesystem::path const& modDir) {
    Atlas atlas;
    atlas.pixels.assign(static_cast<size_t>(kWidth) * kHeight, 0u);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); // fine if the thread already has COM
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        atlas.pixels.clear();
        return atlas;
    }
    std::ifstream in(modDir / "gui" / "malilib_widgets.png", std::ios::binary);
    Bytes         png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    atlas.icons = blit(wic, png, atlas, 0, 0, 256, 256);
    loadButtons(wic, atlas);
    wic->Release();
    if (!atlas.icons && !atlas.buttons) atlas.pixels.clear();
    return atlas;
}

} // namespace item_scroller::sprites
