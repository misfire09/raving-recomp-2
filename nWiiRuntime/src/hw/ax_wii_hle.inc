// Limited Wii AX command processor. Guest addresses and parameter blocks use
// big-endian words. This is an independent implementation of the AX interface.
// Reference: Dolphin's documented AXWii / AX parameter block definitions.
namespace ax_wii {
static constexpr int frames = 96;
static int32_t mix[15][frames]{};
static uint16_t last_volume = 0x8000;
static uint16_t aux_volume[3] = {0x8000, 0x8000, 0x8000};
static uint16_t compressor_position = 0;
static int16_t clip(int64_t n) { return (int16_t)std::clamp<int64_t>(n, -32768, 32767); }
static uint16_t word(uint32_t a) { return g_mmu->read16(a); }
static uint32_t pair(uint32_t a) { return ((uint32_t)word(a) << 16) | word(a + 2); }
static void put(uint32_t a, uint32_t v) { g_mmu->write16(a, v >> 16); g_mmu->write16(a + 2, v); }
static bool ram(uint32_t a, uint32_t n) {
    uint64_t p = a & 0x3fffffffu, end = p + n;
    return end <= g_mmu->mem1.size() - 8 ||
        (p >= 0x10000000ull && end <= 0x10000000ull + g_mmu->mem2.size() - 8);
}
static uint8_t sample_byte(uint32_t a) {
    // Wii accelerator addresses with bit 28 set refer to the ARAM backing
    // store (MEM2 in this runtime); other addresses refer to main RAM.
    uint32_t p = a & 0x0fffffffu;
    if (a & 0x10000000u) {
        return p < g_mmu->mem2.size() - 8 ? g_mmu->mem2[p] : 0;
    }
    return p < g_mmu->mem1.size() - 8 ? g_mmu->mem1[p] : 0;
}
static bool trace_enabled() {
    static const bool enabled = std::getenv("NWII_AXTRACE") != nullptr;
    return enabled;
}
static unsigned active_voices = 0, invalid_voices = 0;
static void voice(uint32_t pb) {
    if (word(pb + 16) != 1) return;
    ++active_voices;
    uint32_t ctrl = pair(pb + 12);
    // The game's 0x347112ba AX microcode omits the update words.
    auto valid_format = [](uint16_t f) { return f == 0 || f == 10 || f == 25; };
    int env = 53;
    int addr = env + 2, ad = addr + 8, src = ad + 20;
    auto rd = [&](int i) { return word(pb + 2 * i); };
    auto wr = [&](int i, uint16_t v) { g_mmu->write16(pb + 2 * i, v); };
    auto p32 = [&](int i) { return ((uint32_t)rd(i) << 16) | rd(i + 1); };
    uint16_t fmt = rd(addr + 1), looping = rd(addr);
    if (!valid_format(fmt)) { ++invalid_voices; return; }
    uint32_t loop = p32(addr + 2) & 0x3fffffffu;
    uint32_t end = p32(addr + 4) & 0x3fffffffu;
    uint32_t cur = p32(addr + 6) & 0xbfffffffu;
    uint32_t ratio = p32(src), frac = rd(src + 2);
    if (ratio > 0x40000u) ratio = 0x40000u;
    int16_t hist[4] = {(int16_t)rd(src+3), (int16_t)rd(src+4),
                       (int16_t)rd(src+5), (int16_t)rd(src+6)};
    int16_t yn1 = (int16_t)rd(ad + 18), yn2 = (int16_t)rd(ad + 19);
    uint16_t pred = rd(ad + 17), gain = rd(ad + 16);
    int16_t coefs[16];
    for (int i = 0; i < 16; ++i) coefs[i] = (int16_t)rd(ad+i);
    bool running = true;
    // Position reached after the last sample. The end address is inclusive.
    // An ADPCM end that points into a frame header stops before the header.
    // Dolphin's accelerator uses the same three cases.
    const uint32_t stop = fmt != 0 || (end & 15) > 1 ? end + 1 : end & ~15u;
    auto input = [&]() -> int16_t {
        if (!running) return 0;
        int16_t out = 0;
        if (fmt == 0) {
            if ((cur & 15) < 2) {
                pred = sample_byte((cur & ~15u) >> 1);
                cur = (cur & ~15u) + 2;
            }
            uint8_t b = sample_byte(cur >> 1);
            int n = (cur & 1) ? (b & 15) : (b >> 4);
            if (n >= 8) n -= 16;
            int ci = ((pred >> 4) & 7) * 2;
            int64_t v = (int64_t)n * (1 << (pred & 15)) +
                ((1024LL + coefs[ci] * (int64_t)yn1 +
                  coefs[ci+1] * (int64_t)yn2) >> 11);
            out = clip(v);
            ++cur;
            yn2 = yn1; yn1 = out;
        } else {
            int16_t raw;
            if (fmt == 10) {
                uint32_t p = cur * 2;
                raw = (int16_t)(((uint16_t)sample_byte(p) << 8) | sample_byte(p+1));
            } else {
                raw = (int16_t)((int8_t)sample_byte(cur) * 256);
            }
            int ci = ((pred >> 4) & 7) * 2;
            out = (int16_t)(((int64_t)(int16_t)gain * raw >> 11) +
                (((int64_t)coefs[ci] * yn1) >> 11) +
                (((int64_t)coefs[ci+1] * yn2) >> 11));
            yn2 = yn1; yn1 = out; ++cur;
        }
        if (cur == stop) {
            cur = loop;
            if (!looping) running = false;
            else {
                pred = rd(ad + 20 + 7);
                if (rd(9) != 1) {
                    yn1 = (int16_t)rd(ad + 20 + 8);
                    yn2 = (int16_t)rd(ad + 20 + 9);
                }
            }
        }
        return out;
    };
    // Loop context offsets follow the SRC block (7 words), after ADPCM.
    // The first loop-context word is pred/scale.
    uint16_t vol = rd(env), delta = rd(env + 1);
    // The Wii parameter block places the loop context after SRC,
    // followed by the optional low-pass filter.
    const int lpf = src + 10;
    const bool filter_enabled = rd(lpf) != 0;
    int16_t filter_history = (int16_t)rd(lpf + 1);
    const uint16_t filter_a = rd(lpf + 2);
    const int16_t filter_b = (int16_t)rd(lpf + 3);
    uint16_t volumes[12], deltas[12];
    for (int c = 0; c < 12; ++c) {
        volumes[c] = rd(10 + c * 2);
        deltas[c] = rd(11 + c * 2);
    }
    bool ramp_main = ctrl & 4;
    const uint32_t flags[12] = {5, 6, 0x50000, 0x60000, 0xA00000,
        0xC00000, 0x14000000, 0x18000000, 0x18, 0x180000, 0x3000000, 0x60000000};
    uint16_t src_type = rd(4);
    // Resolve the routing once. Most voices feed two of the twelve outputs.
    static constexpr uint32_t ramp_flags[12] = {
        4, 4, 0x40000, 0x40000, 0x800000, 0x800000,
        0x10000000, 0x10000000, 0x10, 0x100000, 0x2000000, 0x40000000};
    struct Route { int32_t* out; uint16_t* volume; uint16_t delta; } routes[12];
    int route_count = 0;
    for (int c = 0; c < 12; ++c) {
        if (!(ctrl & flags[c])) continue;
        // Map PB order (L/R pairs, then surrounds) to bus channels.
        int bus = c < 8 ? (c / 2) * 3 + (c & 1) : (c - 8) * 3 + 2;
        const bool ramp = (c < 2 && ramp_main) || (c >= 2 && (ctrl & ramp_flags[c]));
        routes[route_count++] = {mix[bus], &volumes[c], ramp ? deltas[c] : (uint16_t)0};
    }
    static unsigned voice_traces = 0;
    bool trace_voice = trace_enabled() && voice_traces++ < 16;
    if (trace_voice) {
        std::cout << "[AX voice] pb=" << std::hex << pb << " ctrl=" << ctrl
                  << " fmt=" << fmt << " cur=" << cur << " end=" << end
                  << " ratio=" << ratio << " vol=" << vol
                  << " L=" << volumes[0] << " R=" << volumes[1]
                  << " gain=" << gain << " src=" << src_type
                  << std::dec << "\n";
    }
    for (int i = 0; i < frames; ++i) {
        uint32_t pos = frac + ratio;
        if (src_type == 2) {
            hist[0] = hist[1]; hist[1] = hist[2]; hist[2] = hist[3]; hist[3] = input();
            pos = frac;
        }
        while (pos >= 0x10000u) {
            hist[0] = hist[1]; hist[1] = hist[2]; hist[2] = hist[3]; hist[3] = input();
            pos -= 0x10000u;
        }
        frac = pos;
        int16_t s = src_type == 2 ? hist[3] :
            (int16_t)(((int64_t)hist[0] * (65536 - frac) + (int64_t)hist[1] * frac) >> 16);
        s = clip(((int64_t)s * vol) >> 15);
        vol = (uint16_t)(vol + delta);
        if (filter_enabled) {
            s = clip(((int64_t)filter_a * s + (int64_t)filter_b * filter_history) >> 15);
            filter_history = s;
        }
        for (int r = 0; r < route_count; ++r) {
            Route& route = routes[r];
            route.out[i] += clip(((int64_t)s * *route.volume) >> 15);
            *route.volume = (uint16_t)(*route.volume + route.delta);
        }
    }
    wr(8, running ? 1 : 0);
    wr(env, vol);
    if (filter_enabled) wr(lpf + 1, (uint16_t)filter_history);
    wr(addr + 6, cur >> 16); wr(addr + 7, cur);
    wr(ad + 17, pred); wr(ad + 18, yn1); wr(ad + 19, yn2);
    wr(src + 2, frac);
    for (int i = 0; i < 4; ++i) wr(src + 3 + i, hist[i]);
    for (int c = 0; c < 12; ++c) wr(10 + c * 2, volumes[c]);
}
static int execute(uint32_t addr, unsigned count) {
    if (!g_mmu || !count || count > 2048 || !ram(addr, count * 2)) return 0;
    static unsigned traces = 0;
    unsigned list_number = traces++;
    bool trace = trace_enabled() && list_number < 4;
    active_voices = invalid_voices = 0;
    if (trace) std::cout << "[AX] list " << std::hex << addr << std::dec << " words=" << count << " commands";
    unsigned idx = 0;
    int syncs = 0;
    auto take = [&]() -> uint16_t { if (idx >= count) return 0; return word(addr + 2 * idx++); };
    auto take32 = [&]() -> uint32_t { uint32_t hi = take(); return (hi << 16) | take(); };
    auto load = [&](uint32_t p, int c, int i) -> int32_t {
        return ram(p, 12 * frames) ? (int32_t)g_mmu->read32(p + (c * frames + i) * 4) : 0;
    };
    while (idx < count) {
        unsigned cmd = take();
        if (trace) std::cout << " " << cmd;
        if (cmd == 0) {
            uint32_t p = take32();
            for (int c = 0; c < 15; ++c) {
                // AX setup lists have 12 regular buses followed by 8 WM buses.
                // Only the regular stereo/surround buses are rendered here.
                int32_t base = ram(p, 60) ? (int32_t)g_mmu->read32(p + c * 6) : 0;
                int16_t delta = ram(p, 60) ? (int16_t)word(p + c * 6 + 4) : 0;
                for (int i = 0; i < frames; ++i)
                    mix[c][i] = (int32_t)((uint32_t)base + (uint32_t)(i * delta));
            }
        } else if (cmd >= 1 && cmd <= 3) {
            uint32_t p = take32();
            for (int i = 0; i < frames; ++i) {
                int32_t a = load(p, 0, i);
                int32_t b = cmd == 3 ? load(p, 1, i) : a;
                mix[0][i] += cmd == 2 ? -a : a;
                mix[1][i] += cmd == 3 ? -b : a;
            }
        } else if (cmd == 4) {
            uint32_t p = take32();
            if (trace) {
                std::cout << "(pb=" << std::hex << p << " head";
                if (ram(p, 200)) for (int j = 0; j < 100; ++j) {
                    if (j % 10 == 0) std::cout << " |";
                    std::cout << " " << word(p + j*2);
                }
                std::cout << std::dec << ")";
            }
            for (int n = 0; p && n < 256 && ram(p, 200); ++n) {
                uint32_t next = pair(p);
                voice(p);
                if (next == p) break;
                p = next;
            }
        } else if (cmd >= 5 && cmd <= 7) {
            uint16_t vol = take(); uint32_t dst = take32(), src = take32();
            int bus = (cmd - 4) * 3;
            for (int c = 0; c < 3; ++c) for (int i = 0; i < frames; ++i) {
                if (dst && ram(dst, 12 * frames)) put(dst + (c * frames + i) * 4, mix[bus+c][i]);
                int64_t v = load(src, c, i);
                int ramp = aux_volume[cmd-5] + (int)(vol - aux_volume[cmd-5]) * i / frames;
                mix[c][i] += (int32_t)((v * ramp) >> 15);
            }
            aux_volume[cmd-5] = vol;
        } else if (cmd == 8 || cmd == 9) {
            uint16_t vol = take(); uint32_t a[6]; for (auto& v : a) v = take32();
            int bus = cmd == 8 ? 3 : 6;
            // The first two addresses receive the auxiliary buses. The
            // remaining four supply separate main and auxiliary-C inputs.
            if (a[0] && ram(a[0], 3 * frames * 4))
                for (int c = 0; c < 3; ++c) for (int i = 0; i < frames; ++i)
                    put(a[0] + (c * frames + i) * 4, mix[bus + c][i]);
            if (a[1] && ram(a[1], frames * 4))
                for (int i = 0; i < frames; ++i)
                    put(a[1] + i * 4, mix[cmd == 8 ? 13 : 14][i]);
            const int destinations[4] = {0, 1, 2, 12};
            for (int c = 0; c < 4; ++c) {
                if (!a[c + 2] || !ram(a[c + 2], frames * 4)) continue;
                for (int i = 0; i < frames; ++i) {
                    int ramp = aux_volume[cmd-8] + (int)(vol-aux_volume[cmd-8]) * i / frames;
                    int32_t sample = (int32_t)g_mmu->read32(a[c + 2] + i * 4);
                    mix[destinations[c]][i] += (int32_t)(((int64_t)sample * ramp) >> 15);
                }
            }
            aux_volume[cmd-8] = vol;
        } else if (cmd == 10) {
            uint16_t threshold = take(), release = take();
            uint32_t table = take32();
            bool triggered = false;
            for (int i = 0; i < frames; ++i) {
                int64_t l = mix[0][i], r = mix[1][i];
                if (l > threshold || l < -(int64_t)threshold ||
                    r > threshold || r < -(int64_t)threshold) {
                    triggered = true;
                    break;
                }
            }
            uint32_t entry = 0;
            bool apply = false;
            if (triggered) {
                entry = compressor_position;
                compressor_position = release;
                apply = true;
            } else if (compressor_position) {
                entry = 11u + --compressor_position;
                apply = true;
            }
            uint64_t ramp = (uint64_t)table + (uint64_t)entry * frames * 2;
            if (apply && table && ramp <= UINT32_MAX && ram((uint32_t)ramp, frames * 2)) {
                for (int i = 0; i < frames; ++i) {
                    uint16_t coefficient = word((uint32_t)ramp + i * 2);
                    for (int c = 0; c < 2; ++c)
                        mix[c][i] = (int32_t)(((int64_t)mix[c][i] * coefficient) >> 15);
                }
            }
        }
        else if (cmd == 11 || cmd == 12) {
            uint16_t vol = take(); uint32_t surround = take32(), out = take32();
            for (int i = 0; i < frames; ++i) {
                int ramp = last_volume + (int)(vol-last_volume)*i/frames;
                if (surround && ram(surround, frames * 4)) put(surround+i*4, mix[2][i]);
                if (cmd == 12 && surround && ram(surround, frames * 8))
                    put(surround + frames * 4 + i * 4, mix[12][i]);
                if (ram(out, frames * 4)) {
                    g_mmu->write16(out+i*4, clip(((int64_t)mix[1][i]*ramp)>>15));
                    g_mmu->write16(out+i*4+2, clip(((int64_t)mix[0][i]*ramp)>>15));
                }
            }
            if (trace_enabled()) {
                static unsigned outputs = 0;
                int peak = 0;
                for (int i = 0; i < frames; ++i)
                    peak = std::max(peak, (int)std::max(std::abs((int)clip(mix[0][i])),
                                                       std::abs((int)clip(mix[1][i]))));
                if (outputs++ < 8 || (peak && outputs < 100))
                    std::cout << "[AX output] list=" << list_number << " out=" << std::hex << out
                              << " volume=" << vol << std::dec << " active=" << active_voices
                              << " invalid=" << invalid_voices << " peak=" << peak << "\n";
            }
            if (audio_trace_enabled() && ram(out, frames * 4))
                audio_trace('X', out, frames * 4, active_voices, audio_trace_hash(out));
            last_volume = vol; ++syncs;
        } else if (cmd == 13) { for (int j = 0; j < 8; ++j) take(); }
        else if (cmd == 14) break;
        else break;
    }
    if (trace) std::cout << "\n";
    return syncs;
}
}
