/*
 * shared_time_test.cpp — one score on a clock several machines share (2026-11-25).
 *
 * A game whose players are on several machines wants them to hear the same music at the same moment: every
 * machine seeks its transport to the shared time, spawns its beds where the shared time puts them, and gives
 * the engine its own day. Measured here:
 *
 *   1. A late joiner (a fresh engine that seeks to t) renders, once the tails of what it missed have died, the
 *      SAME samples as an engine that has played since 0.
 *   2. A seek moves the transport itself (status' transport_s), not only its instances.
 *   3. start_s: a free-running instance begins that far into its cycle (modulo it, negative too), and a bed
 *      spawned late at the shared phase renders what one spawned early renders.
 *   4. set_hours: the hour the patches and rules read is the host's, wrapped into 0..24; NaN gives the wall
 *      clock back.
 *   6. A late joiner hears the notes ALREADY sounding: a two-second pad that began before the seek is there,
 *      at its phase, from the first block (before 2026-11-25 a seek waited for the next note's start).
 *   5. shared_phase: a Free instance spawned late takes the transport's phase, and a seek moves it with the
 *      music: a bed spawned at any moment on a machine that seeks to the shared time renders what a bed
 *      running since the beginning renders.
 */
#include "vls/engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

int g_fail = 0, g_pass = 0;

#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        if (cond) {                                                        \
            ++g_pass;                                                      \
        } else {                                                           \
            ++g_fail;                                                      \
            std::printf("  FAIL %s:%d: %s — ", __FILE__, __LINE__, #cond); \
            std::printf(__VA_ARGS__);                                      \
            std::printf("\n");                                             \
        }                                                                  \
    } while (0)

/* A one-voice loop: a short sine note every quarter second, two seconds a cycle (the engine test's shape). */
std::string loop_snapshot() {
    std::string notes;
    for (int i = 0; i < 8; ++i) {
        char b[160];
        std::snprintf(b, sizeof b, "%s{\"pitch\":%d,\"velocity\":110,\"start_s\":%g,\"length_s\":0.08}", i ? "," : "",
                      60 + (i * 5) % 12, i * 0.25);
        notes += b;
    }
    return std::string("{\"meta\":{\"ppqn\":96,\"bpm\":120,\"beats_per_bar\":4,\"beat_unit\":4,\"duration_ticks\":0,"
                       "\"duration_s\":2},\"voices\":[{\"generator\":\"osc1\",\"kind\":\"osc\",\"content\":{\"wave\":\"sine\"},"
                       "\"sequencer\":{\"name\":\"seq\"},\"clock\":null,\"sample\":null,\"effects\":[],\"notes\":[") +
           notes + "],\"route\":[\"osc1\",\"output1\"]}],\"outputs\":[{\"name\":\"output1\",\"gain\":1}]}";
}

void pull(vls::Engine& e, int frames, std::vector<float>& rec, int block = 128) {
    std::vector<float> buf(2 * block);
    while (frames > 0) {
        const int n = std::min(frames, block);
        e.process(buf.data(), n);
        for (int i = 0; i < n; ++i) rec.push_back(buf[2 * i]);
        frames -= n;
    }
}

double worst_between(const std::vector<float>& a, size_t a0, const std::vector<float>& b, size_t b0, size_t n) {
    double w = 0;
    for (size_t i = 0; i < n && a0 + i < a.size() && b0 + i < b.size(); ++i) w = std::max(w, (double)std::fabs(a[a0 + i] - b[b0 + i]));
    return w;
}

double peak(const std::vector<float>& x, size_t a, size_t n) {
    double p = 0;
    for (size_t i = a; i < a + n && i < x.size(); ++i) p = std::max(p, (double)std::fabs(x[i]));
    return p;
}

const int kSr = 48000;

void test_late_joiner_hears_the_same() {
    vls::Engine a(kSr), b(kSr);
    for (vls::Engine* e : {&a, &b}) {
        CHECK(e->define("loop", loop_snapshot(), "").ok, "define");
        vls::SpawnOptions o;
        o.clock = vls::Clock::Transport;
        CHECK(e->spawn("loop", "loop", o).ok, "spawn");
        e->play();
    }
    const double t = 5.125;   // the shared time when b joins: between two notes
    std::vector<float> ra, rb;
    pull(a, (int)std::llround(t * kSr), ra);
    b.seek(t);
    pull(b, kSr, rb);
    pull(a, kSr, ra);
    const size_t skip = kSr / 2;   // what b missed (a note's tail at the seek) has died by then
    const double w = worst_between(ra, (size_t)std::llround(t * kSr) + skip, rb, skip, kSr / 2);
    CHECK(peak(rb, skip, kSr / 2) > 0.05, "b is playing (peak %.3f)", peak(rb, skip, kSr / 2));
    CHECK(w < 1e-5, "a late joiner renders the same samples (worst %.2e)", w);
    // the transport went too
    const double ts = b.status().transport_s;
    CHECK(std::fabs(ts - (t + 1.0)) < 0.01, "transport_s after a seek is the shared time (got %.3f, want %.3f)", ts, t + 1.0);
    // a far-off shared time (a world a year old) is no different
    vls::Engine c(kSr);
    c.define("loop", loop_snapshot(), "");
    vls::SpawnOptions o;
    c.spawn("loop", "loop", o);
    c.play();
    const double year = 365.0 * 86400.0 + t;
    c.seek(year);
    std::vector<float> rc;
    pull(c, kSr, rc);
    CHECK(worst_between(rb, skip, rc, skip, kSr / 2) < 1e-5, "a year in, the same bars");
}

void test_start_s() {
    vls::Engine e(kSr);
    e.define("loop", loop_snapshot(), "");
    vls::SpawnOptions o;
    o.clock = vls::Clock::Free;
    o.start_s = 3.25;
    CHECK(e.spawn("bed", "loop", o).ok, "spawn");
    o.start_s = -0.5;
    CHECK(e.spawn("bed2", "loop", o).ok, "spawn");
    std::vector<float> r;
    pull(e, 128, r);
    for (const auto& s : e.status().slots) {
        const double want = s.name == "bed" ? 1.25 : 1.5;
        CHECK(std::fabs(s.position_s - (want + 128.0 / kSr)) < 1e-3, "%s begins %.3f s into its cycle (got %.3f)", s.name.c_str(),
              want, s.position_s - 128.0 / kSr);
    }
    // a bed spawned late at the shared phase renders what one spawned early renders
    vls::Engine early(kSr), late(kSr);
    early.define("loop", loop_snapshot(), "");
    late.define("loop", loop_snapshot(), "");
    vls::SpawnOptions f;
    f.clock = vls::Clock::Free;
    early.spawn("bed", "loop", f);
    std::vector<float> re, rl;
    const double t = 7.625;
    pull(early, (int)std::llround(t * kSr), re);
    f.start_s = t;
    late.spawn("bed", "loop", f);
    pull(late, kSr, rl);
    pull(early, kSr, re);
    const size_t skip = kSr / 2;
    CHECK(worst_between(re, (size_t)std::llround(t * kSr) + skip, rl, skip, kSr / 2) < 1e-5, "a late bed at the shared phase");
}

void test_hours() {
    vls::Engine e(kSr);
    e.set_hours(13.5);
    CHECK(std::fabs(e.hours() - 13.5) < 1e-12, "the host's hour (got %.3f)", e.hours());
    e.set_hours(25.0);
    CHECK(std::fabs(e.hours() - 1.0) < 1e-12, "wrapped into a day (got %.3f)", e.hours());
    e.set_hours(-1.0);
    CHECK(std::fabs(e.hours() - 23.0) < 1e-12, "wrapped from below (got %.3f)", e.hours());
    e.set_hours(std::numeric_limits<double>::quiet_NaN());
    CHECK(e.hours() >= 0 && e.hours() < 24, "NaN: the wall clock again (got %.3f)", e.hours());
}

void test_shared_phase() {
    vls::Engine a(kSr), b(kSr);
    for (vls::Engine* e : {&a, &b}) {
        e->define("loop", loop_snapshot(), "");
        e->play();
    }
    vls::SpawnOptions f;
    f.clock = vls::Clock::Free;
    f.shared_phase = true;
    a.spawn("bed", "loop", f);   // a has had its bed since 0
    std::vector<float> ra, rb;
    const double t = 9.375;
    pull(a, (int)std::llround(t * kSr), ra);
    b.seek(t - 1.5);             // b joined a while ago, seeking to the shared time of then
    pull(b, (int)std::llround(1.5 * kSr) - 4096, rb);
    b.spawn("bed", "loop", f);   // and its bed comes now, mid-cycle: the transport's phase
    pull(b, 4096, rb);
    rb.clear();
    pull(b, kSr, rb);
    pull(a, kSr, ra);
    const size_t skip = kSr / 2;
    CHECK(peak(rb, skip, kSr / 2) > 0.05, "b's bed is playing");
    CHECK(worst_between(ra, (size_t)std::llround(t * kSr) + skip, rb, skip, kSr / 2) < 1e-5, "a late bed on the shared clock");
    // a seek moves it with the music (a Free one without shared_phase stays where it was)
    vls::SpawnOptions plain;
    plain.clock = vls::Clock::Free;
    b.spawn("free", "loop", plain);
    std::vector<float> scratch;
    pull(b, 128, scratch);
    double before_free = 0;
    for (const auto& s : b.status().slots)
        if (s.name == "free") before_free = s.position_s;
    b.seek(0.75);
    pull(b, 128, scratch);
    for (const auto& s : b.status().slots) {
        if (s.name == "bed") CHECK(std::fabs(s.position_s - (0.75 + 128.0 / kSr)) < 1e-3, "the shared bed went with the seek (%.3f)", s.position_s);
        if (s.name == "free") CHECK(std::fabs(s.position_s - (before_free + 128.0 / kSr)) < 1e-3, "a plain Free one did not (%.3f)", s.position_s);
    }
}

void test_notes_in_progress() {
    // one long note a cycle: a pad that sounds for 1.8 of every 2 seconds
    const std::string pad = std::string("{\"meta\":{\"ppqn\":96,\"bpm\":120,\"beats_per_bar\":4,\"beat_unit\":4,\"duration_ticks\":0,"
                                        "\"duration_s\":2},\"voices\":[{\"generator\":\"osc1\",\"kind\":\"osc\",\"content\":{\"wave\":\"saw\"},"
                                        "\"sequencer\":{\"name\":\"seq\"},\"clock\":null,\"sample\":null,\"effects\":[],\"notes\":["
                                        "{\"pitch\":57,\"velocity\":110,\"start_s\":0.1,\"length_s\":1.8}"
                                        "],\"route\":[\"osc1\",\"output1\"]}],\"outputs\":[{\"name\":\"output1\",\"gain\":1}]}");
    vls::Engine a(kSr), b(kSr);
    for (vls::Engine* e : {&a, &b}) {
        e->define("pad", pad, "");
        vls::SpawnOptions o;
        e->spawn("pad", "pad", o);
        e->play();
    }
    const double t = 41.0;   // 1.0 s into a cycle: the pad began 0.9 s ago
    std::vector<float> ra, rb;
    pull(a, (int)std::llround(t * kSr), ra);
    b.seek(t);
    pull(b, kSr / 2, rb);
    pull(a, kSr / 2, ra);
    const size_t at = (size_t)std::llround(t * kSr);
    CHECK(peak(rb, 256, kSr / 4) > 0.1, "the pad is heard at once (peak %.3f)", peak(rb, 256, kSr / 4));
    const double w = worst_between(ra, at + 256, rb, 256, kSr / 4);
    CHECK(w < 1e-4, "and it is the same pad, at its phase (worst %.2e)", w);
}

}  // namespace

int main() {
    test_late_joiner_hears_the_same();
    test_start_s();
    test_hours();
    test_shared_phase();
    test_notes_in_progress();
    std::printf("shared time: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
