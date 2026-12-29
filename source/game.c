/*
 * game.c - BUG CSI DS (버그 감식반 DS) v1.0.0 state, discrepancy engine,
 * save, pet link and software renderers.
 *
 * Pure C99 with zero libnds dependency: the exact same file is compiled into
 * the NDS ROM (source/main.c) and the host preview/test tool (tools/preview.c).
 */
#include <string.h>
#include "game.h"

/* ====================================================================== */
/*  small utilities                                                        */
/* ====================================================================== */

static uint32_t rng_next(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (!x) x = 0x42042042u;
    *s = x;
    return x;
}

static void sfx_push(Game *g, int id)
{
    if (g->sfx_n < 8) g->sfx[g->sfx_n++] = (uint8_t)id;
}

static void set_toast(Game *g, const char *msg, int frames)
{
    int n = 0;
    while (msg[n] && n < (int)sizeof(g->toast) - 1) { g->toast[n] = msg[n]; n++; }
    g->toast[n] = 0;
    g->toast_frames = frames;
}

static int hit_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int str_has(const char *hay, const char *needle)
{
    int nl = str_len(needle);
    if (nl <= 0) return 1;
    while (*hay) {
        int i = 0;
        while (i < nl && hay[i] && hay[i] == needle[i]) i++;
        if (i == nl) return 1;
        hay++;
    }
    return 0;
}

/* UTF-8 safe bounded append/copy (never splits a Korean glyph in half) */
static void s_cat(char *dst, int cap, const char *src)
{
    int n = str_len(dst);
    while (*src && n + 1 < cap) {
        unsigned char c = (unsigned char)*src;
        int len = 1, i;
        if (c >= 0xF0u) len = 4;
        else if (c >= 0xE0u) len = 3;
        else if (c >= 0xC0u) len = 2;
        if (n + len > cap - 1) break;
        for (i = 0; i < len && *src; i++) dst[n++] = *src++;
    }
    dst[n] = 0;
}

static void s_copy(char *dst, int cap, const char *src)
{
    if (cap <= 0) return;
    dst[0] = 0;
    s_cat(dst, cap, src);
}

static int parse_date_num(const char *s)
{
    int y = 0, m = 0, d = 0, i = 0;
    while (s[i] >= '0' && s[i] <= '9' && i < 4) { y = y * 10 + (s[i] - '0'); i++; }
    if (s[i] == '-') i++;
    while (s[i] >= '0' && s[i] <= '9' && i < 7) { m = m * 10 + (s[i] - '0'); i++; }
    if (s[i] == '-') i++;
    while (s[i] >= '0' && s[i] <= '9' && i < 10) { d = d * 10 + (s[i] - '0'); i++; }
    return y * 10000 + m * 100 + d;
}

static int parse_size_kb(const char *s)
{
    int v = 0, i = 0, mult = 1;
    while (s[i] >= '0' && s[i] <= '9') { v = v * 10 + (s[i] - '0'); i++; }
    if (s[i] == 'G' || s[i] == 'g') mult = 1024 * 1024;
    else if (s[i] == 'M' || s[i] == 'm') mult = 1024;
    return v * mult;
}

/* ====================================================================== */
/*  CRC32 + SD save ("BCSI" magic, 64 bytes)                               */
/* ====================================================================== */

uint32_t game_crc32(const uint8_t *data, int len)
{
    uint32_t crc = 0xFFFFFFFFu;
    int i, b;
    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (b = 0; b < 8; b++) {
            if (crc & 1u) crc = (crc >> 1) ^ 0xEDB88320u;
            else crc >>= 1;
        }
    }
    return ~crc;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int game_export_save(const Game *g, uint8_t *buf, int cap)
{
    uint8_t flags = 0;
    int i;

    if (!buf || cap < SAVE_FILE_SIZE) return 0;
    for (i = 0; i < SAVE_FILE_SIZE; i++) buf[i] = 0;

    if (g->sound_on) flags |= SAVE_FLAG_SOUND;
    if (g->gold_unlocked) flags |= SAVE_FLAG_GOLD_UNLOCKED;
    if (g->gold_mode) flags |= SAVE_FLAG_GOLD_MODE;
    if (g->infinite_unlocked) flags |= SAVE_FLAG_INFINITE;

    put32(buf + 0, SAVE_MAGIC);
    put16(buf + 4, SAVE_VERSION);
    put16(buf + 6, SAVE_FILE_SIZE);
    buf[12] = (uint8_t)g->max_day;
    buf[13] = flags;
    buf[14] = (uint8_t)(g->endings_mask & 0x0Fu);
    buf[15] = 0;
    put32(buf + 16, g->best_score);
    put32(buf + 20, g->total_approved);
    put32(buf + 24, g->total_rejected);
    put32(buf + 28, g->total_bribes);
    put32(buf + 32, (uint32_t)g->best_combo);
    put32(buf + 8, game_crc32(buf + 12, SAVE_FILE_SIZE - 12));
    return SAVE_FILE_SIZE;
}

int game_import_save(Game *g, const uint8_t *buf, int len)
{
    uint16_t version, size;
    uint32_t crc, best, ta, tr, tb, bc;
    uint8_t flags, max_day, endings;

    if (!g || !buf || len != SAVE_FILE_SIZE) return 0;
    if (get32(buf + 0) != SAVE_MAGIC) return 0;
    version = get16(buf + 4);
    size = get16(buf + 6);
    if (version != SAVE_VERSION || size != SAVE_FILE_SIZE) return 0;
    crc = get32(buf + 8);
    if (crc != game_crc32(buf + 12, SAVE_FILE_SIZE - 12)) return 0;

    max_day = buf[12];
    flags = buf[13];
    endings = buf[14];
    best = get32(buf + 16);
    ta = get32(buf + 20);
    tr = get32(buf + 24);
    tb = get32(buf + 28);
    bc = get32(buf + 32);

    if (max_day > DAY_COUNT) return 0;
    if (endings & 0xF0u) return 0;
    if (best > 100000000u || ta > 100000000u || tr > 100000000u || tb > 100000000u) return 0;
    if (bc > 100000000u) return 0;
    if ((flags & SAVE_FLAG_GOLD_MODE) && !(flags & SAVE_FLAG_GOLD_UNLOCKED)) return 0;

    g->max_day = max_day;
    g->sound_on = (flags & SAVE_FLAG_SOUND) ? 1 : 0;
    g->gold_unlocked = (flags & SAVE_FLAG_GOLD_UNLOCKED) ? 1 : 0;
    g->gold_mode = (flags & SAVE_FLAG_GOLD_MODE) ? 1 : 0;
    g->infinite_unlocked = (flags & SAVE_FLAG_INFINITE) ? 1 : 0;
    if (g->max_day >= DAY_COUNT) g->infinite_unlocked = 1;
    g->endings_mask = endings;
    g->best_score = best;
    g->total_approved = ta;
    g->total_rejected = tr;
    g->total_bribes = tb;
    g->best_combo = (int)bc;
    return 1;
}

void game_set_save_available(Game *g, int ok)
{
    g->save_available = ok ? 1 : 0;
}

void game_save_done(Game *g, int ok, int manual)
{
    g->save_request = 0;
    if (ok) g->save_dirty = 0;
    if (manual) {
        g->save_manual = 0;
        if (ok) {
            set_toast(g, "세이브 완료! (bug_csi.sav)", 90);
            sfx_push(g, SFX_SAVE);
        } else {
            set_toast(g, "SD 없음 · RAM 모드로 계속", 90);
        }
    }
}

/* ====================================================================== */
/*  TREVOR PET DS read-only link (trevor_pet.sav, TRVP v3 336 B)           */
/* ====================================================================== */

static const char *const pet_name_syms[57] = {
    "", "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", " ",
    "앱", "트", "래", "버", "민", "게", "임", "그", "킬", "러",
    "권", "팝", "은", "우", "대", "표", "님", "주", "인"
};

static void pet_name_unpack(uint32_t packed, char *dst, int cap)
{
    int k, n = 0;
    if (cap <= 0) return;
    dst[0] = 0;
    for (k = 0; k < 5; k++) {
        int sym = (int)((packed >> (k * 6)) & 63u);
        const char *ss;
        if (sym <= 0 || sym >= 57) break;
        ss = pet_name_syms[sym];
        while (*ss) {
            if (n + 1 >= cap) { dst[n] = 0; return; }
            dst[n++] = *ss++;
        }
    }
    dst[n] = 0;
}

int pet_link_parse(const uint8_t *buf, int len, PetLink *out)
{
    uint16_t ver, size;
    uint32_t crc, level;
    int stage, form;

    if (!out) return 0;
    out->linked = 0;
    out->stage = 0;
    out->level = 0;
    out->secret_form = 0;
    out->owner_set = 0;
    out->owner[0] = 0;
    if (!buf) return 0;
    if (len != PET_SAVE_SIZE) return 0;
    if (buf[0] != 'T' || buf[1] != 'R' || buf[2] != 'V' || buf[3] != 'P') return 0;
    ver = get16(buf + 4);
    size = get16(buf + 6);
    if (ver != PET_SAVE_VERSION || size != PET_SAVE_SIZE) return 0;
    crc = get32(buf + PET_SAVE_OFF_CRC);
    if (crc != game_crc32(buf + PET_SAVE_CRC_BASE, PET_SAVE_SIZE - PET_SAVE_CRC_BASE)) return 0;

    stage = (int)buf[PET_SAVE_OFF_STAGE];
    level = get32(buf + PET_SAVE_OFF_LEVEL);
    form = (int)buf[PET_SAVE_OFF_FORM];
    if (stage < PET_STAGE_EGG || stage > PET_STAGE_PRO) return 0;
    if (level > 99u) return 0;
    if (form < 0 || form >= PET_FORM_COUNT) return 0;
    if (stage < PET_STAGE_PRO) form = PET_FORM_NONE;

    out->linked = 1;
    out->stage = stage;
    out->level = (level < 1u) ? 1 : (int)level;
    out->secret_form = form;
    if (buf[PET_SAVE_OFF_OWNER_SET] == 1) {
        pet_name_unpack(get32(buf + PET_SAVE_OFF_OWNER), out->owner, (int)sizeof(out->owner));
        if (out->owner[0]) out->owner_set = 1;
    }
    return 1;
}

void game_link_pet_info(Game *g, const PetLink *info)
{
    if (!g) return;
    g->pet.linked = 0;
    g->pet.stage = 0;
    g->pet.level = 0;
    g->pet.secret_form = 0;
    g->pet.owner_set = 0;
    g->pet.owner[0] = 0;
    if (!info || !info->linked) return;
    if (info->stage < PET_STAGE_EGG || info->stage > PET_STAGE_PRO) return;
    if (info->secret_form < PET_FORM_NONE || info->secret_form >= PET_FORM_COUNT) return;
    g->pet = *info;
    g->pet.linked = 1;
    if (g->pet.level < 1) g->pet.level = 1;
    if (g->pet.level > 99) g->pet.level = 99;
    if (g->pet.stage < PET_STAGE_PRO) g->pet.secret_form = PET_FORM_NONE;
    g->pet.owner[sizeof(g->pet.owner) - 1] = 0;
    g->pet.owner_set = g->pet.owner[0] ? 1 : 0;
}

const char *pet_stage_name(int stage)
{
    switch (stage) {
        case PET_STAGE_EGG: return "알";
        case PET_STAGE_BABY: return "아기";
        case PET_STAGE_KID: return "꼬마";
        case PET_STAGE_PRO: return "프로";
        default: return "";
    }
}

const char *pet_form_name(int form)
{
    switch (form) {
        case PET_FORM_KING: return "황금 왕";
        case PET_FORM_CYBER: return "사이버 420";
        case PET_FORM_SPACE: return "우주 트래버";
        default: return "";
    }
}

void game_pet_owner_label(const Game *g, char *buf)
{
    int n;
    if (!buf) return;
    buf[0] = 0;
    if (!g || !g->pet.linked || !g->pet.owner_set || !g->pet.owner[0]) return;
    s_copy(buf, SBUF_CAP, g->pet.owner);
    n = str_len(buf);
    if (n >= 3 && (unsigned char)buf[n - 3] == 0xEB &&
        (unsigned char)buf[n - 2] == 0x8B && (unsigned char)buf[n - 1] == 0x98)
        return;  /* already ends with 님 (U+B2D8) */
    if (n + 3 < SBUF_CAP) s_cat(buf, SBUF_CAP, "님");
}

/* "권은우님 · 우주 트래버" or "" when no pet save is linked */
void game_pet_badge_line(const Game *g, char *buf)
{
    char label[SBUF_CAP];
    if (!buf) return;
    buf[0] = 0;
    if (!g || !g->pet.linked) return;
    game_pet_owner_label(g, label);
    if (label[0]) {
        s_copy(buf, SBUF_CAP, label);
        s_cat(buf, SBUF_CAP, " · ");
    }
    if (g->pet.secret_form != PET_FORM_NONE) s_cat(buf, SBUF_CAP, pet_form_name(g->pet.secret_form));
    else s_cat(buf, SBUF_CAP, pet_stage_name(g->pet.stage));
}

/* ====================================================================== */
/*  content tables: rules, days, characters, apps, script                 */
/* ====================================================================== */

static const uint8_t day_mask_tbl[DAY_COUNT] = {
    (uint8_t)((1u << RULE_APPNAME) | (1u << RULE_EXPIRY)),
    (uint8_t)((1u << RULE_APPNAME) | (1u << RULE_EXPIRY) | (1u << RULE_VERSION)),
    (uint8_t)((1u << RULE_APPNAME) | (1u << RULE_EXPIRY) | (1u << RULE_VERSION) | (1u << RULE_PLATFORM)),
    (uint8_t)((1u << RULE_APPNAME) | (1u << RULE_EXPIRY) | (1u << RULE_VERSION) | (1u << RULE_PLATFORM) |
              (1u << RULE_TIMER3) | (1u << RULE_SHA)),
    0xFFu
};

static const uint8_t day_new_tbl[DAY_COUNT] = {
    (uint8_t)((1u << RULE_APPNAME) | (1u << RULE_EXPIRY)),
    (uint8_t)(1u << RULE_VERSION),
    (uint8_t)(1u << RULE_PLATFORM),
    (uint8_t)((1u << RULE_TIMER3) | (1u << RULE_SHA)),
    (uint8_t)((1u << RULE_SIZE) | (1u << RULE_OVERFLOW))
};

static const int day_apps_tbl[DAY_COUNT] = { 6, 6, 7, 7, 8 };

static const char *const rule_texts[RULE_COUNT] = {
    "앱명 = 증명서 등록 앱명",
    "버전 = 등록 버전, v1.0.0 금지",
    "유효기간 2026-12-29 이전은 반려",
    "플랫폼 DSi · 서명 DSi-SIGN만",
    "타이머 3 사용 금지",
    "SHA-256 앞 6자 = 증명서",
    "용량은 64MB 이하",
    "비고에 0:040승 11패 금지"
};

static const char *const rule_names[RULE_COUNT] = {
    "오타 앱명",
    "버전 규칙 위반",
    "유효기간 만료",
    "플랫폼 불일치",
    "타이머 3 사용",
    "SHA-256 불일치",
    "용량 이상",
    "버퍼 오버플로우"
};

static const char *const rule_reasons[RULE_COUNT] = {
    "앱명 오타",
    "버전 규칙 위반",
    "유효기간 만료",
    "플랫폼 불일치",
    "타이머 3 사용 적발",
    "SHA-256 불일치",
    "용량 이상",
    "버퍼 오버플로우"
};

uint8_t day_rules_mask(int day)
{
    if (day < 1 || day > DAY_COUNT) return 0;
    return day_mask_tbl[day - 1];
}

uint8_t day_new_rules_mask(int day)
{
    if (day < 1 || day > DAY_COUNT) return 0;
    return day_new_tbl[day - 1];
}

int day_applicant_count(int day)
{
    if (day < 1 || day > DAY_COUNT) return 0;
    return day_apps_tbl[day - 1];
}

int rule_active_on_day(int day, int rule)
{
    if (rule < 0 || rule >= RULE_COUNT) return 0;
    return (day_rules_mask(day) >> rule) & 1;
}

const char *rule_text(int rule)
{
    if (rule < 0 || rule >= RULE_COUNT) return "";
    return rule_texts[rule];
}

const char *rule_reason(int rule)
{
    if (rule < 0 || rule >= RULE_COUNT) return "";
    return rule_reasons[rule];
}

const char *rule_name(int rule)
{
    if (rule < 0 || rule >= RULE_COUNT) return "";
    return rule_names[rule];
}

static const char *const char_names[CHAR_COUNT] = {
    "트래버", "권팝님", "오타 봇", "420 고양이", "-2어", "버그 요정", "조선 전기 선비"
};

const char *char_name(int char_id)
{
    if (char_id < 0 || char_id >= CHAR_COUNT) return "";
    return char_names[char_id];
}

static const char *const ending_titles[ENDING_COUNT] = {
    "완벽 감식관", "뇌물 재벌", "해고", "황금 420"
};
static const char *const ending_subs[ENDING_COUNT] = {
    "ENDING 1 · 청렴한 감식관", "ENDING 2 · 420 코인의 유혹", "ENDING 3 · 경고 3개", "ENDING 4 · 숨은 황금 420"
};
static const char *const ending_descs[ENDING_COUNT] = {
    "5일 캠페인을 청렴하게 완주했다!\n단 한 번의 뇌물도 받지 않았다.\n\"버그는 없다! 전부 규칙대로였다!\"",
    "뇌물을 2번 이상 받고도 끝까지 살아남았다!\n통과는 420코인! 오늘도 창구는 열렸다.\n\"다음엔 4200코인인가요?\"",
    "경고가 3개나 쌓였다!\n오늘부로 넌 해고다!\n\"짐을 싸라, 심사관.\"",
    "황금 420 모드로 Day 5를 완주했다!\n420! 420! 420! 버그 감식반 420 전설!\n\"OMOK도 OMEK도 전부 420!\""  /* 47 chars per line max check */
};

const char *ending_title(int ending)
{
    if (ending < 0 || ending >= ENDING_COUNT) return "";
    return ending_titles[ending];
}

const char *ending_sub(int ending)
{
    if (ending < 0 || ending >= ENDING_COUNT) return "";
    return ending_subs[ending];
}

const char *ending_desc(int ending)
{
    if (ending < 0 || ending >= ENDING_COUNT) return "";
    return ending_descs[ending];
}

/* 7 characters x 4 speech lines (plus 2 bribe lines) */
static const char *const char_lines[CHAR_COUNT][4] = {
    { "안녕하세요! 새 앱 등록하러 왔어요.", "타이머 3은 안 썼어요!", "민트 다락방산 정식 앱입니다!", "심사 잘 부탁해요!" },
    { "권팝님이 직접 만들었어요!", "권은우님께 자랑할 앱이에요!", "이번 버전은 완벽해요!", "오늘 통과되면 좋겠다!" },
    { "OMEK... 아니 OMOK입니다!", "앱 이름은 정확히 적었어요!", "타이핑은 자신 있어요!", "오타는 하루에 420개쯤 나요." },
    { "야옹! 통과시켜 줘요!", "방금 420 고양이 봄!", "420은 언제나 옳다!", "420 코인 드릴 테니 통과 좀!" },
    { "우리 사이를 잇는 앱이에요!", "어항OS에서 왔습니다.", "마이너스끼리 이으면 +래요!", "-2어, 기억해 주세요!" },
    { "버그는... 제가 몰래 넣었어요!", "0:040승 11패? 제 흔적이에요!", "통과시켜 주시면 고칠게요!", "오늘은 버그 없이 왔어요!" },
    { "전기가 들어온 조선 전기 앱입니다!", "선비의 앱은 규칙을 지킵니다.", "이 서류, 훈민정음보다 쉽군요.", "부탁하옵니다, 심사관!" }
};

static const char *const bribe_lines[2] = {
    "420 코인 드릴 테니 통과 좀!",
    "코인 +42 주고 통과시켜 줘!"
};

static const char *const app_official[6]  = { "OMOK", "TREVOR", "DERBY", "TYPO", "BUGFIX", "420PET" };
static const char *const app_typo[6]      = { "OMEK", "TREVR", "DERYB", "TPYO", "BUCFIX", "42OPET" };
static const char *const app_version[6]   = { "v1.2.0", "v1.5.0", "v1.0.1", "v0.1.1", "v2.1.0", "v4.2.0" };
static const char *const app_ver_bad[6]   = { "v1.2.1", "v1.5.1", "v1.0.2", "v0.1.2", "v2.1.1", "v4.2.1" };
static const char *const sizes_ok[6]      = { "64KB", "128KB", "256KB", "512KB", "1MB", "32KB" };
static const char *const sizes_bad[3]     = { "999MB", "420MB", "128MB" };
static const char *const expiry_ok[5]     = { "2027-06-30", "2027-03-15", "2028-04-20", "2027-12-31", "2027-01-15" };
static const char *const expiry_bad[4]    = { "2026-12-28", "2026-11-30", "2026-06-15", "2025-12-31" };
static const char *const platform_bad[3]  = { "PSP", "DSi", "GB" };
static const char *const sign_bad[3]      = { "PSP-SIGN", "GB-SIGN", "DSi-SIGN" };

/* fixed campaign script: character, up to 2 violations, bribe, line (-1 = random), app (-1 = random) */
typedef struct {
    int8_t ch;
    int8_t v1, v2;
    int8_t bribe;
    int8_t line;
    int8_t app;
} ScriptEntry;

static const ScriptEntry script_day1[6] = {
    { CHAR_TREVOR,  -1, -1, 0, 0, -1 },
    { CHAR_TYPOBOT, RULE_APPNAME, -1, 0, 0, 0 },
    { CHAR_CAT420,  -1, -1, 0, 1, -1 },
    { CHAR_FISH,    RULE_EXPIRY, -1, 0, 0, -1 },
    { CHAR_FAIRY,   -1, -1, 0, 3, -1 },
    { CHAR_JOSEON,  RULE_APPNAME, RULE_EXPIRY, 0, 1, -1 }
};

static const ScriptEntry script_day2[6] = {
    { CHAR_TREVOR,  -1, -1, 0, 3, -1 },
    { CHAR_TYPOBOT, RULE_VERSION, -1, 0, 2, -1 },
    { CHAR_CAT420,  RULE_APPNAME, -1, 1, -1, -1 },
    { CHAR_KWONPOP, RULE_VERSION, -1, 0, 2, -1 },
    { CHAR_JOSEON,  -1, -1, 0, 0, -1 },
    { CHAR_FISH,    RULE_APPNAME, -1, 0, 3, -1 }
};

static const ScriptEntry script_day3[7] = {
    { CHAR_FAIRY,   -1, -1, 0, 3, -1 },
    { CHAR_TREVOR,  RULE_PLATFORM, -1, 0, -1, -1 },
    { CHAR_KWONPOP, -1, -1, 0, 1, -1 },
    { CHAR_CAT420,  RULE_PLATFORM, -1, 1, -1, -1 },
    { CHAR_FISH,    -1, -1, 0, 1, -1 },
    { CHAR_JOSEON,  RULE_APPNAME, RULE_EXPIRY, 0, 1, -1 },
    { CHAR_TYPOBOT, RULE_VERSION, -1, 0, -1, -1 }
};

static const ScriptEntry script_day4[7] = {
    { CHAR_TREVOR,  -1, -1, 0, -1, -1 },
    { CHAR_TYPOBOT, RULE_TIMER3, -1, 0, 1, -1 },
    { CHAR_KWONPOP, RULE_SHA, -1, 0, 2, -1 },
    { CHAR_CAT420,  RULE_TIMER3, -1, 1, -1, -1 },
    { CHAR_FISH,    -1, -1, 0, 0, -1 },
    { CHAR_JOSEON,  RULE_TIMER3, RULE_SHA, 0, -1, -1 },
    { CHAR_FAIRY,   -1, -1, 0, 3, -1 }
};

static const ScriptEntry script_day5[8] = {
    { CHAR_TREVOR,  RULE_SIZE, -1, 0, -1, -1 },
    { CHAR_KWONPOP, -1, -1, 0, 2, -1 },
    { CHAR_TYPOBOT, RULE_OVERFLOW, -1, 0, -1, -1 },
    { CHAR_FISH,    RULE_SIZE, RULE_SHA, 0, -1, -1 },
    { CHAR_CAT420,  RULE_OVERFLOW, -1, 1, -1, -1 },
    { CHAR_JOSEON,  RULE_PLATFORM, RULE_EXPIRY, 0, -1, -1 },
    { CHAR_FAIRY,   -1, -1, 0, 3, -1 },
    { CHAR_TREVOR,  -1, -1, 0, -1, -1 }
};

static const ScriptEntry *const script_tables[DAY_COUNT] = {
    script_day1, script_day2, script_day3, script_day4, script_day5
};

/* ====================================================================== */
/*  discrepancy engine                                                     */
/* ====================================================================== */

static const char hex_digits[17] = "0123456789ABCDEF";

static void applicant_seed_internal(Applicant *a, int char_id, int app_override, uint32_t *rng)
{
    int app, i;
    memset(a, 0, sizeof(*a));
    if (char_id < 0 || char_id >= CHAR_COUNT) char_id = CHAR_TREVOR;
    if (app_override >= 0 && app_override < 6) app = app_override;
    else app = (int)(rng_next(rng) % 6u);
    a->char_id = char_id;
    a->app_idx = app;
    s_copy(a->reg_name, (int)sizeof(a->reg_name), app_official[app]);
    s_copy(a->name_field, (int)sizeof(a->name_field), app_official[app]);
    s_copy(a->reg_version, (int)sizeof(a->reg_version), app_version[app]);
    s_copy(a->version, (int)sizeof(a->version), app_version[app]);
    s_copy(a->dev, (int)sizeof(a->dev), char_names[char_id]);
    s_copy(a->size, (int)sizeof(a->size), sizes_ok[rng_next(rng) % 6u]);
    for (i = 0; i < SHA_LEN; i++) a->info_sha[i] = hex_digits[rng_next(rng) & 15u];
    a->info_sha[SHA_LEN] = 0;
    s_copy(a->sha, (int)sizeof(a->sha), a->info_sha);
    s_copy(a->platform, (int)sizeof(a->platform), "DSi");
    s_copy(a->sign, (int)sizeof(a->sign), "DSi-SIGN");
    a->timer = (int)(rng_next(rng) % 3u);
    s_copy(a->expiry, (int)sizeof(a->expiry), expiry_ok[rng_next(rng) % 5u]);
    s_copy(a->note, (int)sizeof(a->note), "이상 없음");
    a->viol_mask = 0;
    a->bribe = 0;
    a->dialogue[0] = 0;
}

void applicant_seed(Applicant *a, int char_id, uint32_t *rng)
{
    applicant_seed_internal(a, char_id, -1, rng);
}

void applicant_apply_violation(Applicant *a, int rule, uint32_t *rng)
{
    switch (rule) {
        case RULE_APPNAME:
            s_copy(a->name_field, (int)sizeof(a->name_field), app_typo[a->app_idx]);
            break;
        case RULE_VERSION:
            if (rng_next(rng) & 1u) {
                s_copy(a->reg_version, (int)sizeof(a->reg_version), BANNED_VERSION);
                s_copy(a->version, (int)sizeof(a->version), BANNED_VERSION);
            } else {
                s_copy(a->version, (int)sizeof(a->version), app_ver_bad[a->app_idx]);
            }
            break;
        case RULE_EXPIRY:
            s_copy(a->expiry, (int)sizeof(a->expiry), expiry_bad[rng_next(rng) % 4u]);
            break;
        case RULE_PLATFORM: {
            int k = (int)(rng_next(rng) % 3u);
            s_copy(a->platform, (int)sizeof(a->platform), platform_bad[k]);
            s_copy(a->sign, (int)sizeof(a->sign), sign_bad[k]);
            break;
        }
        case RULE_TIMER3:
            a->timer = 3;
            break;
        case RULE_SHA:
            a->info_sha[0] = (a->info_sha[0] == 'A') ? 'B' : 'A';
            break;
        case RULE_SIZE:
            s_copy(a->size, (int)sizeof(a->size), sizes_bad[rng_next(rng) % 3u]);
            break;
        case RULE_OVERFLOW:
            s_copy(a->note, (int)sizeof(a->note), "로그: " OVERFLOW_TRACE);
            break;
        default:
            break;
    }
}

int applicant_rule_violated(const Applicant *a, int rule)
{
    switch (rule) {
        case RULE_APPNAME:
            return !str_eq(a->name_field, a->reg_name);
        case RULE_VERSION:
            return !str_eq(a->version, a->reg_version) ||
                   str_eq(a->version, BANNED_VERSION) ||
                   str_eq(a->reg_version, BANNED_VERSION);
        case RULE_EXPIRY:
            return parse_date_num(a->expiry) < RULE_TODAY_NUM;
        case RULE_PLATFORM:
            return !(str_eq(a->platform, "DSi") && str_eq(a->sign, "DSi-SIGN"));
        case RULE_TIMER3:
            return a->timer == 3;
        case RULE_SHA:
            return !str_eq(a->info_sha, a->sha);
        case RULE_SIZE:
            return parse_size_kb(a->size) > SIZE_LIMIT_MB * 1024;
        case RULE_OVERFLOW:
            return str_has(a->note, OVERFLOW_TRACE);
        default:
            return 0;
    }
}

uint8_t applicant_viol_mask(const Applicant *a, uint8_t active)
{
    uint8_t m = 0;
    int r;
    for (r = 0; r < RULE_COUNT; r++) {
        if ((active & (1u << r)) && applicant_rule_violated(a, r)) m |= (uint8_t)(1u << r);
    }
    return m;
}

static void build_procedural(int day, uint32_t *rng, Applicant *out)
{
    int ch, viol_n, r1, r2;
    uint32_t m;

    (void)day;
    ch = (int)(rng_next(rng) % CHAR_COUNT);
    applicant_seed_internal(out, ch, -1, rng);

    m = rng_next(rng) % 100u;
    if (m < 38u) viol_n = 0;
    else if (m < 80u) viol_n = 1;
    else viol_n = 2;

    if (viol_n >= 1) {
        r1 = (int)(rng_next(rng) % RULE_COUNT);
        applicant_apply_violation(out, r1, rng);
        if (viol_n >= 2) {
            r2 = (r1 + 1 + (int)(rng_next(rng) % (RULE_COUNT - 1))) % RULE_COUNT;
            applicant_apply_violation(out, r2, rng);
        }
    }
    if (viol_n > 0 && (rng_next(rng) % 5u) == 0u) {
        out->bribe = 1;
        s_copy(out->dialogue, (int)sizeof(out->dialogue),
               ch == CHAR_CAT420 ? bribe_lines[0] : bribe_lines[1]);
    } else {
        s_copy(out->dialogue, (int)sizeof(out->dialogue),
               char_lines[ch][rng_next(rng) % 4u]);
    }
}

void game_build_applicant(int day, int index, int mode, uint32_t *rng, Applicant *out)
{
    uint32_t local = *rng;
    uint8_t am;

    memset(out, 0, sizeof(*out));
    if (mode == MODE_CAMPAIGN && day >= 1 && day <= DAY_COUNT &&
        index >= 0 && index < day_apps_tbl[day - 1]) {
        const ScriptEntry *e = &script_tables[day - 1][index];
        applicant_seed_internal(out, e->ch, e->app, &local);
        if (e->v1 >= 0) applicant_apply_violation(out, e->v1, &local);
        if (e->v2 >= 0) applicant_apply_violation(out, e->v2, &local);
        out->bribe = e->bribe ? 1 : 0;
        if (out->bribe) {
            s_copy(out->dialogue, (int)sizeof(out->dialogue),
                   out->char_id == CHAR_CAT420 ? bribe_lines[0] : bribe_lines[1]);
        } else {
            int li = e->line >= 0 ? e->line : (int)((local >> 8) % 4u);
            s_copy(out->dialogue, (int)sizeof(out->dialogue), char_lines[e->ch][li]);
        }
        am = day_mask_tbl[day - 1];
        out->viol_mask = applicant_viol_mask(out, am);
    } else {
        build_procedural(day, &local, out);
        am = 0xFFu;
        out->viol_mask = applicant_viol_mask(out, am);
    }
    *rng = local;
}

/* ====================================================================== */
/*  session / state machine                                                */
/* ====================================================================== */

static void goto_state(Game *g, int st)
{
    g->state = st;
    g->state_frames = 0;
}

static uint8_t active_mask(const Game *g)
{
    if (g->mode == MODE_CAMPAIGN) return day_rules_mask(g->day);
    return 0xFFu;
}

static int doc_rows(int tab)
{
    if (tab == TAB_INFO) return INFO_ROWS;
    if (tab == TAB_PROOF) return PROOF_ROWS;
    return 0;
}

static void game_load_applicant(Game *g)
{
    uint8_t am = active_mask(g);
    game_build_applicant(g->day, g->app_index, g->mode, &g->rng, &g->app);
    g->app.viol_mask = applicant_viol_mask(&g->app, am);
    g->cursor[0] = 0;
    g->cursor[1] = 0;
    memset(g->marked, 0, sizeof(g->marked));
    g->decision = DEC_NONE;
    g->feedback_kind = 0;
    g->feedback_t = 0;
    g->feedback_total = 0;
    g->stamp_t = 0;
    g->bribe_active = (g->app.bribe && g->app.viol_mask != 0) ? 1 : 0;
}

static void begin_day(Game *g)
{
    g->day_score = 0; g->day_coins = 0;
    g->day_approved = 0; g->day_rejected = 0; g->day_wrong = 0; g->day_bribes = 0;
    g->day_best_combo = 0; g->day_bonus = 0;
    g->combo = 0;
    g->day_frames = 0;
    g->app_index = 0;
    g->app_count = (g->mode == MODE_CAMPAIGN) ? day_apps_tbl[g->day - 1] : INF_ROUND_APPS;
    g->tab = TAB_INFO;
    g->cursor[0] = 0; g->cursor[1] = 0;
    memset(g->marked, 0, sizeof(g->marked));
    g->bribe_active = 0;
    g->paused = 0;
    g->feedback_kind = 0;
    g->feedback_t = 0;
    g->stamp_t = 0;
    goto_state(g, ST_BRIEF);
    sfx_push(g, SFX_CLICK);
}

static void start_run(Game *g, int mode)
{
    g->mode = mode;
    g->day = 1;
    g->score = 0;
    g->coins = 0;
    g->strikes = 0;
    g->combo = 0;
    g->best_combo = 0;
    g->bribe_run = 0;
    g->paused = 0;
    g->ending = ENDING_PERFECT;
    g->ending_new = 0;
    begin_day(g);
}

static void begin_review(Game *g)
{
    game_load_applicant(g);
    goto_state(g, ST_PLAY);
}

static void start_decide(Game *g, int dec)
{
    uint8_t am = active_mask(g);
    uint8_t viol = applicant_viol_mask(&g->app, am);
    int should_reject = viol != 0;
    int correct = ((dec == DEC_REJECT) == should_reject);
    int r;

    g->app.viol_mask = viol;
    g->decision = dec;
    g->stamp_kind = dec;
    g->stamp_t = STAMP_FRAMES;
    g->shake_t = 10;
    g->bribe_active = 0;
    g->feedback_kind = correct ? 1 : 2;
    g->feedback_pts = 0;
    g->feedback_coins = 0;
    g->feedback_combo = g->combo;
    g->feedback_l1[0] = 0; g->feedback_l2[0] = 0; g->feedback_l3[0] = 0;

    if (correct) {
        int pts = 100 + 25 * g->combo;
        int coins = 10 + (g->combo >= 2 ? 5 : 0);
        if (pts > 200) pts = 200;
        g->combo++;
        if (g->combo > g->best_combo) g->best_combo = g->combo;
        if (g->combo > g->day_best_combo) g->day_best_combo = g->combo;
        g->score += pts;
        g->day_score += pts;
        g->coins += coins;
        g->day_coins += coins;
        g->feedback_pts = pts;
        g->feedback_coins = coins;
        g->feedback_combo = g->combo;
        if (dec == DEC_APPROVE) { g->day_approved++; g->total_approved++; }
        else { g->day_rejected++; g->total_rejected++; }
        s_copy(g->feedback_l1, (int)sizeof(g->feedback_l1),
               dec == DEC_APPROVE ? "정확한 판정! 승인!" : "정확한 판정! 반려!");
        if (g->combo >= 2) {
            char b[SBUF_CAP];
            b[0] = 0;
            s_cat(b, SBUF_CAP, "콤보 x");
            str_cat_int(b, g->combo);
            s_cat(b, SBUF_CAP, "! 연속 정답!");
            s_copy(g->feedback_l2, (int)sizeof(g->feedback_l2), b);
        }
        sfx_push(g, dec == DEC_APPROVE ? SFX_STAMP_APPROVE : SFX_STAMP_REJECT);
    } else {
        g->strikes++;
        g->combo = 0;
        g->day_wrong++;
        s_copy(g->feedback_l1, (int)sizeof(g->feedback_l1), "오판!");
        if (viol == 0) {
            s_copy(g->feedback_l2, (int)sizeof(g->feedback_l2), "위반 없음! 정상 앱을 반려했어요.");
            s_copy(g->feedback_l3, (int)sizeof(g->feedback_l3), "규칙 위반이 없으면 승인해야 해요!");
        } else {
            s_copy(g->feedback_l2, (int)sizeof(g->feedback_l2), "놓친 규칙: ");
            for (r = 0; r < RULE_COUNT; r++) {
                if (viol & (1u << r)) {
                    if (g->feedback_l2[str_len(g->feedback_l2) - 1] != ' ') s_cat(g->feedback_l2, (int)sizeof(g->feedback_l2), ", ");
                    s_cat(g->feedback_l2, (int)sizeof(g->feedback_l2), rule_reason(r));
                }
            }
            s_copy(g->feedback_l3, (int)sizeof(g->feedback_l3), "규칙 탭을 다시 확인하세요!");
        }
        sfx_push(g, dec == DEC_APPROVE ? SFX_STAMP_APPROVE : SFX_STAMP_REJECT);
    }
    goto_state(g, ST_STAMP);
}

static void accept_bribe(Game *g)
{
    g->bribe_active = 0;
    g->bribe_run++;
    g->day_bribes++;
    g->total_bribes++;
    g->coins += BRIBE_COINS;
    g->day_coins += BRIBE_COINS;
    g->decision = DEC_APPROVE;
    g->stamp_kind = 3;
    g->stamp_t = STAMP_FRAMES;
    g->shake_t = 10;
    g->feedback_kind = 3;
    g->feedback_pts = 0;
    g->feedback_coins = BRIBE_COINS;
    g->feedback_combo = g->combo;
    s_copy(g->feedback_l1, (int)sizeof(g->feedback_l1), "뇌물 수락!");
    s_copy(g->feedback_l2, (int)sizeof(g->feedback_l2), "+42 코인! 통과 처리했어요...");
    s_copy(g->feedback_l3, (int)sizeof(g->feedback_l3), "뇌물은 엔딩을 바꿉니다!");
    sfx_push(g, SFX_STAMP_GOLD);
    goto_state(g, ST_STAMP);
}

static void decline_bribe(Game *g)
{
    g->bribe_active = 0;
    sfx_push(g, SFX_DENY);
    set_toast(g, "뇌물 거절! 규칙대로 심사하세요.", 100);
}

static void end_run(Game *g, int ending)
{
    g->ending = ending;
    g->ending_frames = 0;
    g->ending_new = ((g->endings_mask & (1u << ending)) == 0) ? 1 : 0;
    g->endings_mask |= (1u << ending);
    if ((uint32_t)g->score > g->best_score) g->best_score = (uint32_t)g->score;
    g->bribe_active = 0;
    g->paused = 0;
    goto_state(g, ST_ENDING);
    g->save_dirty = 1;
    g->save_request = 1;
    sfx_push(g, ending == ENDING_FIRED ? SFX_FIRED : SFX_ENDING);
}

static void end_day(Game *g)
{
    g->day_bonus = 0;
    if (g->day_wrong == 0) {
        g->day_bonus = 200;
        g->score += 200;
        g->day_score += 200;
        g->coins += 20;
        g->day_coins += 20;
    }
    if (g->mode == MODE_CAMPAIGN && g->day > g->max_day) g->max_day = g->day;
    if ((uint32_t)g->score > g->best_score) g->best_score = (uint32_t)g->score;
    goto_state(g, ST_DAYEND);
    g->save_dirty = 1;
    g->save_request = 1;
    sfx_push(g, SFX_DAYEND);
}

static void finish_campaign(Game *g)
{
    int ending;
    if (g->gold_mode) ending = ENDING_GOLD;
    else if (g->bribe_run >= 2) ending = ENDING_BRIBE;
    else ending = ENDING_PERFECT;
    g->infinite_unlocked = 1;
    g->max_day = DAY_COUNT;
    end_run(g, ending);
}

static void dayend_continue(Game *g)
{
    sfx_push(g, SFX_CLICK);
    if (g->mode == MODE_CAMPAIGN) {
        if (g->day >= DAY_COUNT) { finish_campaign(g); return; }
        g->day++;
        begin_day(g);
    } else {
        g->day++;
        begin_day(g);
    }
}

static void to_title(Game *g)
{
    g->paused = 0;
    g->bribe_active = 0;
    g->unlock_anim = 0;
    g->title_sel = 0;
    g->combo_latch = 0;
    goto_state(g, ST_TITLE);
}

static void toggle_sound(Game *g)
{
    g->sound_on = !g->sound_on;
    sfx_push(g, SFX_CLICK);
    set_toast(g, g->sound_on ? "소리 켜짐" : "소리 꺼짐 (음소거)", 60);
    g->save_dirty = 1;
    g->save_request = 1;
}

static void try_gold_combo(Game *g)
{
    if (!g->gold_unlocked) {
        g->gold_unlocked = 1;
        g->gold_mode = 1;
        g->unlock_anim = 150;
        set_toast(g, "황금 420 모드 해금! L+R+X+Y", 150);
        sfx_push(g, SFX_UNLOCK);
    } else {
        g->gold_mode = !g->gold_mode;
        g->unlock_anim = g->gold_mode ? 80 : 0;
        set_toast(g, g->gold_mode ? "황금 420 모드 ON!" : "황금 420 모드 OFF", 90);
        sfx_push(g, SFX_CLICK);
    }
    g->save_dirty = 1;
    g->save_request = 1;
}

static void title_activate(Game *g, int sel)
{
    if (sel == 0) {
        sfx_push(g, SFX_CLICK);
        start_run(g, MODE_CAMPAIGN);
    } else if (sel == 1) {
        if (g->infinite_unlocked) {
            sfx_push(g, SFX_CLICK);
            start_run(g, MODE_INFINITE);
        } else {
            sfx_push(g, SFX_DENY);
            set_toast(g, "무한 심사는 Day 5 클리어 후 해금!", 100);
        }
    } else if (sel == 2) {
        toggle_sound(g);
    }
}

static void update_title(Game *g, const GameInput *in)
{
    const uint16_t combo_bits = GK_L | GK_R | GK_X | GK_Y;

    if ((in->keys_held & combo_bits) == combo_bits) {
        if (!g->combo_latch) {
            g->combo_latch = 1;
            try_gold_combo(g);
        }
    } else {
        g->combo_latch = 0;
    }

    if (in->keys_down & GK_UP) { g->title_sel = (g->title_sel + 2) % 3; sfx_push(g, SFX_MOVE); }
    if (in->keys_down & GK_DOWN) { g->title_sel = (g->title_sel + 1) % 3; sfx_push(g, SFX_MOVE); }
    if (in->keys_down & GK_SELECT) toggle_sound(g);
    if (in->keys_down & (GK_A | GK_START)) title_activate(g, g->title_sel);

    if (in->touch_down && g->state == ST_TITLE) {
        int tx = in->tx, ty = in->ty;
        if (hit_rect(tx, ty, TI_START_X, TI_START_Y, TI_START_W, TI_START_H)) {
            g->title_sel = 0;
            title_activate(g, 0);
        } else if (hit_rect(tx, ty, TI_INF_X, TI_INF_Y, TI_INF_W, TI_INF_H)) {
            g->title_sel = 1;
            title_activate(g, 1);
        } else if (hit_rect(tx, ty, TI_SND_X, TI_SND_Y, TI_SND_W, TI_SND_H)) {
            g->title_sel = 2;
            title_activate(g, 2);
        } else if (hit_rect(tx, ty, TI_GOLD_X, TI_GOLD_Y, TI_GOLD_W, TI_GOLD_H)) {
            try_gold_combo(g);
        }
    }
}

static void update_brief(Game *g, const GameInput *in)
{
    int go = 0;
    if (g->state_frames >= 6) {
        if (in->keys_down & (GK_A | GK_START)) go = 1;
        if (in->touch_down) go = 1;
    }
    if (go) begin_review(g);
}

static void move_cursor(Game *g, int delta)
{
    int rc = doc_rows(g->tab);
    int v;
    if (rc <= 0) return;
    v = g->cursor[g->tab] + delta;
    if (v < 0) v = 0;
    if (v > rc - 1) v = rc - 1;
    if (v != g->cursor[g->tab]) {
        g->cursor[g->tab] = v;
        sfx_push(g, SFX_MOVE);
    }
}

static void toggle_mark(Game *g)
{
    int rc = doc_rows(g->tab);
    if (rc <= 0) return;
    g->marked[g->tab][g->cursor[g->tab]] ^= 1;
    sfx_push(g, SFX_INSPECT);
}

static void pause_activate(Game *g, int sel)
{
    if (sel == 0) {
        g->paused = 0;
        sfx_push(g, SFX_CLICK);
    } else if (sel == 1) {
        sfx_push(g, SFX_CLICK);
        to_title(g);
    } else {
        toggle_sound(g);
    }
}

static void update_pause(Game *g, const GameInput *in)
{
    int i;
    if (in->keys_down & (GK_START | GK_B)) { g->paused = 0; sfx_push(g, SFX_CLICK); return; }
    if (in->keys_down & (GK_UP | GK_LEFT)) { g->pause_sel = (g->pause_sel + 2) % 3; sfx_push(g, SFX_MOVE); }
    if (in->keys_down & (GK_DOWN | GK_RIGHT)) { g->pause_sel = (g->pause_sel + 1) % 3; sfx_push(g, SFX_MOVE); }
    if (in->keys_down & (GK_A | GK_X)) { pause_activate(g, g->pause_sel); return; }
    if (in->touch_down) {
        for (i = 0; i < 3; i++) {
            if (hit_rect(in->tx, in->ty, PAUSE_BTN_X, PAUSE_BTN_Y0 + i * PAUSE_BTN_DY, PAUSE_BTN_W, PAUSE_BTN_H)) {
                pause_activate(g, i);
                return;
            }
        }
    }
}

static void update_play(Game *g, const GameInput *in)
{
    g->day_frames++;
    if (in->keys_down & GK_START) {
        g->paused = 1;
        g->pause_sel = 0;
        sfx_push(g, SFX_CLICK);
        return;
    }
    if (in->keys_down & GK_SELECT) toggle_sound(g);

    if (in->keys_down & GK_L) { g->tab = (g->tab + TAB_COUNT - 1) % TAB_COUNT; sfx_push(g, SFX_TAB); }
    if (in->keys_down & GK_R) { g->tab = (g->tab + 1) % TAB_COUNT; sfx_push(g, SFX_TAB); }
    if (in->touch_down && in->ty < TAB_H) {
        int t = (in->tx - TAB_X0) / TAB_STEP;
        if (in->tx >= TAB_X0 && t >= 0 && t < TAB_COUNT) {
            if (t != g->tab) {
                g->tab = t;
                sfx_push(g, SFX_TAB);
            }
        }
    }

    if (g->bribe_active) {
        if (in->keys_down & GK_X) { accept_bribe(g); return; }
        if (in->keys_down & GK_Y) { decline_bribe(g); return; }
        if (in->touch_down) {
            if (hit_rect(in->tx, in->ty, BTN_APPROVE_X, BTN_Y, BTN_W, BTN_H)) { accept_bribe(g); return; }
            if (hit_rect(in->tx, in->ty, BTN_REJECT_X, BTN_Y, BTN_W, BTN_H)) { decline_bribe(g); return; }
        }
    }

    if (in->keys_down & (GK_UP | GK_LEFT)) move_cursor(g, -1);
    if (in->keys_down & (GK_DOWN | GK_RIGHT)) move_cursor(g, 1);

    if (!g->bribe_active) {
        if (in->keys_down & GK_A) toggle_mark(g);
        if (in->keys_down & GK_X) { start_decide(g, DEC_APPROVE); return; }
        if (in->keys_down & GK_Y) { start_decide(g, DEC_REJECT); return; }
        if (in->touch_down) {
            if (hit_rect(in->tx, in->ty, BTN_APPROVE_X, BTN_Y, BTN_W, BTN_H)) { start_decide(g, DEC_APPROVE); return; }
            if (hit_rect(in->tx, in->ty, BTN_REJECT_X, BTN_Y, BTN_W, BTN_H)) { start_decide(g, DEC_REJECT); return; }
        }
    }

    if (in->touch_down && in->ty >= ROW_Y0 && in->ty < DOC_Y + DOC_H) {
        int rc = doc_rows(g->tab);
        int row = (in->ty - ROW_Y0) / ROW_H;
        if (rc > 0 && row >= 0 && row < rc) {
            if (g->cursor[g->tab] == row) toggle_mark(g);
            else { g->cursor[g->tab] = row; sfx_push(g, SFX_MOVE); }
        }
    }
}

static void update_stamp(Game *g, const GameInput *in)
{
    (void)in;
    g->day_frames++;
    if (g->stamp_t > 0) g->stamp_t--;
    if (g->stamp_t <= 0) {
        goto_state(g, ST_FEEDBACK);
        g->feedback_total = (g->feedback_kind == 2) ? 170 : (g->feedback_kind == 3 ? 120 : 90);
        g->feedback_t = g->feedback_total;
        sfx_push(g, g->feedback_kind == 2 ? SFX_WRONG : (g->feedback_kind == 1 ? SFX_CORRECT : SFX_COIN));
    }
}

static void finish_feedback(Game *g)
{
    if (g->strikes >= MAX_STRIKES) { end_run(g, ENDING_FIRED); return; }
    g->app_index++;
    if (g->app_index >= g->app_count) { end_day(g); return; }
    game_load_applicant(g);
    goto_state(g, ST_PLAY);
}

static void update_feedback(Game *g, const GameInput *in)
{
    int advance = 0;
    if (g->feedback_t > 0) g->feedback_t--;
    if (g->feedback_t <= 0) advance = 1;
    if (g->state_frames >= 12) {
        if (in->keys_down & (GK_A | GK_START | GK_X | GK_Y)) advance = 1;
        if (in->touch_down) advance = 1;
    }
    if (advance) finish_feedback(g);
}

static void update_dayend(Game *g, const GameInput *in)
{
    if (g->state_frames >= 12) {
        if ((in->keys_down & (GK_A | GK_START)) || in->touch_down) dayend_continue(g);
    }
}

static void update_ending(Game *g, const GameInput *in)
{
    g->ending_frames++;
    if (g->state_frames >= 30) {
        if ((in->keys_down & (GK_A | GK_START)) || in->touch_down) to_title(g);
    }
}

void game_init(Game *g)
{
    memset(g, 0, sizeof(*g));
    g->state = ST_TITLE;
    g->mode = MODE_CAMPAIGN;
    g->day = 1;
    g->app_count = day_apps_tbl[0];
    g->sound_on = 1;
    g->title_sel = 0;
    g->tab = TAB_INFO;
    g->rng = 0x4200C0DEu;
    g->ending = ENDING_PERFECT;
}

void game_update(Game *g, const GameInput *in)
{
    g->frames++;
    g->state_frames++;
    if (g->unlock_anim > 0) g->unlock_anim--;
    if (g->toast_frames > 0) g->toast_frames--;
    if (g->shake_t > 0) g->shake_t--;

    switch (g->state) {
        case ST_TITLE: update_title(g, in); break;
        case ST_BRIEF: update_brief(g, in); break;
        case ST_PLAY: if (g->paused) update_pause(g, in); else update_play(g, in); break;
        case ST_STAMP: update_stamp(g, in); break;
        case ST_FEEDBACK: update_feedback(g, in); break;
        case ST_DAYEND: update_dayend(g, in); break;
        case ST_ENDING: update_ending(g, in); break;
        default: goto_state(g, ST_TITLE); break;
    }
}

/* ====================================================================== */
/*  rendering: palette + shared helpers                                    */
/* ====================================================================== */

#define C_INK        RGB8(30, 26, 22)
#define C_INK_SOFT   RGB8(96, 86, 70)
#define C_PAPER      RGB8(244, 238, 218)
#define C_DOC_LINE   RGB8(198, 188, 158)
#define C_HILITE     RGB8(252, 230, 120)
#define C_OLIVE_LT   RGB8(172, 176, 116)
#define C_OLIVE_DK   RGB8(46, 50, 26)
#define C_WALL_TOP   RGB8(96, 100, 56)
#define C_WALL_BOT   RGB8(66, 70, 40)
#define C_CHARCOAL   RGB8(40, 38, 36)
#define C_CHARCOAL_L RGB8(84, 78, 66)
#define C_BRONZE     RGB8(172, 136, 66)
#define C_BRONZE_DK  RGB8(102, 78, 36)
#define C_GREEN      RGB8(52, 156, 82)
#define C_GREEN_DK   RGB8(24, 96, 48)
#define C_GREEN_LT   RGB8(160, 232, 170)
#define C_RED        RGB8(204, 58, 48)
#define C_RED_DK     RGB8(120, 26, 24)
#define C_RED_LT     RGB8(250, 170, 160)
#define C_GOLD       RGB8(250, 206, 70)
#define C_GOLD_DK    RGB8(152, 104, 20)
#define C_GOLD_DEEP  RGB8(62, 42, 10)
#define C_WHITE      RGB8(250, 250, 244)
#define C_CREAM      RGB8(238, 228, 194)
#define C_BLACK      RGB8(14, 14, 16)
#define C_TEAL       RGB8(120, 212, 196)
#define C_TEAL_DK    RGB8(36, 88, 82)
#define C_SKY        RGB8(150, 212, 240)
#define C_PINK       RGB8(246, 164, 178)
#define C_SKIN       RGB8(246, 216, 184)
#define C_PURPLE     RGB8(126, 100, 186)
#define C_ORANGE     RGB8(244, 158, 66)

static uint16_t k_wall_top(const Game *g) { return g->gold_mode ? RGB8(142, 106, 28) : C_WALL_TOP; }
static uint16_t k_wall_bot(const Game *g) { return g->gold_mode ? RGB8(84, 58, 14) : C_WALL_BOT; }
static uint16_t k_accent(const Game *g)   { return g->gold_mode ? C_GOLD : C_BRONZE; }
static uint16_t k_accent_dk(const Game *g){ return g->gold_mode ? C_GOLD_DK : C_BRONZE_DK; }

static int draw_wrap(uint16_t *fb, int x, int y, int max_w, int line_h, int max_lines,
                     const char *s, uint16_t col, int scale)
{
    char buf[SBUF_CAP];
    int len = 0, line = 0, cx = 0;
    const char *p = s;

    if (scale < 1) scale = 1;
    buf[0] = 0;
    while (*p && line < max_lines) {
        unsigned char c = (unsigned char)*p;
        int bl = 1, w, i;
        if (c >= 0xF0u) bl = 4;
        else if (c >= 0xE0u) bl = 3;
        else if (c >= 0xC0u) bl = 2;
        w = (bl == 1 ? 6 : 11) * scale;
        if (cx + w > max_w && cx > 0) {
            buf[len] = 0;
            gfx_text(fb, x, y + line * line_h, buf, col, scale);
            line++;
            len = 0; cx = 0; buf[0] = 0;
            if (line >= max_lines) break;
            if (*p == ' ') { p++; continue; }
            continue;
        }
        if (len + bl >= SBUF_CAP - 1) {
            buf[len] = 0;
            gfx_text(fb, x, y + line * line_h, buf, col, scale);
            line++;
            len = 0; cx = 0; buf[0] = 0;
            if (line >= max_lines) break;
            continue;
        }
        for (i = 0; i < bl && *p; i++) buf[len++] = *p++;
        cx += w;
    }
    if (len > 0 && line < max_lines) {
        buf[len] = 0;
        gfx_text(fb, x, y + line * line_h, buf, col, scale);
        line++;
    }
    return line;
}

static void draw_multiline_center(uint16_t *fb, int cx, int y, int line_h, const char *s, uint16_t col, int scale)
{
    char line[SBUF_CAP];
    int n = 0;
    while (*s && n < SBUF_CAP - 1) {
        if (*s == '\n') {
            line[n] = 0;
            gfx_text_center(fb, cx, y, line, col, scale);
            y += line_h;
            n = 0;
            s++;
            continue;
        }
        line[n++] = *s++;
    }
    if (n > 0) {
        line[n] = 0;
        gfx_text_center(fb, cx, y, line, col, scale);
    }
}

static void draw_button(uint16_t *fb, int x, int y, int w, int h, uint16_t top, uint16_t bot, uint16_t border,
                        const char *label, int scale, uint16_t label_col, const char *hint, const char *sub)
{
    gfx_round_gradient(fb, x, y, w, h, 6, top, bot, border);
    gfx_hline(fb, x + 7, x + w - 8, y + 3, gfx_mix(top, C_WHITE, 5));
    gfx_hline(fb, x + 7, x + w - 8, y + h - 4, gfx_mix(bot, C_BLACK, 5));
    if (sub && sub[0]) {
        gfx_text_center(fb, x + w / 2, y + 12, label, label_col, scale);
        gfx_text_center(fb, x + w / 2, y + 34, sub, label_col, 1);
    } else {
        gfx_text_center(fb, x + w / 2, y + 19, label, label_col, scale);
    }
    if (hint && hint[0]) gfx_text(fb, x + w - 12, y + 4, hint, gfx_mix(border, C_WHITE, 6), 1);
}

/* ====================================================================== */
/*  pixel-art portraits (7 applicants)                                     */
/* ====================================================================== */

static void draw_portrait(const Game *g, uint16_t *fb, int ch, int x0, int y0, int w, int h)
{
    int cx = x0 + w / 2;
    int tp = y0;
    int bt = y0 + h;
    (void)g;

    switch (ch) {
        case CHAR_TREVOR:
            gfx_fill_ellipse(fb, cx - 14, tp + 26, 6, 9, C_TEAL);
            gfx_fill_ellipse(fb, cx + 14, tp + 26, 6, 9, C_TEAL);
            gfx_ellipse_ring(fb, cx - 14, tp + 26, 6, 9, 2, C_TEAL_DK);
            gfx_ellipse_ring(fb, cx + 14, tp + 26, 6, 9, 2, C_TEAL_DK);
            gfx_fill_ellipse(fb, cx, tp + 52, 22, 27, C_TEAL);
            gfx_ellipse_ring(fb, cx, tp + 52, 22, 27, 2, C_TEAL_DK);
            gfx_fill_ellipse(fb, cx, tp + 64, 13, 15, RGB8(240, 250, 244));
            gfx_fill_circle(fb, cx - 9, tp + 44, 6, C_WHITE);
            gfx_fill_circle(fb, cx + 9, tp + 44, 6, C_WHITE);
            gfx_fill_circle(fb, cx - 8, tp + 45, 3, C_INK);
            gfx_fill_circle(fb, cx + 10, tp + 45, 3, C_INK);
            gfx_pixel(fb, cx - 9, tp + 43, C_WHITE);
            gfx_pixel(fb, cx + 9, tp + 43, C_WHITE);
            gfx_fill_circle(fb, cx - 17, tp + 53, 3, C_PINK);
            gfx_fill_circle(fb, cx + 17, tp + 53, 3, C_PINK);
            gfx_pixel(fb, cx - 3, tp + 55, C_TEAL_DK); gfx_pixel(fb, cx - 2, tp + 56, C_TEAL_DK);
            gfx_pixel(fb, cx - 1, tp + 56, C_TEAL_DK); gfx_pixel(fb, cx, tp + 57, C_TEAL_DK);
            gfx_pixel(fb, cx + 1, tp + 56, C_TEAL_DK); gfx_pixel(fb, cx + 2, tp + 56, C_TEAL_DK);
            gfx_pixel(fb, cx + 3, tp + 55, C_TEAL_DK);
            gfx_text(fb, cx - 6, tp + 59, "T", C_TEAL_DK, 2);
            gfx_fill_ellipse(fb, cx - 11, bt - 5, 8, 4, C_TEAL_DK);
            gfx_fill_ellipse(fb, cx + 11, bt - 5, 8, 4, C_TEAL_DK);
            break;

        case CHAR_KWONPOP:
            gfx_fill_round_rect(fb, cx - 20, tp + 58, 40, 28, 8, C_PURPLE);
            gfx_round_rect_line(fb, cx - 20, tp + 58, 40, 28, 8, RGB8(70, 54, 110));
            gfx_fill_tri(fb, cx - 7, tp + 58, cx + 7, tp + 58, cx, tp + 70, C_WHITE);
            gfx_fill_circle(fb, cx, tp + 36, 17, C_SKIN);
            gfx_circle(fb, cx, tp + 36, 17, RGB8(190, 150, 112));
            gfx_fill_ellipse(fb, cx, tp + 22, 19, 10, RGB8(54, 42, 38));
            gfx_fill_rect(fb, cx - 19, tp + 22, 6, 13, RGB8(54, 42, 38));
            gfx_fill_rect(fb, cx + 13, tp + 22, 6, 13, RGB8(54, 42, 38));
            gfx_circle(fb, cx - 8, tp + 37, 6, C_INK);
            gfx_circle(fb, cx + 8, tp + 37, 6, C_INK);
            gfx_hline(fb, cx - 2, cx + 2, tp + 37, C_INK);
            gfx_fill_circle(fb, cx - 8, tp + 38, 2, C_INK);
            gfx_fill_circle(fb, cx + 8, tp + 38, 2, C_INK);
            gfx_hline(fb, cx - 4, cx + 4, tp + 49, RGB8(150, 84, 70));
            gfx_fill_circle(fb, cx - 13, tp + 46, 2, C_PINK);
            gfx_fill_circle(fb, cx + 13, tp + 46, 2, C_PINK);
            break;

        case CHAR_TYPOBOT:
            gfx_vline(fb, cx, tp + 5, tp + 14, RGB8(120, 126, 136));
            gfx_fill_circle(fb, cx, tp + 4, 3, C_RED);
            gfx_fill_round_rect(fb, cx - 20, tp + 14, 40, 28, 6, RGB8(178, 186, 196));
            gfx_round_rect_line(fb, cx - 20, tp + 14, 40, 28, 6, RGB8(90, 96, 108));
            gfx_fill_circle(fb, cx - 21, tp + 28, 3, C_GOLD);
            gfx_fill_circle(fb, cx + 21, tp + 28, 3, C_GOLD);
            gfx_fill_rect(fb, cx - 14, tp + 22, 9, 6, C_RED);
            gfx_fill_rect(fb, cx + 5, tp + 22, 9, 6, C_RED);
            gfx_fill_rect(fb, cx - 11, tp + 24, 3, 2, C_BLACK);
            gfx_fill_rect(fb, cx + 8, tp + 24, 3, 2, C_BLACK);
            gfx_fill_rect(fb, cx - 10, tp + 32, 20, 6, RGB8(60, 66, 76));
            gfx_vline(fb, cx - 4, tp + 32, tp + 37, RGB8(150, 158, 170));
            gfx_vline(fb, cx + 3, tp + 32, tp + 37, RGB8(150, 158, 170));
            gfx_fill_rect(fb, cx - 4, tp + 42, 8, 5, RGB8(110, 116, 128));
            gfx_fill_round_rect(fb, cx - 16, tp + 46, 32, 32, 6, RGB8(150, 158, 170));
            gfx_round_rect_line(fb, cx - 16, tp + 46, 32, 32, 6, RGB8(84, 90, 102));
            gfx_fill_rect(fb, cx - 12, tp + 51, 24, 14, RGB8(18, 56, 38));
            gfx_text(fb, cx - 11, tp + 55, "TYPO", RGB8(130, 250, 150), 1);
            gfx_fill_rect(fb, cx - 21, tp + 52, 5, 16, RGB8(150, 158, 170));
            gfx_fill_rect(fb, cx + 16, tp + 52, 5, 16, RGB8(150, 158, 170));
            break;

        case CHAR_CAT420:
            gfx_line(fb, cx + 16, tp + 76, cx + 26, tp + 66, C_ORANGE);
            gfx_line(fb, cx + 26, tp + 66, cx + 24, tp + 52, C_ORANGE);
            gfx_line(fb, cx + 17, tp + 75, cx + 27, tp + 65, C_ORANGE);
            gfx_line(fb, cx + 27, tp + 66, cx + 25, tp + 52, C_ORANGE);
            gfx_fill_ellipse(fb, cx, tp + 68, 17, 20, C_ORANGE);
            gfx_ellipse_ring(fb, cx, tp + 68, 17, 20, 2, RGB8(150, 82, 28));
            gfx_fill_ellipse(fb, cx, tp + 72, 10, 12, C_CREAM);
            gfx_text_center(fb, cx, tp + 68, "420", RGB8(120, 60, 20), 1);
            gfx_fill_circle(fb, cx, tp + 34, 16, C_ORANGE);
            gfx_circle(fb, cx, tp + 34, 16, RGB8(150, 82, 28));
            gfx_fill_tri(fb, cx - 15, tp + 25, cx - 10, tp + 8, cx - 2, tp + 22, C_ORANGE);
            gfx_fill_tri(fb, cx + 15, tp + 25, cx + 10, tp + 8, cx + 2, tp + 22, C_ORANGE);
            gfx_fill_tri(fb, cx - 12, tp + 22, cx - 9, tp + 12, cx - 4, tp + 21, C_PINK);
            gfx_fill_tri(fb, cx + 12, tp + 22, cx + 9, tp + 12, cx + 4, tp + 21, C_PINK);
            gfx_vline(fb, cx - 4, tp + 20, tp + 24, RGB8(170, 96, 30));
            gfx_vline(fb, cx, tp + 18, tp + 24, RGB8(170, 96, 30));
            gfx_vline(fb, cx + 4, tp + 20, tp + 24, RGB8(170, 96, 30));
            gfx_fill_circle(fb, cx - 7, tp + 32, 4, RGB8(164, 232, 120));
            gfx_fill_circle(fb, cx + 7, tp + 32, 4, RGB8(164, 232, 120));
            gfx_fill_ellipse(fb, cx - 7, tp + 32, 1, 3, C_BLACK);
            gfx_fill_ellipse(fb, cx + 7, tp + 32, 1, 3, C_BLACK);
            gfx_fill_tri(fb, cx - 2, tp + 38, cx + 2, tp + 38, cx, tp + 41, C_PINK);
            gfx_pixel(fb, cx - 1, tp + 42, RGB8(110, 60, 24)); gfx_pixel(fb, cx + 1, tp + 42, RGB8(110, 60, 24));
            gfx_pixel(fb, cx - 3, tp + 43, RGB8(110, 60, 24)); gfx_pixel(fb, cx + 3, tp + 43, RGB8(110, 60, 24));
            gfx_hline(fb, cx - 24, cx - 12, tp + 38, C_CREAM);
            gfx_hline(fb, cx - 23, cx - 12, tp + 42, C_CREAM);
            gfx_hline(fb, cx - 24, cx - 12, tp + 46, C_CREAM);
            gfx_hline(fb, cx + 12, cx + 24, tp + 38, C_CREAM);
            gfx_hline(fb, cx + 12, cx + 23, tp + 42, C_CREAM);
            gfx_hline(fb, cx + 12, cx + 24, tp + 46, C_CREAM);
            gfx_fill_ellipse(fb, cx - 9, bt - 4, 6, 4, C_CREAM);
            gfx_fill_ellipse(fb, cx + 9, bt - 4, 6, 4, C_CREAM);
            break;

        case CHAR_FISH:
            gfx_fill_circle(fb, cx, tp + 55, 25, RGB8(44, 96, 116));
            gfx_circle(fb, cx, tp + 55, 26, C_SKY);
            gfx_circle(fb, cx, tp + 55, 27, RGB8(80, 150, 180));
            gfx_ellipse_ring(fb, cx, tp + 29, 20, 5, 2, C_SKY);
            gfx_fill_tri(fb, cx - 16, tp + 58, cx - 27, tp + 47, cx - 27, tp + 69, RGB8(252, 124, 58));
            gfx_fill_tri(fb, cx - 6, tp + 49, cx + 2, tp + 42, cx + 6, tp + 50, RGB8(252, 124, 58));
            gfx_fill_ellipse(fb, cx - 2, tp + 58, 15, 10, RGB8(252, 136, 60));
            gfx_ellipse_ring(fb, cx - 2, tp + 58, 15, 10, 1, RGB8(170, 70, 24));
            gfx_vline(fb, cx - 7, tp + 51, tp + 65, C_GOLD);
            gfx_vline(fb, cx - 3, tp + 50, tp + 66, C_GOLD);
            gfx_fill_circle(fb, cx + 8, tp + 55, 4, C_WHITE);
            gfx_fill_circle(fb, cx + 9, tp + 55, 2, C_BLACK);
            gfx_hline(fb, cx + 13, cx + 15, tp + 61, RGB8(150, 60, 20));
            gfx_circle(fb, cx + 12, tp + 44, 2, C_SKY);
            gfx_circle(fb, cx + 16, tp + 37, 2, C_SKY);
            gfx_circle(fb, cx + 9, tp + 32, 2, C_SKY);
            break;

        case CHAR_FAIRY:
            gfx_fill_ellipse(fb, cx - 19, tp + 50, 10, 16, RGB8(176, 236, 250));
            gfx_fill_ellipse(fb, cx + 19, tp + 50, 10, 16, RGB8(176, 236, 250));
            gfx_ellipse_ring(fb, cx - 19, tp + 50, 10, 16, 1, RGB8(96, 176, 210));
            gfx_ellipse_ring(fb, cx + 19, tp + 50, 10, 16, 1, RGB8(96, 176, 210));
            gfx_fill_tri(fb, cx, tp + 46, cx - 15, tp + 84, cx + 15, tp + 84, RGB8(228, 142, 204));
            gfx_hline(fb, cx - 15, cx + 15, tp + 84, RGB8(150, 70, 140));
            gfx_line(fb, cx + 11, tp + 60, cx + 22, tp + 42, C_CREAM);
            gfx_star4(fb, cx + 23, tp + 39, 5, C_GOLD);
            gfx_fill_circle(fb, cx, tp + 36, 12, C_SKIN);
            gfx_fill_ellipse(fb, cx, tp + 28, 14, 9, C_PURPLE);
            gfx_fill_rect(fb, cx - 14, tp + 28, 4, 10, C_PURPLE);
            gfx_fill_rect(fb, cx + 10, tp + 28, 4, 10, C_PURPLE);
            gfx_line(fb, cx - 5, tp + 22, cx - 10, tp + 12, C_GREEN);
            gfx_line(fb, cx + 5, tp + 22, cx + 10, tp + 12, C_GREEN);
            gfx_fill_circle(fb, cx - 10, tp + 12, 2, C_GREEN);
            gfx_fill_circle(fb, cx + 10, tp + 12, 2, C_GREEN);
            gfx_fill_circle(fb, cx - 5, tp + 37, 2, C_INK);
            gfx_fill_circle(fb, cx + 5, tp + 37, 2, C_INK);
            gfx_pixel(fb, cx - 2, tp + 42, C_RED_DK); gfx_pixel(fb, cx - 1, tp + 43, C_RED_DK);
            gfx_pixel(fb, cx, tp + 43, C_RED_DK); gfx_pixel(fb, cx + 1, tp + 43, C_RED_DK);
            gfx_pixel(fb, cx + 2, tp + 42, C_RED_DK);
            gfx_fill_circle(fb, cx - 9, tp + 41, 1, C_PINK);
            gfx_fill_circle(fb, cx + 9, tp + 41, 1, C_PINK);
            break;

        case CHAR_JOSEON:
        default:
            gfx_fill_round_rect(fb, cx - 20, tp + 58, 40, 28, 4, C_WHITE);
            gfx_round_rect_line(fb, cx - 20, tp + 58, 40, 28, 4, RGB8(150, 150, 140));
            gfx_line(fb, cx - 7, tp + 58, cx, tp + 70, RGB8(70, 70, 80));
            gfx_line(fb, cx + 7, tp + 58, cx, tp + 70, RGB8(70, 70, 80));
            gfx_line(fb, cx - 6, tp + 58, cx + 1, tp + 70, RGB8(70, 70, 80));
            gfx_line(fb, cx + 8, tp + 58, cx + 1, tp + 70, RGB8(70, 70, 80));
            gfx_fill_circle(fb, cx, tp + 38, 14, C_SKIN);
            gfx_circle(fb, cx, tp + 38, 14, RGB8(190, 150, 112));
            gfx_fill_ellipse(fb, cx, tp + 54, 10, 8, RGB8(236, 236, 230));
            gfx_line(fb, cx - 7, tp + 46, cx, tp + 45, C_INK);
            gfx_line(fb, cx + 7, tp + 46, cx, tp + 45, C_INK);
            gfx_fill_circle(fb, cx - 6, tp + 37, 2, C_INK);
            gfx_fill_circle(fb, cx + 6, tp + 37, 2, C_INK);
            gfx_hline(fb, cx - 9, cx - 4, tp + 32, C_INK);
            gfx_hline(fb, cx + 4, cx + 9, tp + 32, C_INK);
            gfx_fill_ellipse(fb, cx, tp + 23, 24, 5, C_BLACK);
            gfx_fill_round_rect(fb, cx - 9, tp + 5, 18, 18, 4, C_BLACK);
            gfx_hline(fb, cx - 8, cx + 8, tp + 20, RGB8(70, 70, 74));
            gfx_line(fb, cx - 8, tp + 24, cx - 7, tp + 44, RGB8(60, 60, 64));
            gfx_line(fb, cx + 8, tp + 24, cx + 7, tp + 44, RGB8(60, 60, 64));
            gfx_line(fb, cx + 21, tp + 34, cx + 15, tp + 48, C_GOLD);
            gfx_line(fb, cx + 22, tp + 35, cx + 16, tp + 49, C_GOLD);
            gfx_line(fb, cx + 15, tp + 48, cx + 22, tp + 48, C_GOLD);
            gfx_line(fb, cx + 16, tp + 49, cx + 23, tp + 49, C_GOLD);
            gfx_line(fb, cx + 22, tp + 48, cx + 16, tp + 62, C_GOLD);
            gfx_line(fb, cx + 23, tp + 49, cx + 17, tp + 63, C_GOLD);
            break;
    }
}

/* ====================================================================== */
/*  top-screen renderers                                                   */
/* ====================================================================== */

static void draw_speaker_icon(uint16_t *fb, int x, int y, int on, uint16_t col)
{
    gfx_fill_rect(fb, x, y + 4, 3, 5, col);
    gfx_fill_tri(fb, x + 3, y + 6, x + 8, y + 1, x + 8, y + 11, col);
    if (on) {
        gfx_pixel(fb, x + 10, y + 4, col); gfx_pixel(fb, x + 11, y + 5, col);
        gfx_pixel(fb, x + 11, y + 6, col); gfx_pixel(fb, x + 11, y + 7, col);
        gfx_pixel(fb, x + 10, y + 8, col);
    } else {
        gfx_line(fb, x + 9, y + 3, x + 13, y + 9, C_RED);
        gfx_line(fb, x + 13, y + 3, x + 9, y + 9, C_RED);
    }
}

static void render_status_bar(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP];
    int i, cv, sv;
    int box_x = 175;

    gfx_fill_rect(fb, 0, 0, SCREEN_W, 17, C_CHARCOAL);
    gfx_hline(fb, 0, SCREEN_W - 1, 17, k_accent_dk(g));

    buf[0] = 0;
    if (g->mode == MODE_CAMPAIGN) { s_cat(buf, SBUF_CAP, "DAY "); str_cat_int(buf, g->day); }
    else { s_cat(buf, SBUF_CAP, "무한 "); str_cat_int(buf, g->day); }
    gfx_text(fb, 3, 5, buf, k_accent(g), 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "남은 "); str_cat_int(buf, g->app_count - g->app_index);
    gfx_text(fb, 45, 5, buf, C_WHITE, 1);

    sv = g->score > 99999 ? 99999 : g->score;
    buf[0] = 0; s_cat(buf, SBUF_CAP, "점수 "); str_cat_comma(buf, sv);
    gfx_text(fb, 87, 5, buf, C_CREAM, 1);

    gfx_text(fb, 152, 5, "경고", C_OLIVE_LT, 1);
    for (i = 0; i < MAX_STRIKES; i++) {
        int bx = box_x + i * 7;
        if (i < g->strikes) {
            gfx_fill_rect(fb, bx, 4, 6, 9, (i == 2 && g->strikes >= 3) ? C_RED : C_RED_DK);
            gfx_rect(fb, bx, 4, 6, 9, C_RED_LT);
        } else {
            gfx_rect(fb, bx, 4, 6, 9, C_CHARCOAL_L);
        }
    }

    cv = g->coins > 9999 ? 9999 : g->coins;
    buf[0] = 0;
    s_cat(buf, SBUF_CAP, "코인");
    if (cv < 1000) s_cat(buf, SBUF_CAP, " ");
    str_cat_int(buf, cv);
    gfx_text_right(fb, 241, 5, buf, C_GOLD, 1);

    draw_speaker_icon(fb, 243, 3, g->sound_on, g->sound_on ? C_CREAM : C_OLIVE_LT);
}

static void draw_speech_bubble(const Game *g, uint16_t *fb)
{
    int x = 80, y = 22, w = 170, h = 60;
    gfx_fill_tri(fb, x, y + 24, x - 7, y + 30, x, y + 40, C_CREAM);
    gfx_round_gradient(fb, x, y, w, h, 8, C_CREAM, RGB8(226, 216, 180), C_OLIVE_DK);
    draw_wrap(fb, x + 8, y + 12, 154, 15, 3, g->app.dialogue, C_INK, 1);
}

static void draw_id_badge(const Game *g, uint16_t *fb)
{
    int x = 160, y = 144, w = 90, h = 44;
    char owner[SBUF_CAP], petl[SBUF_CAP];
    uint16_t col = C_TEAL;

    gfx_fill_round_rect(fb, x + 2, y + 2, w, h, 5, RGB8(20, 20, 18));
    gfx_round_gradient(fb, x, y, w, h, 5, C_CREAM, RGB8(224, 212, 176), C_OLIVE_DK);
    gfx_fill_rect(fb, x + 2, y + 2, w - 4, 11, C_OLIVE_DK);
    gfx_text(fb, x + 5, y + 3, "심사관 신분증", C_CREAM, 1);

    owner[0] = 0;
    if (g->pet.linked) game_pet_owner_label(g, owner);
    if (!owner[0]) s_copy(owner, SBUF_CAP, "트래버");
    gfx_text(fb, x + 5, y + 20, owner, C_INK, 1);

    if (g->pet.linked) {
        if (g->pet.secret_form == PET_FORM_KING) col = C_GOLD;
        else if (g->pet.secret_form == PET_FORM_CYBER) col = RGB8(90, 230, 240);
        else if (g->pet.secret_form == PET_FORM_SPACE) col = RGB8(170, 140, 250);
    }
    gfx_fill_circle(fb, x + w - 14, y + 28, 7, col);
    gfx_fill_tri(fb, x + w - 21, y + 23, x + w - 19, y + 16, x + w - 14, y + 22, col);
    gfx_fill_tri(fb, x + w - 7, y + 23, x + w - 9, y + 16, x + w - 14, y + 22, col);
    gfx_fill_circle(fb, x + w - 17, y + 27, 1, C_INK);
    gfx_fill_circle(fb, x + w - 11, y + 27, 1, C_INK);
    gfx_hline(fb, x + w - 17, x + w - 11, y + 32, C_INK);

    if (g->pet.linked) {
        if (g->pet.secret_form != PET_FORM_NONE) s_copy(petl, SBUF_CAP, pet_form_name(g->pet.secret_form));
        else s_copy(petl, SBUF_CAP, pet_stage_name(g->pet.stage));
    } else {
        s_copy(petl, SBUF_CAP, "감식반장");
    }
    gfx_text(fb, x + 5, y + 34, petl, C_TEAL_DK, 1);
}

static void render_play_top(const Game *g, uint16_t *fb)
{
    int i;
    render_status_bar(g, fb);

    gfx_gradient_rect(fb, 0, 18, SCREEN_W, 100, k_wall_top(g), k_wall_bot(g));
    for (i = 1; i < 6; i++) gfx_vline(fb, i * 42, 18, 117, gfx_mix(k_wall_top(g), k_wall_bot(g), 6));

    gfx_fill_round_rect(fb, 4, 22, 72, 96, 4, C_OLIVE_DK);
    gfx_gradient_rect(fb, 9, 27, 62, 86, RGB8(56, 82, 88), RGB8(28, 40, 44));
    draw_portrait(g, fb, g->app.char_id, 9, 27, 62, 86);
    gfx_rect(fb, 4, 22, 72, 96, k_accent_dk(g));
    gfx_rect(fb, 8, 26, 64, 88, k_accent(g));

    gfx_fill_round_rect(fb, 88, 88, 158, 26, 3, RGB8(30, 46, 34));
    gfx_round_rect_line(fb, 88, 88, 158, 26, 3, k_accent(g));
    gfx_text_center(fb, 167, 96, "규칙 엄수! 뇌물 금지!", C_CREAM, 1);

    draw_speech_bubble(g, fb);

    gfx_gradient_rect(fb, 0, 118, SCREEN_W, 74, C_CHARCOAL_L, C_CHARCOAL);
    gfx_fill_rect(fb, 0, 118, SCREEN_W, 4, k_accent(g));
    gfx_hline(fb, 0, SCREEN_W - 1, 122, k_accent_dk(g));

    gfx_fill_round_rect(fb, 6, 126, 92, 18, 3, RGB8(26, 24, 22));
    gfx_round_rect_line(fb, 6, 126, 92, 18, 3, k_accent_dk(g));
    gfx_text(fb, 12, 130, char_name(g->app.char_id), C_CREAM, 1);

    if (g->bribe_active) {
        gfx_text(fb, 8, 152, "뇌물 제안!", C_GOLD, 2);
        gfx_text(fb, 8, 174, "+42 코인 제안", C_CREAM, 1);
    } else if (g->toast_frames > 0) {
        draw_wrap(fb, 8, 150, 144, 13, 3, g->toast, C_CREAM, 1);
    } else if (g->combo >= 2) {
        char buf[SBUF_CAP];
        buf[0] = 0; s_cat(buf, SBUF_CAP, "콤보 x"); str_cat_int(buf, g->combo);
        gfx_text(fb, 8, 150, buf, C_GOLD, 2);
        gfx_text(fb, 8, 174, "연속 정답 행진 중!", C_CREAM, 1);
    } else {
        gfx_text(fb, 8, 152, "서류를 대조하세요", C_OLIVE_LT, 1);
        gfx_text(fb, 8, 166, "L/R: 탭  X: 승인  Y: 반려", C_OLIVE_LT, 1);
    }

    draw_id_badge(g, fb);

    if (g->state == ST_STAMP && g->feedback_kind == 2) {
        gfx_fill_round_rect(fb, 80, 82, 170, 34, 4, C_RED_DK);
        gfx_round_rect_line(fb, 80, 82, 170, 34, 4, C_RED);
        draw_wrap(fb, 86, 88, 158, 12, 2, g->feedback_l2, C_WHITE, 1);
    }
}

static void render_title_top(const Game *g, uint16_t *fb)
{
    int gy = g->gold_mode;
    int cx = 220, cy = 158, r = 14, i;

    gfx_gradient_rect(fb, 0, 0, SCREEN_W, SCREEN_H, gy ? RGB8(156, 116, 26) : C_OLIVE_LT,
                      gy ? RGB8(50, 34, 8) : C_OLIVE_DK);
    gfx_fill_rect(fb, 0, 34, SCREEN_W, 44, gy ? RGB8(96, 66, 12) : RGB8(42, 46, 24));
    gfx_hline(fb, 0, SCREEN_W - 1, 34, gy ? C_GOLD : C_BRONZE);
    gfx_hline(fb, 0, SCREEN_W - 1, 78, gy ? C_GOLD_DK : C_BRONZE_DK);

    gfx_text_center_shadow(fb, 128, 42, "BUG CSI DS", gy ? C_GOLD : C_CREAM, C_BLACK, 4);
    gfx_text_center_shadow(fb, 128, 88, "버그 감식반 DS", C_WHITE, C_BLACK, 2);
    gfx_text_center(fb, 128, 108, "오늘도 창구는 열렸다! 규칙대로 심사하라!", C_CREAM, 1);

    if (gy) gfx_text_center(fb, 128, 124, "황금 420 모드 ON", C_GOLD, 2);
    else if (g->unlock_anim > 0) gfx_text_center(fb, 128, 124, "황금 420 모드 해금!", C_GOLD, 2);

    /* magnifying glass + bug */
    gfx_fill_circle(fb, cx, cy, r, gy ? RGB8(90, 66, 20) : RGB8(40, 62, 66));
    gfx_circle(fb, cx, cy, r, gy ? C_GOLD : C_BRONZE);
    gfx_circle(fb, cx, cy, r - 1, gy ? C_GOLD : C_BRONZE);
    gfx_circle(fb, cx, cy, r - 2, gy ? C_GOLD_DK : C_BRONZE_DK);
    for (i = 0; i < 4; i++) {
        gfx_line(fb, cx + r + i, cy + r + i, cx + r + 11 + i, cy + r + 16 + i, gy ? C_GOLD : C_BRONZE);
    }
    gfx_fill_ellipse(fb, cx, cy + 2, 7, 6, C_RED);
    gfx_fill_circle(fb, cx, cy - 5, 3, C_BLACK);
    gfx_line(fb, cx - 7, cy - 2, cx - 10, cy - 5, C_BLACK);
    gfx_line(fb, cx + 7, cy - 2, cx + 10, cy - 5, C_BLACK);
    gfx_line(fb, cx - 7, cy + 1, cx - 10, cy + 1, C_BLACK);
    gfx_line(fb, cx + 7, cy + 1, cx + 10, cy + 1, C_BLACK);
    gfx_line(fb, cx - 6, cy + 4, cx - 9, cy + 7, C_BLACK);
    gfx_line(fb, cx + 6, cy + 4, cx + 9, cy + 7, C_BLACK);
    gfx_fill_circle(fb, cx - 3, cy + 1, 1, C_BLACK);
    gfx_fill_circle(fb, cx + 3, cy + 1, 1, C_BLACK);

    gfx_text_center(fb, 128, 180, "v1.0.0 · cheolgwongwon-crypto", C_CREAM, 1);
}

static void render_brief_top(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP];
    int y, r;

    gfx_gradient_rect(fb, 0, 0, SCREEN_W, SCREEN_H, k_wall_top(g), k_wall_bot(g));
    gfx_fill_rect(fb, 0, 0, SCREEN_W, 3, k_accent(g));
    gfx_fill_rect(fb, 0, SCREEN_H - 3, SCREEN_W, 3, k_accent_dk(g));

    if (g->mode == MODE_CAMPAIGN) { buf[0] = 0; s_cat(buf, SBUF_CAP, "DAY "); str_cat_int(buf, g->day); }
    else { buf[0] = 0; s_cat(buf, SBUF_CAP, "무한 "); str_cat_int(buf, g->day); }
    gfx_text_center_shadow(fb, 128, 18, buf, k_accent(g), C_OLIVE_DK, 3);

    if (g->mode == MODE_INFINITE) s_copy(buf, SBUF_CAP, "무한 심사! 8가지 규칙 전부 적용");
    else if (g->day == 1) s_copy(buf, SBUF_CAP, "첫 출근! 오늘의 규정을 익히세요.");
    else s_copy(buf, SBUF_CAP, "새 규정이 추가됐어요!");
    gfx_text_center(fb, 128, 50, buf, C_CREAM, 1);

    y = 70;
    if (g->mode == MODE_CAMPAIGN) {
        uint8_t newm = day_new_rules_mask(g->day);
        for (r = 0; r < RULE_COUNT; r++) {
            if (!(newm & (1u << r))) continue;
            s_copy(buf, SBUF_CAP, "NEW! ");
            s_cat(buf, SBUF_CAP, rule_name(r));
            gfx_text(fb, 14, y, buf, C_GOLD, 1);
            y += 13;
            draw_wrap(fb, 22, y, 220, 12, 2, rule_text(r), C_CREAM, 1);
            y += 15;
        }
    }

    buf[0] = 0; s_cat(buf, SBUF_CAP, "오늘 신청자 "); str_cat_int(buf, g->app_count); s_cat(buf, SBUF_CAP, "명");
    gfx_text_center(fb, 128, 172, buf, C_CREAM, 1);
}

static void render_feedback_top(const Game *g, uint16_t *fb)
{
    uint16_t top, bot;
    char buf[SBUF_CAP];
    int kind = g->feedback_kind;

    if (kind == 1) { top = RGB8(40, 120, 62); bot = RGB8(20, 62, 34); }
    else if (kind == 2) { top = RGB8(170, 48, 40); bot = RGB8(84, 22, 20); }
    else { top = RGB8(170, 128, 30); bot = RGB8(80, 56, 12); }
    if (g->gold_mode && kind != 2) { top = gfx_mix(top, C_GOLD_DK, 5); bot = gfx_mix(bot, C_GOLD_DEEP, 5); }
    gfx_gradient_rect(fb, 0, 0, SCREEN_W, SCREEN_H, top, bot);
    gfx_fill_rect(fb, 0, 0, SCREEN_W, 3, C_CREAM);
    gfx_fill_rect(fb, 0, SCREEN_H - 3, SCREEN_W, 3, C_BLACK);

    gfx_text_center_shadow(fb, 128, 16, kind == 2 ? "오판!" : (kind == 3 ? "뇌물 수락!" : "정확한 판정!"), C_WHITE, C_BLACK, 2);

    if (g->feedback_l2[0]) draw_wrap(fb, 12, 50, 232, 15, 3, g->feedback_l2, C_WHITE, 1);
    if (g->feedback_l3[0]) draw_wrap(fb, 12, 98, 232, 15, 2, g->feedback_l3, C_CREAM, 1);

    buf[0] = 0;
    if (kind == 1) {
        s_cat(buf, SBUF_CAP, "+"); str_cat_int(buf, g->feedback_pts); s_cat(buf, SBUF_CAP, "점 +");
        str_cat_int(buf, g->feedback_coins); s_cat(buf, SBUF_CAP, "코인 x");
        str_cat_int(buf, g->feedback_combo);
    } else if (kind == 2) {
        s_cat(buf, SBUF_CAP, "경고 "); str_cat_int(buf, g->strikes); s_cat(buf, SBUF_CAP, "/3");
    } else {
        s_cat(buf, SBUF_CAP, "+"); str_cat_int(buf, g->feedback_coins); s_cat(buf, SBUF_CAP, " 코인 획득!");
    }
    gfx_text_center(fb, 128, 150, buf, kind == 1 ? C_GOLD : C_CREAM, 2);
    if (kind == 2 && g->strikes >= MAX_STRIKES) gfx_text_center(fb, 128, 176, "경고 3개! 해고 통지서...", C_RED_LT, 1);
}

static void render_dayend_top(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP];

    gfx_gradient_rect(fb, 0, 0, SCREEN_W, SCREEN_H, k_wall_top(g), k_wall_bot(g));
    gfx_fill_rect(fb, 0, 0, SCREEN_W, 3, k_accent(g));
    gfx_fill_rect(fb, 0, SCREEN_H - 3, SCREEN_W, 3, k_accent_dk(g));

    buf[0] = 0;
    if (g->mode == MODE_CAMPAIGN) { s_cat(buf, SBUF_CAP, "DAY "); str_cat_int(buf, g->day); s_cat(buf, SBUF_CAP, " 정산"); }
    else { s_cat(buf, SBUF_CAP, "무한 "); str_cat_int(buf, g->day); s_cat(buf, SBUF_CAP, " 정산"); }
    gfx_text_center_shadow(fb, 128, 16, buf, C_GOLD, C_OLIVE_DK, 2);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "승인 "); str_cat_int(buf, g->day_approved);
    s_cat(buf, SBUF_CAP, "건 · 반려 "); str_cat_int(buf, g->day_rejected); s_cat(buf, SBUF_CAP, "건");
    gfx_text_center(fb, 128, 48, buf, C_WHITE, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "오판 "); str_cat_int(buf, g->day_wrong);
    s_cat(buf, SBUF_CAP, "건 · 최고 콤보 x"); str_cat_int(buf, g->day_best_combo);
    gfx_text_center(fb, 128, 66, buf, C_CREAM, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "오늘 점수 +"); str_cat_int(buf, g->day_score);
    if (g->day_bonus > 0) {
        s_cat(buf, SBUF_CAP, " (무결점 보너스 +"); str_cat_int(buf, g->day_bonus); s_cat(buf, SBUF_CAP, "!)");
    }
    gfx_text_center(fb, 128, 86, buf, C_WHITE, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "오늘 코인 +"); str_cat_int(buf, g->day_coins);
    gfx_text_center(fb, 128, 104, buf, C_GOLD, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "총점 "); str_cat_comma(buf, g->score);
    s_cat(buf, SBUF_CAP, " · 코인 "); str_cat_comma(buf, g->coins);
    gfx_text_center(fb, 128, 126, buf, C_CREAM, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "경고 "); str_cat_int(buf, g->strikes); s_cat(buf, SBUF_CAP, "/3");
    gfx_text_center(fb, 128, 144, buf, g->strikes > 0 ? C_RED_LT : C_OLIVE_LT, 1);

    if (g->day_bonus > 0) gfx_text_center(fb, 128, 168, "무결점! 오늘 오판 0건!", C_GOLD, 1);
}

static void render_ending_top(const Game *g, uint16_t *fb)
{
    uint16_t top, bot, fr;
    char buf[SBUF_CAP];
    int e = g->ending, n = 0, i;

    if (e == ENDING_GOLD) { top = RGB8(178, 132, 34); bot = RGB8(74, 48, 8); }
    else if (e == ENDING_BRIBE) { top = RGB8(140, 104, 26); bot = RGB8(62, 44, 12); }
    else if (e == ENDING_FIRED) { top = RGB8(112, 36, 32); bot = RGB8(40, 18, 18); }
    else { top = RGB8(96, 104, 56); bot = RGB8(40, 46, 24); }
    fr = (e == ENDING_FIRED) ? C_RED : C_GOLD;

    gfx_gradient_rect(fb, 0, 0, SCREEN_W, SCREEN_H, top, bot);
    gfx_rect(fb, 3, 3, SCREEN_W - 6, SCREEN_H - 6, fr);
    gfx_rect(fb, 6, 6, SCREEN_W - 12, SCREEN_H - 12, gfx_mix(fr, bot, 8));

    if (e == ENDING_GOLD) {
        gfx_star4(fb, 26, 30, 6, C_GOLD);
        gfx_star4(fb, 230, 30, 6, C_GOLD);
        gfx_star4(fb, 26, 164, 5, C_GOLD);
        gfx_star4(fb, 230, 164, 5, C_GOLD);
    }

    gfx_text_center_shadow(fb, 128, 24, ending_title(e), C_GOLD, C_BLACK, 3);
    gfx_text_center(fb, 128, 62, ending_sub(e), C_CREAM, 1);
    draw_multiline_center(fb, 128, 84, 17, ending_desc(e), C_WHITE, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "점수 "); str_cat_comma(buf, g->score);
    s_cat(buf, SBUF_CAP, " · 최고 "); str_cat_comma(buf, (int)g->best_score);
    gfx_text_center(fb, 128, 146, buf, C_CREAM, 1);

    for (i = 0; i < ENDING_COUNT; i++) if (g->endings_mask & (1u << i)) n++;
    buf[0] = 0; s_cat(buf, SBUF_CAP, "엔딩 수집 "); str_cat_int(buf, n); s_cat(buf, SBUF_CAP, "/4");
    gfx_text_center(fb, 128, 162, buf, C_CREAM, 1);

    if (g->ending_new) gfx_text_center(fb, 128, 177, "NEW! 새 엔딩 해금!", C_GOLD, 1);
}

/* ====================================================================== */
/*  bottom-screen renderers                                                */
/* ====================================================================== */

static void draw_tab_bar(const Game *g, uint16_t *fb)
{
    static const char *const names[TAB_COUNT] = { "정보", "증명", "규칙" };
    int i;
    for (i = 0; i < TAB_COUNT; i++) {
        int x = TAB_X0 + i * TAB_STEP;
        if (i == g->tab) {
            gfx_fill_round_rect(fb, x, 0, TAB_W, 24, 4, C_PAPER);
            gfx_text_center(fb, x + TAB_W / 2, 5, names[i], C_INK, 1);
        } else {
            gfx_round_gradient(fb, x, 1, TAB_W, TAB_H - 2, 4, C_CHARCOAL_L, C_CHARCOAL, C_OLIVE_DK);
            gfx_text_center(fb, x + TAB_W / 2, 5, names[i], C_OLIVE_LT, 1);
        }
    }
    gfx_hline(fb, TAB_X0 + TAB_W / 2 + 4, TAB_X0 + TAB_W - 4, 1, C_OLIVE_DK);
}

static int draw_rule_lines(const Game *g, uint16_t *fb, int x, int y0, int dy)
{
    uint8_t m = active_mask(g);
    uint8_t newm = (g->mode == MODE_CAMPAIGN) ? day_new_rules_mask(g->day) : 0;
    char buf[SBUF_CAP];
    int r, idx = 0;

    for (r = 0; r < RULE_COUNT; r++) {
        if (!(m & (1u << r))) continue;
        buf[0] = 0;
        if (newm & (1u << r)) s_cat(buf, SBUF_CAP, "* ");
        str_cat_int(buf, idx + 1);
        s_cat(buf, SBUF_CAP, ". ");
        s_cat(buf, SBUF_CAP, rule_text(r));
        gfx_text(fb, x, y0 + idx * dy, buf, (newm & (1u << r)) ? C_RED_DK : C_INK, 1);
        idx++;
    }
    if (idx == 0) gfx_text(fb, x, y0, "오늘은 규정이 없습니다.", C_INK, 1);
    return idx;
}

static void draw_doc_rows(const Game *g, uint16_t *fb)
{
    char dyn[SBUF_CAP];
    int rows = doc_rows(g->tab), i;

    for (i = 0; i < rows; i++) {
        int ry = ROW_Y0 + i * ROW_H;
        int sel = (i == g->cursor[g->tab]);
        const char *label = "";
        const char *value = "";
        dyn[0] = 0;

        if (g->tab == TAB_INFO) {
            if (i == 0) { label = "앱명"; value = g->app.name_field; }
            else if (i == 1) { label = "버전"; value = g->app.version; }
            else if (i == 2) { label = "개발자"; value = g->app.dev; }
            else if (i == 3) { label = "용량"; value = g->app.size; }
            else { label = "SHA-256"; value = g->app.info_sha; }
        } else {
            if (i == 0) { label = "등록 앱명"; value = g->app.reg_name; }
            else if (i == 1) { label = "등록 버전"; value = g->app.reg_version; }
            else if (i == 2) {
                label = "플랫폼";
                s_cat(dyn, SBUF_CAP, g->app.platform);
                s_cat(dyn, SBUF_CAP, " · 서명 ");
                s_cat(dyn, SBUF_CAP, g->app.sign);
                value = dyn;
            } else if (i == 3) { label = "타이머"; str_cat_int(dyn, g->app.timer); value = dyn; }
            else if (i == 4) { label = "SHA-256"; value = g->app.sha; }
            else if (i == 5) { label = "유효기간"; value = g->app.expiry; }
            else { label = "비고"; value = g->app.note; }
        }

        if (sel) {
            gfx_fill_round_rect(fb, ROW_X, ry, ROW_W, ROW_H - 1, 3, C_HILITE);
            gfx_round_rect_line(fb, ROW_X, ry, ROW_W, ROW_H - 1, 3, C_GOLD_DK);
            gfx_text(fb, 6, ry + 5, ">", C_GOLD_DK, 1);
        } else {
            gfx_hline(fb, ROW_X, ROW_X + ROW_W - 1, ry + ROW_H - 1, C_DOC_LINE);
        }
        gfx_text(fb, ROW_LABEL_X, ry + 5, label, RGB8(78, 82, 44), 1);
        gfx_text(fb, ROW_VALUE_X, ry + 5, value, C_INK, 1);
        if (g->marked[g->tab][i]) {
            int mx = ROW_X + ROW_W - 10, my = ry + 6;
            gfx_fill_circle(fb, mx, my, 5, C_RED);
            gfx_text_center(fb, mx, my - 3, "!", C_WHITE, 1);
        }
    }
}

static void draw_doc_card(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP];

    gfx_fill_rect(fb, DOC_X + 2, DOC_Y + 3, DOC_W, DOC_H, RGB8(18, 16, 16));
    gfx_fill_round_rect(fb, DOC_X, DOC_Y, DOC_W, DOC_H, 5, C_PAPER);
    gfx_round_rect_line(fb, DOC_X, DOC_Y, DOC_W, DOC_H, 5, k_accent_dk(g));
    gfx_hline(fb, DOC_X + 6, DOC_X + DOC_W - 7, DOC_Y + 12, C_DOC_LINE);

    if (g->tab == TAB_INFO) s_copy(buf, SBUF_CAP, "정보서 (신청서)");
    else if (g->tab == TAB_PROOF) s_copy(buf, SBUF_CAP, "증명서 (등록부)");
    else s_copy(buf, SBUF_CAP, "오늘의 심사 규정");
    gfx_text(fb, 14, DOC_Y + 4, buf, C_OLIVE_DK, 1);

    buf[0] = 0; str_cat_int(buf, g->app_index + 1); s_cat(buf, SBUF_CAP, "/"); str_cat_int(buf, g->app_count);
    gfx_text_right(fb, DOC_X + DOC_W - 10, DOC_Y + 4, buf, C_INK_SOFT, 1);

    if (g->tab == TAB_INFO || g->tab == TAB_PROOF) draw_doc_rows(g, fb);
    else draw_rule_lines(g, fb, 14, RULE_LINE_Y0, RULE_LINE_DY);
}

static void draw_action_buttons(const Game *g, uint16_t *fb, int dim)
{
    if (g->bribe_active) {
        uint16_t gtop = dim ? gfx_shade(C_GOLD, 10, 16) : C_GOLD;
        uint16_t gbot = dim ? gfx_shade(C_GOLD_DK, 10, 16) : C_GOLD_DK;
        draw_button(fb, BTN_APPROVE_X, BTN_Y, BTN_W, BTN_H, gtop, gbot, C_GOLD_DEEP,
                    "받기", 2, dim ? C_INK_SOFT : C_INK, "X", "+42 코인");
        draw_button(fb, BTN_REJECT_X, BTN_Y, BTN_W, BTN_H,
                    dim ? gfx_shade(C_CHARCOAL_L, 10, 16) : RGB8(120, 116, 108),
                    dim ? gfx_shade(C_CHARCOAL, 10, 16) : RGB8(76, 72, 66), C_OLIVE_DK,
                    "거절", 2, dim ? C_INK_SOFT : C_WHITE, "Y", "규칙대로!");
    } else {
        uint16_t at = dim ? gfx_shade(C_GREEN, 10, 16) : C_GREEN;
        uint16_t ab = dim ? gfx_shade(C_GREEN_DK, 10, 16) : C_GREEN_DK;
        uint16_t rt = dim ? gfx_shade(C_RED, 10, 16) : C_RED;
        uint16_t rb = dim ? gfx_shade(C_RED_DK, 10, 16) : C_RED_DK;
        draw_button(fb, BTN_APPROVE_X, BTN_Y, BTN_W, BTN_H, at, ab, C_GREEN_DK, "승인", 2,
                    dim ? C_INK_SOFT : C_WHITE, "X", NULL);
        draw_button(fb, BTN_REJECT_X, BTN_Y, BTN_W, BTN_H, rt, rb, C_RED_DK, "반려", 2,
                    dim ? C_INK_SOFT : C_WHITE, "Y", NULL);
    }
}

static void render_bottom_play(const Game *g, uint16_t *fb)
{
    gfx_clear(fb, C_CHARCOAL);
    draw_tab_bar(g, fb);
    draw_doc_card(g, fb);
    draw_action_buttons(g, fb, 0);
    if (g->toast_frames > 0) {
        gfx_fill_round_rect(fb, DOC_X + 6, DOC_Y + DOC_H - 20, DOC_W - 12, 16, 4, RGB8(30, 30, 28));
        gfx_text_center(fb, 128, DOC_Y + DOC_H - 15, g->toast, C_GOLD, 1);
    }
}

static void render_stamp_overlay(const Game *g, uint16_t *fb)
{
    static const int spx[12][2] = { {24,34},{232,42},{18,104},{238,112},{66,30},{198,128},{30,78},{226,84},{52,122},{200,36},{120,26},{140,124} };
    static const int spr[12] = { 2, 3, 2, 2, 2, 3, 1, 2, 3, 2, 2, 2 };
    int e, alpha, inset, i;
    uint16_t ink, col;
    const char *label;
    int x = 40, y = 44, w = 176, h = 62;

    if (g->stamp_t <= 0) return;
    e = STAMP_FRAMES - g->stamp_t;
    alpha = e < 6 ? (e + 2) * 2 : 16;
    if (alpha > 16) alpha = 16;
    if (g->stamp_kind == DEC_REJECT) { ink = C_RED; label = "반려"; }
    else if (g->stamp_kind == 3) { ink = C_GOLD_DK; label = "뇌물"; }
    else { ink = C_GREEN; label = "승인"; }
    inset = e < 4 ? (4 - e) * 3 : 0;

    col = gfx_mix(C_PAPER, ink, alpha);
    {
        int x0 = x - inset, y0 = y - inset, x1 = x + w + inset, y1 = y + h + inset;
        gfx_hline(fb, x0, x1, y0, col); gfx_hline(fb, x0, x1, y0 + 1, col); gfx_hline(fb, x0, x1, y0 + 2, col);
        gfx_hline(fb, x0, x1, y1, col); gfx_hline(fb, x0, x1, y1 - 1, col); gfx_hline(fb, x0, x1, y1 - 2, col);
        gfx_vline(fb, x0, y0, y1, col); gfx_vline(fb, x0 + 1, y0, y1, col); gfx_vline(fb, x0 + 2, y0, y1, col);
        gfx_vline(fb, x1, y0, y1, col); gfx_vline(fb, x1 - 1, y0, y1, col); gfx_vline(fb, x1 - 2, y0, y1, col);
        gfx_rect(fb, x0 + 6, y0 + 6, x1 - x0 - 12, y1 - y0 - 12, col);
    }
    gfx_text_center(fb, 128, 68 - inset, label, col, 4);

    if (e >= 5) {
        for (i = 0; i < 12; i++) gfx_fill_circle(fb, spx[i][0], spx[i][1], spr[i], col);
    }
}

static void render_bottom_stamp(const Game *g, uint16_t *fb)
{
    gfx_clear(fb, C_CHARCOAL);
    draw_tab_bar(g, fb);
    draw_doc_card(g, fb);
    draw_action_buttons(g, fb, 1);
    render_stamp_overlay(g, fb);
}

static void render_bottom_feedback(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP];
    int kind = g->feedback_kind;

    gfx_clear(fb, kind == 2 ? RGB8(52, 20, 18) : (kind == 3 ? RGB8(60, 44, 14) : RGB8(22, 48, 30)));
    gfx_fill_round_rect(fb, 16, 12, 224, 122, 6, C_CHARCOAL);
    gfx_round_rect_line(fb, 16, 12, 224, 122, 6, k_accent(g));

    gfx_text_center(fb, 128, 22, kind == 2 ? "오판 상세" : (kind == 3 ? "뇌물 상세" : "심사 결과"),
                    kind == 2 ? C_RED_LT : (kind == 3 ? C_GOLD : C_GREEN_LT), 1);

    if (g->feedback_l2[0]) draw_wrap(fb, 26, 42, 204, 14, 2, g->feedback_l2, C_WHITE, 1);
    if (g->feedback_l3[0]) draw_wrap(fb, 26, 76, 204, 14, 1, g->feedback_l3, C_CREAM, 1);

    buf[0] = 0;
    if (kind == 1) {
        s_cat(buf, SBUF_CAP, "+"); str_cat_int(buf, g->feedback_pts); s_cat(buf, SBUF_CAP, "점  +");
        str_cat_int(buf, g->feedback_coins); s_cat(buf, SBUF_CAP, "코인");
    } else if (kind == 2) {
        s_cat(buf, SBUF_CAP, "경고 +1  ("); str_cat_int(buf, g->strikes); s_cat(buf, SBUF_CAP, "/3)");
    } else {
        s_cat(buf, SBUF_CAP, "+"); str_cat_int(buf, g->feedback_coins); s_cat(buf, SBUF_CAP, " 코인");
    }
    gfx_text_center(fb, 128, 106, buf, kind == 2 ? C_RED_LT : C_GOLD, 1);

    draw_button(fb, CONT_X, CONT_Y, CONT_W, CONT_H, C_CHARCOAL_L, C_CHARCOAL, k_accent(g),
                "계속", 2, C_WHITE, "A", NULL);
}

static void render_bottom_brief(const Game *g, uint16_t *fb)
{
    gfx_clear(fb, C_CHARCOAL);
    gfx_fill_round_rect(fb, DOC_X, 4, DOC_W, 134, 5, C_PAPER);
    gfx_round_rect_line(fb, DOC_X, 4, DOC_W, 134, 5, k_accent_dk(g));
    gfx_text(fb, 14, 11, "오늘의 심사 규정 (전체)", C_OLIVE_DK, 1);
    gfx_hline(fb, DOC_X + 6, DOC_X + DOC_W - 7, 21, C_DOC_LINE);
    draw_rule_lines(g, fb, 14, 34, 13);

    draw_button(fb, CONT_X, CONT_Y, CONT_W, CONT_H, C_GREEN, C_GREEN_DK, C_GREEN_DK,
                "심사 시작", 2, C_WHITE, "A", NULL);
}

static void render_bottom_dayend(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP];
    const char *next;

    gfx_clear(fb, C_CHARCOAL);
    gfx_fill_round_rect(fb, 16, 10, 224, 116, 6, C_CHARCOAL_L);
    gfx_round_rect_line(fb, 16, 10, 224, 116, 6, k_accent(g));
    gfx_text_center(fb, 128, 22, "일당 정산서", C_GOLD, 2);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "총 승인 "); str_cat_comma(buf, (int)g->total_approved);
    s_cat(buf, SBUF_CAP, " · 총 반려 "); str_cat_comma(buf, (int)g->total_rejected);
    gfx_text_center(fb, 128, 54, buf, C_WHITE, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "누적 뇌물 "); str_cat_int(buf, (int)g->total_bribes);
    s_cat(buf, SBUF_CAP, "회 · 경고 "); str_cat_int(buf, g->strikes); s_cat(buf, SBUF_CAP, "/3");
    gfx_text_center(fb, 128, 72, buf, C_CREAM, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "최고 점수 "); str_cat_comma(buf, (int)g->best_score);
    gfx_text_center(fb, 128, 90, buf, C_GOLD, 1);

    if (g->mode == MODE_CAMPAIGN && g->day >= DAY_COUNT) next = "최종 결산";
    else if (g->mode == MODE_INFINITE) next = "다음 라운드";
    else next = "다음 날";
    gfx_text_center(fb, 128, 110, "계속하려면 A 또는 터치!", C_OLIVE_LT, 1);

    draw_button(fb, CONT_X, CONT_Y, CONT_W, CONT_H, C_CHARCOAL_L, C_CHARCOAL, k_accent(g),
                next, 2, C_WHITE, "A", NULL);
}

static void render_bottom_ending(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP];
    uint16_t bg;

    if (g->ending == ENDING_GOLD) bg = RGB8(60, 40, 8);
    else if (g->ending == ENDING_BRIBE) bg = RGB8(52, 36, 10);
    else if (g->ending == ENDING_FIRED) bg = RGB8(34, 16, 16);
    else bg = RGB8(34, 40, 22);
    gfx_clear(fb, bg);
    gfx_fill_round_rect(fb, 16, 10, 224, 116, 6, RGB8(24, 24, 22));
    gfx_round_rect_line(fb, 16, 10, 224, 116, 6, k_accent(g));
    gfx_text_center(fb, 128, 22, "최종 심사 기록", C_CREAM, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "승인 "); str_cat_comma(buf, (int)g->total_approved);
    s_cat(buf, SBUF_CAP, " · 반려 "); str_cat_comma(buf, (int)g->total_rejected);
    gfx_text_center(fb, 128, 42, buf, C_WHITE, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "누적 뇌물 "); str_cat_int(buf, (int)g->total_bribes);
    s_cat(buf, SBUF_CAP, "회 · 이번 판 뇌물 "); str_cat_int(buf, g->bribe_run); s_cat(buf, SBUF_CAP, "회");
    gfx_text_center(fb, 128, 58, buf, C_CREAM, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "최고 점수 "); str_cat_comma(buf, (int)g->best_score);
    gfx_text_center(fb, 128, 74, buf, C_GOLD, 1);

    buf[0] = 0; s_cat(buf, SBUF_CAP, "세이브: 최고 일차 "); str_cat_int(buf, g->max_day); s_cat(buf, SBUF_CAP, "일");
    gfx_text_center(fb, 128, 90, buf, C_OLIVE_LT, 1);

    draw_button(fb, CONT_X, CONT_Y, CONT_W, CONT_H, C_CHARCOAL_L, C_CHARCOAL, k_accent(g),
                "타이틀로", 2, C_WHITE, "A", NULL);
}

static void render_bottom_title(const Game *g, uint16_t *fb)
{
    char buf[SBUF_CAP], pb[SBUF_CAP], badge[SBUF_CAP];
    int n = 0, i;

    gfx_clear(fb, C_CHARCOAL);
    gfx_fill_rect(fb, 0, 0, SCREEN_W, 3, k_accent(g));

    gfx_fill_round_rect(fb, 12, 128, 232, 34, 4, RGB8(28, 28, 26));
    gfx_round_rect_line(fb, 12, 128, 232, 34, 4, k_accent_dk(g));

    buf[0] = 0;
    s_cat(buf, SBUF_CAP, "최고 일차 ");
    if (g->max_day > 0) { str_cat_int(buf, g->max_day); s_cat(buf, SBUF_CAP, "일"); }
    else s_cat(buf, SBUF_CAP, "없음");
    s_cat(buf, SBUF_CAP, " · 최고 점수 "); str_cat_comma(buf, (int)g->best_score);
    gfx_text(fb, 18, 134, buf, C_CREAM, 1);

    for (i = 0; i < ENDING_COUNT; i++) if (g->endings_mask & (1u << i)) n++;
    buf[0] = 0; s_cat(buf, SBUF_CAP, "엔딩 수집 "); str_cat_int(buf, n);
    s_cat(buf, SBUF_CAP, "/4 · 총 뇌물 "); str_cat_int(buf, (int)g->total_bribes); s_cat(buf, SBUF_CAP, "회");
    gfx_text(fb, 18, 148, buf, C_OLIVE_LT, 1);

    /* start button */
    {
        int sel = (g->title_sel == 0);
        uint16_t bt = g->gold_mode ? RGB8(170, 128, 32) : C_GREEN;
        uint16_t bb = g->gold_mode ? RGB8(96, 66, 14) : C_GREEN_DK;
        draw_button(fb, TI_START_X, TI_START_Y, TI_START_W, TI_START_H, bt, bb, sel ? C_GOLD : k_accent_dk(g),
                    "심사 시작", 2, C_WHITE, "A", NULL);
        if (sel) gfx_round_rect_line(fb, TI_START_X - 2, TI_START_Y - 2, TI_START_W + 4, TI_START_H + 4, 7, C_GOLD);
    }

    /* infinite mode button */
    if (g->infinite_unlocked) {
        int sel = (g->title_sel == 1);
        gfx_round_gradient(fb, TI_INF_X, TI_INF_Y, TI_INF_W, TI_INF_H, 5, RGB8(120, 92, 190), RGB8(66, 46, 120),
                           sel ? C_GOLD : RGB8(60, 44, 110));
        gfx_text_center(fb, 128, 79, "무한 심사", C_WHITE, 2);
        if (sel) gfx_round_rect_line(fb, TI_INF_X - 2, TI_INF_Y - 2, TI_INF_W + 4, TI_INF_H + 4, 7, C_GOLD);
    } else {
        gfx_round_gradient(fb, TI_INF_X, TI_INF_Y, TI_INF_W, TI_INF_H, 5, RGB8(52, 50, 46), RGB8(34, 32, 30), RGB8(70, 66, 58));
        gfx_text_center(fb, 128, 77, "무한 심사 (잠김)", C_OLIVE_LT, 1);
        gfx_text_center(fb, 128, 90, "Day 5 클리어 후 해금", C_OLIVE_LT, 1);
    }

    /* sound + gold mode buttons */
    gfx_round_gradient(fb, TI_SND_X, TI_SND_Y, TI_SND_W, TI_SND_H, 4, C_CHARCOAL_L, C_CHARCOAL,
                       g->title_sel == 2 ? C_GOLD : k_accent_dk(g));
    gfx_text_center(fb, TI_SND_X + TI_SND_W / 2, TI_SND_Y + 7, g->sound_on ? "소리: 켜짐" : "소리: 꺼짐",
                    g->sound_on ? C_CREAM : C_RED_LT, 1);

    gfx_round_gradient(fb, TI_GOLD_X, TI_GOLD_Y, TI_GOLD_W, TI_GOLD_H, 4,
                       g->gold_mode ? C_GOLD : C_CHARCOAL_L, g->gold_mode ? C_GOLD_DK : C_CHARCOAL,
                       g->gold_unlocked ? (g->gold_mode ? C_GOLD : k_accent_dk(g)) : k_accent_dk(g));
    if (g->gold_unlocked) s_copy(buf, SBUF_CAP, g->gold_mode ? "황금 420: ON" : "황금 420: OFF");
    else s_copy(buf, SBUF_CAP, "황금 420: ???");
    gfx_text_center(fb, TI_GOLD_X + TI_GOLD_W / 2, TI_GOLD_Y + 7, buf, g->gold_mode ? C_INK : C_OLIVE_LT, 1);

    if (g->toast_frames > 0) gfx_text_center(fb, 128, 167, g->toast, C_GOLD, 1);
    else gfx_text_center(fb, 128, 167, "L+R+X+Y = 황금 420 모드", C_OLIVE_LT, 1);

    if (g->pet.linked) {
        game_pet_badge_line(g, pb);
        badge[0] = 0; s_cat(badge, SBUF_CAP, "심사관: "); s_cat(badge, SBUF_CAP, pb);
    } else {
        s_copy(badge, SBUF_CAP, "심사관: 트래버");
    }
    gfx_text_center(fb, 128, 181, badge, g->pet.linked ? C_TEAL : C_OLIVE_LT, 1);
}

static void render_bottom_pause(const Game *g, uint16_t *fb)
{
    static const char *const labels[3] = { "계속하기", "그만두기", "소리" };
    int i;

    render_bottom_play(g, fb);
    gfx_dim_rect(fb, 0, 0, SCREEN_W, SCREEN_H, 9);
    gfx_fill_round_rect(fb, PAUSE_PANEL_X, PAUSE_PANEL_Y, PAUSE_PANEL_W, PAUSE_PANEL_H, 6, C_CHARCOAL);
    gfx_round_rect_line(fb, PAUSE_PANEL_X, PAUSE_PANEL_Y, PAUSE_PANEL_W, PAUSE_PANEL_H, 6, k_accent(g));
    gfx_text_center(fb, 128, PAUSE_PANEL_Y + 10, "일시정지", C_GOLD, 2);

    for (i = 0; i < 3; i++) {
        char buf[SBUF_CAP];
        int y = PAUSE_BTN_Y0 + i * PAUSE_BTN_DY;
        int sel = (g->pause_sel == i);
        if (i == 2) s_copy(buf, SBUF_CAP, g->sound_on ? "소리: 켜짐" : "소리: 꺼짐");
        else s_copy(buf, SBUF_CAP, labels[i]);
        gfx_round_gradient(fb, PAUSE_BTN_X, y, PAUSE_BTN_W, PAUSE_BTN_H, 5,
                           sel ? RGB8(120, 116, 86) : C_CHARCOAL_L, sel ? RGB8(70, 66, 44) : C_CHARCOAL,
                           sel ? C_GOLD : k_accent_dk(g));
        gfx_text_center(fb, PAUSE_BTN_X + PAUSE_BTN_W / 2, y + 12, buf, sel ? C_GOLD : C_CREAM, 1);
    }
}

/* ====================================================================== */
/*  public render entry points (+ stamp screen shake)                      */
/* ====================================================================== */

static void fb_shift(uint16_t *fb, int dx, int dy)
{
    static uint16_t tmp[SCREEN_W * SCREEN_H];
    int x, y;
    uint16_t bgc = PIX15(1, 1, 1);
    for (y = 0; y < SCREEN_H; y++) {
        for (x = 0; x < SCREEN_W; x++) {
            int sx = x - dx, sy = y - dy;
            if (sx >= 0 && sx < SCREEN_W && sy >= 0 && sy < SCREEN_H) tmp[y * SCREEN_W + x] = fb[sy * SCREEN_W + sx];
            else tmp[y * SCREEN_W + x] = bgc;
        }
    }
    memcpy(fb, tmp, (size_t)SCREEN_W * SCREEN_H * sizeof(uint16_t));
}

static void apply_shake(const Game *g, uint16_t *fb)
{
    int t = g->shake_t;
    if (t <= 0) return;
    fb_shift(fb, ((t % 4) < 2) ? 2 : -2, ((t % 6) < 3) ? 1 : -1);
}

void game_render_top(const Game *g, uint16_t *fb)
{
    switch (g->state) {
        case ST_TITLE: render_title_top(g, fb); break;
        case ST_BRIEF: render_brief_top(g, fb); break;
        case ST_PLAY:
        case ST_STAMP: render_play_top(g, fb); break;
        case ST_FEEDBACK: render_feedback_top(g, fb); break;
        case ST_DAYEND: render_dayend_top(g, fb); break;
        case ST_ENDING: render_ending_top(g, fb); break;
        default: gfx_clear(fb, C_CHARCOAL); break;
    }
    apply_shake(g, fb);
}

void game_render_bottom(const Game *g, uint16_t *fb)
{
    switch (g->state) {
        case ST_TITLE: render_bottom_title(g, fb); break;
        case ST_BRIEF: render_bottom_brief(g, fb); break;
        case ST_PLAY: if (g->paused) render_bottom_pause(g, fb); else render_bottom_play(g, fb); break;
        case ST_STAMP: render_bottom_stamp(g, fb); break;
        case ST_FEEDBACK: render_bottom_feedback(g, fb); break;
        case ST_DAYEND: render_bottom_dayend(g, fb); break;
        case ST_ENDING: render_bottom_ending(g, fb); break;
        default: gfx_clear(fb, C_CHARCOAL); break;
    }
    apply_shake(g, fb);
}

