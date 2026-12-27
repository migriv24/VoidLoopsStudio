/* capi.cpp — vls.h over vls::Session. Nothing throws past this file. */
#include "vls/vls.h"

#include "cJSON.h"
#include "vls/session.hpp"

#include <new>
#include <string>

struct vls_engine {
    vls::Session session;
    vls_engine(int sr, int ch) : session(sr, ch) {}
};

struct vls_result {
    bool ok;
    std::string json;
};

namespace {
vls_result* make(bool ok, std::string json) {
    auto* r = new (std::nothrow) vls_result{ok, std::move(json)};
    return r;
}
// the one result we can always return, even when memory is gone
vls_result g_oom{false, "{\"ok\":false,\"data\":null,\"error\":\"out of memory\"}"};
} // namespace

extern "C" {

vls_engine* vls_engine_new(const char* config_json) {
    int sr = 48000, ch = 2;
    if (config_json) {
        if (cJSON* c = cJSON_Parse(config_json)) {
            const cJSON* v = cJSON_GetObjectItemCaseSensitive(c, "sample_rate");
            if (v && cJSON_IsNumber(v) && v->valuedouble > 0) sr = (int)v->valuedouble;
            const cJSON* k = cJSON_GetObjectItemCaseSensitive(c, "channels");
            if (k && cJSON_IsNumber(k) && k->valuedouble > 0) ch = (int)k->valuedouble;
            cJSON_Delete(c);
        }
    }
    try {
        return new vls_engine(sr, ch);
    } catch (...) {
        return nullptr;
    }
}

void vls_engine_free(vls_engine* e) { delete e; }

vls_result* vls_dispatch(vls_engine* e, const char* verb, const char* args_json) {
    if (!e || !verb) {
        vls_result* r = make(false, "{\"ok\":false,\"data\":null,\"error\":\"no engine or no verb\"}");
        return r ? r : &g_oom;
    }
    try {
        vls::Session::Reply rep = e->session.dispatch(verb, args_json ? args_json : "{}");
        vls_result* r = make(rep.ok, std::move(rep.json));
        return r ? r : &g_oom;
    } catch (const std::exception& ex) {
        std::string msg = ex.what();
        for (char& c : msg) if (c == '"' || c == '\\') c = '\'';
        vls_result* r = make(false, "{\"ok\":false,\"data\":null,\"error\":\"" + msg + "\"}");
        return r ? r : &g_oom;
    } catch (...) {
        return &g_oom;
    }
}

int vls_result_ok(const vls_result* r) { return r && r->ok ? 1 : 0; }
const char* vls_result_json(const vls_result* r) { return r ? r->json.c_str() : "null"; }
void vls_result_free(vls_result* r) {
    if (r && r != &g_oom) delete r;
}

int vls_control_id(vls_engine* e, const char* name) {
    if (!e || !name) return -1;
    try { return e->session.engine().control_id(name); } catch (...) { return -1; }
}
void vls_set_control(vls_engine* e, int id, float value) {
    if (e) e->session.engine().set_control(id, value);
}
int vls_event_id(vls_engine* e, const char* name) {
    if (!e || !name) return -1;
    try { return e->session.engine().event_id(name); } catch (...) { return -1; }
}
void vls_send_event(vls_engine* e, int id, float velocity, float pitch, float pan) {
    if (!e) return;
    try { e->session.engine().send_event(id, velocity, pitch, pan); } catch (...) {}
}
void vls_process(vls_engine* e, float* out, int frames) {
    if (e && out && frames > 0) e->session.engine().process(out, frames);
}
int vls_channels(vls_engine* e) { return e ? e->session.engine().channels() : 0; }
const char* vls_version(void) { return vls::kVersion; }

} // extern "C"
