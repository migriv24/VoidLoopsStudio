/* vls/vls.h — Void Loops Studio's audio library, the C ABI.
 *
 * The one door for every consumer that is not C++ (Python through ctypes, a
 * Rust or C# host) and the stable one for those that are. The shape is the
 * family's (Void Core, Void Jelly): a VERB TABLE reached through one dispatch
 * call with JSON in and JSON out, so an agent can `describe` the whole surface;
 * plus a handful of typed calls for the model-rate hot path a game uses every
 * frame (set a control, send an event) and for hosts that own their own device
 * (`vls_process`).
 *
 * Rules for anything added here (Void Jelly's, adopted):
 *  1. NO EXCEPTIONS CROSS THIS BOUNDARY. Failures come back as ok == false with
 *     a sentence.
 *  2. NO C++ TYPES IN THE SIGNATURES. ctypes must describe each in one line.
 *  3. THE CALLER FREES WHAT IT IS GIVEN with vls_result_free, and only that.
 *  4. vls_process IS THE AUDIO THREAD. It never blocks or allocates; every other
 *     call is a host call (any host thread, model rate).
 *
 * Verbs (`describe` returns this table as data, with each verb's arguments and
 * whether it is an EFFECT — reaches a device or a file):
 *   version describe devices open close define forget patches spawn despawn
 *   instances load unload slots play stop seek tempo cue gain active place
 *   local assign group master declare set controls event events tone status
 *   render, and the world mixer's world.* (vls/world.hpp)
 */
#ifndef VLS_VLS_H
#define VLS_VLS_H

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(VLS_BUILDING_SHARED)
#define VLS_API __declspec(dllexport)
#elif defined(_WIN32) && defined(VLS_USING_SHARED)
#define VLS_API __declspec(dllimport)
#else
#define VLS_API
#endif

typedef struct vls_engine vls_engine;
typedef struct vls_result vls_result;

/* A new engine. `config_json` may be NULL; keys: {"sample_rate": 48000, "channels": 2}.
 * Returns NULL only if memory is exhausted. No device is opened: `open` does. */
VLS_API vls_engine* vls_engine_new(const char* config_json);
VLS_API void vls_engine_free(vls_engine* e);

/* Run a verb. `args_json` may be NULL ({}). Never returns NULL. */
VLS_API vls_result* vls_dispatch(vls_engine* e, const char* verb, const char* args_json);
VLS_API int vls_result_ok(const vls_result* r);
/* The whole envelope: {"ok":bool,"data":any,"error":"..."?,"warnings":[...]?} */
VLS_API const char* vls_result_json(const vls_result* r);
VLS_API void vls_result_free(vls_result* r);

/* The hot path: resolve a name once, then set or send by id every frame. */
VLS_API int vls_control_id(vls_engine* e, const char* name);   /* -1 if undeclared */
VLS_API void vls_set_control(vls_engine* e, int id, float value);
VLS_API int vls_event_id(vls_engine* e, const char* name);     /* declares on first use */
VLS_API void vls_send_event(vls_engine* e, int id, float velocity, float pitch, float pan);

/* For a host that owns its device: pull `frames` interleaved frames of
 * vls_channels() channels. Do not call while the engine's own device (`open`)
 * is running. */
VLS_API void vls_process(vls_engine* e, float* out, int frames);
VLS_API int vls_channels(vls_engine* e);

VLS_API const char* vls_version(void);

#ifdef __cplusplus
}
#endif

#endif /* VLS_VLS_H */
