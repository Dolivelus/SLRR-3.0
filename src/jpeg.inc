// Baseline JPEG (SOF0) decoder. Included by texture.cpp.
//
// Scope is deliberately what the install contains and nothing more: SOF0,
// Huffman coding, 1 or 3 components, 8-bit quantisation tables (16-bit is
// handled too since it costs two lines), restart intervals. Progressive,
// arithmetic coding and 12-bit samples are refused by name rather than
// decoded wrong.

namespace {

struct HuffTable {
    uint8_t  bits[17] = {0};
    uint8_t  vals[256] = {0};
    // Decoding acceleration: for each length, the first code and the index
    // of its first value, plus the largest code of that length.
    int32_t  mincode[17], maxcode[18];
    int32_t  valptr[17];
    bool     present = false;

    void build() {
        int code = 0, k = 0;
        for (int l = 1; l <= 16; l++) {
            valptr[l] = k;
            mincode[l] = code;
            code += bits[l];
            k += bits[l];
            maxcode[l] = code - 1;
            if (bits[l] == 0) maxcode[l] = -1;
            code <<= 1;
        }
        maxcode[17] = 0x7FFFFFFF;
        present = true;
    }
};

struct Component {
    int id = 0, h = 1, v = 1, tq = 0;
    int td = 0, ta = 0;
    int dcPred = 0;
    int bx = 0, by = 0;                 // blocks across / down, padded
    std::vector<uint8_t> pixels;        // bx*8 by by*8
};

struct JpegReader {
    const uint8_t* d;
    size_t n, p = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;
    bool eof = false;

    uint8_t byte() { return p < n ? d[p++] : (eof = true, 0); }
    uint16_t be16() { const uint8_t a = byte(), b = byte(); return (uint16_t)((a << 8) | b); }

    void resetBits() { bitBuf = 0; bitCount = 0; }

    int bit() {
        if (bitCount == 0) {
            if (p >= n) { eof = true; return 0; }
            uint8_t b = d[p++];
            if (b == 0xFF) {
                // A stuffed zero is data; any other marker ends the entropy
                // stream and must not be consumed as bits.
                if (p < n && d[p] == 0x00) p++;
                else { eof = true; return 0; }
            }
            bitBuf = b;
            bitCount = 8;
        }
        bitCount--;
        return (int)((bitBuf >> bitCount) & 1);
    }

    int bits(int k) {
        int v = 0;
        for (int i = 0; i < k; i++) v = (v << 1) | bit();
        return v;
    }
};

int extend(int v, int t) {
    return v < (1 << (t - 1)) ? v - (1 << t) + 1 : v;
}

int decodeHuff(JpegReader& r, const HuffTable& h) {
    int code = r.bit();
    int l = 1;
    while (l <= 16 && (h.maxcode[l] < 0 || code > h.maxcode[l])) {
        code = (code << 1) | r.bit();
        l++;
    }
    if (l > 16) return 0;
    return h.vals[h.valptr[l] + code - h.mincode[l]];
}

const int kZigZag[64] = {
     0, 1, 8,16, 9, 2, 3,10,
    17,24,32,25,18,11, 4, 5,
    12,19,26,33,40,48,41,34,
    27,20,13, 6, 7,14,21,28,
    35,42,49,56,57,50,43,36,
    29,22,15,23,30,37,44,51,
    58,59,52,45,38,31,39,46,
    53,60,61,54,47,55,62,63
};

// Separable float IDCT. Not the fastest, but it is the textbook definition
// and therefore the one least likely to be subtly wrong.
void idct8x8(const int* in, uint8_t* out, int stride) {
    static float cs[8][8];
    static bool built = false;
    if (!built) {
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++)
                cs[x][u] = (float)((u == 0 ? 0.353553390593f : 0.5f)
                                   * std::cos((2 * x + 1) * u * 3.14159265358979 / 16.0));
        built = true;
    }
    float tmp[64];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            float s = 0;
            for (int u = 0; u < 8; u++) s += cs[x][u] * (float)in[y * 8 + u];
            tmp[y * 8 + x] = s;
        }
    for (int x = 0; x < 8; x++)
        for (int y = 0; y < 8; y++) {
            float s = 0;
            for (int v = 0; v < 8; v++) s += cs[y][v] * tmp[v * 8 + x];
            int val = (int)std::lround(s) + 128;
            out[y * stride + x] = (uint8_t)(val < 0 ? 0 : val > 255 ? 255 : val);
        }
}

} // namespace

bool decodeJpeg(const uint8_t* data, size_t n, Image& out, std::string* err) {
    auto fail = [&](const char* why) {
        if (err) *err = why;
        return false;
    };
    if (n < 4 || data[0] != 0xFF || data[1] != 0xD8) return fail("not a JPEG");

    JpegReader r{data, n, 2};
    uint16_t qt[4][64] = {{0}};
    HuffTable hdc[4], hac[4];
    std::vector<Component> comps;
    int width = 0, height = 0, hmax = 1, vmax = 1, restart = 0;
    bool haveFrame = false;

    while (!r.eof) {
        uint8_t m = r.byte();
        if (m != 0xFF) continue;
        while (m == 0xFF && !r.eof) m = r.byte();
        if (r.eof) break;

        if (m == 0xD9) break;                       // EOI
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;

        const size_t segStart = r.p;
        const uint16_t len = r.be16();
        if (len < 2 || segStart + len > n) return fail("segment runs past the end");
        const size_t segEnd = segStart + len;

        switch (m) {
        case 0xDB:                                  // DQT
            while (r.p < segEnd) {
                const uint8_t pq = r.byte();
                const int id = pq & 15, prec = pq >> 4;
                if (id > 3) return fail("bad quant table id");
                for (int i = 0; i < 64; i++)
                    qt[id][i] = prec ? r.be16() : r.byte();
            }
            break;
        case 0xC4:                                  // DHT
            while (r.p < segEnd) {
                const uint8_t tc = r.byte();
                const int id = tc & 15, cls = tc >> 4;
                if (id > 3 || cls > 1) return fail("bad huffman table id");
                HuffTable& h = cls ? hac[id] : hdc[id];
                int total = 0;
                for (int i = 1; i <= 16; i++) { h.bits[i] = r.byte(); total += h.bits[i]; }
                if (total > 256) return fail("huffman table too long");
                for (int i = 0; i < total; i++) h.vals[i] = r.byte();
                h.build();
            }
            break;
        case 0xDD:                                  // DRI
            restart = r.be16();
            break;
        case 0xC0: {                                // SOF0
            r.byte();                               // precision; 8 in practice
            height = r.be16();
            width  = r.be16();
            const int nc = r.byte();
            if (nc != 1 && nc != 3) return fail("only 1 or 3 components supported");
            comps.resize((size_t)nc);
            for (Component& c : comps) {
                c.id = r.byte();
                const uint8_t hv = r.byte();
                c.h = hv >> 4; c.v = hv & 15;
                c.tq = r.byte();
                if (c.h < 1 || c.v < 1 || c.h > 4 || c.v > 4) return fail("bad sampling factor");
                hmax = std::max(hmax, c.h);
                vmax = std::max(vmax, c.v);
            }
            haveFrame = true;
            break;
        }
        case 0xC1: case 0xC2: case 0xC3: case 0xC5: case 0xC6: case 0xC7:
        case 0xC9: case 0xCA: case 0xCB: case 0xCD: case 0xCE: case 0xCF:
            return fail("not a baseline JPEG (progressive or extended)");
        case 0xDA: {                                // SOS
            if (!haveFrame) return fail("scan before frame");
            const int ns = r.byte();
            for (int i = 0; i < ns; i++) {
                const int id = r.byte();
                const uint8_t t = r.byte();
                for (Component& c : comps)
                    if (c.id == id) { c.td = t >> 4; c.ta = t & 15; }
            }
            r.byte(); r.byte(); r.byte();           // Ss, Se, Ah/Al

            const int mcuW = hmax * 8, mcuH = vmax * 8;
            const int mcusX = (width + mcuW - 1) / mcuW;
            const int mcusY = (height + mcuH - 1) / mcuH;
            for (Component& c : comps) {
                c.bx = mcusX * c.h;
                c.by = mcusY * c.v;
                c.pixels.assign((size_t)c.bx * 8 * c.by * 8, 128);
                c.dcPred = 0;
            }

            r.resetBits();
            int sinceRestart = 0;
            int block[64];
            uint8_t px[64];
            for (int my = 0; my < mcusY && !r.eof; my++)
                for (int mx = 0; mx < mcusX && !r.eof; mx++) {
                    if (restart && sinceRestart == restart) {
                        // Byte-align, consume the RSTn marker, reset predictors.
                        r.resetBits();
                        while (r.p + 1 < r.n && !(r.d[r.p] == 0xFF
                                                  && r.d[r.p + 1] >= 0xD0
                                                  && r.d[r.p + 1] <= 0xD7)) r.p++;
                        if (r.p + 1 < r.n) r.p += 2;
                        for (Component& c : comps) c.dcPred = 0;
                        sinceRestart = 0;
                    }
                    for (Component& c : comps)
                        for (int by = 0; by < c.v; by++)
                            for (int bx = 0; bx < c.h; bx++) {
                                std::memset(block, 0, sizeof block);
                                const HuffTable& dh = hdc[c.td];
                                const HuffTable& ah = hac[c.ta];
                                if (!dh.present || !ah.present) return fail("missing huffman table");
                                const int t = decodeHuff(r, dh);
                                int diff = t ? extend(r.bits(t), t) : 0;
                                c.dcPred += diff;
                                block[0] = c.dcPred * qt[c.tq][0];
                                for (int k = 1; k < 64;) {
                                    const int rs = decodeHuff(r, ah);
                                    const int s = rs & 15, run = rs >> 4;
                                    if (s == 0) {
                                        if (run != 15) break;
                                        k += 16;
                                        continue;
                                    }
                                    k += run;
                                    if (k > 63) break;
                                    block[kZigZag[k]] = extend(r.bits(s), s) * qt[c.tq][k];
                                    k++;
                                }
                                idct8x8(block, px, 8);
                                const int ox = (mx * c.h + bx) * 8;
                                const int oy = (my * c.v + by) * 8;
                                const int stride = c.bx * 8;
                                for (int y = 0; y < 8; y++)
                                    std::memcpy(&c.pixels[(size_t)(oy + y) * stride + ox],
                                                &px[y * 8], 8);
                            }
                    sinceRestart++;
                }

            // Upsample and colour-convert.
            out.width = (uint32_t)width;
            out.height = (uint32_t)height;
            out.rgba.assign((size_t)width * height * 4, 255);
            for (int y = 0; y < height; y++)
                for (int x = 0; x < width; x++) {
                    uint8_t* o = &out.rgba[((size_t)y * width + x) * 4];
                    // Triangle ("fancy") upsampling for subsampled planes.
                    // Nearest-neighbour costs nothing on luma but shows up as
                    // a visible chroma stairstep on sharp edges, and against a
                    // reference decoder it was the whole residual: alpha, from
                    // a non-subsampled stream, matched to 0.01 mean while
                    // chroma was 0.18. The half-pixel offset is what makes a
                    // 2x plane land on libjpeg's 3:1 weights.
                    auto sample = [&](const Component& c) -> int {
                        const int stride = c.bx * 8;
                        const int cw = (width * c.h + hmax - 1) / hmax;
                        const int ch = (height * c.v + vmax - 1) / vmax;
                        if (c.h == hmax && c.v == vmax)
                            return c.pixels[(size_t)y * stride + x];
                        const float fx = (x + 0.5f) * (float)c.h / (float)hmax - 0.5f;
                        const float fy = (y + 0.5f) * (float)c.v / (float)vmax - 0.5f;
                        int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
                        const float tx = fx - (float)x0, ty = fy - (float)y0;
                        const int x1 = std::min(std::max(x0 + 1, 0), cw - 1);
                        const int y1 = std::min(std::max(y0 + 1, 0), ch - 1);
                        x0 = std::min(std::max(x0, 0), cw - 1);
                        y0 = std::min(std::max(y0, 0), ch - 1);
                        const float a = (float)c.pixels[(size_t)y0 * stride + x0];
                        const float b = (float)c.pixels[(size_t)y0 * stride + x1];
                        const float cc = (float)c.pixels[(size_t)y1 * stride + x0];
                        const float dd = (float)c.pixels[(size_t)y1 * stride + x1];
                        const float top = a + (b - a) * tx;
                        const float bot = cc + (dd - cc) * tx;
                        return (int)std::lround(top + (bot - top) * ty);
                    };
                    if (comps.size() == 1) {
                        const int g = sample(comps[0]);
                        o[0] = o[1] = o[2] = (uint8_t)g;
                    } else {
                        const float Y  = (float)sample(comps[0]);
                        const float Cb = (float)sample(comps[1]) - 128.0f;
                        const float Cr = (float)sample(comps[2]) - 128.0f;
                        const float rr = Y + 1.402f * Cr;
                        const float gg = Y - 0.344136f * Cb - 0.714136f * Cr;
                        const float bb = Y + 1.772f * Cb;
                        o[0] = (uint8_t)(rr < 0 ? 0 : rr > 255 ? 255 : (int)std::lround(rr));
                        o[1] = (uint8_t)(gg < 0 ? 0 : gg > 255 ? 255 : (int)std::lround(gg));
                        o[2] = (uint8_t)(bb < 0 ? 0 : bb > 255 ? 255 : (int)std::lround(bb));
                    }
                    o[3] = 255;
                }
            return true;
        }
        default:
            r.p = segEnd;                           // APPn, COM, anything else
            break;
        }
        r.p = segEnd;
    }
    return fail("no scan found");
}
