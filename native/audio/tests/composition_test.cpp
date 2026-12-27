/*
 * composition_test.cpp — the vocabulary layer: composition, song, soundscape.
 *
 * Through the session's verb table, exactly as an agent or the CLI would: a
 * composition is declared and set current; a song is declared, its members
 * edited and its loop flag set; the soundscape is started, shared, stopped and
 * asked for status (which forwards into the world's verbs).
 */
#include "vls/session.hpp"

#include <cstdio>
#include <string>

namespace {

int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (cond) ++g_pass;                                                    \
        else {                                                                 \
            ++g_fail;                                                          \
            std::printf("  FAIL %s:%d: %s — ", __FILE__, __LINE__, #cond);    \
            std::printf(__VA_ARGS__);                                          \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

bool ok(const vls::Session::Reply& r) { return r.ok; }
bool has(const vls::Session::Reply& r, const char* s) {
    return r.json.find(s) != std::string::npos;
}

void test_composition_container() {
    std::printf("composition: the container\n");
    vls::Session s;
    CHECK(!ok(s.dispatch("composition.new", "{}")), "a composition needs a name");
    CHECK(ok(s.dispatch("composition.new", "{\"name\":\"c1\"}")), "declare c1");
    CHECK(!ok(s.dispatch("composition.new", "{\"name\":\"c1\"}")), "a name is taken");
    CHECK(ok(s.dispatch("composition.set", "{\"name\":\"c1\"}")), "set c1 current");
    CHECK(!ok(s.dispatch("composition.set", "{\"name\":\"nope\"}")), "set needs an existing name");
    CHECK(has(s.dispatch("composition.status", "{}"), "\"composition\":\"c1\""), "status names the current");
    CHECK(has(s.dispatch("composition.list", "{}"), "\"current\":true"), "list marks the current");
    CHECK(!ok(s.dispatch("composition.remove", "{\"name\":\"main\"}")), "the default main is not removable");
    CHECK(ok(s.dispatch("composition.remove", "{\"name\":\"c1\"}")), "remove c1");
}

void test_song_on_the_transport() {
    std::printf("song: transport-anchored, bounded or looping\n");
    vls::Session s;
    CHECK(!ok(s.dispatch("song.new", "{}")), "a song needs a name");
    CHECK(ok(s.dispatch("song.new", "{\"name\":\"verse\"}")), "declare a song");
    CHECK(ok(s.dispatch("song.member", "{\"name\":\"verse\",\"instance\":\"x\"}")), "add a member");
    CHECK(has(s.dispatch("song.list", "{}"), "\"song\":\"verse\""), "the song is listed");
    CHECK(has(s.dispatch("song.list", "{}"), "\"current\":true"), "a new song is current");
    CHECK(ok(s.dispatch("song.member", "{\"name\":\"verse\",\"instance\":\"x\",\"value\":false}")), "drop a member");
    CHECK(ok(s.dispatch("song.loop", "{\"name\":\"verse\",\"value\":false}")),
          "loop can be set false (recorded)");
    CHECK(has(s.dispatch("song.loop", "{\"name\":\"verse\",\"value\":false}"), "not built"),
          "a bounded song says honestly it is not built yet");
    CHECK(!ok(s.dispatch("song.loop", "{\"name\":\"nope\",\"value\":true}")), "loop needs an existing song");
    CHECK(ok(s.dispatch("song.remove", "{\"name\":\"verse\"}")), "remove a song");
    CHECK(!ok(s.dispatch("song.remove", "{\"name\":\"verse\"}")), "removed twice is not there");
}

void test_soundscape_is_the_world() {
    std::printf("soundscape: world-anchored, unbounded\n");
    vls::Session s;
    CHECK(ok(s.dispatch("soundscape.start", "{}")), "start the soundscape");
    CHECK(has(s.dispatch("soundscape.status", "{}"), "\"paused\":false"), "started: not paused");
    CHECK(ok(s.dispatch("soundscape.shared", "{\"value\":true}")), "set the shared flag");
    CHECK(has(s.dispatch("soundscape.shared", "{\"value\":true}"), "not built"),
          "shared worlds say honestly they are not built yet");
    CHECK(has(s.dispatch("soundscape.status", "{}"), "\"shared\":true"), "status reports shared");
    CHECK(ok(s.dispatch("soundscape.stop", "{}")), "pause the soundscape");
    CHECK(has(s.dispatch("soundscape.status", "{}"), "\"paused\":true"), "stopped: paused");
    CHECK(ok(s.dispatch("soundscape.start", "{}")), "resume the soundscape");
    /* the rest of soundscape.* is the world's verbs, under the noun: a bad emitter
     * is refused by the world, proving the forwarding happened */
    CHECK(!ok(s.dispatch("soundscape.emitter", "{\"id\":\"f\",\"patch\":\"none\"}")),
          "soundscape.emitter reaches the world (and refuses an unknown patch)");
}

} // namespace

int main() {
    test_composition_container();
    test_song_on_the_transport();
    test_soundscape_is_the_world();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
