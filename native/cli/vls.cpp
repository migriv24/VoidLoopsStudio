/*
 * native/cli/vls.cpp — `vls`, the audio library on a command line.
 *
 *   vls describe                          the verb table (JSON)
 *   vls devices                           backends and output devices
 *   vls tone [--hz 440] [--seconds 1]     a test sine: can this machine make sound?
 *   vls play <snapshot.json> [--seconds N] [--slot NAME]...
 *                                         play live, printing the transport once a second
 *   vls render <snapshot.json>... <out.wav> [--loop] [--seconds N] [--rate 44100]
 *                                         offline; several snapshots render as lock-step slots
 *   vls do <verb> ['<json>']              one verb on a fresh session
 *   vls serve                             a line protocol on stdin/stdout: each line is
 *                                         `<verb> <json>`, each answer one envelope line.
 *                                         How a process that does not link us (Void Squid's
 *                                         studio, a script) drives a live engine.
 *
 * Device options for tone/play/serve: --backend NAME --device ID --rate HZ --buffer FRAMES.
 * Every command prints the envelopes it dispatches, so a run is its own transcript.
 */
#include "vls/session.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string quote(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        o += c;
    }
    return o + "\"";
}

struct Opts {
    std::vector<std::string> pos;
    std::string backend, device, slot_prefix = "s";
    std::vector<std::string> slots;
    int rate = 0, buffer = 0;
    double seconds = 0, hz = 440;
    bool loop = false;
};

Opts parse(int argc, char** argv, int from) {
    Opts o;
    for (int i = from; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--backend") o.backend = next();
        else if (a == "--device") o.device = next();
        else if (a == "--rate") o.rate = std::atoi(next().c_str());
        else if (a == "--buffer") o.buffer = std::atoi(next().c_str());
        else if (a == "--seconds") o.seconds = std::atof(next().c_str());
        else if (a == "--hz") o.hz = std::atof(next().c_str());
        else if (a == "--slot") o.slots.push_back(next());
        else if (a == "--loop") o.loop = true;
        else o.pos.push_back(a);
    }
    return o;
}

std::string open_args(const Opts& o) {
    std::string j = "{";
    auto add = [&](const std::string& kv) { j += (j.size() > 1 ? "," : "") + kv; };
    if (!o.backend.empty()) add("\"backend\":" + quote(o.backend));
    if (!o.device.empty()) add("\"device\":" + quote(o.device));
    if (o.rate > 0) add("\"sample_rate\":" + std::to_string(o.rate));
    if (o.buffer > 0) add("\"buffer_frames\":" + std::to_string(o.buffer));
    return j + "}";
}

vls::Session::Reply run(vls::Session& s, const std::string& verb, const std::string& args) {
    vls::Session::Reply r = s.dispatch(verb, args);
    std::printf("%s %s\n  -> %s\n", verb.c_str(), args.c_str(), r.json.c_str());
    std::fflush(stdout);
    return r;
}

int usage() {
    std::fprintf(stderr,
                 "usage: vls describe | devices | tone | play <snapshot.json> | "
                 "render <snapshot.json>... <out.wav> | do <verb> [json] | serve\n"
                 "       device options: --backend NAME --device ID --rate HZ --buffer FRAMES\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string cmd = argv[1];
    Opts o = parse(argc, argv, 2);
    vls::Session s(o.rate > 0 ? o.rate : 48000);

    if (cmd == "describe") { std::printf("%s\n", vls::Session::describe().c_str()); return 0; }
    if (cmd == "devices") return run(s, "devices", "{}").ok ? 0 : 1;
    if (cmd == "do") {
        if (o.pos.empty()) return usage();
        return run(s, o.pos[0], o.pos.size() > 1 ? o.pos[1] : "{}").ok ? 0 : 1;
    }
    if (cmd == "tone") {
        if (!run(s, "open", open_args(o)).ok) return 1;
        const double secs = o.seconds > 0 ? o.seconds : 1.0;
        run(s, "tone", "{\"hz\":" + std::to_string(o.hz) + ",\"seconds\":" + std::to_string(secs) + "}");
        std::this_thread::sleep_for(std::chrono::milliseconds((int)(secs * 1000) + 150));
        run(s, "status", "{}");
        run(s, "close", "{}");
        return 0;
    }
    if (cmd == "render") {
        if (o.pos.size() < 2) return usage();
        const std::string out = o.pos.back();
        for (size_t i = 0; i + 1 < o.pos.size(); ++i) {
            const std::string slot = i < o.slots.size() ? o.slots[i] : o.slot_prefix + std::to_string(i + 1);
            if (!run(s, "load", "{\"slot\":" + quote(slot) + ",\"path\":" + quote(o.pos[i]) + "}").ok) return 1;
        }
        std::string args = "{\"path\":" + quote(out) + ",\"loop\":" + (o.loop ? "true" : "false");
        if (o.seconds > 0) args += ",\"seconds\":" + std::to_string(o.seconds);
        args += ",\"sample_rate\":" + std::to_string(o.rate > 0 ? o.rate : 44100) + "}";
        return run(s, "render", args).ok ? 0 : 1;
    }
    if (cmd == "play") {
        if (o.pos.empty()) return usage();
        for (size_t i = 0; i < o.pos.size(); ++i) {
            const std::string slot = i < o.slots.size() ? o.slots[i] : o.slot_prefix + std::to_string(i + 1);
            if (!run(s, "load", "{\"slot\":" + quote(slot) + ",\"path\":" + quote(o.pos[i]) + "}").ok) return 1;
        }
        if (!run(s, "open", open_args(o)).ok) return 1;
        run(s, "play", "{}");
        const double secs = o.seconds > 0 ? o.seconds : 8.0;
        for (int t = 0; t < (int)secs; ++t) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            run(s, "status", "{}");
        }
        run(s, "stop", "{}");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        run(s, "close", "{}");
        return 0;
    }
    if (cmd == "serve") {
        // one envelope per line, nothing else on stdout, so a parent can read it blind
        std::string line;
        while (std::getline(std::cin, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            const size_t sp = line.find(' ');
            const std::string verb = line.substr(0, sp);
            const std::string args = sp == std::string::npos ? "{}" : line.substr(sp + 1);
            if (verb == "quit" || verb == "exit") break;
            if (verb == "sleep") {   // for scripts: let the engine run
                std::this_thread::sleep_for(std::chrono::milliseconds((int)(std::atof(args.c_str()) * 1000)));
                std::printf("{\"ok\":true,\"data\":null}\n");
                std::fflush(stdout);
                continue;
            }
            std::printf("%s\n", s.dispatch(verb, args).json.c_str());
            std::fflush(stdout);
        }
        s.close_device();
        return 0;
    }
    return usage();
}
