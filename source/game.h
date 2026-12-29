/*
 * game.h - BUG CSI DS (버그 감식반 DS) v1.0.0 state, rules, discrepancy
 * engine and renderers.  Nintendo DS / DSi homebrew, pure C99 core.
 *
 * "Papers, Please" meets the 권은우 / 트래버 universe: you are the app-store
 * inspector behind an olive & charcoal government counter.  Applicants bring
 * an application form (정보서) and a registry certificate (증명서); each day
 * adds 1-2 new inspection rules.  Spot the real discrepancies, stamp 승인 or
 * 반려, resist 420-coin bribes, and survive all 5 days.
 *
 * Architecture is the same proven layout as OMEK DS / TREVOR PET DS:
 *   - hardware-free C99 state machine + software renderers (game.c)
 *   - Johab (조합형) Hangul engine covering all 11,172 syllables (font_kr.h)
 *   - real-time 60 Hz catch-up clock (clock60.h, never touches timers 2/3)
 *   - SD save bug_csi.sav ("BCSI" magic + CRC32, 64 bytes, RAM fallback)
 *   - READ-ONLY TREVOR PET DS link: trevor_pet.sav (TRVP v3, 336 B) displays
 *     the owner name and pet form on the inspector's ID badge
 */
#ifndef BUG_CSI_GAME_H
#define BUG_CSI_GAME_H

#include <stdint.h>
#include "gfx.h"

/* key bits - identical layout to the NDS keypad register / libnds KEY_* */
#define GK_A      0x0001
#define GK_B      0x0002
#define GK_SELECT 0x0004
#define GK_START  0x0008
#define GK_RIGHT  0x0010
#define GK_LEFT   0x0020
#define GK_UP     0x0040
#define GK_DOWN   0x0080
#define GK_R      0x0100
#define GK_L      0x0200
#define GK_X      0x0400
#define GK_Y      0x0800

/* ------------------------------------------------------------------ game */
#define DAY_COUNT      5
#define INF_ROUND_APPS 6
#define MAX_STRIKES    3
#define STAMP_FRAMES   56
#define SHA_LEN        6

/* the reference "today" (2026-12-29): expiry dates before this are expired */
#define RULE_TODAY_Y 2026
#define RULE_TODAY_M 12
#define RULE_TODAY_D 29
#define RULE_TODAY_NUM 20261229
#define BANNED_VERSION "v1.0.0"
#define SIZE_LIMIT_MB  64
#define OVERFLOW_TRACE "0:040승 11패"
#define BRIBE_COINS    42

/* ------------------------------------------------------------- rule set */
typedef enum {
    RULE_APPNAME = 0,   /* 정보 앱명 == 증명 등록 앱명 (오타 앱명 금지)          */
    RULE_VERSION,       /* 정보 버전 == 등록 버전, v1.0.0 금지                     */
    RULE_EXPIRY,        /* 유효기간 >= 2026-12-29                                  */
    RULE_PLATFORM,      /* 플랫폼 DSi + 서명 DSi-SIGN                              */
    RULE_TIMER3,        /* 타이머 3 사용 금지 (calico)                             */
    RULE_SHA,           /* SHA-256 앞 6자 == 증명서                                */
    RULE_SIZE,          /* 용량 64MB 이하                                          */
    RULE_OVERFLOW,      /* 비고에 0:040승 11패 흔적 금지                           */
    RULE_COUNT
} RuleId;

/* ---------------------------------------------------------------- save */
#define SAVE_FILE_NAME "bug_csi.sav"
#define SAVE_TMP_NAME  "bug_csi.tmp"
#define SAVE_FILE_SIZE 64
#define SAVE_VERSION   1
#define SAVE_MAGIC     0x49534342u   /* 'B','C','S','I' little endian */
#define SAVE_FLAG_SOUND 0x01u        /* 1 = sound on (mute = bit clear) */
#define SAVE_FLAG_GOLD_UNLOCKED 0x02u
#define SAVE_FLAG_GOLD_MODE 0x04u
#define SAVE_FLAG_INFINITE 0x08u

/* ---- TREVOR PET DS save link (trevor_pet.sav, "TRVP" v3, 336 bytes) ----
 * READ-ONLY cross-game link: BUG CSI DS only reads trevor_pet.sav.  Layout
 * verified from trevor-pet-ds source/game.h + game.c (same parser as
 * OMEK DS v1.1.0):
 *   0..3    magic 'T','R','V','P'
 *   4..5    version u16 LE (3 = v3; v1=126B / v2=192B are older saves)
 *   6..7    size u16 LE (336)
 *   8..11   CRC32 u32 LE over bytes 12..335 (IEEE, poly 0xEDB88320)
 *   16      stage (0 알, 1 아기, 2 꼬마, 3 프로)
 *   26..29  level u32 LE (1..99)
 *   180     secret_form (0 없음, 1 황금 왕, 2 사이버 420, 3 우주 트래버)
 *   322..325 owner name: up to 5 x 6-bit symbol ids packed little-endian
 *   326     owner_set (1 = owner name valid)
 */
#define PET_SAVE_FILE_NAME "trevor_pet.sav"
#define PET_SAVE_V1_SIZE   126
#define PET_SAVE_V2_SIZE   192
#define PET_SAVE_SIZE      336
#define PET_SAVE_VERSION   3
#define PET_SAVE_OFF_CRC       8
#define PET_SAVE_OFF_STAGE     16
#define PET_SAVE_OFF_LEVEL     26
#define PET_SAVE_OFF_FORM      180
#define PET_SAVE_OFF_OWNER     322
#define PET_SAVE_OFF_OWNER_SET 326
#define PET_SAVE_CRC_BASE      12

typedef enum { PET_STAGE_EGG = 0, PET_STAGE_BABY, PET_STAGE_KID, PET_STAGE_PRO } PetStage;
typedef enum { PET_FORM_NONE = 0, PET_FORM_KING, PET_FORM_CYBER, PET_FORM_SPACE, PET_FORM_COUNT } PetForm;

typedef struct {
    int linked;
    int stage;
    int level;
    int secret_form;
    int owner_set;
    char owner[24];
} PetLink;

/* ------------------------------------------------------------ sound fx */
typedef enum {
    SFX_NONE = 0,
    SFX_STAMP_REJECT,   /* 쿵! red reject stamp */
    SFX_STAMP_APPROVE,  /* 쿵! green approve stamp */
    SFX_STAMP_GOLD,     /* 뇌물 받기 gold stamp */
    SFX_CORRECT,        /* correct-call ding-ding jingle */
    SFX_WRONG,          /* buzzer */
    SFX_CLICK,          /* button confirm */
    SFX_TAB,            /* tab switch */
    SFX_MOVE,           /* cursor move */
    SFX_INSPECT,        /* pin mark */
    SFX_COIN,           /* bribe coins */
    SFX_UNLOCK,         /* gold 420 unlock jingle */
    SFX_DAYEND,         /* day clear fanfare */
    SFX_FIRED,          /* fired descending tone */
    SFX_DENY,           /* cannot do that */
    SFX_SAVE,           /* save done */
    SFX_ENDING          /* ending jingle */
} SfxId;

typedef enum { ST_TITLE = 0, ST_BRIEF, ST_PLAY, ST_STAMP, ST_FEEDBACK, ST_DAYEND, ST_ENDING, ST_COUNT } GameState;
typedef enum { MODE_CAMPAIGN = 0, MODE_INFINITE = 1 } GameMode;
typedef enum { DEC_NONE = 0, DEC_APPROVE = 1, DEC_REJECT = 2 } Decision;
typedef enum { ENDING_PERFECT = 0, ENDING_BRIBE, ENDING_FIRED, ENDING_GOLD, ENDING_COUNT } EndingId;

/* characters (7 pixel-art portraits) */
typedef enum {
    CHAR_TREVOR = 0,   /* 트래버 */
    CHAR_KWONPOP,      /* 권팝님 */
    CHAR_TYPOBOT,      /* 오타 봇 */
    CHAR_CAT420,       /* 420 고양이 */
    CHAR_FISH,         /* -2어 */
    CHAR_FAIRY,        /* 버그 요정 */
    CHAR_JOSEON,       /* 조선 전기 선비 */
    CHAR_COUNT
} CharId;

/* ------------------------------------------------------ applicant record */
typedef struct {
    int char_id;
    int app_idx;           /* official app template index 0..5 */
    char name_field[28];   /* 정보: 앱명 */
    char version[12];      /* 정보: 버전 */
    char dev[28];          /* 정보: 개발자 */
    char size[12];         /* 정보: 용량 */
    char info_sha[12];     /* 정보: SHA-256 앞 6자 */
    char reg_name[28];     /* 증명: 등록 앱명 */
    char reg_version[12];  /* 증명: 등록 버전 */
    char platform[12];     /* 증명: 플랫폼 */
    char sign[16];         /* 증명: 서명 */
    char sha[12];          /* 증명: SHA-256 앞 6자 */
    char expiry[16];       /* 증명: 유효기간 YYYY-MM-DD */
    char note[48];         /* 증명: 비고 */
    int timer;             /* 증명: 타이머 (0..3) */
    uint8_t viol_mask;     /* violated rules among active rules (RULE_*) */
    uint8_t bribe;         /* 1 = offers a bribe */
    char dialogue[96];     /* speech bubble line */
} Applicant;

typedef struct {
    uint16_t keys_down;
    uint16_t keys_held;
    int touch;
    int touch_down;
    int tx, ty;
} GameInput;

/* ---------------------------------------------------------- screen layout */
/* bottom-screen tab bar: 3 tabs (정보 / 증명 / 규칙) */
#define TAB_COUNT   3
#define TAB_Y       0
#define TAB_H       18
#define TAB_W       82
#define TAB_X0      2
#define TAB_STEP    84
#define TAB_INFO    0
#define TAB_PROOF   1
#define TAB_RULES   2

#define DOC_X       4
#define DOC_Y       20
#define DOC_W       248
#define DOC_H       118
#define ROW_X       10
#define ROW_W       236
#define ROW_Y0      34
#define ROW_H       14
#define ROW_LABEL_X 14
#define ROW_VALUE_X 96
#define INFO_ROWS   5
#define PROOF_ROWS  7
#define RULE_LINE_Y0 42
#define RULE_LINE_DY 12

/* bottom action buttons */
#define BTN_Y       142
#define BTN_H       46
#define BTN_W       120
#define BTN_APPROVE_X 4
#define BTN_REJECT_X  132
#define BTN_MID_Y   (BTN_Y + BTN_H + 2)

/* title bottom screen buttons */
#define TI_START_X 28
#define TI_START_Y 26
#define TI_START_W 200
#define TI_START_H 40
#define TI_INF_X   28
#define TI_INF_Y   70
#define TI_INF_W   200
#define TI_INF_H   28
#define TI_SND_X   16
#define TI_SND_Y   102
#define TI_SND_W   108
#define TI_SND_H   24
#define TI_GOLD_X  128
#define TI_GOLD_Y  102
#define TI_GOLD_W  112
#define TI_GOLD_H  24

/* pause overlay (bottom screen) */
#define PAUSE_PANEL_X 28
#define PAUSE_PANEL_Y 22
#define PAUSE_PANEL_W 200
#define PAUSE_PANEL_H 148
#define PAUSE_BTN_X   48
#define PAUSE_BTN_W   160
#define PAUSE_BTN_H   30
#define PAUSE_BTN_Y0  46
#define PAUSE_BTN_DY  38

/* generic continue button for brief / feedback / dayend / ending */
#define CONT_X 48
#define CONT_Y 142
#define CONT_W 160
#define CONT_H 40

typedef struct {
    /* session */
    int state;             /* GameState */
    int mode;              /* GameMode */
    int day;               /* campaign 1..5, infinite round 1.. */
    int app_index;
    int app_count;
    Applicant app;

    /* desk interaction */
    int tab;               /* TAB_INFO / TAB_PROOF / TAB_RULES */
    int cursor[2];         /* selected row per document tab */
    uint8_t marked[2][PROOF_ROWS]; /* player's red "의심!" pins */

    /* stamp / feedback pipeline */
    int decision;          /* Decision */
    int stamp_kind;        /* STAMP kind: DEC_APPROVE / DEC_REJECT / 3 = bribe gold */
    int stamp_t;           /* frames left (ST_STAMP) */
    int shake_t;           /* frames of screen shake left */
    int feedback_kind;     /* 0 none, 1 correct, 2 wrong, 3 bribe accepted */
    int feedback_t;        /* frames left in ST_FEEDBACK (auto-advance) */
    int feedback_total;    /* initial feedback_t for the input guard */
    int feedback_pts;
    int feedback_coins;
    int feedback_combo;
    char feedback_l1[72];
    char feedback_l2[72];
    char feedback_l3[72];

    /* bribe */
    int bribe_active;      /* 1 while offer is pending */
    int bribe_run;         /* bribes accepted in this run */

    /* run + day stats */
    int strikes;
    int combo;
    int best_combo;
    int score;
    int coins;
    int day_score, day_coins, day_approved, day_rejected, day_wrong, day_bribes;
    int day_best_combo, day_bonus;

    /* persistent (save) */
    int sound_on;
    int gold_unlocked;
    int gold_mode;
    int infinite_unlocked;
    int max_day;
    uint32_t best_score;
    uint32_t total_approved, total_rejected, total_bribes;
    uint32_t endings_mask;

    /* read-only TREVOR PET DS link */
    PetLink pet;

    /* ending */
    int ending;            /* EndingId */
    int ending_frames;
    int ending_new;        /* 1 = first time this ending was unlocked */

    /* title */
    int title_sel;         /* 0 심사 시작, 1 무한 심사, 2 소리 */
    int unlock_anim;       /* frames of the gold 420 unlock celebration */
    int combo_latch;       /* L+R+X+Y combo edge detector on the title */

    /* misc */
    int frames;            /* global frame counter (animations) */
    int state_frames;      /* frames since the current state was entered */
    int day_frames;        /* frames in current day */
    char toast[72];
    int toast_frames;

    /* save handshake (platform) */
    int save_available;
    int save_request;
    int save_dirty;
    int save_manual;

    uint32_t rng;
    uint8_t sfx[8];
    int sfx_n;

    int paused;
    int pause_sel;         /* 0 계속, 1 그만두기, 2 소리 */
} Game;

/* ---- lifecycle ---- */
void game_init(Game *g);
void game_update(Game *g, const GameInput *in);
void game_render_top(const Game *g, uint16_t *fb);
void game_render_bottom(const Game *g, uint16_t *fb);
void game_set_save_available(Game *g, int ok);
void game_save_done(Game *g, int ok, int manual);

/* ---- save file ("BCSI" magic + CRC32, 64 bytes) ---- */
uint32_t game_crc32(const uint8_t *data, int len);
int game_export_save(const Game *g, uint8_t *buf, int cap);
int game_import_save(Game *g, const uint8_t *buf, int len);

/* ---- TREVOR PET DS read-only link (trevor_pet.sav, TRVP v3 336 B) ---- */
int pet_link_parse(const uint8_t *buf, int len, PetLink *out);
void game_link_pet_info(Game *g, const PetLink *info);
const char *pet_stage_name(int stage);   /* 알 / 아기 / 꼬마 / 프로 */
const char *pet_form_name(int form);     /* 황금 왕 / 사이버 420 / 우주 트래버 */
void game_pet_owner_label(const Game *g, char *buf);   /* "권은우님" etc. */
void game_pet_badge_line(const Game *g, char *buf);    /* "권은우님 · 우주 트래버" */

/* ---- rules & content (exposed for host checks) ---- */
uint8_t day_rules_mask(int day);       /* active rule bitmask for campaign day 1..5 */
uint8_t day_new_rules_mask(int day);   /* rules introduced on that day */
int day_applicant_count(int day);      /* campaign applicants for day 1..5 */
int rule_active_on_day(int day, int rule);
const char *rule_text(int rule);       /* full checklist line (no number) */
const char *rule_reason(int rule);     /* short reason label for feedback */
const char *rule_name(int rule);       /* rule display name for briefing */
const char *char_name(int char_id);
const char *ending_title(int ending);
const char *ending_sub(int ending);
const char *ending_desc(int ending);

/* ---- discrepancy engine ---- */
void applicant_seed(Applicant *a, int char_id, uint32_t *rng);
void applicant_apply_violation(Applicant *a, int rule, uint32_t *rng);
int applicant_rule_violated(const Applicant *a, int rule);
uint8_t applicant_viol_mask(const Applicant *a, uint8_t active);
void game_build_applicant(int day, int index, int mode, uint32_t *rng, Applicant *out);

#endif /* BUG_CSI_GAME_H */
