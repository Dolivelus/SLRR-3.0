#include "jpegwrite.h"
#include "workers.h"
#include <cmath>
#include <cstring>
namespace slrr {
namespace {
const uint8_t kZig[64] = {0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63};
const uint8_t kLum[64] = {16,11,10,16,24,40,51,61,12,12,14,19,26,58,60,55,14,13,16,24,40,57,69,56,14,17,22,29,51,87,80,62,18,22,37,56,68,109,103,77,24,35,55,64,81,104,113,92,49,64,78,87,103,121,120,101,72,92,95,98,112,100,103,99};
const uint8_t kChr[64] = {17,18,24,47,99,99,99,99,18,21,26,66,99,99,99,99,24,26,56,99,99,99,99,99,47,66,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99};
// the standard Huffman tables (ITU T.81, annex K): how many codes of each length, and their values
const uint8_t kDcN[2][16] = {{0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0}, {0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0}};
const uint8_t kAcN[2][16] = {{0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d}, {0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77}};
const uint8_t kAcV[2][162] = {
{0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa},
{0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa}};
struct Codes { uint16_t code[256]; uint8_t len[256]; };
void build(const uint8_t* n, const uint8_t* v, Codes& c) {
    std::memset(&c, 0, sizeof c);
    uint32_t code = 0; int k = 0;
    for (int l = 1; l <= 16; ++l, code <<= 1)
        for (int i = 0; i < n[l - 1]; ++i, ++k, ++code) { const int s = v ? v[k] : k; c.code[s] = (uint16_t)code; c.len[s] = (uint8_t)l; }
}
struct Bits {
    std::vector<uint8_t>& o; uint64_t acc = 0; int n = 0;
    void put(uint32_t v, int len) {
        acc = acc << len | v; n += len;
        while (n >= 8) { const uint8_t b = (uint8_t)(acc >> (n - 8)); o.push_back(b); if (b == 0xFF) o.push_back(0); n -= 8; }
    }
    void end() { if (n) put((1u << (8 - n)) - 1, 8 - n); }
};
struct Dct { float c[8][8]; Dct() { for (int u = 0; u < 8; ++u) for (int x = 0; x < 8; ++x) c[u][x] = (float)(std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16) * (u ? 0.5 : 0.35355339059327373)); } };
void block(Bits& b, const float* in, const float* rq, int& last, const Codes& dc, const Codes& ac) {
    static const Dct D;
    int q[64]; int top = 0;
    bool flat = true;
    for (int i = 1; i < 64 && flat; ++i) flat = in[i] == in[0];
    if (flat) q[0] = (int)std::lrint(in[0] * 8 * rq[0]);
    else {
        float t[64];
        for (int y = 0; y < 8; ++y) for (int u = 0; u < 8; ++u) { float s = 0; for (int x = 0; x < 8; ++x) s += in[y * 8 + x] * D.c[u][x]; t[y * 8 + u] = s; }
        float f[64] = {};
        for (int v = 0; v < 8; ++v) for (int y = 0; y < 8; ++y) { const float k = D.c[v][y]; for (int u = 0; u < 8; ++u) f[v * 8 + u] += t[y * 8 + u] * k; }
        for (int i = 0; i < 64; ++i) { const float x = f[kZig[i]] * rq[i]; q[i] = (int)(x < 0 ? x - 0.5f : x + 0.5f); if (i && q[i]) top = i; }
    }
    auto size = [](int v) { v = v < 0 ? -v : v; int s = 0; while (v) { ++s; v >>= 1; } return s; };
    auto val = [&](int v, int s) { if (s) b.put((uint32_t)(v < 0 ? v + (1 << s) - 1 : v), s); };
    const int d = q[0] - last, s = size(d); last = q[0];
    b.put(dc.code[s], dc.len[s]); val(d, s);
    int run = 0;
    for (int i = 1; i <= top; ++i) {
        if (!q[i]) { ++run; continue; }
        while (run > 15) { b.put(ac.code[0xF0], ac.len[0xF0]); run -= 16; }
        const int z = size(q[i]), k = run << 4 | z; b.put(ac.code[k], ac.len[k]); val(q[i], z); run = 0;
    }
    if (top < 63) b.put(ac.code[0], ac.len[0]);
}
} // namespace
void writeJpeg(const uint8_t* rgb, int step, int w, int h, int quality, std::vector<uint8_t>& out) {
    quality = quality < 1 ? 1 : quality > 100 ? 100 : quality;
    const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    uint8_t qt[2][64]; float rq[2][64];
    for (int t = 0; t < 2; ++t) for (int i = 0; i < 64; ++i) {
        int v = ((t ? kChr : kLum)[kZig[i]] * scale + 50) / 100; v = v < 1 ? 1 : v > 255 ? 255 : v;
        qt[t][i] = (uint8_t)v; rq[t][i] = 1.f / (float)v;
    }
    Codes dc[2], ac[2];
    for (int t = 0; t < 2; ++t) { build(kDcN[t], nullptr, dc[t]); build(kAcN[t], kAcV[t], ac[t]); }
    const int mw = (w + 15) / 16, mh = (h + 15) / 16;
    std::vector<std::vector<uint8_t>> rows((size_t)mh);
    parallelFor(mh, [&](int my) {                     // one row of 16x16 each, between restart markers
        std::vector<uint8_t>& o = rows[(size_t)my];
        o.reserve((size_t)mw * 32);
        Bits b{o}; int last[3] = {0, 0, 0};
        for (int mx = 0; mx < mw; ++mx) {
            float Y[4][64], C[2][64] = {};
            for (int y = 0; y < 16; ++y) {
                const int sy = my * 16 + y < h ? my * 16 + y : h - 1;
                for (int x = 0; x < 16; ++x) {
                    const int sx = mx * 16 + x < w ? mx * 16 + x : w - 1;
                    const uint8_t* p = rgb + ((size_t)sy * w + sx) * step;
                    const float r = p[0], g = p[1], a = p[2];
                    Y[(y >> 3) * 2 + (x >> 3)][(y & 7) * 8 + (x & 7)] = 0.299f * r + 0.587f * g + 0.114f * a - 128.f;
                    const int c = (y >> 1) * 8 + (x >> 1);
                    C[0][c] += (-0.168736f * r - 0.331264f * g + 0.5f * a) * 0.25f;
                    C[1][c] += (0.5f * r - 0.418688f * g - 0.081312f * a) * 0.25f;
                }
            }
            for (auto& y : Y) block(b, y, rq[0], last[0], dc[0], ac[0]);
            for (int c = 0; c < 2; ++c) block(b, C[c], rq[1], last[1 + c], dc[1], ac[1]);
        }
        b.end();
    });
    out.clear();
    auto put = [&](std::initializer_list<int> v) { for (int x : v) out.push_back((uint8_t)x); };
    put({0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0});
    for (int t = 0; t < 2; ++t) { put({0xFF, 0xDB, 0, 67, t}); out.insert(out.end(), qt[t], qt[t] + 64); }
    put({0xFF, 0xC0, 0, 17, 8, h >> 8, h & 255, w >> 8, w & 255, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1});
    for (int t = 0; t < 2; ++t) {
        put({0xFF, 0xC4, 0, 19 + 12, t}); out.insert(out.end(), kDcN[t], kDcN[t] + 16); for (int i = 0; i < 12; ++i) out.push_back((uint8_t)i);
        put({0xFF, 0xC4, 0, 19 + 162, 0x10 | t}); out.insert(out.end(), kAcN[t], kAcN[t] + 16); out.insert(out.end(), kAcV[t], kAcV[t] + 162);
    }
    put({0xFF, 0xDD, 0, 4, mw >> 8, mw & 255});
    put({0xFF, 0xDA, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0});
    for (int y = 0; y < mh; ++y) { out.insert(out.end(), rows[(size_t)y].begin(), rows[(size_t)y].end()); if (y + 1 < mh) put({0xFF, 0xD0 + (y & 7)}); }
    put({0xFF, 0xD9});
}
} // namespace slrr
