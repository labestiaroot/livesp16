/*
 * SPDX-License-Identifier: MIT
 *
 * The report of the sp16plugins conformance plug-in (conformance/plugin), for host test suites.
 *
 * The conformance plug-in is a strict CLAP plug-in: it records every call its host makes and checks it against
 * SPEC.md. A host's test suite loads it like any plug-in, drives it, and then reads what it saw through one extra
 * exported C function, `sp16plugins_conformance_report`. That function is for tests only: SPEC 1.2 (a `.clap` exports
 * exactly one symbol, `clap_entry`) is the rule for real plug-ins, and `sp16plugins-check --unit` exempts this symbol
 * only in a file whose plug-in ids all start with SP16PLUGINS_CONFORMANCE_ID_PREFIX.
 *
 * A host test finds the function with dlsym on its own handle of the same file (dlopen of the same path returns the
 * library the host already loaded, so the report is the one the host's calls wrote), and calls it after the host is
 * done:
 *
 *     auto report = (sp16plugins_conformance_report_fn)dlsym(handle, SP16PLUGINS_CONFORMANCE_REPORT_SYMBOL);
 *     const sp16plugins_conformance_report_t* r = report(SP16PLUGINS_CONFORMANCE_FINAL);
 *     for (uint32_t i = 0; i < r->violation_count; ++i)
 *         printf("SPEC %s %s: %s\n", r->violations[i].section, r->violations[i].plugin_id, r->violations[i].message);
 *
 * The returned pointer stays valid until the next call. The function may be called from any thread, also after
 * clap_entry.deinit, as long as the library is loaded.
 */
#ifndef SP16PLUGINS_CONFORMANCE_H
#define SP16PLUGINS_CONFORMANCE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SP16PLUGINS_CONFORMANCE_REPORT_SYMBOL "sp16plugins_conformance_report"
#define SP16PLUGINS_CONFORMANCE_REPORT_VERSION 1u
#define SP16PLUGINS_CONFORMANCE_ID_PREFIX "org.sp16plugins.conformance."
#define SP16PLUGINS_CONFORMANCE_MAX_VIOLATIONS 64
#define SP16PLUGINS_CONFORMANCE_MAX_WARNINGS 16

/* The plug-ins in the file. */
#define SP16PLUGINS_CONFORMANCE_INSTRUMENT_ID "org.sp16plugins.conformance.instrument"
#define SP16PLUGINS_CONFORMANCE_PARAMS_ONLY_ID "org.sp16plugins.conformance.params-only"
#define SP16PLUGINS_CONFORMANCE_STEREO_FX_ID "org.sp16plugins.conformance.stereo-fx"
#define SP16PLUGINS_CONFORMANCE_MONO_FX_ID "org.sp16plugins.conformance.mono-fx"

enum sp16plugins_conformance_flags
{
    /* Take a snapshot only. */
    SP16PLUGINS_CONFORMANCE_READ = 0,
    /* The host is done with the library: also report what is still open (the entry still initialised, instances
     * not destroyed, notes still held). */
    SP16PLUGINS_CONFORMANCE_FINAL = 1u << 0,
    /* After taking the snapshot, clear the counters, the violations and the warnings (the live state, such as
     * initialised, instances and held notes, is kept). For a test suite that runs several cases in one process. */
    SP16PLUGINS_CONFORMANCE_RESET = 1u << 1
};

typedef struct sp16plugins_conformance_violation
{
    char section[8];    /* the SPEC.md section, e.g. "10.2" */
    char code[32];      /* a stable short name of the rule, e.g. "process-on-main" */
    char plugin_id[48]; /* the plug-in it happened to, "" for the library (clap_entry) */
    char message[160];  /* the first occurrence, in words */
    uint32_t count;     /* how many times it happened */
} sp16plugins_conformance_violation_t;

typedef struct sp16plugins_conformance_report
{
    uint32_t struct_size; /* sizeof(sp16plugins_conformance_report_t) */
    uint32_t version;     /* SP16PLUGINS_CONFORMANCE_REPORT_VERSION */

    /* clap_entry (SPEC 10.1) */
    uint32_t inits;
    uint32_t deinits;
    uint32_t entry_initialized; /* 1 between init and deinit */

    /* Live state, all instances of all plug-ins in the file. */
    int32_t live_instances;       /* created and not destroyed */
    int32_t active_instances;     /* between activate and deactivate */
    int32_t processing_instances; /* between start_processing and stop_processing */
    int32_t held_notes;           /* NOTE_ON (or MIDI note on) with no off or choke yet */
    int32_t open_screens;         /* screen pages between on_open and on_close */

    /* Counts of host calls. */
    uint32_t created, destroyed;
    uint32_t activations, deactivations;
    uint32_t starts, stops, resets;
    uint32_t note_ons, note_offs, note_chokes, midi_events;
    uint32_t param_values, gestures, flushes_main, flushes_audio;
    uint32_t state_saves, state_loads, preset_loads;
    uint32_t screen_opens, screen_closes, renders_v2, renders_v1, touches, selector_events;
    uint32_t redraw_requests; /* request_redraw calls the plug-in made */
    uint32_t sleeps;          /* process returned CLAP_PROCESS_SLEEP */
    uint32_t min_block, max_block; /* frames_count seen (0 before the first process) */
    uint64_t process_calls;
    uint64_t frames;

    /* The last activate. */
    double sample_rate;
    uint32_t min_frames, max_frames;

    /* The last transport, read the way SPEC 5 asks: a field is read only when its flag is set (0 otherwise). */
    uint32_t transport_flags;
    uint32_t tsig_num, tsig_denom;
    uint32_t playing;
    double tempo;
    double song_pos_beats;

    /* Violations of SPEC.md by the host. */
    uint32_t violation_total; /* every violation, repeats and the ones that did not fit included */
    uint32_t violation_count; /* entries in violations[] */
    uint32_t violations_lost; /* not listed: the list was full, or busy when the audio thread had one */
    uint32_t warning_count;   /* entries in warnings[] */
    sp16plugins_conformance_violation_t violations[SP16PLUGINS_CONFORMANCE_MAX_VIOLATIONS];
    /* What CLAP allows but the SPEC advises against, or that is worth knowing (for example audio-thread calls on an
     * instance's main thread, which CLAP permits). Not violations: a host passes with warnings. */
    sp16plugins_conformance_violation_t warnings[SP16PLUGINS_CONFORMANCE_MAX_WARNINGS];
} sp16plugins_conformance_report_t;

typedef const sp16plugins_conformance_report_t* (*sp16plugins_conformance_report_fn)(uint32_t flags);

#ifdef __cplusplus
}
#endif

#endif /* SP16PLUGINS_CONFORMANCE_H */
