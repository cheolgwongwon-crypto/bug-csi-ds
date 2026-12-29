/*
 * tools/preview.c - host-side screenshot + test harness for BUG CSI DS v1.0.0
 *
 * Builds the exact same game.c / gfx.c that goes into the NDS ROM, drives the
 * game with scripted inputs, dumps 256x384 (top+bottom) PPM screenshots and
 * runs the automated discrepancy/rule/save/pet-link/campaign checks plus a
 * long random-input fuzz.
 *
 *   zig cc -O2 -std=c99 -Wall -Wextra -Werror -o preview tools/preview.c source/game.c source/gfx.c
 *   ./preview shots [outdir]   -> 01_title.ppm ... 13_brief_day2.ppm
 *   ./preview checks           -> automated checks (exit 1 on failure)
 *   ./preview fuzz [frames]    -> random input fuzz + invariant checks
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../source/game.h"
#include "../source/clock60.h"

static uint16_t top_fb[SCREEN_W * SCREEN_H];
static uint16_t bot_fb[SCREEN_W * SCREEN_H];
static const char *g_outdir = "shots";
static int g_shot_no = 0;

static int fail_count = 0;
static int check_count = 0;

#define CHECK(cond, msg) do { \
    check_count++; \
    if (!(cond)) { \
        printf("FAIL: %s (line %d)\n", msg, __LINE__); \
        fail_count++; \
    } \
} while (0)

/* ------------------------------------------------------------ frame input */

static uint8_t g_sfx_buf[128];
static int g_sfx_cnt;

static void sfx_clear(void) { g_sfx_cnt = 0; }

static int has_sfx(int id)
{
    int i;
    for (i = 0; i < g_sfx_cnt; i++) if (g_sfx_buf[i] == id) return 1;
    return 0;
}

static void drain_sfx(Game *g)
{
    int i;
    for (i = 0; i < g->sfx_n && g_sfx_cnt < (int)sizeof(g_sfx_buf); i++)
        g_sfx_buf[g_sfx_cnt++] = g->sfx[i];
    g->sfx_n = 0;
}

static void step(Game *g, uint16_t down, uint16_t held, int touch, int tdown, int tx, int ty)
{
    GameInput in;
    in.keys_down = down;
    in.keys_held = held;
    in.touch = touch;
    in.touch_down = tdown;
    in.tx = tx;
    in.ty = ty;
    game_update(g, &in);
    drain_sfx(g);
    /* emulate main.c's SD save handshake */
    if (g->save_request) {
        uint8_t b[SAVE_FILE_SIZE];
        int n = game_export_save(g, b, (int)sizeof(b));
        game_save_done(g, (n == SAVE_FILE_SIZE && g->save_available) ? 1 : 0, g->save_manual);
    }
}

static void idle(Game *g, int frames)
{
    int i;
    for (i = 0; i < frames; i++) step(g, 0, 0, 0, 0, 0, 0);
}

static void key(Game *g, uint16_t k)
{
    step(g, k, k, 0, 0, 0, 0);
}

static void tap(Game *g, int x, int y)
{
    step(g, 0, 0, 1, 1, x, y);
    step(g, 0, 0, 0, 0, x, y);
}

/* --------------------------------------------------------------- helpers */

static int has_sub(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (nl == 0) return 1;
    while (*hay) {
        if (strncmp(hay, needle, nl) == 0) return 1;
        hay++;
    }
    return 0;
}

static void start_campaign(Game *g)
{
    game_init(g);
    g->save_available = 1;
    step(g, GK_A, GK_A, 0, 0, 0, 0);   /* title -> brief */
    idle(g, 8);
    step(g, GK_A, GK_A, 0, 0, 0, 0);   /* brief -> play */
}

static void wait_stamp_done(Game *g)
{
    int i;
    for (i = 0; i < 200 && g->state == ST_STAMP; i++) step(g, 0, 0, 0, 0, 0, 0);
}

static void dismiss_feedback(Game *g)
{
    idle(g, 13);
    if (g->state == ST_FEEDBACK) key(g, GK_A);
}

/* plays the current day with correct decisions; returns 1 when ST_DAYEND */
static int solve_day(Game *g, int bribe_policy)
{
    int guard = 0;
    while (g->state == ST_PLAY && guard++ < 100) {
        if (g->bribe_active) {
            if (bribe_policy == 1) key(g, GK_X);   /* accept the bribe */
            else key(g, GK_Y);                     /* decline */
        }
        if (g->state == ST_PLAY) {
            if (g->app.viol_mask) key(g, GK_Y);
            else key(g, GK_X);
        }
        wait_stamp_done(g);
        dismiss_feedback(g);
    }
    return g->state == ST_DAYEND;
}

/* dayend -> next brief -> next day play */
static void next_day(Game *g)
{
    idle(g, 14);
    key(g, GK_A);
    idle(g, 8);
    key(g, GK_A);
}

/* from ST_BRIEF/brief already showing: plays `n` whole days */
static void play_days(Game *g, int n, int bribe_policy)
{
    int d;
    for (d = 0; d < n; d++) {
        if (g->state == ST_BRIEF) {
            idle(g, 8);
            key(g, GK_A);
        }
        solve_day(g, bribe_policy);
        if (d + 1 < n) next_day(g);
    }
}

static void play_campaign(Game *g, int bribe_policy)
{
    int d;
    for (d = 1; d <= DAY_COUNT; d++) {
        CHECK(g->day == d && (g->state == ST_BRIEF || (d == 1 && g->state == ST_PLAY)), "campaign reaches each day");
        if (g->state == ST_BRIEF) {
            idle(g, 8);
            key(g, GK_A);
        }
        CHECK(g->state == ST_PLAY, "briefing dismiss enters play");
        CHECK(solve_day(g, bribe_policy), "day ends in ST_DAYEND");
        CHECK(g->day_approved + g->day_rejected + g->day_wrong + g->day_bribes == g->app_count, "all applicants processed");
        CHECK(g->day_wrong == 0 && g->day_bonus == 200, "perfect day earns the 200 point bonus");
        idle(g, 14);
        key(g, GK_A);
    }
}

/* --------------------------------------------------------- ppm / shots */

static void save_ppm_path(const char *path)
{
    FILE *f = fopen(path, "wb");
    int i;
    if (!f) {
        printf("FAIL: cannot write %s\n", path);
        fail_count++;
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H * 2);
    for (i = 0; i < SCREEN_W * SCREEN_H * 2; i++) {
        uint16_t p = i < SCREEN_W * SCREEN_H ? top_fb[i] : bot_fb[i - SCREEN_W * SCREEN_H];
        unsigned char rgb[3];
        rgb[0] = (unsigned char)(((p & 31u) * 255u) / 31u);
        rgb[1] = (unsigned char)((((p >> 5) & 31u) * 255u) / 31u);
        rgb[2] = (unsigned char)((((p >> 10) & 31u) * 255u) / 31u);
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static void shot(const Game *g, const char *name)
{
    char path[512];
    game_render_top(g, top_fb);
    game_render_bottom(g, bot_fb);
    g_shot_no++;
    snprintf(path, sizeof(path), "%s/%02d_%s.ppm", g_outdir, g_shot_no, name);
    save_ppm_path(path);
    printf("  shot %s\n", path);
}

static int render_diff(const uint16_t *a, const uint16_t *b)
{
    int i, n = 0;
    for (i = 0; i < SCREEN_W * SCREEN_H; i++) if (a[i] != b[i]) n++;
    return n;
}

static int render_nonuniform(const uint16_t *fb)
{
    int i, n = 0;
    uint16_t ref = fb[0];
    for (i = 0; i < SCREEN_W * SCREEN_H; i++) if (fb[i] != ref) n++;
    return n;
}

static int count_diff_rect(const uint16_t *a, const uint16_t *b, int x, int y, int w, int h)
{
    int px, py, n = 0;
    for (py = y; py < y + h; py++) {
        for (px = x; px < x + w; px++) {
            int i = py * SCREEN_W + px;
            if (i >= 0 && i < SCREEN_W * SCREEN_H && a[i] != b[i]) n++;
        }
    }
    return n;
}

/* -------------------------------------------------------------- fixtures */

static int load_fixture(const char *name, uint8_t *buf, int cap)
{
    static const char *const dirs[2] = { "tools/fixtures/", "../tools/fixtures/" };
    int d;
    for (d = 0; d < 2; d++) {
        char path[512];
        FILE *f;
        size_t n;
        snprintf(path, sizeof(path), "%s%s", dirs[d], name);
        f = fopen(path, "rb");
        if (!f) continue;
        n = fread(buf, 1, (size_t)cap, f);
        fclose(f);
        return (int)n;
    }
    return -1;
}

static void fix_pet_crc(uint8_t *b)
{
    uint32_t c = game_crc32(b + 12, PET_SAVE_SIZE - 12);
    b[8] = (uint8_t)(c & 0xFFu);
    b[9] = (uint8_t)((c >> 8) & 0xFFu);
    b[10] = (uint8_t)((c >> 16) & 0xFFu);
    b[11] = (uint8_t)((c >> 24) & 0xFFu);
}

static int str_all_drawable(const char *s)
{
    while (*s) {
        unsigned char c = (unsigned char)*s;
        int cp, len = 1;
        if (c < 0x80u) { cp = c; }
        else if ((c & 0xE0u) == 0xC0u) { cp = ((c & 0x1Fu) << 6) | ((unsigned char)s[1] & 0x3Fu); len = 2; }
        else if ((c & 0xF0u) == 0xE0u) {
            cp = ((c & 0x0Fu) << 12) | (((unsigned char)s[1] & 0x3Fu) << 6) | ((unsigned char)s[2] & 0x3Fu);
            len = 3;
        } else { cp = 0xFFFD; len = 1; }
        if (cp == '\n') { s++; continue; }
        if (!gfx_glyph_exists((uint32_t)cp)) return 0;
        s += len;
    }
    return 1;
}

/* ======================================================================== */
/*  checks: content & discrepancy engine                                    */
/* ======================================================================== */

static int applicant_field_widths_ok(const Applicant *a)
{
    char buf[SBUF_CAP];
    int w;
    if (gfx_text_width(a->name_field, 1) > 144) return 0;
    if (gfx_text_width(a->version, 1) > 144) return 0;
    if (gfx_text_width(a->dev, 1) > 144) return 0;
    if (gfx_text_width(a->size, 1) > 144) return 0;
    if (gfx_text_width(a->info_sha, 1) > 144) return 0;
    if (gfx_text_width(a->reg_name, 1) > 144) return 0;
    if (gfx_text_width(a->reg_version, 1) > 144) return 0;
    if (gfx_text_width(a->sha, 1) > 144) return 0;
    if (gfx_text_width(a->expiry, 1) > 144) return 0;
    if (gfx_text_width(a->note, 1) > 144) return 0;
    buf[0] = 0;
    str_cat(buf, a->platform);
    str_cat(buf, " · 서명 ");
    str_cat(buf, a->sign);
    w = gfx_text_width(buf, 1);
    if (w > 144) return 0;
    if (gfx_text_width(char_name(a->char_id), 1) > 86) return 0;
    return 1;
}

static void test_content(void)
{
    int d, r, i;
    uint8_t acc = 0;
    static const int expect_rules[DAY_COUNT] = { 2, 3, 4, 6, 8 };
    static const int expect_apps[DAY_COUNT] = { 6, 6, 7, 7, 8 };

    CHECK(DAY_COUNT == 5, "5 day campaign");
    for (d = 1; d <= DAY_COUNT; d++) {
        uint8_t m = day_rules_mask(d), nw = day_new_rules_mask(d);
        int cnt = 0;
        CHECK((m & nw) == nw, "new rules are part of the day mask");
        CHECK((acc & nw) == 0, "new rules do not repeat an earlier day");
        acc |= nw;
        CHECK(m == acc, "day mask is the union of new rules so far");
        CHECK(day_applicant_count(d) == expect_apps[d - 1], "applicant count progression 6,6,7,7,8");
        for (r = 0; r < RULE_COUNT; r++) if (rule_active_on_day(d, r)) cnt++;
        CHECK(cnt == expect_rules[d - 1], "active rule count 2,3,4,6,8 per day");
    }
    CHECK(acc == 0xFF, "all 8 rules introduced across the 5 days");
    CHECK(day_rules_mask(0) == 0 && day_rules_mask(6) == 0 && day_applicant_count(9) == 0, "out of range days are empty");
    CHECK(rule_active_on_day(1, RULE_APPNAME) && rule_active_on_day(1, RULE_EXPIRY) && !rule_active_on_day(1, RULE_VERSION), "day 1 active rules");

    for (r = 0; r < RULE_COUNT; r++) {
        char buf[SBUF_CAP];
        buf[0] = 0;
        str_cat(buf, "* 8. ");
        str_cat(buf, rule_text(r));
        CHECK(str_len(rule_text(r)) > 0 && gfx_text_width(buf, 1) <= 232, "rule line fits the doc card");
        CHECK(str_len(rule_reason(r)) > 0 && str_len(rule_name(r)) > 0, "rule reason/name text present");
        CHECK(str_all_drawable(rule_text(r)) && str_all_drawable(rule_name(r)) && str_all_drawable(rule_reason(r)),
              "rule texts drawable (zero tofu)");
    }
    for (i = 0; i < CHAR_COUNT; i++) {
        CHECK(str_len(char_name(i)) > 0 && str_all_drawable(char_name(i)), "char name drawable");
        CHECK(gfx_text_width(char_name(i), 1) <= 86, "char name fits name plate");
    }
    CHECK(CHAR_COUNT == 7, "7 portrait characters");
    for (i = 0; i < ENDING_COUNT; i++) {
        CHECK(str_len(ending_title(i)) > 0 && str_len(ending_sub(i)) > 0 && str_len(ending_desc(i)) > 0, "ending strings present");
        CHECK(str_all_drawable(ending_title(i)) && str_all_drawable(ending_sub(i)) && str_all_drawable(ending_desc(i)),
              "ending strings drawable");
    }
    CHECK(gfx_text_width(ending_title(0), 3) <= 240 && gfx_text_width(ending_title(3), 3) <= 240, "ending title scale 3 fits");

    /* script integrity day by day */
    {
        int seen_char[CHAR_COUNT];
        int seen_vio[RULE_COUNT];
        int total_apps = 0, total_bribes = 0;
        memset(seen_char, 0, sizeof(seen_char));
        memset(seen_vio, 0, sizeof(seen_vio));

        for (d = 1; d <= DAY_COUNT; d++) {
            uint32_t rng = 0x1234u + (uint32_t)d;
            uint8_t dm = day_rules_mask(d);
            int n = day_applicant_count(d), valid = 0, bad = 0, bribes = 0;
            for (i = 0; i < n; i++) {
                Applicant a;
                int bits = 0;
                game_build_applicant(d, i, MODE_CAMPAIGN, &rng, &a);
                total_apps++;
                CHECK((a.viol_mask & ~dm) == 0, "scripted violations are within the day's active rules");
                CHECK(a.viol_mask == applicant_viol_mask(&a, dm), "viol_mask agrees with rule checks");
                for (r = 0; r < RULE_COUNT; r++) bits += (a.viol_mask >> r) & 1;
                CHECK(bits <= 2, "at most 2 violations per applicant");
                CHECK(str_len(a.dialogue) > 0 && str_all_drawable(a.dialogue), "dialogue present & drawable");
                CHECK(a.char_id >= 0 && a.char_id < CHAR_COUNT, "char id valid");
                CHECK(applicant_field_widths_ok(&a), "applicant fields fit the document card");
                CHECK(a.timer >= 0 && a.timer <= 3, "timer value 0..3");
                seen_char[a.char_id] = 1;
                for (r = 0; r < RULE_COUNT; r++) if (a.viol_mask & (1u << r)) seen_vio[r] = 1;
                if (a.viol_mask == 0) valid++; else bad++;
                if (a.bribe) {
                    bribes++;
                    CHECK(a.viol_mask != 0, "bribe offers only from bad applicants");
                    CHECK(has_sub(a.dialogue, "420 코인") || has_sub(a.dialogue, "42"), "bribe dialogue mentions coins");
                }
            }
            CHECK(valid >= 2, "each day has at least 2 valid applicants");
            CHECK(bad >= 1, "each day has at least 1 bad applicant");
            if (d >= 2) CHECK(bribes >= 1, "a bribe event happens on days 2..5");
            total_bribes += bribes;
        }
        CHECK(total_apps == 34, "34 scripted campaign applicants");
        CHECK(total_bribes == 4, "4 bribe events in the campaign");
        for (i = 0; i < CHAR_COUNT; i++) CHECK(seen_char[i] == 1, "every character appears in the campaign");
        for (r = 0; r < RULE_COUNT; r++) CHECK(seen_vio[r] == 1, "every violation type appears in the campaign");
    }

    /* Day 1 first applicant is a valid 트래버 */
    {
        Applicant a;
        uint32_t rng = 0x99u;
        game_build_applicant(1, 0, MODE_CAMPAIGN, &rng, &a);
        CHECK(a.char_id == CHAR_TREVOR && a.viol_mask == 0, "Day 1 first applicant is valid 트래버");
    }
    /* Day 1 typo-bot OMEK line matches its app (OMOK -> OMEK) */
    {
        Applicant a;
        uint32_t rng = 0x99u;
        game_build_applicant(1, 1, MODE_CAMPAIGN, &rng, &a);
        CHECK(a.char_id == CHAR_TYPOBOT && a.viol_mask == (1u << RULE_APPNAME), "Day 1 #2 is the 오타 앱명 lesson");
        CHECK(strcmp(a.reg_name, "OMOK") == 0 && strcmp(a.name_field, "OMEK") == 0, "OMEK vs OMOK typo");
    }
    /* bribe applicant on day 2 is the 420 cat with the 420 coin line */
    {
        Applicant a;
        uint32_t rng = 0x99u;
        int idx = -1;
        for (i = 0; i < day_applicant_count(2); i++) {
            game_build_applicant(2, i, MODE_CAMPAIGN, &rng, &a);
            if (a.bribe) { idx = i; break; }
        }
        CHECK(idx >= 0, "day 2 has a bribe applicant");
        CHECK(a.char_id == CHAR_CAT420 && strcmp(a.dialogue, "420 코인 드릴 테니 통과 좀!") == 0, "420 cat bribe dialogue");
        CHECK(a.viol_mask != 0, "bribe applicant has a real violation");
    }
    /* determinism */
    {
        Applicant a1, a2;
        uint32_t r1 = 777u, r2 = 777u;
        game_build_applicant(3, 4, MODE_CAMPAIGN, &r1, &a1);
        game_build_applicant(3, 4, MODE_CAMPAIGN, &r2, &a2);
        CHECK(memcmp(&a1, &a2, sizeof(a1)) == 0, "deterministic applicant generation");
    }
    /* procedural infinite-mode applicants */
    {
        uint32_t rng = 0xBEEF42u;
        int valid = 0, bad = 0, bribes = 0, both = 0;
        for (i = 0; i < 600; i++) {
            Applicant a;
            int bits = 0;
            game_build_applicant(1, i, MODE_INFINITE, &rng, &a);
            for (r = 0; r < RULE_COUNT; r++) bits += (a.viol_mask >> r) & 1;
            if (bits > 2) both++;
            if (a.viol_mask == applicant_viol_mask(&a, 0xFF)) valid++;
            if (a.viol_mask == 0) bad++;
            if (a.bribe) { bribes++; CHECK(a.viol_mask != 0, "procedural bribe only from bad applicants"); }
            CHECK(a.char_id >= 0 && a.char_id < CHAR_COUNT, "procedural char valid");
            CHECK(a.timer >= 0 && a.timer <= 3, "procedural timer valid");
            CHECK(applicant_field_widths_ok(&a), "procedural fields fit");
            CHECK(str_all_drawable(a.dialogue) && str_len(a.dialogue) > 0, "procedural dialogue drawable");
        }
        CHECK(valid == 600, "procedural viol_mask always matches rule checks");
        CHECK(both == 0, "procedural applicants have at most 2 violations");
        CHECK(bad >= 100 && bad <= 400, "procedural mix of valid and invalid (~38% valid)");
        CHECK(bribes > 0 && bribes < 150, "procedural bribe offers appear occasionally");
    }
}

static void test_engine(void)
{
    int rule, k;

    /* every seeded applicant is valid in all 8 rules */
    for (k = 0; k < 200; k++) {
        Applicant a;
        uint32_t rng = 0xABC0u + (uint32_t)k * 7919u;
        applicant_seed(&a, k % CHAR_COUNT, &rng);
        CHECK(applicant_viol_mask(&a, 0xFF) == 0, "seeded applicant is valid in all 8 rules");
        CHECK(a.timer >= 0 && a.timer <= 2, "seeded timer is 0..2 (never 3)");
        CHECK(strcmp(a.name_field, a.reg_name) == 0 && strcmp(a.version, a.reg_version) == 0, "seeded name/version match");
        CHECK(strcmp(a.info_sha, a.sha) == 0 && strlen(a.info_sha) == SHA_LEN, "seeded sha matches");
        CHECK(strcmp(a.platform, "DSi") == 0 && strcmp(a.sign, "DSi-SIGN") == 0, "seeded platform DSi + DSi-SIGN");
        CHECK(strcmp(a.expiry, "2026-12-29") >= 0, "seeded expiry not before today");
        CHECK(!applicant_rule_violated(&a, RULE_SIZE), "seeded size <= 64MB");
    }

    /* for each rule: applying it violates exactly that rule, no collateral */
    for (rule = 0; rule < RULE_COUNT; rule++) {
        for (k = 0; k < 60; k++) {
            Applicant a;
            uint32_t rng = 0x5555u + (uint32_t)(rule * 100 + k);
            applicant_seed(&a, k % CHAR_COUNT, &rng);
            applicant_apply_violation(&a, rule, &rng);
            CHECK(applicant_rule_violated(&a, rule) == 1, "applied violation is detected");
            CHECK(applicant_viol_mask(&a, 0xFF) == (uint8_t)(1u << rule), "exactly one violation, no collateral");
            CHECK(applicant_viol_mask(&a, (uint8_t)~(1u << rule)) == 0, "violation hidden when its rule is inactive");
            CHECK(str_all_drawable(a.note) && str_all_drawable(a.name_field), "mutated fields drawable");
        }
    }

    /* specific field mutations */
    {
        uint32_t rng = 11;
        Applicant a;
        applicant_seed(&a, CHAR_TREVOR, &rng);
        applicant_apply_violation(&a, RULE_APPNAME, &rng);
        CHECK(strcmp(a.name_field, a.reg_name) != 0, "RULE_APPNAME: name_field differs from reg_name");
    }
    {
        int banned = 0, mismatch = 0;
        for (k = 0; k < 40; k++) {
            uint32_t rng = 100 + (uint32_t)k;
            Applicant a;
            applicant_seed(&a, CHAR_TREVOR, &rng);
            applicant_apply_violation(&a, RULE_VERSION, &rng);
            if (strcmp(a.version, "v1.0.0") == 0) { banned++; CHECK(strcmp(a.reg_version, "v1.0.0") == 0, "banned version in both fields"); }
            else { mismatch++; CHECK(strcmp(a.version, a.reg_version) != 0, "version typo mismatch"); }
        }
        CHECK(banned > 0 && mismatch > 0, "RULE_VERSION has both banned-v1.0.0 and mismatch variants");
    }
    {
        uint32_t rng = 22;
        Applicant a;
        applicant_seed(&a, CHAR_TREVOR, &rng);
        applicant_apply_violation(&a, RULE_EXPIRY, &rng);
        CHECK(strcmp(a.expiry, "2026-12-29") < 0, "RULE_EXPIRY: expiry before 2026-12-29");
    }
    {
        int psp = 0, gbsign = 0, gb = 0;
        for (k = 0; k < 30; k++) {
            uint32_t rng = 300 + (uint32_t)k;
            Applicant a;
            applicant_seed(&a, CHAR_TREVOR, &rng);
            applicant_apply_violation(&a, RULE_PLATFORM, &rng);
            CHECK(!(strcmp(a.platform, "DSi") == 0 && strcmp(a.sign, "DSi-SIGN") == 0), "RULE_PLATFORM: platform/sign mismatch");
            if (strcmp(a.platform, "PSP") == 0) psp++;
            if (strcmp(a.sign, "GB-SIGN") == 0) gbsign++;
            if (strcmp(a.platform, "GB") == 0) gb++;
        }
        CHECK(psp > 0 && gbsign > 0 && gb > 0, "RULE_PLATFORM: PSP binary, GB signature and GB platform all appear");
    }
    {
        uint32_t rng = 44;
        Applicant a;
        applicant_seed(&a, CHAR_TREVOR, &rng);
        applicant_apply_violation(&a, RULE_TIMER3, &rng);
        CHECK(a.timer == 3, "RULE_TIMER3: timer == 3");
        applicant_seed(&a, CHAR_TREVOR, &rng);
        applicant_apply_violation(&a, RULE_SHA, &rng);
        CHECK(strcmp(a.info_sha, a.sha) != 0 && strlen(a.info_sha) == SHA_LEN, "RULE_SHA: info sha differs from certificate sha");
        applicant_seed(&a, CHAR_TREVOR, &rng);
        applicant_apply_violation(&a, RULE_SIZE, &rng);
        CHECK(strcmp(a.size, "999MB") == 0 || strcmp(a.size, "420MB") == 0 || strcmp(a.size, "128MB") == 0, "RULE_SIZE: oversized bytes");
        applicant_seed(&a, CHAR_TREVOR, &rng);
        applicant_apply_violation(&a, RULE_OVERFLOW, &rng);
        CHECK(has_sub(a.note, "0:040승 11패"), "RULE_OVERFLOW: trace in note");
    }

    /* boundary rules */
    {
        Applicant a;
        uint32_t rng = 55;
        applicant_seed(&a, CHAR_TREVOR, &rng);
        CHECK(applicant_rule_violated(&a, RULE_EXPIRY) == 0, "expiry baseline valid");
        strcpy(a.expiry, "2026-12-29");
        CHECK(applicant_rule_violated(&a, RULE_EXPIRY) == 0, "expiry exactly on 2026-12-29 is valid");
        strcpy(a.expiry, "2026-12-28");
        CHECK(applicant_rule_violated(&a, RULE_EXPIRY) == 1, "expiry one day before is expired");
        strcpy(a.size, "64MB");
        CHECK(applicant_rule_violated(&a, RULE_SIZE) == 0, "64MB is allowed");
        strcpy(a.size, "65MB");
        CHECK(applicant_rule_violated(&a, RULE_SIZE) == 1, "65MB is over the limit");
        strcpy(a.size, "64KB");
        CHECK(applicant_rule_violated(&a, RULE_SIZE) == 0, "64KB is allowed");
        strcpy(a.size, "1GB");
        CHECK(applicant_rule_violated(&a, RULE_SIZE) == 1, "1GB is over the limit");
        strcpy(a.version, "v1.0.1");
        strcpy(a.reg_version, "v1.0.1");
        CHECK(applicant_rule_violated(&a, RULE_VERSION) == 0, "matching v1.0.1 is valid");
        strcpy(a.version, "v1.0.0");
        strcpy(a.reg_version, "v1.0.0");
        CHECK(applicant_rule_violated(&a, RULE_VERSION) == 1, "v1.0.0 is banned even when both match");
        a.timer = 2;
        CHECK(applicant_rule_violated(&a, RULE_TIMER3) == 0, "timer 2 is fine");
        a.timer = 3;
        CHECK(applicant_rule_violated(&a, RULE_TIMER3) == 1, "timer 3 is banned");
        strcpy(a.platform, "DSi");
        strcpy(a.sign, "DSi-SIGN");
        CHECK(applicant_rule_violated(&a, RULE_PLATFORM) == 0, "DSi + DSi-SIGN valid");
        strcpy(a.sign, "GB-SIGN");
        CHECK(applicant_rule_violated(&a, RULE_PLATFORM) == 1, "GB signature on DSi submission is rejected");
        strcpy(a.note, "이상 없음");
        CHECK(applicant_rule_violated(&a, RULE_OVERFLOW) == 0, "clean note ok");
        strcpy(a.note, "로그: 0:040승 11패");
        CHECK(applicant_rule_violated(&a, RULE_OVERFLOW) == 1, "overflow trace detected");
    }

    /* two violations at once */
    {
        Applicant a;
        uint32_t rng = 77;
        applicant_seed(&a, CHAR_FISH, &rng);
        applicant_apply_violation(&a, RULE_APPNAME, &rng);
        applicant_apply_violation(&a, RULE_EXPIRY, &rng);
        CHECK(applicant_viol_mask(&a, 0xFF) == (uint8_t)((1u << RULE_APPNAME) | (1u << RULE_EXPIRY)), "two violations combine");
        CHECK(applicant_viol_mask(&a, day_rules_mask(1)) == (uint8_t)((1u << RULE_APPNAME) | (1u << RULE_EXPIRY)), "day 1 sees both");
        CHECK(applicant_viol_mask(&a, (uint8_t)(1u << RULE_APPNAME)) == (uint8_t)(1u << RULE_APPNAME), "inactive expiry is masked out");
    }
}

/* ======================================================================== */
/*  checks: save file                                                       */
/* ======================================================================== */

static void save_put_crc(uint8_t *buf)
{
    uint32_t c = game_crc32(buf + 12, SAVE_FILE_SIZE - 12);
    buf[8] = (uint8_t)(c & 0xFFu);
    buf[9] = (uint8_t)((c >> 8) & 0xFFu);
    buf[10] = (uint8_t)((c >> 16) & 0xFFu);
    buf[11] = (uint8_t)((c >> 24) & 0xFFu);
}

static void test_save(void)
{
    Game g, h;
    uint8_t buf[SAVE_FILE_SIZE + 8];
    uint8_t src[SAVE_FILE_SIZE + 8];
    int n;

    game_init(&g);
    g.max_day = 3;
    g.best_score = 12345;
    g.endings_mask = 0x05;
    g.total_approved = 17;
    g.total_rejected = 23;
    g.total_bribes = 2;
    g.best_combo = 7;
    g.sound_on = 0;
    g.gold_unlocked = 1;
    g.gold_mode = 0;
    g.infinite_unlocked = 0;

    n = game_export_save(&g, buf, (int)sizeof(buf));
    CHECK(n == SAVE_FILE_SIZE, "export returns 64 bytes");
    CHECK(buf[0] == 'B' && buf[1] == 'C' && buf[2] == 'S' && buf[3] == 'I', "BCSI magic");
    CHECK(buf[4] == 1 && buf[5] == 0, "version 1 little endian");
    CHECK(buf[6] == 64 && buf[7] == 0, "size 64 little endian");
    CHECK(buf[12] == 3 && buf[14] == 5, "max_day and ending mask bytes");
    CHECK(buf[8] == (uint8_t)(game_crc32(buf + 12, SAVE_FILE_SIZE - 12) & 0xFFu), "CRC32 stored at offset 8");
    CHECK(game_export_save(&g, buf, 32) == 0, "export rejects a too-small buffer");

    game_init(&h);
    n = game_import_save(&h, buf, SAVE_FILE_SIZE);
    CHECK(n == 1, "import accepts a valid save");
    CHECK(h.max_day == 3 && h.best_score == 12345 && h.endings_mask == 0x05, "roundtrip: max_day / best_score / endings");
    CHECK(h.total_approved == 17 && h.total_rejected == 23 && h.total_bribes == 2 && h.best_combo == 7, "roundtrip: totals / best combo");
    CHECK(h.sound_on == 0 && h.gold_unlocked == 1 && h.gold_mode == 0 && h.infinite_unlocked == 0, "roundtrip: flags");

    /* gold mode + infinite roundtrip */
    g.gold_mode = 1; g.infinite_unlocked = 1; g.sound_on = 1; g.max_day = 5;
    n = game_export_save(&g, buf, SAVE_FILE_SIZE);
    CHECK(n == 64, "export 2");
    game_init(&h);
    CHECK(game_import_save(&h, buf, SAVE_FILE_SIZE) == 1, "import 2");
    CHECK(h.gold_unlocked == 1 && h.gold_mode == 1 && h.infinite_unlocked == 1 && h.sound_on == 1, "gold + infinite + sound flags roundtrip");

    /* corruption / truncation / wrong magic / wrong version / bad fields */
    memcpy(src, buf, SAVE_FILE_SIZE);
    src[20] ^= 0xFFu;
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "corrupt CRC is rejected");

    memcpy(src, buf, SAVE_FILE_SIZE);
    src[0] = 'X'; save_put_crc(src);
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "wrong magic rejected");

    memcpy(src, buf, SAVE_FILE_SIZE);
    src[4] = 2; save_put_crc(src);
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "wrong version rejected");

    memcpy(src, buf, SAVE_FILE_SIZE);
    src[6] = 32; save_put_crc(src);
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "wrong size field rejected");

    memcpy(src, buf, SAVE_FILE_SIZE);
    src[12] = 9; save_put_crc(src);
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "max_day 9 rejected");

    memcpy(src, buf, SAVE_FILE_SIZE);
    src[14] = 0x80; save_put_crc(src);
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "ending mask overflow rejected");

    memcpy(src, buf, SAVE_FILE_SIZE);
    src[13] = SAVE_FLAG_GOLD_MODE; save_put_crc(src);
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "gold_mode without gold_unlocked rejected");

    memcpy(src, buf, SAVE_FILE_SIZE);
    src[16] = 0xFF; src[17] = 0xFF; src[18] = 0xFF; src[19] = 0xFF; save_put_crc(src);
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0, "absurd best_score rejected");

    CHECK(game_import_save(&h, buf, 63) == 0, "63-byte file rejected");
    CHECK(game_import_save(&h, buf, 65) == 0, "65-byte file rejected");
    CHECK(game_import_save(&h, NULL, 0) == 0, "NULL buffer rejected");

    /* import does not corrupt the existing state on failure */
    h.max_day = 2;
    memcpy(src, buf, SAVE_FILE_SIZE);
    src[20] ^= 0x55u;
    CHECK(game_import_save(&h, src, SAVE_FILE_SIZE) == 0 && h.max_day == 2, "failed import leaves the game state alone");

    /* platform handshake */
    g.save_dirty = 1; g.save_request = 1; g.save_manual = 0;
    game_save_done(&g, 1, 0);
    CHECK(g.save_request == 0 && g.save_dirty == 0, "successful save clears request/dirty");
    g.save_request = 1; g.save_manual = 1;
    game_save_done(&g, 0, 1);
    CHECK(g.save_manual == 0 && has_sub(g.toast, "RAM"), "RAM mode toast on failed manual save");
    g.save_request = 1; g.save_manual = 1;
    game_save_done(&g, 1, 1);
    CHECK(has_sub(g.toast, "세이브 완료"), "manual save success toast");

    /* zero / default save is valid */
    game_init(&g);
    n = game_export_save(&g, buf, SAVE_FILE_SIZE);
    game_init(&h);
    CHECK(n == 64 && game_import_save(&h, buf, SAVE_FILE_SIZE) == 1, "fresh default save roundtrips");
    CHECK(h.sound_on == 1 && h.max_day == 0 && h.best_score == 0 && h.endings_mask == 0, "fresh defaults");
}

/* ======================================================================== */
/*  checks: TREVOR PET DS read-only link                                    */
/* ======================================================================== */

static void test_pet_link(void)
{
    uint8_t buf[512], orig[512];
    PetLink pi;
    int n;
    static const char *const names[9] = {
        "trevor_pet_space.sav", "trevor_pet_cyber.sav", "trevor_pet_king.sav",
        "trevor_pet_baby.sav", "trevor_pet_egg.sav", "trevor_pet_pro.sav",
        "trevor_pet_cyber_noname.sav", "trevor_pet_legacy_v1.sav", "trevor_pet_legacy_v2.sav"
    };
    int i;

    for (i = 0; i < 9; i++) {
        n = load_fixture(names[i], buf, (int)sizeof(buf));
        CHECK(n > 0, "fixture file present");
    }

    /* space -> 권은우, 우주 트래버 */
    n = load_fixture("trevor_pet_space.sav", buf, (int)sizeof(buf));
    memcpy(orig, buf, (size_t)n);
    CHECK(n == PET_SAVE_SIZE && pet_link_parse(buf, n, &pi) == 1, "space fixture parses");
    CHECK(memcmp(buf, orig, (size_t)n) == 0, "pet_link_parse is strictly read-only (buffer unchanged)");
    CHECK(pi.linked == 1 && pi.stage == PET_STAGE_PRO && pi.secret_form == PET_FORM_SPACE && pi.level == 16, "space fixture fields");
    CHECK(pi.owner_set == 1 && strcmp(pi.owner, "권은우") == 0, "space fixture owner 권은우");

    /* king -> 권팝님, 황금 왕 */
    n = load_fixture("trevor_pet_king.sav", buf, (int)sizeof(buf));
    CHECK(pet_link_parse(buf, n, &pi) == 1 && pi.secret_form == PET_FORM_KING && strcmp(pi.owner, "권팝") == 0, "king fixture: 황금 왕 / 권팝");
    {
        Game g;
        char label[SBUF_CAP], badge[SBUF_CAP];
        game_init(&g);
        game_link_pet_info(&g, &pi);
        game_pet_owner_label(&g, label);
        game_pet_badge_line(&g, badge);
        CHECK(strcmp(label, "권팝님") == 0, "owner label appends 님");
        CHECK(strcmp(badge, "권팝님 · 황금 왕") == 0, "badge line 권팝님 · 황금 왕");
    }

    /* cyber -> 주인님 (already ends with 님) */
    n = load_fixture("trevor_pet_cyber.sav", buf, (int)sizeof(buf));
    CHECK(pet_link_parse(buf, n, &pi) == 1 && pi.secret_form == PET_FORM_CYBER && strcmp(pi.owner, "주인님") == 0, "cyber fixture");
    {
        Game g;
        char badge[SBUF_CAP];
        game_init(&g);
        game_link_pet_info(&g, &pi);
        game_pet_badge_line(&g, badge);
        CHECK(strcmp(badge, "주인님 · 사이버 420") == 0, "badge line does not double 님");
    }

    /* cyber_noname -> no owner, still linked */
    n = load_fixture("trevor_pet_cyber_noname.sav", buf, (int)sizeof(buf));
    CHECK(pet_link_parse(buf, n, &pi) == 1 && pi.owner_set == 0 && pi.secret_form == PET_FORM_CYBER, "noname fixture linked without owner");
    {
        Game g;
        char badge[SBUF_CAP], label[SBUF_CAP];
        game_init(&g);
        game_link_pet_info(&g, &pi);
        game_pet_owner_label(&g, label);
        game_pet_badge_line(&g, badge);
        CHECK(label[0] == 0, "no owner label when owner_set = 0");
        CHECK(strcmp(badge, "사이버 420") == 0, "badge shows form only without owner");
    }

    /* baby / egg / pro */
    n = load_fixture("trevor_pet_baby.sav", buf, (int)sizeof(buf));
    CHECK(pet_link_parse(buf, n, &pi) == 1 && pi.stage == PET_STAGE_BABY && pi.secret_form == PET_FORM_NONE, "baby fixture: secret form cleared below PRO");
    {
        Game g;
        char badge[SBUF_CAP];
        game_init(&g);
        game_link_pet_info(&g, &pi);
        game_pet_badge_line(&g, badge);
        CHECK(strcmp(badge, "권은우님 · 아기") == 0, "baby badge");
    }
    n = load_fixture("trevor_pet_egg.sav", buf, (int)sizeof(buf));
    CHECK(pet_link_parse(buf, n, &pi) == 1 && pi.stage == PET_STAGE_EGG, "egg fixture");
    {
        Game g;
        char badge[SBUF_CAP];
        game_init(&g);
        game_link_pet_info(&g, &pi);
        game_pet_badge_line(&g, badge);
        CHECK(strcmp(badge, "주인님 · 알") == 0, "egg badge");
    }
    n = load_fixture("trevor_pet_pro.sav", buf, (int)sizeof(buf));
    CHECK(pet_link_parse(buf, n, &pi) == 1 && pi.stage == PET_STAGE_PRO && pi.secret_form == PET_FORM_NONE, "pro fixture");
    {
        Game g;
        char badge[SBUF_CAP];
        game_init(&g);
        game_link_pet_info(&g, &pi);
        game_pet_badge_line(&g, badge);
        CHECK(strcmp(badge, "대표님 · 프로") == 0, "pro badge");
    }

    /* legacy v1 / v2 rejected silently */
    n = load_fixture("trevor_pet_legacy_v1.sav", buf, (int)sizeof(buf));
    CHECK(n == PET_SAVE_V1_SIZE && pet_link_parse(buf, n, &pi) == 0 && pi.linked == 0, "legacy v1 (126 B) rejected");
    n = load_fixture("trevor_pet_legacy_v2.sav", buf, (int)sizeof(buf));
    CHECK(n == PET_SAVE_V2_SIZE && pet_link_parse(buf, n, &pi) == 0 && pi.linked == 0, "legacy v2 (192 B) rejected");

    /* corrupt CRC / bad fields with valid CRC / truncated */
    n = load_fixture("trevor_pet_space.sav", buf, (int)sizeof(buf));
    buf[100] ^= 0xFFu;
    CHECK(pet_link_parse(buf, n, &pi) == 0, "corrupt CRC rejected");
    n = load_fixture("trevor_pet_space.sav", buf, (int)sizeof(buf));
    buf[PET_SAVE_OFF_STAGE] = 9; fix_pet_crc(buf);
    CHECK(pet_link_parse(buf, n, &pi) == 0, "bad stage with valid CRC rejected");
    buf[PET_SAVE_OFF_STAGE] = 3; buf[PET_SAVE_OFF_FORM] = 7; fix_pet_crc(buf);
    CHECK(pet_link_parse(buf, n, &pi) == 0, "bad secret form rejected");
    buf[PET_SAVE_OFF_FORM] = 3; buf[PET_SAVE_OFF_LEVEL] = 100; buf[PET_SAVE_OFF_LEVEL + 1] = 0; fix_pet_crc(buf);
    CHECK(pet_link_parse(buf, n, &pi) == 0, "level 100 rejected");
    n = load_fixture("trevor_pet_space.sav", buf, (int)sizeof(buf));
    CHECK(pet_link_parse(buf, 337, &pi) == 0, "337-byte length rejected");
    CHECK(pet_link_parse(buf, 0, &pi) == 0, "0-byte length rejected");
    CHECK(pet_link_parse(NULL, 336, &pi) == 0, "NULL buffer rejected");

    /* badge rendering difference: linked vs unlinked on play screen */
    {
        static uint16_t t1[SCREEN_W * SCREEN_H], b1[SCREEN_W * SCREEN_H];
        static uint16_t t2[SCREEN_W * SCREEN_H], b2[SCREEN_W * SCREEN_H];
        Game g;
        n = load_fixture("trevor_pet_space.sav", buf, (int)sizeof(buf));
        (void)pet_link_parse(buf, n, &pi);
        start_campaign(&g);
        idle(&g, 4);
        game_render_top(&g, t1);
        game_render_bottom(&g, b1);
        game_link_pet_info(&g, &pi);
        game_render_top(&g, t2);
        game_render_bottom(&g, b2);
        CHECK(count_diff_rect(t1, t2, 160, 144, 90, 44) > 300, "pet link changes the inspector badge on the play screen");
        CHECK(render_diff(b1, b2) == 0, "pet link does not change the bottom screen");
        /* each secret form gives a different badge (vs unlinked and pairwise) */
        {
            static uint16_t tb[3][SCREEN_W * SCREEN_H];
            static const char *const fnames[3] = { "trevor_pet_king.sav", "trevor_pet_cyber.sav", "trevor_pet_space.sav" };
            int k, j;
            for (k = 0; k < 3; k++) {
                PetLink pk;
                n = load_fixture(fnames[k], buf, (int)sizeof(buf));
                (void)pet_link_parse(buf, n, &pk);
                game_link_pet_info(&g, &pk);
                game_render_top(&g, tb[k]);
                CHECK(count_diff_rect(t1, tb[k], 160, 144, 90, 44) > 300, "each secret form badge differs from unlinked");
            }
            for (k = 0; k < 3; k++) for (j = k + 1; j < 3; j++)
                CHECK(count_diff_rect(tb[k], tb[j], 160, 144, 90, 44) > 20, "secret form badges are pairwise different");
        }
    }
}

/* ======================================================================== */
/*  checks: clock60 + Johab font                                            */
/* ======================================================================== */

static void test_clock60(void)
{
    Clock60 c;
    const uint32_t freq = 523655u;
    const uint32_t vb_q8 = clock60_vb_ticks_q8(freq);
    uint64_t now = 1000000ull;
    int i, sum = 0, r;

    clock60_init(&c, now, freq, 4);
    now += vb_q8 / 256;
    r = clock60_step(&c, now);
    CHECK(r == 1, "clock60: one VBlank interval -> 1 frame");
    now += (vb_q8 / 256) * 3 + 20;
    r = clock60_step(&c, now);
    CHECK(r >= 2 && r <= 4, "clock60: multi-VBlank catch-up");
    now += (uint64_t)freq * 10;
    r = clock60_step(&c, now);
    CHECK(r == 4, "clock60: lid-sleep gap clamps to 4 frames");
    clock60_init(&c, now, freq, 4);
    for (i = 0; i < 600; i++) {
        now += vb_q8 / 256;
        sum += clock60_step(&c, now);
    }
    CHECK(sum == 600, "clock60: 600 VBlanks -> exactly 600 ticks");
    CHECK(clock60_max_ticks(freq, 4) > (uint32_t)(freq / 16) && clock60_max_ticks(freq, 4) < (uint32_t)(freq / 14),
          "clock60: max_ticks matches 4 VBlanks (~35,012 ticks)");
}

static void test_font(void)
{
    uint16_t rows[10];
    uint16_t fb[SCREEN_W * 40];
    int cp, ok = 0, nonzero = 0;
    int painted = 0;

    for (cp = 0xAC00; cp <= 0xD7A3; cp++) {
        int y, nz = 0;
        if (gfx_kr_compose((uint32_t)cp, rows)) {
            ok++;
            for (y = 0; y < 10; y++) if (rows[y]) nz++;
            if (nz > 0) nonzero++;
        }
    }
    CHECK(ok == 11172, "Johab engine composes all 11,172 Hangul syllables");
    CHECK(nonzero == 11172, "every syllable produces at least one pixel row");
    CHECK(gfx_glyph_exists('A') && gfx_glyph_exists(0xAC00) && gfx_glyph_exists(0xD7A3) &&
          gfx_glyph_exists(0x314C) && gfx_glyph_exists(0x00B7), "supported glyph set");
    CHECK(!gfx_glyph_exists(0x2605) && !gfx_glyph_exists(0x2026) && !gfx_glyph_exists(0x2192),
          "unsupported glyphs flagged (no tofu)");
    CHECK(gfx_utf8_count("버그 감식반 DS") == 9, "utf8 count mixed");
    CHECK(gfx_text_width("가나다", 1) == 3 * 11 - 1, "Hangul advance width");
    CHECK(gfx_text_width("AB", 1) == 2 * 6 - 1, "ASCII advance width");

    memset(fb, 0, sizeof(fb));
    gfx_text(fb, 10, 20, "버그 감식반 420 심사관!", 0xFFFFu, 1);
    for (cp = 0; cp < SCREEN_W * 40; cp++) if (fb[cp] != 0) painted++;
    CHECK(painted > 80, "gfx_text paints Korean + ASCII pixels");

    /* key UI strings are all drawable */
    CHECK(str_all_drawable("신청 잘 부탁해요! 정확한 판정 420 코인 · 타이머 3 사용 적발"), "sample UI string drawable");
}

/* ======================================================================== */
/*  checks: flow / navigation / pause / title                               */
/* ======================================================================== */

static void test_flow(void)
{
    Game g;

    game_init(&g);
    g.save_available = 1;
    CHECK(g.state == ST_TITLE && g.day == 1 && g.app_count == 6, "init: title state");
    idle(&g, 20);
    game_render_top(&g, top_fb);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(top_fb) > 20000 && render_nonuniform(bot_fb) > 20000, "title screens drawn");

    /* sound toggle by SELECT */
    CHECK(g.sound_on == 1, "sound starts on");
    key(&g, GK_SELECT);
    CHECK(g.sound_on == 0, "SELECT mutes");
    key(&g, GK_SELECT);
    CHECK(g.sound_on == 1, "SELECT unmutes");

    /* title cursor cycling */
    CHECK(g.title_sel == 0, "title cursor starts on 심사 시작");
    key(&g, GK_DOWN);
    CHECK(g.title_sel == 1, "DOWN -> 무한 심사");
    key(&g, GK_DOWN);
    CHECK(g.title_sel == 2, "DOWN -> 소리");
    key(&g, GK_DOWN);
    CHECK(g.title_sel == 0, "DOWN wraps to 심사 시작");
    key(&g, GK_UP);
    CHECK(g.title_sel == 2, "UP wraps to 소리");
    key(&g, GK_UP);
    key(&g, GK_UP);
    CHECK(g.title_sel == 0, "UP back to 심사 시작");

    /* infinite mode locked before Day 5 */
    key(&g, GK_DOWN);
    sfx_clear();
    key(&g, GK_A);
    CHECK(g.state == ST_TITLE, "locked infinite mode does not start");
    CHECK(has_sfx(SFX_DENY) && has_sub(g.toast, "무한 심사"), "locked infinite shows deny + toast");
    key(&g, GK_UP);

    /* gold 420 cheat combo on title */
    sfx_clear();
    step(&g, GK_L | GK_R | GK_X | GK_Y, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    CHECK(g.gold_unlocked == 1 && g.gold_mode == 1 && g.unlock_anim > 0, "L+R+X+Y unlocks gold 420 mode");
    CHECK(has_sfx(SFX_UNLOCK), "gold unlock jingle");
    CHECK(has_sub(g.toast, "황금 420"), "gold unlock toast");
    /* latch: holding the combo does not retrigger */
    step(&g, 0, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    CHECK(g.gold_mode == 1, "holding the combo does not toggle again");
    step(&g, 0, 0, 0, 0, 0, 0);
    step(&g, GK_L | GK_R | GK_X | GK_Y, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    CHECK(g.gold_mode == 0 && g.gold_unlocked == 1, "second combo toggles gold mode off");
    step(&g, 0, 0, 0, 0, 0, 0);
    step(&g, GK_L | GK_R | GK_X | GK_Y, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    CHECK(g.gold_mode == 1, "third combo toggles gold mode on");
    step(&g, 0, 0, 0, 0, 0, 0);
    idle(&g, 20);

    /* title touch buttons: sound, gold */
    {
        int so = g.sound_on;
        tap(&g, TI_SND_X + 20, TI_SND_Y + 10);
        CHECK(g.sound_on != so, "touch toggles sound button");
        tap(&g, TI_SND_X + 20, TI_SND_Y + 10);
        g.gold_mode = 1;
        tap(&g, TI_GOLD_X + 20, TI_GOLD_Y + 10);
        CHECK(g.gold_mode == 0, "touch gold button toggles gold mode");
        tap(&g, TI_GOLD_X + 20, TI_GOLD_Y + 10);
        CHECK(g.gold_mode == 1, "touch gold button toggles back on");
    }

    /* start campaign via touch on 심사 시작 */
    tap(&g, TI_START_X + 50, TI_START_Y + 15);
    CHECK(g.state == ST_BRIEF && g.day == 1 && g.mode == MODE_CAMPAIGN, "touch start enters Day 1 briefing");
    game_render_top(&g, top_fb);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(top_fb) > 20000 && render_nonuniform(bot_fb) > 20000, "briefing screens drawn");

    /* brief input guard */
    key(&g, GK_A);
    CHECK(g.state == ST_BRIEF, "briefing ignores input for the first frames");
    idle(&g, 8);
    key(&g, GK_A);
    CHECK(g.state == ST_PLAY && g.app_index == 0, "briefing dismiss enters play");
    CHECK(g.app.char_id == CHAR_TREVOR && g.app.viol_mask == 0, "Day 1 first applicant 트래버 (valid)");
    CHECK(g.tab == TAB_INFO && g.cursor[0] == 0, "desk starts on 정보 tab row 0");

    /* tab switching via L/R */
    key(&g, GK_R);
    CHECK(g.tab == TAB_PROOF, "R -> 증명 tab");
    key(&g, GK_R);
    CHECK(g.tab == TAB_RULES, "R -> 규칙 tab");
    key(&g, GK_R);
    CHECK(g.tab == TAB_INFO, "R wraps to 정보");
    key(&g, GK_L);
    CHECK(g.tab == TAB_RULES, "L wraps to 규칙");
    key(&g, GK_L);
    CHECK(g.tab == TAB_PROOF, "L -> 증명");
    key(&g, GK_L);
    CHECK(g.tab == TAB_INFO, "L -> 정보");

    /* touch tab switching */
    tap(&g, TAB_X0 + TAB_STEP + 40, 8);
    CHECK(g.tab == TAB_PROOF, "touch tab -> 증명");
    tap(&g, TAB_X0 + TAB_STEP * 2 + 40, 8);
    CHECK(g.tab == TAB_RULES, "touch tab -> 규칙");
    tap(&g, TAB_X0 + 40, 8);
    CHECK(g.tab == TAB_INFO, "touch tab -> 정보");

    /* cursor movement + clamping on 정보 (5 rows) */
    key(&g, GK_DOWN);
    CHECK(g.cursor[0] == 1, "DOWN moves cursor");
    key(&g, GK_DOWN);
    key(&g, GK_RIGHT);
    key(&g, GK_DOWN);
    key(&g, GK_DOWN);
    key(&g, GK_DOWN);
    CHECK(g.cursor[0] == INFO_ROWS - 1, "cursor clamps at the last row");
    key(&g, GK_UP);
    key(&g, GK_LEFT);
    CHECK(g.cursor[0] == INFO_ROWS - 3, "UP/LEFT move cursor back");

    /* A toggles the red 의심 pin on the selected row */
    key(&g, GK_A);
    CHECK(g.marked[TAB_INFO][g.cursor[0]] == 1, "A pins the selected row");
    key(&g, GK_A);
    CHECK(g.marked[TAB_INFO][g.cursor[0]] == 0, "A unpins");

    /* tapping a row selects it; tapping the selected row pins it */
    tap(&g, 100, ROW_Y0 + ROW_H * 1 + 6);
    CHECK(g.cursor[0] == 1, "touch selects row 1");
    tap(&g, 100, ROW_Y0 + ROW_H * 1 + 6);
    CHECK(g.marked[TAB_INFO][1] == 1, "second tap pins the row");
    tap(&g, 100, ROW_Y0 + ROW_H * 1 + 6);
    CHECK(g.marked[TAB_INFO][1] == 0, "third tap unpins");

    /* 증명 tab has 7 rows */
    key(&g, GK_R);
    CHECK(g.cursor[1] == 0, "증명 cursor starts at 0");
    key(&g, GK_DOWN);
    key(&g, GK_DOWN);
    key(&g, GK_DOWN);
    CHECK(g.cursor[1] == 3, "증명 cursor row 3");
    key(&g, GK_A);
    CHECK(g.marked[TAB_PROOF][3] == 1, "pin on 증명 tab row 3");
    {
        int i;
        for (i = 0; i < 10; i++) key(&g, GK_DOWN);
        CHECK(g.cursor[1] == PROOF_ROWS - 1, "증명 cursor clamps at row 7");
    }

    /* 규칙 tab: d-pad and A are harmless */
    key(&g, GK_R);
    CHECK(g.tab == TAB_RULES, "on 규칙 tab");
    key(&g, GK_DOWN);
    key(&g, GK_A);
    CHECK(g.tab == TAB_RULES && g.state == ST_PLAY, "규칙 tab ignores cursor/A");

    /* play renders (all 3 tabs) */
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(bot_fb) > 20000, "규칙 tab drawn");
    key(&g, GK_R);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(bot_fb) > 20000, "증명 tab drawn");
    key(&g, GK_R);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(bot_fb) > 20000, "정보 tab drawn");

    /* pause over START freezes the day clock; menu navigation */
    {
        int df;
        key(&g, GK_START);
        CHECK(g.paused == 1 && g.pause_sel == 0, "START opens pause menu");
        df = g.day_frames;
        idle(&g, 10);
        CHECK(g.day_frames == df, "pause freezes the day clock");
        game_render_bottom(&g, bot_fb);
        CHECK(render_nonuniform(bot_fb) > 20000, "pause overlay drawn");
        key(&g, GK_DOWN);
        CHECK(g.pause_sel == 1, "pause cursor down");
        key(&g, GK_UP);
        CHECK(g.pause_sel == 0, "pause cursor up");
        key(&g, GK_SELECT);
        key(&g, GK_START);
        CHECK(g.paused == 0, "START resumes");
        key(&g, GK_START);
        CHECK(g.paused == 1, "pause again");
        key(&g, GK_A);
        CHECK(g.paused == 0, "A on 계속하기 resumes");
        key(&g, GK_START);
        key(&g, GK_DOWN);
        key(&g, GK_A);
        CHECK(g.state == ST_TITLE, "pause -> 그만두기 returns to title");
    }

    /* pause touch button */
    start_campaign(&g);
    key(&g, GK_START);
    tap(&g, PAUSE_BTN_X + 20, PAUSE_BTN_Y0 + 15);
    CHECK(g.paused == 0 && g.state == ST_PLAY, "touch 계속하기 resumes");
}

/* ======================================================================== */
/*  checks: decisions, combo, strikes, feedback                              */
/* ======================================================================== */

static void test_decisions(void)
{
    Game g;

    start_campaign(&g);
    CHECK(g.state == ST_PLAY, "campaign started");
    sfx_clear();
    key(&g, GK_X);   /* approve valid 트래버 */
    CHECK(g.state == ST_STAMP && g.decision == DEC_APPROVE && g.stamp_kind == DEC_APPROVE, "X approves -> stamp");
    CHECK(g.stamp_t == STAMP_FRAMES && g.shake_t > 0, "stamp starts with frame timer and screen shake");
    CHECK(has_sfx(SFX_STAMP_APPROVE), "approve stamp SFX");
    /* input is ignored while the stamp lands */
    key(&g, GK_Y);
    CHECK(g.state == ST_STAMP && g.decision == DEC_APPROVE, "stamp animation ignores extra decisions");
    wait_stamp_done(&g);
    CHECK(g.state == ST_FEEDBACK && g.feedback_kind == 1, "stamp -> feedback screen");
    CHECK(g.feedback_pts == 100 && g.feedback_coins == 10 && g.feedback_combo == 1, "first correct: +100, +10 coin, combo 1");
    CHECK(g.score == 100 && g.coins == 10 && g.combo == 1 && g.best_combo == 1, "score/coins/combo updated");
    CHECK(g.day_approved == 1 && g.total_approved == 1 && g.day_wrong == 0 && g.strikes == 0, "counters updated");
    CHECK(has_sfx(SFX_CORRECT), "correct jingle queued when feedback starts");
    CHECK(has_sub(g.feedback_l1, "승인"), "approve feedback headline");
    game_render_top(&g, top_fb);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(top_fb) > 20000 && render_nonuniform(bot_fb) > 20000, "feedback screens drawn");

    /* feedback input guard + A advance */
    key(&g, GK_A);
    CHECK(g.state == ST_FEEDBACK, "feedback ignores A during the first frames");
    idle(&g, 13);
    key(&g, GK_A);
    CHECK(g.state == ST_PLAY && g.app_index == 1, "feedback A -> next applicant");
    CHECK(g.app.char_id == CHAR_TYPOBOT && g.app.viol_mask == (1u << RULE_APPNAME), "applicant 2 is 오타 봇 with 앱명 오타");
    CHECK(g.tab == TAB_INFO && g.cursor[0] == 0 && g.marked[0][0] == 0 && g.marked[1][0] == 0, "desk resets pins/cursor for the next applicant");

    /* wrong approve on a bad applicant */
    sfx_clear();
    key(&g, GK_X);
    CHECK(g.state == ST_STAMP && g.feedback_kind == 2, "wrong approve stamping");
    game_render_top(&g, top_fb);   /* wrong-decision banner during stamp */
    CHECK(render_nonuniform(top_fb) > 20000, "wrong banner renders on top screen");
    wait_stamp_done(&g);
    CHECK(g.state == ST_FEEDBACK && g.feedback_kind == 2, "wrong -> wrong feedback");
    CHECK(g.strikes == 1 && g.combo == 0 && g.day_wrong == 1 && g.score == 100, "strike added, combo reset, no points");
    CHECK(has_sfx(SFX_WRONG), "wrong buzzer");
    CHECK(has_sub(g.feedback_l1, "오판"), "wrong headline");
    CHECK(has_sub(g.feedback_l2, "놓친 규칙") && has_sub(g.feedback_l2, "앱명 오타"), "reason names the missed rule");
    dismiss_feedback(&g);
    CHECK(g.state == ST_PLAY && g.app_index == 2, "next applicant after wrong feedback");

    /* false reject on a valid applicant */
    CHECK(g.app.viol_mask == 0, "applicant 3 is valid (420 cat)");
    key(&g, GK_Y);
    wait_stamp_done(&g);
    CHECK(g.state == ST_FEEDBACK && g.feedback_kind == 2 && g.strikes == 2, "false reject adds a strike");
    CHECK(has_sub(g.feedback_l2, "위반 없음"), "false reject explains: no violation");
    CHECK(g.day_rejected == 0, "a wrong reject is not counted as a rejection");
    dismiss_feedback(&g);
    CHECK(g.app_index == 3 && g.app.viol_mask == (1u << RULE_EXPIRY), "applicant 4 has expired date");

    /* correct reject via touch on 반려 button */
    sfx_clear();
    tap(&g, BTN_REJECT_X + 60, BTN_Y + 20);
    CHECK(g.state == ST_STAMP && g.decision == DEC_REJECT, "touch 반려 -> reject stamp");
    CHECK(g.stamp_kind == DEC_REJECT && has_sfx(SFX_STAMP_REJECT), "reject stamp sfx");
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(bot_fb) > 20000, "reject stamp drawn");
    wait_stamp_done(&g);
    CHECK(g.feedback_kind == 1 && g.combo == 1 && g.feedback_pts == 100, "correct reject: +100, combo 1");
    CHECK(g.day_rejected == 1 && g.total_rejected == 1, "rejection counted");
    dismiss_feedback(&g);
    CHECK(g.app_index == 4 && g.app.viol_mask == 0, "applicant 5 valid bug fairy");

    /* combo chain: x2, x3 and score formula */
    key(&g, GK_X);
    wait_stamp_done(&g);
    CHECK(g.feedback_kind == 1 && g.combo == 2 && g.feedback_pts == 125 && has_sub(g.feedback_l2, "콤보 x2"), "combo x2: +125");
    dismiss_feedback(&g);
    CHECK(g.app_index == 5 && g.app.viol_mask == ((1u << RULE_APPNAME) | (1u << RULE_EXPIRY)), "applicant 6 has two violations");
    key(&g, GK_Y);
    wait_stamp_done(&g);
    CHECK(g.feedback_kind == 1 && g.combo == 3 && g.feedback_pts == 150 && has_sub(g.feedback_l2, "콤보 x3"), "combo x3: +150");
    dismiss_feedback(&g);
    CHECK(g.state == ST_DAYEND && g.app_index == g.app_count, "day ends after the last applicant");
    CHECK(g.day_approved == 2 && g.day_rejected == 2 && g.day_wrong == 2, "day totals: 2 approve / 2 reject / 2 wrong");
    CHECK(g.day_bonus == 0 && g.day_score == 100 + 100 + 125 + 150, "no-penalty-free day gets no bonus; score sums");
    CHECK(has_sfx(SFX_DAYEND), "day end fanfare");
    game_render_top(&g, top_fb);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(top_fb) > 20000 && render_nonuniform(bot_fb) > 20000, "day end screens drawn");
    key(&g, GK_A);
    CHECK(g.state == ST_DAYEND, "day end input guard");
    idle(&g, 14);
    key(&g, GK_A);
    CHECK(g.state == ST_BRIEF && g.day == 2 && g.strikes == 2, "next day briefing keeps strikes");

    /* strike out -> fired ending */
    {
        Game h;
        start_campaign(&h);
        /* wrong on all three: reject valid #1, approve invalid #2, reject valid #3 */
        key(&h, GK_Y);
        wait_stamp_done(&h);
        CHECK(h.strikes == 1 && h.feedback_kind == 2, "strike 1");
        dismiss_feedback(&h);
        key(&h, GK_X);
        wait_stamp_done(&h);
        CHECK(h.strikes == 2, "strike 2");
        dismiss_feedback(&h);
        key(&h, GK_Y);
        wait_stamp_done(&h);
        CHECK(h.strikes == 3 && h.feedback_kind == 2, "strike 3");
        CHECK(h.state == ST_FEEDBACK, "third strike still shows feedback first");
        game_render_top(&h, top_fb);
        CHECK(render_nonuniform(top_fb) > 20000, "final warning feedback renders");
        dismiss_feedback(&h);
        CHECK(h.state == ST_ENDING && h.ending == ENDING_FIRED, "3 strikes -> 해고 ending");
        CHECK((h.endings_mask & (1u << ENDING_FIRED)) != 0 && h.ending_new == 1, "fired ending unlocked & flagged new");
        CHECK(has_sfx(SFX_FIRED), "fired sfx");
        game_render_top(&h, top_fb);
        game_render_bottom(&h, bot_fb);
        CHECK(render_nonuniform(top_fb) > 20000 && render_nonuniform(bot_fb) > 20000, "fired ending screens drawn");
        /* ending input guard then return to title */
        key(&h, GK_A);
        CHECK(h.state == ST_ENDING, "ending ignores input for the first frames");
        idle(&h, 32);
        key(&h, GK_A);
        CHECK(h.state == ST_TITLE, "ending A -> title");
        /* new run resets the run stats but keeps persistent unlock */
        key(&h, GK_A);
        idle(&h, 8);
        key(&h, GK_A);
        CHECK(h.state == ST_PLAY && h.strikes == 0 && h.score == 0 && h.coins == 0, "new run resets run stats");
        CHECK((h.endings_mask & (1u << ENDING_FIRED)) != 0, "ending unlock persists");
    }
}

/* ======================================================================== */
/*  checks: bribe events                                                    */
/* ======================================================================== */

static void goto_day(Game *g, int target_day)
{
    int guard = 0;
    while (g->state != ST_PLAY || g->day != target_day) {
        if (guard++ > 2000) break;
        if (g->state == ST_BRIEF) { idle(g, 8); key(g, GK_A); }
        else if (g->state == ST_PLAY) {
            if (g->bribe_active) key(g, GK_Y);
            if (g->state == ST_PLAY) { if (g->app.viol_mask) key(g, GK_Y); else key(g, GK_X); }
            wait_stamp_done(g);
            dismiss_feedback(g);
        } else if (g->state == ST_DAYEND) { idle(g, 14); key(g, GK_A); }
        else break;
    }
}

static void test_bribe(void)
{
    Game g;

    /* ---- accept via X on Day 2 cat ---- */
    start_campaign(&g);
    goto_day(&g, 2);
    CHECK(g.state == ST_PLAY && g.day == 2 && g.app_index == 0, "reached day 2 play");
    /* applicants 0 and 1 are normal */
    key(&g, GK_X);   /* #0 valid */
    wait_stamp_done(&g);
    dismiss_feedback(&g);
    CHECK(g.app_index == 1 && !g.bribe_active, "applicant 2 is not a bribe");
    key(&g, GK_Y);   /* #1 version violation */
    wait_stamp_done(&g);
    dismiss_feedback(&g);
    CHECK(g.app_index == 2 && g.state == ST_PLAY, "applicant 3 is the bribe event");
    CHECK(g.app.char_id == CHAR_CAT420 && g.bribe_active == 1, "420 cat activates the bribe choice");
    CHECK(strcmp(g.app.dialogue, "420 코인 드릴 테니 통과 좀!") == 0, "bribe dialogue shown");
    CHECK(g.app.viol_mask != 0, "bribe applicant really is a bad applicant");

    /* render before deciding: bribe buttons differ from the normal buttons */
    {
        static uint16_t b1[SCREEN_W * SCREEN_H], b2[SCREEN_W * SCREEN_H];
        Game normal;
        game_render_bottom(&g, b1);
        start_campaign(&normal);
        game_render_bottom(&normal, b2);
        CHECK(count_diff_rect(b1, b2, BTN_APPROVE_X, BTN_Y, BTN_W, BTN_H) > 500, "받기 button replaces 승인");
        CHECK(count_diff_rect(b1, b2, BTN_REJECT_X, BTN_Y, BTN_W, BTN_H) > 500, "거절 button replaces 반려");
        game_render_top(&g, top_fb);
        CHECK(render_nonuniform(top_fb) > 20000, "bribe top screen drawn");
    }

    /* A does nothing while the bribe choice is pending */
    key(&g, GK_A);
    CHECK(g.state == ST_PLAY && g.bribe_active == 1 && g.decision == DEC_NONE, "A cannot bypass the bribe choice");

    /* accept with X */
    {
        int coins_before = g.coins;
        int strikes_before = g.strikes;
        int approved_before = g.day_approved;
        sfx_clear();
        key(&g, GK_X);
        CHECK(g.state == ST_STAMP && g.stamp_kind == 3, "X accepts the bribe -> gold stamp");
        CHECK(has_sfx(SFX_STAMP_GOLD), "gold bribe stamp sfx");
        CHECK(g.coins == coins_before + 42 && g.day_coins >= 42, "+42 coins for the bribe");
        CHECK(g.bribe_run == 1 && g.day_bribes == 1 && g.total_bribes == 1, "bribe counters");
        CHECK(g.strikes == strikes_before && g.decision == DEC_APPROVE, "bribe acceptance: no strike, approved");
        CHECK(g.day_approved == approved_before, "bribe approval is tracked separately from clean approvals");
        game_render_bottom(&g, bot_fb);
        CHECK(render_nonuniform(bot_fb) > 20000, "gold bribe stamp drawn");
        wait_stamp_done(&g);
        CHECK(g.state == ST_FEEDBACK && g.feedback_kind == 3, "bribe -> bribe feedback");
        CHECK(has_sub(g.feedback_l1, "뇌물 수락") && has_sub(g.feedback_l2, "+42"), "bribe feedback text");
        CHECK(has_sfx(SFX_COIN), "coin jingle");
        dismiss_feedback(&g);
        CHECK(g.state == ST_PLAY && g.app_index == 3, "next applicant after bribe");
    }

    /* ---- accept via touch on the gold 받기 button (Day 3 cat) ---- */
    goto_day(&g, 3);
    {
        int guard = 0;
        while (g.state == ST_PLAY && !g.bribe_active && guard++ < 20) {
            if (g.app.viol_mask) key(&g, GK_Y); else key(&g, GK_X);
            wait_stamp_done(&g);
            dismiss_feedback(&g);
        }
    }
    CHECK(g.state == ST_PLAY && g.bribe_active == 1 && g.day == 3, "day 3 bribe event reached");
    {
        int before = g.coins;
        tap(&g, BTN_APPROVE_X + 60, BTN_Y + 20);
        CHECK(g.state == ST_STAMP && g.stamp_kind == 3 && g.coins == before + 42, "touch 받기 accepts the bribe");
        wait_stamp_done(&g);
        dismiss_feedback(&g);
        CHECK(g.bribe_run == 2, "second bribe accepted");
    }

    /* ---- decline via touch on 거절 (Day 4 cat) then reject properly ---- */
    goto_day(&g, 4);
    {
        int guard = 0;
        while (g.state == ST_PLAY && !g.bribe_active && guard++ < 20) {
            if (g.app.viol_mask) key(&g, GK_Y); else key(&g, GK_X);
            wait_stamp_done(&g);
            dismiss_feedback(&g);
        }
    }
    CHECK(g.state == ST_PLAY && g.bribe_active == 1 && g.day == 4, "day 4 bribe event reached");
    {
        int coins_before = g.coins;
        sfx_clear();
        tap(&g, BTN_REJECT_X + 60, BTN_Y + 20);
        CHECK(g.state == ST_PLAY && g.bribe_active == 0, "touch 거절 declines the bribe");
        CHECK(has_sfx(SFX_DENY) && has_sub(g.toast, "거절"), "decline sfx + toast");
        CHECK(g.coins == coins_before, "declining gives no coins");
        CHECK(g.app.viol_mask != 0, "declined applicant is still a bad applicant");
        key(&g, GK_Y);   /* proper reject */
        wait_stamp_done(&g);
        CHECK(g.feedback_kind == 1, "after declining, rejecting is a correct call");
        dismiss_feedback(&g);
    }
    /* decline via Y key on the Day 5 bribe, then wrongly approve -> missed rule */
    goto_day(&g, 5);
    {
        int guard = 0;
        while (g.state == ST_PLAY && !g.bribe_active && guard++ < 30) {
            if (g.app.viol_mask) key(&g, GK_Y); else key(&g, GK_X);
            wait_stamp_done(&g);
            dismiss_feedback(&g);
        }
    }
    CHECK(g.state == ST_PLAY && g.bribe_active == 1 && g.day == 5, "day 5 bribe event reached");
    {
        int strikes_before = g.strikes;
        key(&g, GK_Y);
        CHECK(g.bribe_active == 0 && g.state == ST_PLAY, "Y declines the bribe");
        key(&g, GK_X);   /* wrong: approve a bad applicant */
        wait_stamp_done(&g);
        CHECK(g.feedback_kind == 2 && g.strikes == strikes_before + 1, "approving after decline is a wrong call");
        CHECK(has_sub(g.feedback_l2, "놓친 규칙") && has_sub(g.feedback_l2, "버퍼 오버플로우"), "missed rule is 버퍼 오버플로우");
        dismiss_feedback(&g);
    }
}

/* ======================================================================== */
/*  checks: full campaign endings + infinite mode                           */
/* ======================================================================== */

static void verify_save_matches(const Game *g)
{
    uint8_t buf[SAVE_FILE_SIZE];
    Game h;
    int n = game_export_save(g, buf, (int)sizeof(buf));
    CHECK(n == SAVE_FILE_SIZE, "ending: save exports");
    CHECK(buf[8] == (uint8_t)(game_crc32(buf + 12, SAVE_FILE_SIZE - 12) & 0xFFu), "ending: save CRC valid");
    game_init(&h);
    CHECK(game_import_save(&h, buf, SAVE_FILE_SIZE) == 1, "ending: save imports");
    CHECK(h.max_day == g->max_day && h.best_score == g->best_score && h.endings_mask == g->endings_mask, "ending: persistent fields match");
    CHECK(h.total_approved == g->total_approved && h.total_rejected == g->total_rejected && h.total_bribes == g->total_bribes, "ending: totals match");
    CHECK(h.gold_unlocked == g->gold_unlocked && h.gold_mode == g->gold_mode && h.infinite_unlocked == g->infinite_unlocked, "ending: flags match");
    CHECK(h.sound_on == g->sound_on, "ending: sound flag matches");
}

static void test_campaign_endings(void)
{
    Game g;

    /* 1) 완벽 감식관: all 5 days, no bribes */
    start_campaign(&g);
    play_campaign(&g, 0);
    CHECK(g.state == ST_ENDING && g.ending == ENDING_PERFECT, "clean Day 5 clear -> 완벽 감식관 ending");
    CHECK(g.endings_mask == (1u << ENDING_PERFECT) && g.ending_new == 1, "perfect ending unlocked");
    CHECK(g.max_day == 5 && g.infinite_unlocked == 1, "Day 5 cleared: max_day 5, infinite unlocked");
    CHECK(g.best_score == (uint32_t)g.score && g.score >= 5 * 200, "best_score updated and 5-day bonus earned");
    CHECK(g.bribe_run == 0 && g.total_bribes == 0, "no bribes taken");
    CHECK(g.total_approved + g.total_rejected == 34, "all 34 applicants judged");
    CHECK(g.strikes == 0, "no strikes");
    verify_save_matches(&g);
    game_render_top(&g, top_fb);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(top_fb) > 20000 && render_nonuniform(bot_fb) > 20000, "perfect ending screens drawn");
    /* A after guard returns to title, infinite mode now selectable */
    idle(&g, 32);
    key(&g, GK_A);
    CHECK(g.state == ST_TITLE, "ending -> title");
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(bot_fb) > 20000, "title with unlocked infinite drawn");

    /* ---- infinite mode: all 8 rules, rounds advance, 3 strikes ends run ---- */
    {
        uint8_t orig_mask = g.endings_mask;
        key(&g, GK_DOWN);
        CHECK(g.title_sel == 1, "title cursor on 무한 심사");
        key(&g, GK_A);
        CHECK(g.state == ST_BRIEF && g.mode == MODE_INFINITE && g.day == 1 && g.app_count == INF_ROUND_APPS, "infinite run starts");
        idle(&g, 8);
        key(&g, GK_A);
        CHECK(g.state == ST_PLAY && g.mode == MODE_INFINITE, "infinite play begins");
        CHECK(g.app.viol_mask == applicant_viol_mask(&g.app, 0xFF), "infinite mode enforces all 8 rules");
        CHECK(solve_day(&g, 1), "infinite round 1 ends in dayend");
        CHECK(g.day_approved + g.day_rejected + g.day_wrong + g.day_bribes == INF_ROUND_APPS, "infinite round judged 6 applicants");
        idle(&g, 14);
        key(&g, GK_A);
        CHECK(g.state == ST_BRIEF && g.mode == MODE_INFINITE && g.day == 2, "infinite continues to round 2");
        idle(&g, 8);
        key(&g, GK_A);
        CHECK(g.state == ST_PLAY && g.day == 2, "infinite round 2 play");
        /* now lose in round 2: 3 wrong decisions in a row */
        {
            int wrongs = 0, guard = 0;
            while (wrongs < 3 && g.state == ST_PLAY && guard++ < 20) {
                if (g.bribe_active) { key(&g, GK_Y); }
                if (g.state == ST_PLAY) {
                    if (g.app.viol_mask) key(&g, GK_X); else key(&g, GK_Y);   /* wrong on purpose */
                    wrongs++;
                }
                wait_stamp_done(&g);
                dismiss_feedback(&g);
            }
        }
        CHECK(g.state == ST_ENDING && g.ending == ENDING_FIRED, "infinite mode ends with 해고 after 3 strikes");
        CHECK((g.endings_mask & (1u << ENDING_FIRED)) != 0, "fired ending bit set");
        CHECK((orig_mask & (1u << ENDING_FIRED)) == 0, "fired ending was new in this run");
    }

    /* 2) 뇌물 재벌: accept every bribe during the campaign */
    start_campaign(&g);
    play_campaign(&g, 1);
    CHECK(g.state == ST_ENDING && g.ending == ENDING_BRIBE, "2+ bribes -> 뇌물 재벌 ending");
    CHECK(g.bribe_run == 4 && g.total_bribes == 4, "all 4 bribes accepted");
    CHECK(g.coins >= 4 * 42, "bribe coins collected");
    CHECK(g.endings_mask == (1u << ENDING_BRIBE) && g.ending_new == 1, "bribe ending unlocked");
    CHECK(g.max_day == 5 && g.infinite_unlocked == 1, "campaign completed with bribes");
    verify_save_matches(&g);

    /* 3) 황금 420: unlock gold mode on the title + clean clear */
    game_init(&g);
    g.save_available = 1;
    step(&g, GK_L | GK_R | GK_X | GK_Y, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    CHECK(g.gold_unlocked == 1 && g.gold_mode == 1, "title combo enables gold mode");
    idle(&g, 10);
    game_render_top(&g, top_fb);
    CHECK(render_nonuniform(top_fb) > 20000, "gold title drawn");
    key(&g, GK_A);
    idle(&g, 8);
    key(&g, GK_A);
    CHECK(g.state == ST_PLAY && g.mode == MODE_CAMPAIGN && g.gold_mode == 1, "gold campaign running");
    {
        Game normal;
        static uint16_t tg[SCREEN_W * SCREEN_H], tn[SCREEN_W * SCREEN_H];
        game_render_top(&g, tg);
        start_campaign(&normal);
        idle(&normal, 4);
        game_render_top(&normal, tn);
        CHECK(render_diff(tg, tn) > 5000, "gold mode changes the top screen palette");
    }
    play_campaign(&g, 0);
    CHECK(g.state == ST_ENDING && g.ending == ENDING_GOLD, "gold mode + Day 5 clear -> 황금 420 ending");
    CHECK(g.endings_mask == (1u << ENDING_GOLD) && g.ending_new == 1, "gold ending unlocked");
    CHECK(g.max_day == 5 && g.infinite_unlocked == 1 && g.gold_mode == 1, "gold ending persists flags");
    verify_save_matches(&g);
    game_render_top(&g, top_fb);
    game_render_bottom(&g, bot_fb);
    CHECK(render_nonuniform(top_fb) > 20000 && render_nonuniform(bot_fb) > 20000, "gold ending screens drawn");

    /* 4 endings are distinct bit positions */
    CHECK((1u << ENDING_PERFECT) == 1 && (1u << ENDING_BRIBE) == 2 && (1u << ENDING_FIRED) == 4 && (1u << ENDING_GOLD) == 8,
          "ending bitmask layout");
}

/* ======================================================================== */
/*  checks: render coverage & visual differences                            */
/* ======================================================================== */

static void test_render(void)
{
    static uint16_t t1[SCREEN_W * SCREEN_H], b1[SCREEN_W * SCREEN_H];
    static uint16_t t2[SCREEN_W * SCREEN_H], b2[SCREEN_W * SCREEN_H];
    Game g;
    int i;

    /* play: the 3 tabs look different */
    start_campaign(&g);
    idle(&g, 4);
    game_render_bottom(&g, b1);           /* 정보 */
    key(&g, GK_R);
    game_render_bottom(&g, b2);           /* 증명 */
    CHECK(render_diff(b1, b2) > 800, "정보 vs 증명 tab differ");
    {
        static uint16_t b3[SCREEN_W * SCREEN_H];
        key(&g, GK_R);
        game_render_bottom(&g, b3);       /* 규칙 */
        CHECK(render_diff(b2, b3) > 800 && render_diff(b1, b3) > 800, "규칙 tab differs from both");
        key(&g, GK_R);
    }

    /* portrait check: all 7 characters render distinctly */
    {
        static uint16_t frames[CHAR_COUNT][SCREEN_W * SCREEN_H];
        for (i = 0; i < CHAR_COUNT; i++) {
            g.app.char_id = i;
            game_render_top(&g, frames[i]);
            CHECK(render_nonuniform(frames[i]) > 20000, "portrait frame drawn");
        }
        for (i = 0; i < CHAR_COUNT; i++) {
            int j, dmin = 999999;
            for (j = 0; j < CHAR_COUNT; j++) {
                int d;
                if (i == j) continue;
                d = count_diff_rect(frames[i], frames[j], 9, 27, 62, 86);
                if (d < dmin) dmin = d;
            }
            CHECK(dmin > 150, "each of the 7 portraits is visually distinct");
        }
    }

    /* approve vs reject stamp differ on the bottom screen */
    {
        Game a, r;
        start_campaign(&a);
        start_campaign(&r);
        key(&a, GK_X);
        key(&r, GK_Y);
        idle(&a, 8);
        idle(&r, 8);
        game_render_bottom(&a, b1);
        game_render_bottom(&r, b2);
        CHECK(render_diff(b1, b2) > 1200, "green 승인 stamp differs from red 반려 stamp");
        CHECK(render_nonuniform(b1) > 20000 && render_nonuniform(b2) > 20000, "stamp screens drawn");
    }

    /* feedback screens for correct / wrong / bribe */
    {
        Game f;
        start_campaign(&f);
        key(&f, GK_X);
        wait_stamp_done(&f);
        game_render_top(&f, t1);
        game_render_bottom(&f, b1);
        CHECK(render_nonuniform(t1) > 20000 && render_nonuniform(b1) > 20000, "correct feedback drawn");
        start_campaign(&f);
        key(&f, GK_Y);
        wait_stamp_done(&f);
        game_render_top(&f, t2);
        game_render_bottom(&f, b2);
        CHECK(render_diff(t1, t2) > 20000 && render_diff(b1, b2) > 8000, "correct vs wrong feedback differ");
    }

    /* gold title differs from normal title */
    {
        Game n;
        game_init(&n);
        idle(&n, 5);
        game_render_top(&n, t1);
        game_render_bottom(&n, b1);
        n.gold_unlocked = 1;
        n.gold_mode = 1;
        game_render_top(&n, t2);
        game_render_bottom(&n, b2);
        CHECK(render_diff(t1, t2) > 30000, "gold title differs from normal title");
        CHECK(render_diff(b1, b2) > 500, "gold title bottom screen shows gold mode buttons");
    }

    /* brief, dayend screens drawn */
    start_campaign(&g);
    game_render_top(&g, t1);
    game_render_bottom(&g, b1);
    CHECK(render_nonuniform(t1) > 20000 && render_nonuniform(b1) > 20000, "brief screen drawn");
    idle(&g, 8);
    key(&g, GK_A);
    solve_day(&g, 0);
    game_render_top(&g, t1);
    game_render_bottom(&g, b1);
    CHECK(render_nonuniform(t1) > 20000 && render_nonuniform(b1) > 20000, "dayend screen drawn");
}

/* ======================================================================== */
/*  checks dispatcher                                                       */
/* ======================================================================== */

static void checks(void)
{
    fail_count = 0;
    check_count = 0;
    printf("== BUG CSI DS v1.0.0 host checks ==\n");
    test_content();
    printf("  done: content (day rule masks 2/3/4/6/8, 34 scripted applicants, 7 chars, 8 violations, 4 bribes)\n");
    test_engine();
    printf("  done: discrepancy engine (all 8 rules, no collateral, boundaries, 2-violation combos)\n");
    test_save();
    printf("  done: bug_csi.sav (BCSI magic, CRC32, roundtrip, corruption/bounds rejection, handshake)\n");
    test_pet_link();
    printf("  done: TREVOR PET read-only link (9 fixtures, corrupt/legacy rejected, owner/form/성별 badge)\n");
    test_clock60();
    printf("  done: 60Hz catch-up clock\n");
    test_font();
    printf("  done: Johab 11,172 syllables + UTF-8 + UI strings drawable\n");
    test_flow();
    printf("  done: title/brief/play flow, tabs, cursor, pins, pause, sound, gold combo, touch\n");
    test_decisions();
    printf("  done: decisions/stamp/combo/feedback reason/strikes/fired ending\n");
    test_bribe();
    printf("  done: bribe events (X/touch accept, Y/touch decline, +42 coins, endings hook)\n");
    test_campaign_endings();
    printf("  done: campaign endings (완벽 감식관/뇌물 재벌/해고/황금 420) + infinite mode + save\n");
    test_render();
    printf("  done: render coverage (tabs, 7 portraits, stamps, feedback, gold title, brief/dayend)\n");
    printf("== checks: %d passed, %d failed ==\n", check_count - fail_count, fail_count);
}

/* ======================================================================== */
/*  fuzz                                                                    */
/* ======================================================================== */

static int fuzz_invariants(const Game *g)
{
    int bad = 0;
    int rows;

    if (g->state < 0 || g->state >= ST_COUNT) bad++;
    if (g->day < 1) bad++;
    if (g->mode == MODE_CAMPAIGN) { if (g->day > DAY_COUNT) bad++; }
    else { if (g->day > 100000) bad++; }
    if (g->app_count <= 0 || g->app_count > 8) bad++;
    if (g->app_index < 0 || g->app_index > g->app_count) bad++;
    if (g->state == ST_PLAY || g->state == ST_STAMP || g->state == ST_FEEDBACK) {
        if (g->app_index >= g->app_count) bad++;
    }
    if (g->tab < 0 || g->tab >= TAB_COUNT) bad++;
    rows = g->tab == TAB_INFO ? INFO_ROWS : (g->tab == TAB_PROOF ? PROOF_ROWS : 0);
    if (rows > 0 && (g->cursor[g->tab] < 0 || g->cursor[g->tab] >= rows)) bad++;
    if (g->marked[0][0] > 1 || g->marked[1][PROOF_ROWS - 1] > 1) bad++;
    if (g->strikes < 0 || g->strikes > MAX_STRIKES) bad++;
    if (g->strikes >= MAX_STRIKES && g->state != ST_STAMP && g->state != ST_FEEDBACK &&
        g->state != ST_ENDING && g->state != ST_TITLE) bad++;
    if (g->state == ST_ENDING) {
        if (g->ending < 0 || g->ending >= ENDING_COUNT) bad++;
        else if (!(g->endings_mask & (1u << g->ending))) bad++;
    }
    if (g->state == ST_STAMP && (g->stamp_t <= 0 || g->stamp_t > STAMP_FRAMES)) bad++;
    if (g->bribe_active) {
        if (g->state != ST_PLAY) bad++;
        if (g->app.bribe != 1) bad++;
        if (g->app.viol_mask == 0) bad++;
    }
    if (g->state == ST_PLAY || g->state == ST_STAMP) {
        uint8_t am = g->mode == MODE_CAMPAIGN ? day_rules_mask(g->day) : 0xFFu;
        if (g->app.viol_mask != applicant_viol_mask(&g->app, am)) bad++;
        if (g->app.viol_mask & ~am) bad++;
    }
    if (g->score < 0 || g->coins < 0 || g->combo < 0 || g->best_combo < 0) bad++;
    if (g->best_combo < g->combo) bad++;
    if (g->day_score < 0 || g->day_coins < 0 || g->day_approved < 0 || g->day_rejected < 0 ||
        g->day_wrong < 0 || g->day_bribes < 0) bad++;
    if (g->endings_mask >= 16u) bad++;
    if (g->max_day < 0 || g->max_day > DAY_COUNT) bad++;
    if (g->paused && g->state != ST_PLAY) bad++;
    if (g->stamp_t < 0 || g->stamp_t > STAMP_FRAMES) bad++;
    if (g->shake_t < 0) bad++;
    if (g->state == ST_FEEDBACK && g->feedback_t < 0) bad++;
    if (g->app.char_id < 0 || g->app.char_id >= CHAR_COUNT) bad++;
    if (g->sfx_n < 0 || g->sfx_n > 8) bad++;
    if (g->save_request) bad++;   /* step() emulates the platform handshake */
    return bad;
}

static void fuzz(int frames)
{
    Game g;
    uint32_t seed = 0xC51F00D5u;
    int i, violations = 0, renders = 0;
    int state_counts[ST_COUNT];
    int ending_seen[ENDING_COUNT] = { 0, 0, 0, 0 };
    int max_day_seen = 0, bribe_frames = 0, stamp_frames = 0, dayends = 0;

    memset(state_counts, 0, sizeof(state_counts));
    game_init(&g);
    g.save_available = 1;

    for (i = 0; i < frames && violations == 0; i++) {
        uint16_t kd = 0, kh = 0;
        int touch = 0, tdown = 0, tx = 0, ty = 0;
        uint32_t r;

        seed = seed * 1664525u + 1013904223u;
        r = seed >> 8;
        {
            uint32_t m = r % 100u;
            if (m < 8u) {
                tx = (int)((r >> 8) % 256u);
                ty = (int)((r >> 16) % 192u);
                touch = 1; tdown = 1;
            } else if (m < 16u) {
                static const uint16_t keys[] = {
                    GK_A, GK_B, GK_START, GK_SELECT, GK_UP, GK_DOWN, GK_LEFT, GK_RIGHT,
                    GK_X, GK_Y, GK_L, GK_R
                };
                kd = keys[(r >> 6) % 12u]; kh = kd;
            } else if (m < 20u) {
                kd = GK_L | GK_R | GK_X | GK_Y; kh = kd;
            } else if (m < 24u) {
                kd = (r & 1u) ? GK_START : GK_SELECT; kh = kd;
            } else if (m < 46u) {
                /* "smart" player moves that push the campaign forward */
                if (g.state == ST_TITLE) { kd = GK_A; kh = kd; }
                else if (g.state == ST_BRIEF || g.state == ST_DAYEND) {
                    if (g.state_frames >= 12) { kd = GK_A; kh = kd; }
                } else if (g.state == ST_ENDING) {
                    if (g.state_frames >= 30) { kd = GK_A; kh = kd; }
                } else if (g.state == ST_FEEDBACK) {
                    if (g.state_frames >= 13) { kd = GK_A; kh = kd; }
                } else if (g.state == ST_PLAY) {
                    if (g.paused) { kd = GK_A; kh = kd; }
                    else if (g.bribe_active) { kd = ((r >> 9) & 1u) ? GK_X : GK_Y; kh = kd; }
                    else { kd = g.app.viol_mask ? GK_Y : GK_X; kh = kd; }
                }
            } else if (m < 54u) {
                kd = (r & 1u) ? GK_RIGHT : GK_DOWN; kh = kd;
            } else if (m < 60u) {
                kd = (r % 3u == 0u) ? GK_X : (r % 3u == 1u ? GK_Y : GK_A); kh = kd;
            } else if (m < 64u) {
                kd = GK_L; kh = GK_L;
            } else if (m < 68u) {
                kd = GK_R; kh = GK_R;
            } else if (m < 72u) {
                kd = (r & 1u) ? GK_UP : GK_LEFT; kh = kd;
            } else if (m < 78u) {
                kd = GK_A; kh = kd;
            }
        }
        step(&g, kd, kh, touch, tdown, tx, ty);

        violations += fuzz_invariants(&g);
        if (g.state >= 0 && g.state < ST_COUNT) state_counts[g.state]++;
        if (g.state == ST_ENDING) ending_seen[g.ending & 3] = 1;
        if (g.day > max_day_seen) max_day_seen = g.day;
        if (g.bribe_active) bribe_frames++;
        if (g.state == ST_STAMP) stamp_frames++;
        if (g.state == ST_DAYEND && g.state_frames == 0) dayends++;

        if (violations) {
            printf("fuzz violation at frame %d (state %d, violations %d)\n", i, g.state, violations);
            break;
        }
        if ((i % 53) == 0) {
            game_render_top(&g, top_fb);
            game_render_bottom(&g, bot_fb);
            renders++;
            if (render_nonuniform(top_fb) < 100 || render_nonuniform(bot_fb) < 100) {
                printf("fuzz blank screen at frame %d (state %d)\n", i, g.state);
                violations++;
                break;
            }
        }
    }
    check_count++;
    if (violations) {
        fail_count++;
        printf("FAIL: fuzz found %d invariant violations\n", violations);
    } else {
        printf("  fuzz ok: %d frames, 0 crashes, 0 invariant violations (%d renders, max day %d, dayends %d, "
               "stamp frames %d, bribe frames %d)\n",
               frames, renders, max_day_seen, dayends, stamp_frames, bribe_frames);
        printf("  states: title %d brief %d play %d stamp %d feedback %d dayend %d ending %d\n",
               state_counts[ST_TITLE], state_counts[ST_BRIEF], state_counts[ST_PLAY], state_counts[ST_STAMP],
               state_counts[ST_FEEDBACK], state_counts[ST_DAYEND], state_counts[ST_ENDING]);
        printf("  endings seen: perfect %d bribe %d fired %d gold %d\n",
               ending_seen[ENDING_PERFECT], ending_seen[ENDING_BRIBE], ending_seen[ENDING_FIRED], ending_seen[ENDING_GOLD]);
    }
    printf("== fuzz: %d frames, %d violations ==\n", frames, violations);
}

/* ======================================================================== */
/*  screenshots                                                             */
/* ======================================================================== */

static void shots(const char *outdir)
{
    Game g;

    g_outdir = outdir;
    g_shot_no = 0;

    /* 01: title screen */
    game_init(&g);
    idle(&g, 30);
    shot(&g, "title");

    /* 02: Day 1 desk - first applicant 트래버 */
    start_campaign(&g);
    idle(&g, 4);
    printf("  (02 state=%d day=%d idx=%d char=%d app=%s viol=%d)\n", g.state, g.day, g.app_index,
           g.app.char_id, g.app.reg_name, g.app.viol_mask);
    shot(&g, "day1_desk");

    /* 03: discrepancy caught - timer 3 on Day 4, proof tab pinned, red 반려 stamp slamming */
    start_campaign(&g);
    play_days(&g, 3, 0);
    next_day(&g);                    /* Day 4 play */
    key(&g, GK_X);                   /* #0 valid Trevor -> approve */
    wait_stamp_done(&g);
    dismiss_feedback(&g);
    CHECK(g.day == 4 && g.app_index == 1 && g.app.char_id == CHAR_TYPOBOT && g.app.timer == 3, "shot 03 applicant is timer-3 typo bot");
    key(&g, GK_R);                   /* 증명 tab */
    key(&g, GK_DOWN);
    key(&g, GK_DOWN);
    key(&g, GK_DOWN);                /* 타이머 row */
    key(&g, GK_A);                   /* pin it */
    key(&g, GK_Y);                   /* reject -> stamp */
    idle(&g, 10);
    printf("  (03 state=%d day=%d idx=%d timer=%d stamp_t=%d)\n", g.state, g.day, g.app_index, g.app.timer, g.stamp_t);
    shot(&g, "discrepancy_stamp_reject");

    /* 04: green 승인 stamp on a valid applicant */
    start_campaign(&g);
    key(&g, GK_X);
    idle(&g, 10);
    printf("  (04 state=%d stamp_kind=%d stamp_t=%d)\n", g.state, g.stamp_kind, g.stamp_t);
    shot(&g, "stamp_approve");

    /* 05: 420 cat bribe event on Day 2 */
    start_campaign(&g);
    play_days(&g, 1, 0);
    next_day(&g);                    /* Day 2 play */
    key(&g, GK_X);                   /* #0 valid */
    wait_stamp_done(&g);
    dismiss_feedback(&g);
    key(&g, GK_Y);                   /* #1 version violation */
    wait_stamp_done(&g);
    dismiss_feedback(&g);
    CHECK(g.day == 2 && g.app_index == 2 && g.bribe_active == 1 && g.app.char_id == CHAR_CAT420, "shot 05 is the 420 cat bribe");
    idle(&g, 4);
    printf("  (05 state=%d day=%d idx=%d bribe=%d)\n", g.state, g.day, g.app_index, g.bribe_active);
    shot(&g, "bribe_event");

    /* 06: hidden gold 420 ending */
    game_init(&g);
    g.save_available = 1;
    step(&g, GK_L | GK_R | GK_X | GK_Y, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    idle(&g, 6);
    key(&g, GK_A);                   /* title -> brief (gold campaign) */
    idle(&g, 8);
    key(&g, GK_A);
    play_campaign(&g, 0);
    CHECK(g.state == ST_ENDING && g.ending == ENDING_GOLD, "shot 06 gold ending reached");
    idle(&g, 30);
    shot(&g, "ending_gold_420");

    /* 07: day-end summary (Day 1 perfect) */
    start_campaign(&g);
    play_days(&g, 1, 0);
    CHECK(g.state == ST_DAYEND && g.day == 1 && g.day_bonus == 200, "shot 07 day 1 summary");
    idle(&g, 15);
    shot(&g, "dayend_summary");

    /* 08: Day 5 rules tab with all 8 rules (2 new on day 5) */
    start_campaign(&g);
    play_days(&g, 4, 0);
    next_day(&g);                    /* Day 5 play */
    key(&g, GK_R);
    key(&g, GK_R);                   /* 규칙 tab */
    idle(&g, 4);
    printf("  (08 state=%d day=%d tab=%d)\n", g.state, g.day, g.tab);
    shot(&g, "rules_tab_day5");

    /* 09: wrong decision feedback with the missed rule reason */
    start_campaign(&g);
    key(&g, GK_Y);                   /* wrongly reject valid 트래버 */
    wait_stamp_done(&g);
    idle(&g, 5);
    printf("  (09 state=%d kind=%d l2=%s)\n", g.state, g.feedback_kind, g.feedback_l2);
    shot(&g, "feedback_wrong");

    /* 10: infinite mode (after clearing the campaign) */
    game_init(&g);
    g.save_available = 1;
    step(&g, GK_L | GK_R | GK_X | GK_Y, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    idle(&g, 6);
    key(&g, GK_A);                   /* title -> brief (campaign) */
    idle(&g, 8);
    key(&g, GK_A);
    play_campaign(&g, 0);            /* ST_ENDING gold */
    idle(&g, 32);
    key(&g, GK_A);                   /* -> title */
    key(&g, GK_DOWN);                /* 무한 심사 */
    key(&g, GK_A);                   /* -> brief (infinite) */
    idle(&g, 8);
    key(&g, GK_A);                   /* -> play */
    CHECK(g.state == ST_PLAY && g.mode == MODE_INFINITE && g.day == 1, "shot 10 infinite mode play");
    key(&g, GK_R);                   /* 증명 tab */
    idle(&g, 3);
    shot(&g, "infinite_mode");

    /* 11: gold 420 title (unlocked via L+R+X+Y) */
    game_init(&g);
    idle(&g, 4);
    step(&g, GK_L | GK_R | GK_X | GK_Y, GK_L | GK_R | GK_X | GK_Y, 0, 0, 0, 0);
    idle(&g, 24);
    shot(&g, "gold_420_title");

    /* 12: TREVOR PET read-only link - inspector badge (우주 트래버 / 권은우님) */
    {
        uint8_t buf[512];
        PetLink pi;
        int n = load_fixture("trevor_pet_space.sav", buf, (int)sizeof(buf));
        CHECK(n == PET_SAVE_SIZE && pet_link_parse(buf, n, &pi) == 1, "shot 12 pet fixture");
        start_campaign(&g);
        game_link_pet_info(&g, &pi);
        key(&g, GK_R);               /* 증명 tab */
        idle(&g, 4);
        shot(&g, "pet_link_badge");
    }

    /* 13: Day 2 briefing with the new rule card */
    start_campaign(&g);
    play_days(&g, 1, 0);
    idle(&g, 14);
    key(&g, GK_A);                   /* dayend -> day 2 brief */
    idle(&g, 10);
    CHECK(g.state == ST_BRIEF && g.day == 2, "shot 13 day 2 briefing");
    shot(&g, "brief_day2");

    /* 14: correct feedback (combo x2) */
    start_campaign(&g);
    key(&g, GK_X);
    wait_stamp_done(&g);
    dismiss_feedback(&g);
    key(&g, GK_Y);
    wait_stamp_done(&g);
    idle(&g, 6);
    CHECK(g.state == ST_FEEDBACK && g.feedback_kind == 1 && g.combo == 2, "shot 14 combo x2 feedback");
    shot(&g, "feedback_combo");

    printf("shots: %d images written to %s\n", g_shot_no, outdir);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "shots") == 0) {
        shots(argc >= 3 ? argv[2] : "shots");
        return fail_count ? 1 : 0;
    }
    if (argc >= 2 && strcmp(argv[1], "checks") == 0) {
        checks();
        return fail_count ? 1 : 0;
    }
    if (argc >= 2 && strcmp(argv[1], "fuzz") == 0) {
        int n = argc >= 3 ? atoi(argv[2]) : 20000;
        fail_count = 0;
        check_count = 0;
        fuzz(n);
        return fail_count ? 1 : 0;
    }
    printf("usage: preview shots [dir] | checks | fuzz [frames]\n");
    return 1;
}
