/* rr_skin.h - Client-side cosmetic skin changer.
 *
 * Swaps ViewDescriptions dictionary entries so the game draws a chosen skin
 * instead of the equipped one. Nothing server-replicated is modified.
 *
 * Object chain:
 *   BattleEntitiesModel (g_battle+0x90) -> Player (0xD0) -> ClientModel (0x18)
 *   -> MaleSkinLoadingModel (0xE8) / FemaleSkinLoadingModel (0xF0)
 *   -> CurrentValue (0x28) -> snapshot (CustomizationMale/FemaleSnapshotModel)
 *   -> _customizerViewDescription (0x10) -> per-slot ViewDescriptions
 *   -> _dictionary (0x20) -> Dictionary<Description, ViewDescription>
 */
#ifndef RR_SKIN_H
#define RR_SKIN_H

#include <string.h>
#include "rr_game.h"
#include "rr_unity.h"
#include "rr_mem.h"
#include "robrun_sdk_offsets.h"

#define SKIN_SLOTS      4
#define SKIN_MAX_OPTS   64
#define SKIN_ID_LEN     64

/* Offsets along the skin chain. */
#define SK_OFF_ENTITIES_PLAYER  0xD0u
#define SK_OFF_PENT_CLIENT      0x18u
#define SK_OFF_CLIENT_MALE_LM   0xE8u
#define SK_OFF_CLIENT_FEMALE_LM 0xF0u
#define SK_OFF_LM_VERSION       0x18u
#define SK_OFF_LM_CURRENT       0x28u
#define SK_OFF_SNAP_CUSTOMIZER  0x10u
#define SK_OFF_SNAP_VERSION     0x18u
#define SK_OFF_VD_LIST          0x18u
#define SK_OFF_VD_DICT          0x20u
#define SK_OFF_IDENTIFIED_ID    0x10u

/* Snapshot field offsets for the real equipped item per slot. */
/* Female snapshot: _fBody=0x20, _fBag=0x58, _fMask=0x60, _fKeychain=0x90 */
/* Male snapshot:   _body=0x28,  _bag=0x70,  _mask=0x78,  _keychain=0x90 */
static const uint32_t sk_snap_female[SKIN_SLOTS] = { 0x20, 0x60, 0x58, 0x90 };
static const uint32_t sk_snap_male[SKIN_SLOTS]   = { 0x28, 0x78, 0x70, 0x90 };

/* CustomizerViewDescription offsets for per-slot ViewDescriptions objects. */
/* Female: FBodiesVD=0x88, FMasksVD=0x48, BagsVD=0x38, KeychainsVD=0x68 */
/* Male:   BodiesVD=0x20,  MasksVD=0x40,  BagsVD=0x38, KeychainsVD=0x68 */
static const uint32_t sk_views_female[SKIN_SLOTS] = { 0x88, 0x48, 0x38, 0x68 };
static const uint32_t sk_views_male[SKIN_SLOTS]   = { 0x20, 0x40, 0x38, 0x68 };

static const char* sk_slot_names[SKIN_SLOTS] = { "Outfit", "Mask", "Bag", "Keychain" };

/* Offset of the LocalizedString Name field on each view description type.
 * Index matches SKIN_SLOTS order: Outfit, Mask, Bag, Keychain. */
static const uint32_t sk_name_offset[SKIN_SLOTS] = { 0x30, 0x40, 0x20, 0x40 };

/* ---- Shared state (game thread writes, menu thread reads) ---- */
typedef struct {
    char id[SKIN_ID_LEN];
    char name[SKIN_ID_LEN];
} SKIN_OPT;

typedef struct {
    int n_options;
    SKIN_OPT options[SKIN_MAX_OPTS];
    char real_id[SKIN_ID_LEN];
    char wanted_id[SKIN_ID_LEN]; /* set by menu, read by game thread */
    char status[128];
    int active;
    uint64_t value_addr;
    uint64_t original_ptr;
    uint64_t applied_ptr;
    char applied_id[SKIN_ID_LEN];
} SKIN_SLOT_STATE;

typedef struct {
    CRITICAL_SECTION cs;
    int inited;
    int valid;
    int female;
    SKIN_SLOT_STATE slot[SKIN_SLOTS];
} SKIN_STATE;

#ifdef __cplusplus
extern "C" {
#endif

#ifdef RR_SKIN_OWNER
SKIN_STATE g_skin;
#else
extern SKIN_STATE g_skin;
#endif

#ifdef __cplusplus
}
#endif

static void skin_init(void) {
    if (!g_skin.inited) {
        InitializeCriticalSection(&g_skin.cs);
        g_skin.inited = 1;
    }
}

/* Read the IL2CPP string id from a Description object (Identified.Id at 0x10). */
static int skin_read_id(uint64_t desc, char* out, int max) {
    out[0] = 0;
    if (!PL(desc)) return 0;
    uint64_t str = rr_u64(desc + SK_OFF_IDENTIFIED_ID);
    if (!PL(str)) return 0;
    return u_string(str, out, max);
}

/* Read a display name from a LocalizedString object.
 * Tries m_CurrentStringChangedValue (+0xA0) first, then the table key (+0x48). */
static int skin_read_localized(uint64_t locstr, char* out, int max) {
    out[0] = 0;
    if (!PL(locstr)) return 0;
    uint64_t resolved = rr_u64(locstr + 0xA0);
    if (PL(resolved) && u_string(resolved, out, max) > 0 && out[0])
        return 1;
    uint64_t key = rr_u64(locstr + 0x48);
    if (PL(key) && u_string(key, out, max) > 0 && out[0])
        return 1;
    return 0;
}

/* Walk a ViewDescriptions._dictionary (Dictionary<string, TViewDescription>).
 * Keys are IL2CPP string objects. Stride 0x18: key at +0x08, value at +0x10.
 * name_off: offset of the LocalizedString Name field on each value object (0 to skip). */
static int skin_enum_dict(uint64_t views, SKIN_OPT* out, int max, uint32_t name_off) {
    if (!PL(views)) return 0;
    uint64_t dict = rr_u64(views + SK_OFF_VD_DICT);
    int n = 0; uint64_t entries = 0; int stride = 0;
    if (!u_dict(dict, &n, &entries, &stride) || n <= 0 || n > 4096)
        return 0;
    int count = 0;
    for (int i = 0; i < n && count < max; i++) {
        uint64_t e = entries + (uint64_t)i * 0x18;
        uint64_t key = rr_u64(e + 0x08);
        uint64_t val = rr_u64(e + 0x10);
        if (!PL(key) || !PL(val)) continue;
        char id[SKIN_ID_LEN];
        if (u_string(key, id, sizeof(id)) > 0 && id[0]) {
            strncpy(out[count].id, id, SKIN_ID_LEN - 1);
            out[count].id[SKIN_ID_LEN - 1] = 0;
            out[count].name[0] = 0;
            if (name_off) {
                uint64_t locstr = rr_u64(val + name_off);
                skin_read_localized(locstr, out[count].name, SKIN_ID_LEN);
            }
            count++;
        }
    }
    return count;
}

/* Find a dictionary entry whose string key matches target. Returns the address
 * of the value field (entry + 0x10), or 0 if not found. */
static uint64_t skin_dict_find(uint64_t views, const char* target, uint64_t* out_value) {
    if (!PL(views) || !target[0]) return 0;
    uint64_t dict = rr_u64(views + SK_OFF_VD_DICT);
    int n = 0; uint64_t entries = 0; int stride = 0;
    if (!u_dict(dict, &n, &entries, &stride) || n <= 0 || n > 4096)
        return 0;
    for (int i = 0; i < n; i++) {
        uint64_t e = entries + (uint64_t)i * 0x18;
        uint64_t key = rr_u64(e + 0x08);
        if (!PL(key)) continue;
        char id[SKIN_ID_LEN];
        if (u_string(key, id, sizeof(id)) > 0 && _stricmp(id, target) == 0) {
            if (out_value) *out_value = rr_u64(e + 0x10);
            return e + 0x10;
        }
    }
    return 0;
}

/* Restore a single slot's dictionary swap. */
static void skin_restore_slot(SKIN_SLOT_STATE* s) {
    if (!s->active) return;
    if (PL(s->value_addr)) {
        uint64_t current = rr_u64(s->value_addr);
        if (current == s->applied_ptr)
            rr_write(s->value_addr, &s->original_ptr, sizeof(s->original_ptr));
    }
    s->active = 0;
    s->value_addr = 0;
    s->original_ptr = 0;
    s->applied_ptr = 0;
    s->applied_id[0] = 0;
}

static void skin_restore_all(void) {
    for (int i = 0; i < SKIN_SLOTS; i++)
        skin_restore_slot(&g_skin.slot[i]);
}

/* Bump an int32 at address (read, increment, write). */
static void skin_bump_int(uint64_t addr) {
    if (!PL(addr)) return;
    int32_t v = 0;
    if (!rr_read(addr, &v, sizeof(v))) return;
    v = (v == 0x7FFFFFFF) ? 0 : v + 1;
    rr_write(addr, &v, sizeof(v));
}

/* Main tick, called from the game loop. */
static void skin_tick(uint64_t battle, int enabled) {
    static uint64_t last_resolve = 0;
    static uint64_t last_enum = 0;
    static uint64_t snapshot = 0, loading_model = 0, customizer = 0;
    static uint64_t views[SKIN_SLOTS] = {0};
    static int ctx_valid = 0;

    skin_init();
    DWORD now = GetTickCount();

    if (!enabled) {
        if (g_skin.valid) {
            EnterCriticalSection(&g_skin.cs);
            skin_restore_all();
            g_skin.valid = 0;
            for (int i = 0; i < SKIN_SLOTS; i++)
                strcpy(g_skin.slot[i].status, "Off");
            LeaveCriticalSection(&g_skin.cs);
        }
        ctx_valid = 0;
        return;
    }

    /* Resolve context every second. */
    if (!ctx_valid || now - last_resolve >= 1000) {
        last_resolve = now;
        ctx_valid = 0;
        snapshot = loading_model = customizer = 0;
        memset(views, 0, sizeof(views));

        const char* fail_reason = NULL;
        /* g_battle IS the BattleEntitiesModel already. */
        uint64_t player_ent = rr_u64(battle + SK_OFF_ENTITIES_PLAYER);
        if (!PL(player_ent)) { fail_reason = "No PlayerEntityModel"; goto ctx_fail; }

        uint64_t client = rr_u64(player_ent + SK_OFF_PENT_CLIENT);
        if (!PL(client)) { fail_reason = "No ClientModel"; goto ctx_fail; }

        /* Try female first, then male. */
        int female = 0;
        uint64_t fl = rr_u64(client + SK_OFF_CLIENT_FEMALE_LM);
        uint64_t fs = PL(fl) ? rr_u64(fl + SK_OFF_LM_CURRENT) : 0;
        uint64_t ml = rr_u64(client + SK_OFF_CLIENT_MALE_LM);
        uint64_t ms = PL(ml) ? rr_u64(ml + SK_OFF_LM_CURRENT) : 0;

        if (PL(fs) && u_is(fs, "CustomizationFemaleSnapshotModel")) {
            female = 1; snapshot = fs; loading_model = fl;
        } else if (PL(ms) && u_is(ms, "CustomizationMaleSnapshotModel")) {
            female = 0; snapshot = ms; loading_model = ml;
        } else {
            /* Debug: report what class we actually found. */
            char cls[80] = {0};
            if (PL(fs)) { uint64_t k = u_klass(fs); u_class_name(k, cls, sizeof(cls)); }
            else if (PL(ms)) { uint64_t k = u_klass(ms); u_class_name(k, cls, sizeof(cls)); }
            static char dbg[128];
            snprintf(dbg, sizeof(dbg), "No snapshot (fl=%d fs=%d ml=%d ms=%d cls=%s)",
                PL(fl)?1:0, PL(fs)?1:0, PL(ml)?1:0, PL(ms)?1:0, cls[0]?cls:"none");
            fail_reason = dbg;
            goto ctx_fail;
        }

        customizer = rr_u64(snapshot + SK_OFF_SNAP_CUSTOMIZER);
        if (!PL(customizer)) { fail_reason = "No CustomizerViewDescription"; goto ctx_fail; }

        const uint32_t* voffs = female ? sk_views_female : sk_views_male;
        int views_found = 0;
        for (int i = 0; i < SKIN_SLOTS; i++) {
            views[i] = rr_u64(customizer + voffs[i]);
            if (PL(views[i])) views_found++;
        }
        if (!views_found) { fail_reason = "No ViewDescriptions found"; goto ctx_fail; }

        EnterCriticalSection(&g_skin.cs);
        g_skin.female = female;
        g_skin.valid = 1;
        LeaveCriticalSection(&g_skin.cs);
        ctx_valid = 1;
        goto ctx_done;

    ctx_fail:
        EnterCriticalSection(&g_skin.cs);
        if (g_skin.valid) skin_restore_all();
        g_skin.valid = 0;
        for (int i = 0; i < SKIN_SLOTS; i++)
            strncpy(g_skin.slot[i].status, fail_reason ? fail_reason : "Not in a match", 127);
        LeaveCriticalSection(&g_skin.cs);
        return;
    ctx_done:;
    }

    if (!ctx_valid) return;

    /* Enumerate available skins every 3 seconds. */
    if (now - last_enum >= 3000) {
        last_enum = now;
        EnterCriticalSection(&g_skin.cs);
        const uint32_t* soffs = g_skin.female ? sk_snap_female : sk_snap_male;
        for (int i = 0; i < SKIN_SLOTS; i++) {
            g_skin.slot[i].n_options = skin_enum_dict(views[i],
                g_skin.slot[i].options, SKIN_MAX_OPTS, sk_name_offset[i]);
            skin_read_id(rr_u64(snapshot + soffs[i]),
                g_skin.slot[i].real_id, SKIN_ID_LEN);
            if (!g_skin.slot[i].wanted_id[0]) {
                /* Show debug info when no skin is selected. */
                uint64_t dict = PL(views[i]) ? rr_u64(views[i] + SK_OFF_VD_DICT) : 0;
                snprintf(g_skin.slot[i].status, sizeof(g_skin.slot[i].status),
                    "%d skins (vd=%d dict=%d real=%s)",
                    g_skin.slot[i].n_options, PL(views[i])?1:0, PL(dict)?1:0,
                    g_skin.slot[i].real_id[0] ? g_skin.slot[i].real_id : "?");
            }
        }
        LeaveCriticalSection(&g_skin.cs);
    }

    /* Apply or restore swaps every tick. */
    int need_rebuild = 0;
    EnterCriticalSection(&g_skin.cs);
    const uint32_t* soffs = g_skin.female ? sk_snap_female : sk_snap_male;
    for (int i = 0; i < SKIN_SLOTS; i++) {
        SKIN_SLOT_STATE* s = &g_skin.slot[i];
        char real_id[SKIN_ID_LEN], wanted[SKIN_ID_LEN];
        skin_read_id(rr_u64(snapshot + soffs[i]), real_id, SKIN_ID_LEN);
        strncpy(s->real_id, real_id, SKIN_ID_LEN - 1);
        strncpy(wanted, s->wanted_id, SKIN_ID_LEN - 1);
        wanted[SKIN_ID_LEN - 1] = 0;

        if (!wanted[0] || !real_id[0] || _stricmp(wanted, real_id) == 0) {
            if (s->active) { skin_restore_slot(s); need_rebuild = 1; }
            strcpy(s->status, !wanted[0] ? "Real item" : "Already wearing it");
            continue;
        }

        /* Check if swap is still in place. */
        if (s->active && _stricmp(s->applied_id, wanted) == 0) {
            uint64_t current = PL(s->value_addr) ? rr_u64(s->value_addr) : 0;
            if (current == s->applied_ptr) {
                snprintf(s->status, sizeof(s->status), "Showing: %s", wanted);
                continue;
            }
            /* Game rebuilt the entry — redo swap. */
            s->active = 0;
        } else if (s->active) {
            skin_restore_slot(s);
            need_rebuild = 1;
        }

        /* Perform swap: find both entries in dictionary. */
        uint64_t real_view = 0, target_view = 0;
        uint64_t real_addr = skin_dict_find(views[i], real_id, &real_view);
        (void)skin_dict_find(views[i], wanted, &target_view);

        if (!real_addr || !PL(real_view)) {
            strcpy(s->status, "Your item not in lookup");
            continue;
        }
        if (!PL(target_view)) {
            snprintf(s->status, sizeof(s->status), "Skin '%s' not found", wanted);
            continue;
        }

        /* Write the target's view description into the real item's entry. */
        if (rr_write(real_addr, &target_view, sizeof(target_view))) {
            uint64_t verify = rr_u64(real_addr);
            if (verify == target_view) {
                s->active = 1;
                s->value_addr = real_addr;
                s->original_ptr = real_view;
                s->applied_ptr = target_view;
                strncpy(s->applied_id, wanted, SKIN_ID_LEN - 1);
                s->applied_id[SKIN_ID_LEN - 1] = 0;
                need_rebuild = 1;
                snprintf(s->status, sizeof(s->status), "Showing: %s", wanted);
            } else {
                strcpy(s->status, "Write failed");
            }
        } else {
            strcpy(s->status, "Write failed");
        }
    }
    LeaveCriticalSection(&g_skin.cs);

    /* Bump version counters to trigger a visual rebuild. */
    if (need_rebuild && PL(snapshot) && PL(loading_model)) {
        skin_bump_int(snapshot + SK_OFF_SNAP_VERSION);
        skin_bump_int(loading_model + SK_OFF_LM_VERSION);
    }
}

static int skin_json_str(char* buf, int max, const char* s) {
    int p = 0;
    for (; *s && p < max - 2; s++) {
        if (*s == '"' || *s == '\\') { if (p < max - 3) { buf[p++] = '\\'; buf[p++] = *s; } }
        else buf[p++] = *s;
    }
    buf[p] = 0;
    return p;
}

/* Called by menu_webview.cpp to build JSON for the page. */
static int skin_build_json(char* buf, int max) {
    if (!g_skin.inited) return snprintf(buf, max, "{\"valid\":false}");
    EnterCriticalSection(&g_skin.cs);
    int pos = 0;
    pos += snprintf(buf + pos, max - pos, "{\"valid\":%s,\"female\":%s,\"slots\":[",
        g_skin.valid ? "true" : "false",
        g_skin.female ? "true" : "false");
    for (int i = 0; i < SKIN_SLOTS; i++) {
        SKIN_SLOT_STATE* s = &g_skin.slot[i];
        if (i) pos += snprintf(buf + pos, max - pos, ",");
        pos += snprintf(buf + pos, max - pos,
            "{\"name\":\"%s\",\"real\":\"%s\",\"wanted\":\"%s\","
            "\"status\":\"%s\",\"active\":%s,\"options\":[",
            sk_slot_names[i], s->real_id, s->wanted_id,
            s->status, s->active ? "true" : "false");
        for (int j = 0; j < s->n_options && pos < max - 200; j++) {
            if (j) pos += snprintf(buf + pos, max - pos, ",");
            if (s->options[j].name[0]) {
                char esc[SKIN_ID_LEN * 2];
                skin_json_str(esc, sizeof(esc), s->options[j].name);
                pos += snprintf(buf + pos, max - pos, "{\"id\":\"%s\",\"name\":\"%s\"}",
                    s->options[j].id, esc);
            } else
                pos += snprintf(buf + pos, max - pos, "{\"id\":\"%s\"}", s->options[j].id);
        }
        pos += snprintf(buf + pos, max - pos, "]}");
    }
    pos += snprintf(buf + pos, max - pos, "]}");
    LeaveCriticalSection(&g_skin.cs);
    return pos;
}

/* Called by menu_webview.cpp when the user selects a skin. */
static void skin_set_wanted(int slot, const char* id) {
    if (slot < 0 || slot >= SKIN_SLOTS) return;
    skin_init();
    EnterCriticalSection(&g_skin.cs);
    strncpy(g_skin.slot[slot].wanted_id, id ? id : "", SKIN_ID_LEN - 1);
    g_skin.slot[slot].wanted_id[SKIN_ID_LEN - 1] = 0;
    LeaveCriticalSection(&g_skin.cs);
}

#endif /* RR_SKIN_H */
