#include "ui.h"
#include "gfx.h"
#include "common.h"
#include "savefs.h"
#include "ziputil.h"
#include "sha256.h"
#include "http.h"
#include "api.h"
#include "webui.h"
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

/* ------------------------------------------------------------------------- */
/* state                                                                     */
/* ------------------------------------------------------------------------- */

typedef enum {
    SC_HOME = 0, SC_INSTALLED, SC_BROWSE, SC_TRENDING, SC_RECENT,
    SC_BACKUPS, SC_DOWNLOADS, SC_PROFILE, SC_SETTINGS,
    SC_GAME, SC_SAVE, SC_UPLOAD, SC_RESTORE
} Screen;

typedef struct {
    char title_id[17];
    char game_name[128];
    char name[128];
    char path[512];
    uint64_t size;
    long long created_at;
    bool external; /* Checkpoint dir */
    bool nx2flow;  /* layeredfs (nx2-flow) backup */
} BackupEntry;

typedef struct {
    char path[512];
    char name[128];
    int save_id;
    uint64_t size;
} DownloadEntry;

typedef struct {
    uint32_t bg, panel, card, card_hi, stroke, text, muted, accent, accent2, success, danger, warn, shadow;
} Theme;

typedef struct {
    Screen screen;
    Screen stack[8];
    int stack_top;
    int nav_sel;
    bool nav_focus;
    int home_sel;
    int settings_sel;
    Theme th;

    TitleEntry titles[200];
    int title_count;
    int community_saves;
    int title_sel, title_scroll;
    int game_section; /* legacy */
    int gpage_sel;    /* game page unified cursor */
    int lb_sel, lb_scroll;
    Image title_icons[200];
    bool title_icon_loaded[200];
    Image backup_icons[160];
    bool backup_icon_loaded[160];

    ApiGame games[API_MAX_GAMES];
    int game_count;
    int game_sel, game_scroll;
    char game_query[128];
    Image game_icons[API_MAX_GAMES];
    bool game_icon_loaded[API_MAX_GAMES];

    ApiSave saves[API_MAX_SAVES];
    int save_count;
    int save_sel, save_scroll;
    Image save_icons[API_MAX_SAVES];
    bool save_icon_loaded[API_MAX_SAVES];
    int save_sort_idx;
    char save_query[128];
    char cur_tid[17];
    char cur_name[128];
    bool game_community_only;

    BackupEntry backups[160];
    int backup_count;
    int backup_sel, backup_scroll;
    bool backup_select;
    bool backup_mark[160];

    DownloadEntry downloads[80];
    int download_count;
    int download_sel, download_scroll;

    Profile profiles[8];
    int profile_count;
    Image avatar;
    Image app_icon;
    char avatar_uid[40];
    bool avatar_tried;

    char toast[300];
    uint64_t toast_until;
    bool busy;
    char busy_label[160];
    uint64_t prog_cur, prog_total;

    /* hidden home-screen overlay */
    bool egg_active;
    Gif egg_gif;
    uint64_t egg_start_ms;

    /* confirm modal */
    bool confirm_active;
    char confirm_msg[300];
    int confirm_action; /* 1 delete backup, 2 delete download, 3 logout, 4 delete community save */

    /* upload flow */
    int up_step; /* 0 profile, 1 working, 2 form, 4 done */
    int up_focus;
    char up_tid[17];
    char up_name[128];
    char up_version[48];
    int up_title_idx;
    int up_profile_idx;
    int up_source; /* 0 auto, 1 standard save, 2 nx2-flow save */
    char up_dir[512];
    char up_zip[512];
    uint64_t up_zip_size;
    char up_sha[65];
    char up_title[96];
    char up_desc[512];
    char up_tags[160];
    char up_msg[300];

    /* restore flow */
    int rs_step; /* 1 confirm, 2 working, 3 result */    int rs_mode; /* 0 community, 1 local backup, 2 downloaded zip */
    char rs_tid[17];
    char rs_name[128];
    char rs_title[128];
    char rs_uploader[64];
    char rs_sha[65];
    int rs_save_id;
    char rs_src[512];        /* backup dir or zip path */
    char rs_zip[512];
    char rs_extract[512];
    char rs_backup[512];
    bool rs_backup_made;
    bool rs_ok;
    bool rs_from_backup;
    int rs_profile_idx;
    int rs_target;       /* 0 auto, 1 SysNAND, 2 nx2-flow */
    bool rs_has_nand;
    bool rs_has_nx2;
    SaveSlot rs_slot;
    char rs_msg[400];
} App;

static App g;
static PadState g_pad;

static void enter_screen(Screen sc);
static void load_installed(void);
static void load_backups(void);
static void reset_save_icons(void);
static void load_downloads(void);
static void load_games(const char* query);
static void load_saves(void);
static void draw_all(void);

/* ------------------------------------------------------------------------- */
/* helpers                                                                   */
/* ------------------------------------------------------------------------- */

static void theme_set(int light)
{
    if (!light) {
        g.th.bg = RGBA(10, 13, 20, 255);
        g.th.panel = RGBA(17, 22, 32, 255);
        g.th.card = RGBA(24, 30, 43, 255);
        g.th.card_hi = RGBA(35, 43, 61, 255);
        g.th.stroke = RGBA(52, 62, 84, 255);
        g.th.text = RGBA(241, 245, 249, 255);
        g.th.muted = RGBA(148, 163, 184, 255);
        g.th.accent = RGBA(139, 92, 246, 255);
        g.th.accent2 = RGBA(34, 211, 238, 255);
        g.th.success = RGBA(52, 211, 153, 255);
        g.th.danger = RGBA(248, 113, 113, 255);
        g.th.warn = RGBA(251, 191, 36, 255);
        g.th.shadow = RGBA(0, 0, 0, 120);
    } else {
        g.th.bg = RGBA(243, 246, 251, 255);
        g.th.panel = RGBA(255, 255, 255, 255);
        g.th.card = RGBA(255, 255, 255, 255);
        g.th.card_hi = RGBA(237, 241, 249, 255);
        g.th.stroke = RGBA(203, 213, 225, 255);
        g.th.text = RGBA(15, 23, 42, 255);
        g.th.muted = RGBA(100, 116, 139, 255);
        g.th.accent = RGBA(109, 40, 217, 255);
        g.th.accent2 = RGBA(8, 145, 178, 255);
        g.th.success = RGBA(5, 150, 105, 255);
        g.th.danger = RGBA(220, 38, 38, 255);
        g.th.warn = RGBA(180, 83, 9, 255);
        g.th.shadow = RGBA(15, 23, 42, 40);
    }
}

static void toast(const char* msg)
{
    sh_strcpy(g.toast, sizeof g.toast, msg);
    g.toast_until = armGetSystemTick() + (armGetSystemTickFreq() * 3);
}

static void busy_draw(const char* label, uint64_t cur, uint64_t total)
{
    g.busy = true;
    sh_strcpy(g.busy_label, sizeof g.busy_label, label);
    g.prog_cur = cur;
    g.prog_total = total;
    gfx_begin();
    draw_all();
    gfx_end();
}

static uint64_t ui_now_ms(void)
{
    uint64_t f = armGetSystemTickFreq();
    uint64_t t = armGetSystemTick();
    if (!f) return 0;
    uint64_t s = t / f;
    uint64_t r = t - s * f;
    return s * 1000 + (r * 1000) / f;
}

static void egg_open(void)
{
    if (!gfx_gif_load_file("romfs:/doro.gif", &g.egg_gif)) {
        sh_log("easter egg gif load failed");
        return;
    }
    g.egg_active = true;
    g.egg_start_ms = ui_now_ms();
    sh_log("easter egg opened frames=%d", g.egg_gif.count);
}

static void egg_close(void)
{
    g.egg_active = false;
    gfx_gif_free(&g.egg_gif);
}

static bool konami_feed(u64 down)
{
    static const u64 seq[10] = {
        HidNpadButton_Up, HidNpadButton_Up,
        HidNpadButton_Down, HidNpadButton_Down,
        HidNpadButton_Left, HidNpadButton_Right,
        HidNpadButton_Left, HidNpadButton_Right,
        HidNpadButton_B, HidNpadButton_A
    };
    static int idx = 0;
    u64 relevant = HidNpadButton_Up | HidNpadButton_Down | HidNpadButton_Left |
                   HidNpadButton_Right | HidNpadButton_B | HidNpadButton_A;
    if (!(down & relevant)) return false;
    if (down & seq[idx]) {
        idx++;
        if (idx >= 10) { idx = 0; return true; }
        return false;
    }
    idx = (down & seq[0]) ? 1 : 0;
    return false;
}

static void draw_egg(void)
{
    const Theme* t = &g.th;
    gfx_fill(0, 0, SCREEN_W, SCREEN_H, RGBA(0, 0, 0, 180));
    int cw = 840, ch = 640, cx = (SCREEN_W - cw) / 2, cy = (SCREEN_H - ch) / 2;
    gfx_rrect(cx, cy, cw, ch, 24, t->card);
    if (g.egg_gif.count > 0 && g.egg_gif.frames) {
        uint64_t elapsed = ui_now_ms() - g.egg_start_ms;
        int total = 0;
        for (int i = 0; i < g.egg_gif.count; i++) total += g.egg_gif.delays[i];
        if (total <= 0) total = 1;
        int off = (int)(elapsed % (uint64_t)total);
        int acc = 0, frame = 0;
        for (int i = 0; i < g.egg_gif.count; i++) {
            if (off < acc + g.egg_gif.delays[i]) { frame = i; break; }
            acc += g.egg_gif.delays[i];
        }
        if (frame < 0) frame = 0;
        if (frame >= g.egg_gif.count) frame = g.egg_gif.count - 1;
        const Image* fr = &g.egg_gif.frames[frame];
        int iw = 800, ih = fr->w > 0 ? iw * fr->h / fr->w : 480;
        int ix = (SCREEN_W - iw) / 2;
        int iy = cy + 24;
        gfx_image_draw(fr, ix, iy, iw, ih);
        const char* hint = "B  Close";
        int tw = gfx_text_width(FONT_BODY, hint);
        gfx_text((SCREEN_W - tw) / 2, cy + ch - 48, FONT_BODY, hint, t->muted);
    }
}

static void busy_done(void) { g.busy = false; }

static void progress_cb(const char* label, uint64_t cur, uint64_t total)
{
    static uint64_t last = 0;
    uint64_t now = armGetSystemTick();
    if (now - last > armGetSystemTickFreq() / 8) {
        last = now;
        busy_draw(label, cur, total);
    }
}

static void http_progress_cb(uint64_t cur, uint64_t total)
{
    progress_cb("Downloading archive", cur, total);
}

static bool prompt_text(const char* header, const char* guide, const char* initial, char* out, size_t cap, bool password, int max_len)
{
    SwkbdConfig kbd;
    char tmp[512];
    memset(tmp, 0, sizeof tmp);
    if (swkbdCreate(&kbd, 0) != 0) return false;
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, header);
    if (guide && guide[0]) swkbdConfigSetGuideText(&kbd, guide);
    if (initial && initial[0]) swkbdConfigSetInitialText(&kbd, initial);
    if (password) swkbdConfigSetPasswordFlag(&kbd, 1);
    if (max_len > 0) swkbdConfigSetStringLenMax(&kbd, (u32)max_len);
    Result rc = swkbdShow(&kbd, tmp, sizeof tmp);
    swkbdClose(&kbd);
    if (R_FAILED(rc)) return false;
    sh_strcpy(out, cap, tmp);
    return true;
}

static void push_screen(Screen sc)
{
    if (g.stack_top < 8) g.stack[g.stack_top++] = g.screen;
    g.screen = sc;
}

static bool pop_screen(void)
{
    if (g.stack_top <= 0) return false;
    g.screen = g.stack[--g.stack_top];
    return true;
}

/* Load a title icon by title id: console ControlData first, then nx2-flow
 * cache, then icons fetched from the SaveHub server. */
static void load_icon_tid(const char* tid, Image* out)
{
    if (!tid || !tid[0] || out->px) return;
    NsApplicationControlData* acd = (NsApplicationControlData*)malloc(sizeof(NsApplicationControlData));
    if (acd) {
        u64 actual = 0;
        u64 id = strtoull(tid, NULL, 16);
        if (savefs_control_data(id, acd, &actual)) {
            u64 icon_len = actual > sizeof(NacpStruct) ? actual - sizeof(NacpStruct) : 0;
            if (icon_len > 0 && icon_len <= sizeof acd->icon) {
                gfx_image_load_mem(acd->icon, (int)icon_len, out, 96);
            }
        }
        free(acd);
    }
    if (!out->px) {
        char path[512];
        snprintf(path, sizeof path, "sdmc:/nx2-flow/cache/%s.jpg", tid);
        if (sh_file_exists(path)) gfx_image_load_file(path, out);
    }
    if (!out->px) {
        char path[512];
        snprintf(path, sizeof path, SH_CACHE "/icons/%s.jpg", tid);
        if (sh_file_exists(path)) gfx_image_load_file(path, out);
    }
}

static void title_icon(int idx)
{
    if (idx < 0 || idx >= g.title_count || g.title_icon_loaded[idx]) return;
    g.title_icon_loaded[idx] = true;
    load_icon_tid(g.titles[idx].id, &g.title_icons[idx]);
}

static void backup_icon(int idx)
{
    if (idx < 0 || idx >= g.backup_count || g.backup_icon_loaded[idx]) return;
    g.backup_icon_loaded[idx] = true;
    load_icon_tid(g.backups[idx].title_id, &g.backup_icons[idx]);
}

static int backups_for(const char* tid)
{
    int n = 0;
    for (int i = 0; i < g.backup_count; i++) {
        if (!strcasecmp(g.backups[i].title_id, tid)) n++;
    }
    return n;
}

static int find_title(const char* tid)
{
    for (int i = 0; i < g.title_count; i++) {
        if (!strcasecmp(g.titles[i].id, tid)) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* loading                                                                   */
/* ------------------------------------------------------------------------- */

static int active_profile_index(void);

static void refresh_stats(void)
{
    int n = api_fetch_stats(NULL);
    if (n >= 0) g.community_saves = n;
}

static void load_installed(void)
{
    if (g.title_count == 0) {
        g.title_count = savefs_titles(g.titles, 200);
        if (g.title_count < 0) g.title_count = 0;
        if (g.profile_count > 0) {
            int p = active_profile_index();
            for (int i = 0; i < g.title_count; i++) {
                if (g.titles[i].has_save) continue;
                char path[600];
                u64 id = strtoull(g.titles[i].id, NULL, 16);
                if (savefs_nx2flow_path(id, &g.profiles[p].uid, path, sizeof path) == 0) {
                    g.titles[i].has_save = true;
                    g.titles[i].save_size = savefs_dir_size(path, NULL);
                }
            }
        }
    }
    if (g.title_sel >= g.title_count) g.title_sel = g.title_count > 0 ? g.title_count - 1 : 0;
}

static void parse_tid_from_folder(const char* folder, char* out, size_t cap, char* name_out, size_t name_cap)
{
    const char* p = folder;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    char hex[20];
    int n = 0;
    while (n < 16 && ((p[n] >= '0' && p[n] <= '9') || (p[n] >= 'a' && p[n] <= 'f') || (p[n] >= 'A' && p[n] <= 'F'))) n++;
    if (n == 16) {
        memcpy(hex, p, 16); hex[16] = 0;
        for (int i = 0; i < 16; i++) hex[i] = (char)tolower((unsigned char)hex[i]);
        sh_strcpy(out, cap, hex);
        const char* rest = p + 16;
        while (*rest == ' ') rest++;
        if (name_out) sh_strcpy(name_out, name_cap, rest[0] ? rest : out);
    } else {
        sh_strcpy(out, cap, "0000000000000000");
        sh_strcpy(name_out, name_cap, folder);
    }
}

static bool digits_at(const char* p, int n)
{
    for (int i = 0; i < n; i++) if (p[i] < '0' || p[i] > '9') return false;
    return true;
}

/* Parse a YYYYMMDD-HHMMSS stamp from anywhere in a folder name. */
static long long backup_parse_time(const char* name)
{
    for (const char* p = name; *p; p++) {
        if (digits_at(p, 8) && p[8] == '-' && digits_at(p + 9, 6)) {
            int y = atoi((char[]){p[0], p[1], p[2], p[3], 0});
            int mo = atoi((char[]){p[4], p[5], 0});
            int d = atoi((char[]){p[6], p[7], 0});
            int hh = atoi((char[]){p[9], p[10], 0});
            int mm = atoi((char[]){p[11], p[12], 0});
            int ss = atoi((char[]){p[13], p[14], 0});
            if (y >= 2000 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31 &&
                hh <= 23 && mm <= 59 && ss <= 59) {
                struct tm tm;
                memset(&tm, 0, sizeof tm);
                tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d;
                tm.tm_hour = hh; tm.tm_min = mm; tm.tm_sec = ss;
                tm.tm_isdst = -1;
                time_t t = mktime(&tm);
                if (t > 0) return (long long)t;
            }
        }
    }
    return 0;
}

static const char* backup_game_name(const BackupEntry* b)
{
    int ti = find_title(b->title_id);
    if (ti >= 0 && g.titles[ti].name[0]) return g.titles[ti].name;
    if (b->game_name[0] && strcasecmp(b->game_name, b->title_id) != 0) return b->game_name;
    return b->title_id;
}

static void scan_backup_root(const char* root, bool external)
{
    DIR* td = opendir(root);
    if (!td) return;
    struct dirent* te;
    while ((te = readdir(td)) != NULL && g.backup_count < 160) {
        if (te->d_name[0] == '.') continue;
        char tpath[512];
        snprintf(tpath, sizeof tpath, "%s/%s", root, te->d_name);
        if (!sh_dir_exists(tpath)) continue;
        char tid[17], gname[128];
        parse_tid_from_folder(te->d_name, tid, sizeof tid, gname, sizeof gname);
        DIR* bd = opendir(tpath);
        if (!bd) continue;
        struct dirent* be;
        while ((be = readdir(bd)) != NULL && g.backup_count < 160) {
            if (be->d_name[0] == '.') continue;
            char bpath[600];
            snprintf(bpath, sizeof bpath, "%s/%s", tpath, be->d_name);
            if (!sh_dir_exists(bpath)) continue;
            BackupEntry* e = &g.backups[g.backup_count];
            memset(e, 0, sizeof *e);
            sh_strcpy(e->title_id, sizeof e->title_id, tid);
            sh_strcpy(e->game_name, sizeof e->game_name, gname);
            sh_strcpy(e->name, sizeof e->name, be->d_name);
            sh_strcpy(e->path, sizeof e->path, bpath);
            e->external = external;
            long long meta_created = 0;
            /* meta.json: game name, created_at, source */
            char mpath[640];
            snprintf(mpath, sizeof mpath, "%s/meta.json", bpath);
            FILE* mf = fopen(mpath, "rb");
            if (mf) {
                char buf[1024];
                size_t n = fread(buf, 1, sizeof buf - 1, mf);
                fclose(mf);
                buf[n] = 0;
                char gn[128] = "";
                if (sh_json_get_str(buf, "game_name", gn, sizeof gn) && gn[0] &&
                    (e->game_name[0] == 0 || !strcasecmp(e->game_name, e->title_id)))
                    sh_strcpy(e->game_name, sizeof e->game_name, gn);
                char src[32] = "";
                if (sh_json_get_str(buf, "source", src, sizeof src) && !strcasecmp(src, "nx2-flow"))
                    e->nx2flow = true;
                double ca = 0;
                if (sh_json_get_num(buf, "created_at", &ca) && ca > 0)
                    meta_created = (long long)ca;
            }
            int files = 0;
            e->size = savefs_dir_size(bpath, &files);
            if (files == 0) continue; /* skip empty dirs */
            long long ts = backup_parse_time(be->d_name);
            if (ts <= 0) ts = meta_created;
            if (ts <= 0) {
                struct stat st;
                if (stat(bpath, &st) == 0) ts = (long long)st.st_mtime;
            }
            e->created_at = ts;
            g.backup_count++;
        }
        closedir(bd);
    }
    closedir(td);
}

static int cmp_backup(const void* a, const void* b)
{
    const BackupEntry* x = (const BackupEntry*)a;
    const BackupEntry* y = (const BackupEntry*)b;
    return (y->created_at > x->created_at) ? 1 : (y->created_at < x->created_at ? -1 : 0);
}

static void load_backups(void)
{
    g.backup_count = 0;
    memset(g.backup_mark, 0, sizeof g.backup_mark);
    for (int i = 0; i < 160; i++) { gfx_image_free(&g.backup_icons[i]); g.backup_icon_loaded[i] = false; }
    sh_mkdir_p(SH_BACKUPS);
    scan_backup_root(SH_BACKUPS, false);
    scan_backup_root(SH_CP_BACKUPS, true);
    if (g.backup_count > 0) qsort(g.backups, (size_t)g.backup_count, sizeof(BackupEntry), cmp_backup);
    if (g.backup_sel >= g.backup_count) g.backup_sel = g.backup_count > 0 ? g.backup_count - 1 : 0;
}

static void load_downloads(void)
{
    g.download_count = 0;
    sh_mkdir_p(SH_DOWNLOADS);
    DIR* d = opendir(SH_DOWNLOADS);
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL && g.download_count < 80) {
        if (e->d_name[0] == '.') continue;
        size_t l = strlen(e->d_name);
        if (l < 4 || strcasecmp(e->d_name + l - 4, ".zip")) continue;
        DownloadEntry* de = &g.downloads[g.download_count];
        memset(de, 0, sizeof *de);
        snprintf(de->path, sizeof de->path, "%s/%s", SH_DOWNLOADS, e->d_name);
        struct stat st;
        if (stat(de->path, &st) != 0) continue;
        de->size = (uint64_t)st.st_size;
        sh_strcpy(de->name, sizeof de->name, e->d_name);
        if (sscanf(e->d_name, "save-%d-", &de->save_id) != 1) de->save_id = 0;
        g.download_count++;
    }
    closedir(d);
    if (g.download_sel >= g.download_count) g.download_sel = g.download_count > 0 ? g.download_count - 1 : 0;
}

static void load_games(const char* query)
{
    busy_draw("Loading community catalogue...", 0, 0);
    g.game_count = api_fetch_games(query, g.games, API_MAX_GAMES);
    if (g.game_count < 0) g.game_count = 0;
    for (int i = 0; i < API_MAX_GAMES; i++) { gfx_image_free(&g.game_icons[i]); g.game_icon_loaded[i] = false; }
    if (g.game_sel >= g.game_count) g.game_sel = g.game_count > 0 ? g.game_count - 1 : 0;
    busy_done();
}

static void load_saves(void)
{
    static const char* sorts[] = {"popular", "rating", "newest", "downloads"};
    const char* sort = sorts[g.save_sort_idx % 4];
    busy_draw("Loading saves...", 0, 0);
    reset_save_icons();
    g.save_count = api_fetch_saves(g.cur_tid, sort, g.save_query, g.saves, API_MAX_SAVES);
    if (g.save_count < 0) {
        g.save_count = 0;
        toast("Cannot reach SaveHub server. Check Settings -> Server URL.");
    }
    if (g.save_sel >= g.save_count) g.save_sel = g.save_count > 0 ? g.save_count - 1 : 0;
    busy_done();
}

static void reset_save_icons(void)
{
    for (int i = 0; i < API_MAX_SAVES; i++) { gfx_image_free(&g.save_icons[i]); g.save_icon_loaded[i] = false; }
}

static void game_icon(int idx)
{
    if (idx < 0 || idx >= g.game_count || g.game_icon_loaded[idx]) return;
    g.game_icon_loaded[idx] = true;
    char path[512];
    snprintf(path, sizeof path, SH_CACHE "/icons/%s.jpg", g.games[idx].title_id);
    if (!sh_file_exists(path)) {
        if (!g.games[idx].has_icon) { load_icon_tid(g.games[idx].title_id, &g.game_icons[idx]); return; }
        char api_path[128];
        snprintf(api_path, sizeof api_path, "/api/v1/games/%s/icon", g.games[idx].title_id);
        sh_mkdir_p(SH_CACHE "/icons");
        int st = 0;
        if (http_download(api_path, path, NULL, &st) != 0 || st != 200) {
            unlink(path);
            load_icon_tid(g.games[idx].title_id, &g.game_icons[idx]);
            return;
        }
    }
    if (!gfx_image_load_file(path, &g.game_icons[idx])) {
        unlink(path);
        load_icon_tid(g.games[idx].title_id, &g.game_icons[idx]);
    }
}

static void save_icon(int idx)
{
    if (idx < 0 || idx >= g.save_count || g.save_icon_loaded[idx]) return;
    g.save_icon_loaded[idx] = true;
    const char* tid = g.saves[idx].game_title_id;
    if (!tid[0]) return;
    char path[512];
    snprintf(path, sizeof path, SH_CACHE "/icons/%s.jpg", tid);
    if (!sh_file_exists(path)) {
        char api_path[128];
        snprintf(api_path, sizeof api_path, "/api/v1/games/%s/icon", tid);
        sh_mkdir_p(SH_CACHE "/icons");
        int st = 0;
        if (http_download(api_path, path, NULL, &st) != 0 || st != 200) {
            unlink(path);
            load_icon_tid(tid, &g.save_icons[idx]);
            return;
        }
    }
    if (!gfx_image_load_file(path, &g.save_icons[idx])) {
        unlink(path);
        load_icon_tid(tid, &g.save_icons[idx]);
    }
}

static BackupEntry* local_backup_at(const char* tid, int k)
{
    int n = 0;
    for (int i = 0; i < g.backup_count; i++) {
        if (!strcasecmp(g.backups[i].title_id, tid)) {
            if (n == k) return &g.backups[i];
            n++;
        }
    }
    return NULL;
}

static int active_profile_index(void)
{
    if (g_cfg.profile_uid[0]) {
        for (int i = 0; i < g.profile_count; i++) {
            char hex[40];
            savefs_uid_hex(&g.profiles[i].uid, hex, sizeof hex);
            if (!strcmp(hex, g_cfg.profile_uid)) return i;
        }
    }
    return 0;
}

typedef struct {
    int kind; /* 1 = standard installed save, 2 = nx2-flow local save */
    SaveSlot slot;
    char path[600];
    uint64_t size;
} LocalSaveEntry;

static int build_local_saves(const char* tid, int prof_idx, LocalSaveEntry* out, int max)
{
    int n = 0;
    if (!tid || !tid[0] || prof_idx < 0 || prof_idx >= g.profile_count || max <= 0) return 0;
    u64 app_id = strtoull(tid, NULL, 16);
    SaveSlot sl = savefs_find_save(app_id, &g.profiles[prof_idx].uid);
    if (sl.valid && n < max) {
        memset(&out[n], 0, sizeof out[n]);
        out[n].kind = 1;
        out[n].slot = sl;
        out[n].size = sl.size;
        n++;
    }
    char p[600];
    if (n < max && savefs_nx2flow_path(app_id, &g.profiles[prof_idx].uid, p, sizeof p) == 0) {
        memset(&out[n], 0, sizeof out[n]);
        out[n].kind = 2;
        sh_strcpy(out[n].path, sizeof out[n].path, p);
        out[n].size = savefs_dir_size(p, NULL);
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------------- */
/* drawing primitives / chrome                                               */
/* ------------------------------------------------------------------------- */

static void draw_sidebar(void)
{
    const Theme* t = &g.th;
    gfx_fill(0, 0, 256, SCREEN_H, t->panel);
    gfx_fill(255, 0, 1, SCREEN_H, t->stroke);
    /* logo mark */
    if (g.app_icon.px) {
        gfx_image_draw_round(&g.app_icon, 22, 24, 50, 50, 14);
    } else {
        gfx_rrect(24, 26, 46, 46, 14, t->accent);
        gfx_rrect(34, 36, 26, 26, 8, t->accent2);
        gfx_text(38, 36, FONT_HEAD, "S", RGBA(255, 255, 255, 255));
    }
    gfx_text(84, 28, FONT_HEAD, "SaveHub", t->text);
    gfx_text(84, 60, FONT_SMALL, "community save library", t->muted);

    static const char* labels[] = {"Home", "Installed Games", "Community Saves", "Trending Saves",
                                   "Recently Uploaded", "Local Backups", "Downloads", "Profile", "Settings"};
    static const char* glyphs[] = {"H", "I", "B", "T", "R", "L", "D", "P", "S"};
    for (int i = 0; i < 9; i++) {
        int y = 112 + i * 52;
        bool sel = (g.nav_sel == i);
        if (sel) {
            gfx_rrect(14, y, 226, 44, 12, g.nav_focus ? t->card_hi : t->card);
            if (g.nav_focus) gfx_fill(14, y + 10, 4, 24, t->accent);
        }
        gfx_rrect(26, y + 10, 24, 24, 7, sel ? t->accent : t->card_hi);
        gfx_text(32, y + 12, FONT_SMALL, glyphs[i], sel ? RGBA(255, 255, 255, 255) : t->muted);
        gfx_text_ellipsis(60, y + 10, 184, FONT_BODY, labels[i], sel ? t->text : t->muted);
    }
    /* footer connection status */
    int fy = SCREEN_H - 78;
    gfx_rrect(16, fy, 224, 60, 12, t->card);
    bool logged = g_cfg.token[0] != 0;
    gfx_fill(28, fy + 16, 8, 8, logged ? t->success : t->muted);
    gfx_text(44, fy + 10, FONT_SMALL, logged ? g_cfg.username : "Not connected", t->text);
    char srv[80];
    sh_strcpy(srv, sizeof srv, g_cfg.server);
    gfx_text_ellipsis(28, fy + 32, 200, FONT_SMALL,
                      cfg_server_is_default() ? "Community server" : srv, t->muted);
}

static void draw_header(const char* title, const char* subtitle)
{
    gfx_text(288, 30, FONT_HERO, title, g.th.text);
    if (subtitle && subtitle[0]) gfx_text(290, 88, FONT_BODY, subtitle, g.th.muted);
    gfx_fill(288, 120, 952, 1, g.th.stroke);
}

static void draw_pill(int x, int y, const char* text, uint32_t bg, uint32_t fg)
{
    int w = gfx_text_width(FONT_SMALL, text) + 20;
    gfx_rrect(x, y, w, 28, 14, bg);
    gfx_text(x + 10, y + 5, FONT_SMALL, text, fg);
}

static void draw_stars(int x, int y, double rating, uint32_t on, uint32_t off)
{
    char buf[8];
    for (int i = 1; i <= 5; i++) {
        bool filled = rating >= (double)i - 0.25;
        snprintf(buf, sizeof buf, "%s", filled ? "*" : ".");
        gfx_text(x + (i - 1) * 14, y - 6, FONT_HEAD, buf, filled ? on : off);
    }
}

static void draw_scrollbar(int x, int y, int h, int count, int visible, int scroll)
{
    if (count <= visible) return;
    int bar_h = h * visible / count;
    if (bar_h < 24) bar_h = 24;
    int max_scroll = count - visible;
    int bar_y = y + (h - bar_h) * (max_scroll > 0 ? scroll / max_scroll : 0);
    gfx_rrect(x, y, 6, h, 3, g.th.card_hi);
    gfx_rrect(x, bar_y, 6, bar_h, 3, g.th.accent);
}

static void draw_confirm_modal(void)
{
    if (!g.confirm_active) return;
    gfx_fill(0, 0, SCREEN_W, SCREEN_H, RGBA(0, 0, 0, 150));
    int w = 720, h = 260, x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2;
    gfx_rrect(x, y, w, h, 20, g.th.panel);
    gfx_rrect(x, y, w, 6, 3, g.th.danger);
    gfx_text(x + 32, y + 30, FONT_HEAD, "Please confirm", g.th.text);
    gfx_text_wrap(x + 32, y + 82, w - 64, FONT_BODY, g.confirm_msg, g.th.text, 3);
    draw_pill(x + 32, y + h - 64, "A  Confirm", g.th.danger, RGBA(255, 255, 255, 255));
    draw_pill(x + 210, y + h - 64, "B  Cancel", g.th.card_hi, g.th.text);
}

static void draw_toast(void)
{
    if (!g.toast[0]) return;
    if (armGetSystemTick() > g.toast_until) { g.toast[0] = 0; return; }
    int w = gfx_text_width(FONT_BODY, g.toast) + 56;
    if (w > 900) w = 900;
    int x = 288 + (952 - w) / 2;
    gfx_rrect(x, SCREEN_H - 92, w, 56, 16, g.th.card_hi);
    gfx_rrect(x, SCREEN_H - 92, 6, 56, 3, g.th.accent);
    gfx_text_ellipsis(x + 26, SCREEN_H - 76, w - 48, FONT_BODY, g.toast, g.th.text);
}

static void draw_busy_overlay(void)
{
    if (!g.busy) return;
    gfx_fill(0, 0, SCREEN_W, SCREEN_H, RGBA(5, 8, 14, 200));
    int w = 760, h = 220, x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2;
    gfx_rrect(x, y, w, h, 22, g.th.panel);
    gfx_text(x + 36, y + 34, FONT_HEAD, g.busy_label, g.th.text);
    int bx = x + 36, bw = w - 72;
    gfx_rrect(bx, y + 100, bw, 22, 11, g.th.card);
    int pct = g.prog_total > 0 ? (int)(g.prog_cur * 100 / g.prog_total) : 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (pct > 0) gfx_rrect(bx, y + 100, bw * pct / 100, 22, 11, g.th.accent);
    char line[128];
    if (g.prog_total > 0) {
        char a[32], b[32];
        sh_human_size(g.prog_cur, a, sizeof a);
        sh_human_size(g.prog_total, b, sizeof b);
        snprintf(line, sizeof line, "%s / %s  (%d%%)", a, b, pct);
    } else {
        sh_strcpy(line, sizeof line, "Please wait...");
    }
    gfx_text(x + 36, y + 140, FONT_BODY, line, g.th.muted);
}

/* ------------------------------------------------------------------------- */
/* screens                                                                   */
/* ------------------------------------------------------------------------- */

static void render_home(void)
{
    const Theme* t = &g.th;
    draw_header("Home", "Discover, share and restore game saves");
    /* hero */
    gfx_rrect(288, 142, 952, 156, 22, t->card);
    gfx_rrect(288, 142, 952, 4, 2, t->accent);
    if (g.app_icon.px) {
        gfx_image_draw_round(&g.app_icon, 310, 166, 64, 64, 16);
    } else {
        gfx_rrect(310, 166, 64, 64, 18, t->accent);
        gfx_text(329, 176, FONT_HERO, "S", RGBA(255, 255, 255, 255));
    }
    gfx_text(396, 164, FONT_HERO, "SaveHub", t->text);
    gfx_text(398, 226, FONT_BODY, "A community library for game saves. Back up, share, discover, restore.", t->muted);
    char stat[96], pill[96];
    if (g.community_saves >= 0)
        snprintf(pill, sizeof pill, "%d community save%s", g.community_saves, g.community_saves == 1 ? "" : "s");
    else
        sh_strcpy(pill, sizeof pill, "Community save library");
    draw_pill(398, 264, pill, t->card_hi, t->accent2);
    int px = 398 + gfx_text_width(FONT_SMALL, pill) + 32;
    snprintf(stat, sizeof stat, "%d installed titles", g.title_count);
    draw_pill(px, 264, stat, t->card_hi, t->text);
    px += gfx_text_width(FONT_SMALL, stat) + 32;
    snprintf(stat, sizeof stat, "%d local backups", g.backup_count);
    draw_pill(px, 264, stat, t->card_hi, t->text);

    static const char* titles[] = {"Installed Games", "Community Saves", "Trending Saves", "Recently Uploaded",
                                   "Local Backups", "Downloads", "Profile", "Settings"};
    static const char* descs[] = {"Your console library", "Community catalogue", "Popular right now", "Fresh from the community",
                                  "Backup & restore", "Downloaded archives", "Switch profile & username", "Server & appearance"};
    for (int i = 0; i < 8; i++) {
        int col = i % 4, row = i / 4;
        int x = 288 + col * 244, y = 320 + row * 150;
        bool sel = (g.home_sel == i);
        gfx_rrect(x, y, 228, 134, 18, sel ? t->card_hi : t->card);
        if (sel) {
            gfx_rrect(x, y, 228, 134, 18, t->accent);
            gfx_rrect(x + 3, y + 3, 222, 128, 15, sel ? t->card_hi : t->card);
        }
        gfx_rrect(x + 18, y + 16, 38, 38, 11, sel ? t->accent : t->card_hi);
        char gch[2] = { titles[i][0], 0 };
        gfx_text(x + 30, y + 22, FONT_BODY, gch, sel ? RGBA(255, 255, 255, 255) : t->muted);
        gfx_text_ellipsis(x + 18, y + 66, 192, FONT_BODY, titles[i], t->text);
        gfx_text_ellipsis(x + 18, y + 96, 192, FONT_SMALL, descs[i], t->muted);
    }
}

static void render_installed(void)
{
    const Theme* t = &g.th;
    char sub[160];
    snprintf(sub, sizeof sub, "%d installed titles  -  A: open game  -  Y: backup all saves", g.title_count);
    draw_header("Installed Games", sub);
    int y0 = 136, row_h = 88, visible = 6;
    if (g.title_count == 0) {
        gfx_text(300, 200, FONT_BODY, "No installed games found.", t->muted);
        return;
    }
    if (g.title_sel < g.title_scroll) g.title_scroll = g.title_sel;
    if (g.title_sel >= g.title_scroll + visible) g.title_scroll = g.title_sel - visible + 1;
    for (int i = 0; i < visible; i++) {
        int idx = g.title_scroll + i;
        if (idx >= g.title_count) break;
        int y = y0 + i * (row_h + 8);
        bool sel = (idx == g.title_sel);
        gfx_rrect(288, y, 952, row_h, 18, sel ? t->card_hi : t->card);
        if (sel) gfx_fill(288, y + 14, 4, row_h - 28, t->accent);
        title_icon(idx);
        int ix = 312;
        if (g.title_icons[idx].px) gfx_image_draw_round(&g.title_icons[idx], ix, y + 10, 68, 68, 14);
        else {
            gfx_rrect(ix, y + 10, 68, 68, 14, t->card_hi);
            char init[2] = { g.titles[idx].name[0] ? g.titles[idx].name[0] : '?', 0 };
            gfx_text(ix + 22, y + 26, FONT_HEAD, init, t->accent);
        }
        gfx_text_ellipsis(ix + 86, y + 12, 600, FONT_BODY, g.titles[idx].name, t->text);
        char line[160];
        snprintf(line, sizeof line, "%s  v%s", g.titles[idx].id, g.titles[idx].version[0] ? g.titles[idx].version : "-");
        gfx_text(ix + 86, y + 46, FONT_SMALL, line, t->muted);
        int bcount = backups_for(g.titles[idx].id);
        char btxt[64];
        snprintf(btxt, sizeof btxt, "%d backup%s", bcount, bcount == 1 ? "" : "s");
        draw_pill(1040, y + 16, btxt, t->card, t->accent2);
        if (g.titles[idx].has_save) draw_pill(1040, y + 48, "save data", t->card, t->success);
        else draw_pill(1040, y + 48, "no save yet", t->card, t->muted);
    }
    draw_scrollbar(1248, y0, visible * (row_h + 8), g.title_count, visible, g.title_scroll);
}

static void render_browse(void)
{
    const Theme* t = &g.th;
    char sub[160];
    snprintf(sub, sizeof sub, "%d community games  -  A: open  -  ZL: search%s%s", g.game_count,
             g.game_query[0] ? "  -  query: " : "", g.game_query);
    draw_header("Community Saves", sub);
    int y0 = 136, row_h = 74, visible = 7;
    if (g.game_count == 0) {
        gfx_text(300, 200, FONT_BODY, "No community games yet. Share the first save from Installed Games.", t->muted);
        return;
    }
    if (g.game_sel < g.game_scroll) g.game_scroll = g.game_sel;
    if (g.game_sel >= g.game_scroll + visible) g.game_scroll = g.game_sel - visible + 1;
    for (int i = 0; i < visible; i++) {
        int idx = g.game_scroll + i;
        if (idx >= g.game_count) break;
        int y = y0 + i * (row_h + 8);
        bool sel = (idx == g.game_sel);
        gfx_rrect(288, y, 952, row_h, 16, sel ? t->card_hi : t->card);
        if (sel) gfx_fill(288, y + 12, 4, row_h - 24, t->accent);
        int ix = 306;
        game_icon(idx);
        if (g.game_icons[idx].px) gfx_image_draw_round(&g.game_icons[idx], ix, y + 8, 58, 58, 14);
        else {
            gfx_rrect(ix, y + 8, 58, 58, 14, t->card_hi);
            char init[2] = { g.games[idx].name[0] ? g.games[idx].name[0] : '?', 0 };
            gfx_text(ix + 18, y + 20, FONT_HEAD, init, t->accent);
        }
        gfx_text_ellipsis(ix + 74, y + 8, 520, FONT_BODY, g.games[idx].name, t->text);
        gfx_text(ix + 74, y + 40, FONT_SMALL, g.games[idx].title_id, t->muted);
        char cc[64];
        snprintf(cc, sizeof cc, "%d saves", g.games[idx].save_count);
        draw_pill(1040, y + 22, cc, t->card, t->accent2);
    }
    draw_scrollbar(1248, y0, visible * (row_h + 8), g.game_count, visible, g.game_scroll);
}

static void render_feed(bool trending)
{
    const Theme* t = &g.th;
    draw_header(trending ? "Trending Saves" : "Your Recent Uploads",
                trending ? "A: view details and restore  -  saves from every game in the community"
                         : "A: view details and restore  -  X: delete upload");
    int y0 = 136, row_h = 96, visible = 5;
    if (g.save_count == 0) {
        gfx_text(300, 200, FONT_BODY, trending ? "No saves in the feed yet." : "You have not uploaded any saves yet.", t->muted);
        return;
    }
    if (g.save_sel < g.save_scroll) g.save_scroll = g.save_sel;
    if (g.save_sel >= g.save_scroll + visible) g.save_scroll = g.save_sel - visible + 1;
    for (int i = 0; i < visible; i++) {
        int idx = g.save_scroll + i;
        if (idx >= g.save_count) break;
        const ApiSave* s = &g.saves[idx];
        int y = y0 + i * (row_h + 8);
        bool sel = (idx == g.save_sel);
        save_icon(idx);
        gfx_rrect(288, y, 952, row_h, 18, sel ? t->card_hi : t->card);
        if (sel) gfx_fill(288, y + 14, 4, row_h - 28, t->accent);
        int ix = 308;
        if (g.save_icons[idx].px) gfx_image_draw_round(&g.save_icons[idx], ix, y + 16, 64, 64, 14);
        else {
            gfx_rrect(ix, y + 16, 64, 64, 14, t->card_hi);
            char init[2] = { g.saves[idx].game_name[0] ? g.saves[idx].game_name[0] : '?', 0 };
            gfx_text(ix + 20, y + 28, FONT_HEAD, init, t->accent);
        }
        int tx = ix + 80;
        gfx_text_ellipsis(tx, y + 12, 520, FONT_BODY, s->title, t->text);
        char line[220];
        snprintf(line, sizeof line, "%s  -  by %s", s->game_name[0] ? s->game_name : s->game_title_id, s->uploader);
        gfx_text_ellipsis(tx, y + 42, 600, FONT_SMALL, line, t->muted);
        char sz[32];
        sh_human_size((uint64_t)s->file_size, sz, sizeof sz);
        char meta[160];
        snprintf(meta, sizeof meta, "%s  -  %d downloads", sz, s->downloads);
        gfx_text(tx, y + 66, FONT_SMALL, meta, t->muted);
        char rt[32];
        snprintf(rt, sizeof rt, "%.1f", s->rating);
        gfx_text(1120, y + 14, FONT_HEAD, rt, t->warn);
        draw_stars(1060, y + 52, s->rating, t->warn, t->stroke);
    }
    draw_scrollbar(1248, y0, visible * (row_h + 8), g.save_count, visible, g.save_scroll);
}

static void render_game_community(void)
{
    const Theme* t = &g.th;
    static const char* sorts[] = {"Popular", "Top Rated", "Newest", "Most Downloaded"};
    char sub[220];
    snprintf(sub, sizeof sub, "%d community save%s  -  A: details  -  X: sort  -  Y: search",
             g.save_count, g.save_count == 1 ? "" : "s");
    draw_header(g.cur_name[0] ? g.cur_name : g.cur_tid, sub);

    gfx_fill(300, 138, 8, 8, t->accent2);
    gfx_text(318, 130, FONT_SMALL, "COMMUNITY SAVES", t->text);
    char hint[280];
    snprintf(hint, sizeof hint, "sort: %s (X)  -  Y: search%s%s", sorts[g.save_sort_idx % 4],
             g.save_query[0] ? "  -  query: " : "", g.save_query);
    gfx_text_ellipsis(760, 130, 460, FONT_SMALL, hint, t->muted);

    int y0 = 156, row_h = 96, visible = 5;
    if (g.save_count == 0) {
        gfx_rrect(288, y0, 952, row_h, 16, t->card);
        gfx_text(316, y0 + 34, FONT_SMALL, "No community saves for this game yet.", t->muted);
        return;
    }
    if (g.gpage_sel >= g.save_count) g.gpage_sel = g.save_count - 1;
    if (g.gpage_sel < 0) g.gpage_sel = 0;
    if (g.gpage_sel < g.save_scroll) g.save_scroll = g.gpage_sel;
    if (g.gpage_sel >= g.save_scroll + visible) g.save_scroll = g.gpage_sel - visible + 1;
    for (int i = 0; i < visible; i++) {
        int idx = g.save_scroll + i;
        if (idx >= g.save_count) break;
        const ApiSave* s = &g.saves[idx];
        int y = y0 + i * (row_h + 8);
        bool sel = (idx == g.gpage_sel);
        save_icon(idx);
        gfx_rrect(288, y, 952, row_h, 16, sel ? t->card_hi : t->card);
        if (sel) gfx_fill(288, y + 12, 4, row_h - 24, t->accent2);
        int ix = 306;
        if (g.save_icons[idx].px) gfx_image_draw_round(&g.save_icons[idx], ix, y + 16, 64, 64, 14);
        else {
            gfx_rrect(ix, y + 16, 64, 64, 14, t->card_hi);
            char init[2] = { s->game_name[0] ? s->game_name[0] : '?', 0 };
            gfx_text(ix + 20, y + 28, FONT_HEAD, init, t->accent);
        }
        int tx = ix + 80;
        gfx_text_ellipsis(tx, y + 12, 520, FONT_BODY, s->title, t->text);
        char line[240];
        snprintf(line, sizeof line, "by %s  -  %s", s->uploader, s->game_version[0] ? s->game_version : "any version");
        gfx_text_ellipsis(tx, y + 42, 560, FONT_SMALL, line, t->muted);
        char sz[32];
        sh_human_size((uint64_t)s->file_size, sz, sizeof sz);
        char meta[200];
        snprintf(meta, sizeof meta, "%s  -  %d downloads  -  rating %.1f (%d)", sz, s->downloads, s->rating, s->rating_count);
        gfx_text_ellipsis(tx, y + 68, 580, FONT_SMALL, meta, t->muted);
        draw_stars(1120, y + 68, s->rating, t->warn, t->stroke);
    }
    draw_scrollbar(1248, y0, visible * (row_h + 8), g.save_count, visible, g.save_scroll);
}

static void render_game(void)
{
    const Theme* t = &g.th;
    if (g.game_community_only) { render_game_community(); return; }
    static const char* sorts[] = {"Popular", "Top Rated", "Newest", "Most Downloaded"};
    int cur_prof = active_profile_index();
    LocalSaveEntry local[2];
    int local_count = build_local_saves(g.cur_tid, cur_prof, local, 2);
    int local_rows = local_count > 0 ? local_count : 1;
    int lb_count = backups_for(g.cur_tid);
    int cur_total = local_rows + lb_count + g.save_count;
    if (g.gpage_sel >= cur_total) g.gpage_sel = cur_total - 1;
    if (g.gpage_sel < 0) g.gpage_sel = 0;
    char sub[220];
    snprintf(sub, sizeof sub, "%d local save%s  -  %d backup%s  -  %d community save%s  -  Up/Down: select",
             local_count, local_count == 1 ? "" : "s",
             lb_count, lb_count == 1 ? "" : "s", g.save_count, g.save_count == 1 ? "" : "s");
    draw_header(g.cur_name[0] ? g.cur_name : g.cur_tid, sub);

    /* ---- Local saves (installed save data and/or nx2-flow save data) ---- */
    bool sec0 = (g.gpage_sel < local_rows);
    gfx_fill(300, 138, 8, 8, sec0 ? t->accent : t->stroke);
    gfx_text(318, 130, FONT_SMALL, "LOCAL SAVES", sec0 ? t->text : t->muted);
    gfx_text(760, 130, FONT_SMALL, "A: backup now  -  Y: upload", t->muted);
    int lrow_h = 64, ly0 = 150;
    for (int i = 0; i < local_rows; i++) {
        int y = ly0 + i * (lrow_h + 6);
        bool sel = (g.gpage_sel == i);
        gfx_rrect(288, y, 952, lrow_h, 16, sel ? t->card_hi : t->card);
        if (sel) gfx_fill(288, y + 12, 4, lrow_h - 24, t->accent);
        char nm[64];
        sh_strcpy(nm, sizeof nm, g.profile_count > 0 ? g.profiles[cur_prof].nickname : "Console");
        char line[220];
        if (i < local_count) {
            LocalSaveEntry* e = &local[i];
            char sz[32];
            sh_human_size(e->size, sz, sizeof sz);
            snprintf(line, sizeof line, "Current save  -  %s  -  %s", nm, sz);
            gfx_text_ellipsis(312, y + 8, 560, FONT_BODY, line, t->text);
            gfx_text_ellipsis(312, y + 36, 560, FONT_SMALL,
                              e->kind == 2 ? "nx2-flow local save on this console. A: backup now  -  Y: upload"
                                           : "Live save data on this console. A: backup now  -  Y: upload",
                              t->muted);
            draw_pill(1040, y + 18, "current save", t->card, t->success);
            if (e->kind == 2) {
                int nw = gfx_text_width(FONT_SMALL, "nx2-flow") + 20;
                draw_pill(1040 - nw - 8, y + 18, "nx2-flow", RGBA(125, 211, 252, 255), RGBA(8, 47, 73, 255));
            }
        } else {
            snprintf(line, sizeof line, "Current save  -  no save data");
            gfx_text_ellipsis(312, y + 8, 620, FONT_BODY, line, t->muted);
            snprintf(line, sizeof line, "No save data for %s. Launch the game once first.", nm);
            gfx_text_ellipsis(312, y + 36, 620, FONT_SMALL, line, t->muted);
            draw_pill(1040, y + 18, "no save yet", t->card, t->muted);
        }
    }

    /* ---- Backups ---- */
    int by_hdr = ly0 + local_rows * (lrow_h + 6) + 8;
    int by0 = by_hdr + 22;
    int brow_h = 64;
    int bvisible = local_rows > 1 ? 1 : 2;
    bool sec1 = (g.gpage_sel >= local_rows && g.gpage_sel < local_rows + lb_count);
    gfx_fill(300, by_hdr + 8, 8, 8, sec1 ? t->accent : t->stroke);
    gfx_text(318, by_hdr, FONT_SMALL, "BACKUPS", sec1 ? t->text : t->muted);
    gfx_text(760, by_hdr, FONT_SMALL, "A: restore  -  Y: upload", t->muted);
    if (lb_count == 0) {
        gfx_rrect(288, by0, 952, brow_h, 16, t->card);
        gfx_text(316, by0 + 22, FONT_SMALL, "No local backups yet. Press A on Current save to make one.", t->muted);
    } else {
        int bsel = g.gpage_sel - local_rows;
        if (sec1) {
            if (bsel < g.lb_scroll) g.lb_scroll = bsel;
            if (bsel >= g.lb_scroll + bvisible) g.lb_scroll = bsel - bvisible + 1;
        }
        for (int i = 0; i < bvisible; i++) {
            int idx = g.lb_scroll + i;
            BackupEntry* b = local_backup_at(g.cur_tid, idx);
            if (!b) break;
            int y = by0 + i * (brow_h + 6);
            bool sel = sec1 && idx == bsel;
            gfx_rrect(288, y, 952, brow_h, 16, sel ? t->card_hi : t->card);
            if (sel) gfx_fill(288, y + 12, 4, brow_h - 24, t->accent);
            char bdate[32];
            sh_time_str(b->created_at, bdate, sizeof bdate);
            gfx_text_ellipsis(312, y + 6, 580, FONT_BODY, bdate, t->text);
            char sz[32];
            sh_human_size(b->size, sz, sizeof sz);
            char meta[160];
            snprintf(meta, sizeof meta, "%s  -  %s", sz, b->external ? "Checkpoint" : "SaveHub backup");
            gfx_text(312, y + 34, FONT_SMALL, meta, t->muted);
            draw_pill(1040, y + 14, "A Restore", t->card, t->accent2);
        }
        draw_scrollbar(1248, by0, bvisible * (brow_h + 6), lb_count, bvisible, g.lb_scroll);
    }

    /* ---- Community saves ---- */
    int cy_hdr = by0 + bvisible * (brow_h + 6) + 12;
    int y0 = cy_hdr + 22, row_h = 76, visible = 3;
    bool sec2 = (g.gpage_sel >= local_rows + lb_count);
    gfx_fill(300, cy_hdr + 8, 8, 8, sec2 ? t->accent2 : t->stroke);
    gfx_text(318, cy_hdr, FONT_SMALL, "COMMUNITY SAVES", sec2 ? t->text : t->muted);
    char hint[220];
    snprintf(hint, sizeof hint, "sort: %s (X)  -  Y: search%s%s", sorts[g.save_sort_idx % 4],
             g.save_query[0] ? "  -  query: " : "", g.save_query);
    gfx_text_ellipsis(760, cy_hdr, 460, FONT_SMALL, hint, t->muted);
    if (g.save_count == 0) {
        gfx_rrect(288, y0, 952, row_h, 16, t->card);
        gfx_text(316, y0 + 26, FONT_SMALL, "No community saves for this game yet. Upload yours from Local Saves or Backups (Y).", t->muted);
    } else {
        int ssel = g.gpage_sel - (local_rows + lb_count);
        if (sec2) {
            if (ssel < g.save_scroll) g.save_scroll = ssel;
            if (ssel >= g.save_scroll + visible) g.save_scroll = ssel - visible + 1;
        }
        for (int i = 0; i < visible; i++) {
            int idx = g.save_scroll + i;
            if (idx >= g.save_count) break;
            const ApiSave* s = &g.saves[idx];
            int y = y0 + i * (row_h + 8);
            bool sel = sec2 && idx == ssel;
            save_icon(idx);
            gfx_rrect(288, y, 952, row_h, 16, sel ? t->card_hi : t->card);
            if (sel) gfx_fill(288, y + 12, 4, row_h - 24, t->accent2);
            int ix = 306;
            if (g.save_icons[idx].px) gfx_image_draw_round(&g.save_icons[idx], ix, y + 12, 52, 52, 12);
            else {
                gfx_rrect(ix, y + 12, 52, 52, 12, t->card_hi);
                char init[2] = { s->game_name[0] ? s->game_name[0] : '?', 0 };
                gfx_text(ix + 16, y + 22, FONT_HEAD, init, t->accent);
            }
            int tx = ix + 64;
            gfx_text_ellipsis(tx, y + 6, 600, FONT_BODY, s->title, t->text);
            char line[240];
            snprintf(line, sizeof line, "by %s  -  %s", s->uploader, s->game_version[0] ? s->game_version : "any version");
            gfx_text_ellipsis(tx, y + 30, 560, FONT_SMALL, line, t->muted);
            char sz[32];
            sh_human_size((uint64_t)s->file_size, sz, sizeof sz);
            char meta[200];
            snprintf(meta, sizeof meta, "%s  -  %d downloads  -  rating %.1f (%d)", sz, s->downloads, s->rating, s->rating_count);
            gfx_text_ellipsis(tx, y + 52, 580, FONT_SMALL, meta, t->muted);
            draw_stars(1120, y + 52, s->rating, t->warn, t->stroke);
        }
        draw_scrollbar(1248, y0, visible * (row_h + 8), g.save_count, visible, g.save_scroll);
    }
}

static void render_save(void)
{
    const Theme* t = &g.th;
    if (g.save_count == 0 || g.save_sel >= g.save_count) { draw_header("Save", "No save selected"); return; }
    const ApiSave* s = &g.saves[g.save_sel];
    draw_header(s->title, s->game_name[0] ? s->game_name : s->game_title_id);
    int x = 300, y = 140, w = 928;
    gfx_rrect(288, y, 952, 470, 20, t->card);
    char line[512];
    snprintf(line, sizeof line, "by %s   -   uploaded %lld", s->uploader, s->created_at);
    gfx_text(x, y + 22, FONT_BODY, line, t->accent2);
    gfx_text_wrap(x, y + 60, w, FONT_BODY, s->description[0] ? s->description : "(no description)", t->text, 4);
    int ly = y + 170;
    snprintf(line, sizeof line, "Version: %s", s->game_version[0] ? s->game_version : "any");
    gfx_text(x, ly, FONT_SMALL, line, t->muted); ly += 28;
    snprintf(line, sizeof line, "Required DLC: %s", s->dlc[0] ? s->dlc : "none");
    gfx_text(x, ly, FONT_SMALL, line, t->muted); ly += 28;
    snprintf(line, sizeof line, "Compatibility: %s", s->compat[0] ? s->compat : "not specified");
    gfx_text_ellipsis(x, ly, 500, FONT_SMALL, line, t->muted); ly += 28;
    char sz[32];
    sh_human_size((uint64_t)s->file_size, sz, sizeof sz);
    snprintf(line, sizeof line, "Archive: %s  -  %d files  -  %d downloads", sz, s->file_count, s->downloads);
    gfx_text(x, ly, FONT_SMALL, line, t->muted); ly += 28;
    snprintf(line, sizeof line, "Rating: %.1f / 5  (%d ratings)", s->rating, s->rating_count);
    gfx_text(x, ly, FONT_SMALL, line, t->warn); ly += 28;
    if (s->tags[0]) {
        snprintf(line, sizeof line, "Tags: %s", s->tags);
        gfx_text_ellipsis(x, ly, w, FONT_SMALL, line, t->accent2); ly += 28;
    }
    snprintf(line, sizeof line, "SHA-256: %.32s...", s->sha256);
    gfx_text(x, ly, FONT_SMALL, line, t->muted);
    /* action bar */
    draw_pill(288, 630, "A  Download & Restore", t->accent, RGBA(255, 255, 255, 255));
    draw_pill(580, 630, "X  Rate", t->card_hi, t->text);
    draw_pill(700, 630, "Y  Report", t->card_hi, t->text);
    draw_pill(820, 630, "B  Back", t->card_hi, t->text);
}

static void render_backups(void)
{
    const Theme* t = &g.th;
    char sub[200];
    if (g.backup_select) {
        int marked = 0;
        for (int i = 0; i < g.backup_count; i++) if (g.backup_mark[i]) marked++;
        snprintf(sub, sizeof sub, "%d marked  -  A mark/unmark  X mark all/clear  Y delete marked  ZR restore marked  B done",
                 marked);
    } else {
        snprintf(sub, sizeof sub, "%d local backups  -  A restore  X rename  Y delete  ZR share  Minus select",
                 g.backup_count);
    }
    draw_header("Local Backups", sub);
    int y0 = 136, row_h = 78, visible = 6;
    if (g.backup_count == 0) {
        gfx_text(300, 200, FONT_BODY, "No local backups yet. Back up a game save from Installed Games (Y).", t->muted);
        return;
    }
    if (g.backup_sel < g.backup_scroll) g.backup_scroll = g.backup_sel;
    if (g.backup_sel >= g.backup_scroll + visible) g.backup_scroll = g.backup_sel - visible + 1;
    for (int i = 0; i < visible; i++) {
        int idx = g.backup_scroll + i;
        if (idx >= g.backup_count) break;
        const BackupEntry* b = &g.backups[idx];
        int y = y0 + i * (row_h + 8);
        bool sel = (idx == g.backup_sel);
        bool marked = g.backup_select && g.backup_mark[idx];
        gfx_rrect(288, y, 952, row_h, 16, sel ? t->card_hi : (marked ? t->panel : t->card));
        if (sel) gfx_fill(288, y + 12, 4, row_h - 24, t->accent);
        backup_icon(idx);
        int ti = find_title(b->title_id);
        int ix = 306;
        if (g.backup_select) {
            gfx_rrect(ix, y + 25, 28, 28, 7, marked ? t->accent : t->card_hi);
            if (marked) gfx_rrect(ix + 7, y + 32, 14, 14, 3, RGBA(255, 255, 255, 255));
            ix += 36;
        }
        if (g.backup_icons[idx].px) gfx_image_draw_round(&g.backup_icons[idx], ix, y + 8, 58, 58, 12);
        else if (ti >= 0 && g.title_icons[ti].px) gfx_image_draw_round(&g.title_icons[ti], ix, y + 8, 58, 58, 12);
        else {
            gfx_rrect(ix, y + 8, 58, 58, 12, t->card_hi);
            gfx_text(ix + 18, y + 18, FONT_HEAD, "B", t->accent);
        }
        gfx_text_ellipsis(ix + 74, y + 8, 480, FONT_BODY, backup_game_name(b), t->text);
        char date[32];
        sh_time_str(b->created_at, date, sizeof date);
        char sz[32];
        sh_human_size(b->size, sz, sizeof sz);
        char line[220];
        snprintf(line, sizeof line, "%s  %s  %s", b->title_id, date, sz);
        gfx_text_ellipsis(ix + 74, y + 40, 470, FONT_SMALL, line, t->muted);
        if (b->external)
            draw_pill(1100, y + 24, "Checkpoint", t->card, t->accent2);
        if (b->nx2flow)
            draw_pill(1040, y + 24, "LayeredFS", RGBA(125, 211, 252, 255), RGBA(8, 47, 73, 255));
        else
            draw_pill(1040, y + 24, "SysNAND", t->card, t->success);
    }
    draw_scrollbar(1248, y0, visible * (row_h + 8), g.backup_count, visible, g.backup_scroll);
}

static void draw_autodel_toggle(int y)
{
    const Theme* t = &g.th;
    gfx_rrect(288, y, 952, 62, 16, t->card);
    gfx_rrect(312, y + 18, 26, 26, 6, g_cfg.auto_delete_dl ? t->accent : t->card_hi);
    if (g_cfg.auto_delete_dl) gfx_rrect(318, y + 24, 14, 14, 3, RGBA(255, 255, 255, 255));
    gfx_text(352, y + 16, FONT_BODY, "Auto-delete archive after restoring from it", t->text);
    draw_pill(1010, y + 15, "Y  Toggle", t->card_hi, t->accent2);
}

static void render_downloads(void)
{
    const Theme* t = &g.th;
    char sub[160];
    snprintf(sub, sizeof sub, "%d downloaded archives  -  A restore  X delete  Y auto-delete", g.download_count);
    draw_header("Downloads", sub);
    if (g.download_count == 0) {
        gfx_text(300, 200, FONT_BODY, "No downloaded saves yet. Download one from a game library.", t->muted);
        draw_autodel_toggle(600);
        return;
    }
    int y0 = 160, row_h = 78, visible = 5;
    for (int i = 0; i < visible && i < g.download_count; i++) {
        int idx = i;
        const DownloadEntry* d = &g.downloads[idx];
        int y = y0 + i * (row_h + 8);
        bool sel = (idx == g.download_sel);
        gfx_rrect(288, y, 952, row_h, 16, sel ? t->card_hi : t->card);
        if (sel) gfx_fill(288, y + 12, 4, row_h - 24, t->accent);
        gfx_text_ellipsis(310, y + 10, 760, FONT_BODY, d->name, t->text);
        char sz[32];
        sh_human_size(d->size, sz, sizeof sz);
        gfx_text(310, y + 40, FONT_SMALL, sz, t->muted);
    }
    draw_autodel_toggle(600);
}

static bool profile_key_get(const char* uid, char* out, size_t cap)
{
    const char* p = g_cfg.profile_keys;
    size_t ul = strlen(uid);
    while (p && *p) {
        const char* end = strchr(p, '|');
        if (!end) end = p + strlen(p);
        const char* eq = memchr(p, '=', (size_t)(end - p));
        if (eq && (size_t)(eq - p) == ul && !strncmp(p, uid, ul)) {
            size_t kl = (size_t)(end - (eq + 1));
            if (kl >= cap) kl = cap - 1;
            memcpy(out, eq + 1, kl);
            out[kl] = 0;
            return out[0] != 0;
        }
        p = *end ? end + 1 : end;
    }
    return false;
}

static void profile_key_put(const char* uid, const char* key)
{
    char buf[1024];
    size_t o = 0;
    const char* p = g_cfg.profile_keys;
    size_t ul = strlen(uid);
    buf[0] = 0;
    while (p && *p) {
        const char* end = strchr(p, '|');
        if (!end) end = p + strlen(p);
        const char* eq = memchr(p, '=', (size_t)(end - p));
        bool same = eq && (size_t)(eq - p) == ul && !strncmp(p, uid, ul);
        size_t len = (size_t)(end - p);
        if (!same && o + len + 2 < sizeof buf) {
            memcpy(buf + o, p, len);
            o += len;
            buf[o++] = '|';
        }
        p = *end ? end + 1 : end;
    }
    if (o + ul + strlen(key) + 3 < sizeof buf) {
        memcpy(buf + o, uid, ul); o += ul;
        buf[o++] = '=';
        size_t kl = strlen(key);
        memcpy(buf + o, key, kl); o += kl;
        buf[o++] = '|';
    }
    buf[o] = 0;
    sh_strcpy(g_cfg.profile_keys, sizeof g_cfg.profile_keys, buf);
}

static void profile_gen_key(char* out, size_t cap)
{
    uint8_t b[32];
    randomGet(b, sizeof b);
    static const char* hx = "0123456789abcdef";
    size_t o = 0;
    for (size_t i = 0; i < sizeof b && o + 2 < cap; i++) {
        out[o++] = hx[b[i] >> 4];
        out[o++] = hx[b[i] & 15];
    }
    out[o] = 0;
}

static void active_profile_info(char* uid_hex, size_t cap, char* nick, size_t ncap)
{
    uid_hex[0] = 0;
    sh_strcpy(nick, ncap, "Player");
    if (g.profile_count <= 0) return;
    int idx = -1;
    AccountUid last;
    memset(&last, 0, sizeof last);
    if (R_SUCCEEDED(accountGetLastOpenedUser(&last))) {
        for (int i = 0; i < g.profile_count; i++) {
            if (memcmp(&g.profiles[i].uid, &last, sizeof last) == 0) { idx = i; break; }
        }
    }
    if (idx < 0) idx = 0;
    savefs_uid_hex(&g.profiles[idx].uid, uid_hex, cap);
    sh_strcpy(nick, ncap, g.profiles[idx].nickname);
}

/* Write the current account token to /switch/SaveHub/account.token so another
 * console can use the same SaveHub account/username. */
static void profile_export_token(void)
{
    if (!g_cfg.token[0]) { toast("Not connected to SaveHub."); return; }
    sh_mkdir_p(SH_ROOT);
    char es[512], et[256], eu[128], ed[128];
    sh_json_escape(g_cfg.server, es, sizeof es);
    sh_json_escape(g_cfg.token, et, sizeof et);
    sh_json_escape(g_cfg.username, eu, sizeof eu);
    sh_json_escape(g_cfg.display_name, ed, sizeof ed);
    FILE* f = fopen(SH_ACCOUNT_FILE, "wb");
    if (!f) { toast("Could not write account.token"); return; }
    fprintf(f, "{\n  \"server\": \"%s\",\n  \"username\": \"%s\",\n  \"display_name\": \"%s\",\n  \"token\": \"%s\"\n}\n",
            es, eu, ed, et);
    fclose(f);
    g_cfg.account_linked = 1;
    cfg_save();
    sh_log("account token exported user=%s", g_cfg.username);
    toast("Link file saved: /switch/SaveHub/account.token");
}

/* Import /switch/SaveHub/account.token and validate it with the server. */
static int profile_import_token(bool quiet)
{
    if (!sh_file_exists(SH_ACCOUNT_FILE)) {
        if (!quiet) toast("No account.token file found.");
        return -1;
    }
    FILE* f = fopen(SH_ACCOUNT_FILE, "rb");
    if (!f) { if (!quiet) toast("Could not read account.token"); return -1; }
    char buf[2048];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    char tok[160] = "", uname[64] = "";
    sh_json_get_str(buf, "token", tok, sizeof tok);
    sh_json_get_str(buf, "username", uname, sizeof uname);
    if (!tok[0]) {
        if (!quiet) toast("account.token is invalid.");
        return -1;
    }
    char oldtok[160];
    sh_strcpy(oldtok, sizeof oldtok, g_cfg.token);
    sh_strcpy(g_cfg.token, sizeof g_cfg.token, tok);
    ApiAuthResult r;
    int rc = api_get_me(&r);
    if (rc != 0) {
        sh_strcpy(g_cfg.token, sizeof g_cfg.token, oldtok);
        sh_log("account token import failed: %s", r.error);
        if (!quiet) toast(r.error[0] ? r.error : "Account token is invalid or expired.");
        return -1;
    }
    sh_strcpy(g_cfg.username, sizeof g_cfg.username, r.username[0] ? r.username : uname);
    sh_strcpy(g_cfg.display_name, sizeof g_cfg.display_name, r.display_name);
    g_cfg.account_linked = 1;
    cfg_save();
    sh_log("account token linked user=%s", g_cfg.username);
    if (!quiet) {
        char msg[128];
        snprintf(msg, sizeof msg, "Linked to @%s", g_cfg.username);
        toast(msg);
    }
    return 0;
}

/* Device-key account per Switch profile. Creates one automatically on first use.
 * If account.token is present, that linked account is used instead. */
static int profile_ensure(bool show_busy)
{
    if (g.profile_count <= 0) return -1;
    char uid[40], nick[64];
    active_profile_info(uid, sizeof uid, nick, sizeof nick);
    if (!uid[0]) return -1;
    if (strcmp(g_cfg.profile_uid, uid) != 0) {
        /* switched Switch profile: cached per-profile account belongs to previous profile,
         * unless this console is linked to a shared account via account.token */
        sh_strcpy(g_cfg.profile_uid, sizeof g_cfg.profile_uid, uid);
        sh_strcpy(g_cfg.profile_name, sizeof g_cfg.profile_name, nick);
        if (!g_cfg.account_linked)
            g_cfg.token[0] = g_cfg.username[0] = g_cfg.display_name[0] = 0;
    } else {
        sh_strcpy(g_cfg.profile_name, sizeof g_cfg.profile_name, nick);
    }
    if (sh_file_exists(SH_ACCOUNT_FILE)) {
        if (show_busy) busy_draw("Connecting SaveHub profile...", 0, 0);
        int irc = profile_import_token(true);
        if (show_busy) busy_done();
        if (irc == 0) return 0;
    }
    if (g_cfg.token[0]) {
        if (show_busy) busy_draw("Connecting SaveHub profile...", 0, 0);
        ApiAuthResult vr;
        int vrc = api_get_me(&vr);
        if (show_busy) busy_done();
        if (vrc == 0) {
            sh_strcpy(g_cfg.username, sizeof g_cfg.username, vr.username[0] ? vr.username : g_cfg.username);
            sh_strcpy(g_cfg.display_name, sizeof g_cfg.display_name, vr.display_name);
            cfg_save();
            sh_log("profile_ensure reused user=%s token_len=%d", g_cfg.username, (int)strlen(g_cfg.token));
            return 0;
        }
        g_cfg.token[0] = 0;
        if (!g_cfg.account_linked) g_cfg.username[0] = g_cfg.display_name[0] = 0;
    }
    char key[80];
    if (!profile_key_get(uid, key, sizeof key)) {
        profile_gen_key(key, sizeof key);
        profile_key_put(uid, key);
    }
    sh_strcpy(g_cfg.device_key, sizeof g_cfg.device_key, key);
    cfg_save();
    if (show_busy) busy_draw("Connecting SaveHub profile...", 0, 0);
    ApiAuthResult r;
    int rc = api_device_auth(key, nick, &r);
    if (show_busy) busy_done();
    if (rc == 0) {
        sh_strcpy(g_cfg.token, sizeof g_cfg.token, r.token);
        sh_strcpy(g_cfg.username, sizeof g_cfg.username, r.username);
        sh_strcpy(g_cfg.display_name, sizeof g_cfg.display_name, r.display_name);
        g_cfg.account_linked = 0;
        cfg_save();
        sh_log("profile_ensure ok user=%s token_len=%d", g_cfg.username, (int)strlen(g_cfg.token));
        return 0;
    }
    sh_log("profile_ensure failed err=%s", r.error);
    return -1;
}

static void profile_edit_username(void)
{
    if (!g_cfg.token[0]) {
        toast("SaveHub account not connected. Check the server URL in Settings.");
        return;
    }
    char user[64] = "";
    sh_strcpy(user, sizeof user, g_cfg.username);
    if (!prompt_text("SaveHub username", "3-32 chars: letters digits _ . -", g_cfg.username, user, sizeof user, false, 32)) return;
    sh_trim(user);
    if (!user[0] || strcmp(user, g_cfg.username) == 0) return;
    busy_draw("Updating username...", 0, 0);
    ApiAuthResult r;
    int rc = api_update_me(user, NULL, &r);
    busy_done();
    if (rc == 0) {
        sh_strcpy(g_cfg.username, sizeof g_cfg.username, r.username[0] ? r.username : user);
        cfg_save();
        toast("Username updated.");
    } else {
        toast(r.error[0] ? r.error : "Could not update username.");
    }
}

static void profile_load_avatar(void)
{
    if (g.avatar_tried && strcmp(g.avatar_uid, g_cfg.profile_uid) == 0) return;
    g.avatar_tried = true;
    gfx_image_free(&g.avatar);
    sh_strcpy(g.avatar_uid, sizeof g.avatar_uid, g_cfg.profile_uid);
    AccountUid uid;
    memset(&uid, 0, sizeof uid);
    bool found = false;
    for (int i = 0; i < g.profile_count; i++) {
        char hex[40];
        savefs_uid_hex(&g.profiles[i].uid, hex, sizeof hex);
        if (!strcmp(hex, g_cfg.profile_uid)) { uid = g.profiles[i].uid; found = true; break; }
    }
    if (!found) return;
    AccountProfile prof;
    if (R_FAILED(accountGetProfile(&prof, uid))) return;
    u32 img_size = 0;
    if (R_SUCCEEDED(accountProfileGetImageSize(&prof, &img_size)) && img_size > 0 && img_size <= 1024 * 1024) {
        uint8_t* buf = (uint8_t*)malloc(img_size);
        u32 actual = 0;
        if (buf && R_SUCCEEDED(accountProfileLoadImage(&prof, buf, img_size, &actual)) && actual > 0) {
            gfx_image_load_mem(buf, (int)actual, &g.avatar, 0);
        }
        free(buf);
    }
    accountProfileClose(&prof);
}

static void render_profile(void)
{
    const Theme* t = &g.th;
    draw_header("Profile", "Your Switch profile and SaveHub identity");
    int y = 150;
    gfx_rrect(288, y, 952, 288, 20, t->card);
    const char* nick = g_cfg.profile_name[0] ? g_cfg.profile_name : "Switch player";
    profile_load_avatar();
    if (g.avatar.px) {
        gfx_image_draw_round(&g.avatar, 318, y + 30, 96, 96, 48);
    } else {
        gfx_rrect(318, y + 30, 96, 96, 28, t->accent);
        char init[2] = { nick[0] ? (char)toupper((unsigned char)nick[0]) : 'P', 0 };
        gfx_text(348, y + 44, FONT_HERO, init, RGBA(255, 255, 255, 255));
    }
    gfx_text_ellipsis(440, y + 30, 760, FONT_HEAD, nick, t->text);
    gfx_text(440, y + 70, FONT_SMALL, "Switch profile  -  linked automatically, no sign-in needed", t->muted);
    if (g_cfg.token[0]) {
        char line[128];
        snprintf(line, sizeof line, "@%s", g_cfg.username);
        gfx_text_ellipsis(440, y + 104, 760, FONT_BODY, line, t->accent2);
        draw_pill(318, y + 148, "A  Edit username", t->accent, RGBA(255, 255, 255, 255));
        draw_pill(560, y + 148, "X  Export link", t->card_hi, t->accent2);
        draw_pill(746, y + 148, "Y  Import link", t->card_hi, t->accent2);
        gfx_text(318, y + 196, FONT_SMALL, "Link file: /switch/SaveHub/account.token", t->muted);
        gfx_text(318, y + 222, FONT_SMALL, g_cfg.account_linked
                     ? "Linked account: same username on every console."
                     : "Copy account.token to another console to share this account.", t->muted);
    } else {
        gfx_text(440, y + 104, FONT_BODY, "Not connected", t->warn);
        gfx_text(318, y + 152, FONT_SMALL, "Cannot reach the SaveHub server. Check Settings -> Server URL.", t->muted);
        draw_pill(318, y + 184, "Y  Retry connection", t->card_hi, t->accent2);
    }
    gfx_rrect(288, y + 300, 952, 84, 18, t->card);
    gfx_text(318, y + 318, FONT_SMALL, "Server", t->muted);
    gfx_text_ellipsis(318, y + 344, 880, FONT_SMALL,
                      cfg_server_is_default() ? "Community server (built-in)" : g_cfg.server, t->text);
}

static void settings_row(int y, const char* title, const char* value, bool sel,
                         const char* action, const Theme* t)
{
    gfx_rrect(288, y, 952, 88, 18, sel ? t->card_hi : t->card);
    if (sel) gfx_fill(288, y + 14, 4, 60, t->accent);
    gfx_text(312, y + 16, FONT_BODY, title, t->text);
    gfx_text_ellipsis(312, y + 48, 740, FONT_SMALL, value, sel ? t->text : t->muted);
    if (sel) draw_pill(1120, y + 28, action, t->card, t->accent2);
}

static void render_settings(void)
{
    const Theme* t = &g.th;
    draw_header("Settings", "Server connection and appearance");
    int y = 150;
    static const char* sorts[] = {"popular", "rating", "newest", "downloads"};
    char sortval[32];
    snprintf(sortval, sizeof sortval, "%s", sorts[g.save_sort_idx % 4]);
    settings_row(y, "Server URL",
                 cfg_server_is_default() ? "Community server (built-in)" : g_cfg.server,
                 g.settings_sel == 0, "A  Edit", t);
    y += 104;
    settings_row(y, "Theme", g_cfg.theme == 0 ? "Dark" : "Light",
                 g.settings_sel == 1, "A  Toggle", t);
    y += 104;
    settings_row(y, "Default save sorting", sortval,
                 g.settings_sel == 2, "A  Cycle", t);
    y += 104;
    gfx_rrect(288, y, 952, 88, 18, t->card);
    gfx_text(312, y + 16, FONT_BODY, "Local browser access", t->text);
    char weburl[96];
    if (webui_get_url(weburl, sizeof weburl)) {
        char line2[160];
        snprintf(line2, sizeof line2, "%s", weburl);
        gfx_text_ellipsis(312, y + 48, 760, FONT_SMALL, line2, t->accent2);
    } else {
        gfx_text(312, y + 48, FONT_SMALL, "Connect to Wi-Fi to manage saves from a PC browser", t->muted);
    }
    draw_pill(1050, y + 28, "Port 42069", t->card_hi, t->accent2);
    y += 104;
    gfx_rrect(288, y, 952, 88, 18, t->card);
    gfx_text(312, y + 16, FONT_BODY, "About SaveHub", t->text);
    char line[192];
    snprintf(line, sizeof line, "Version %s  -  community save library for Switch 2 homebrew", SH_VERSION);
    gfx_text(312, y + 48, FONT_SMALL, line, t->muted);
}

static void render_upload(void)
{
    const Theme* t = &g.th;
    if (g.up_step == 0) {
        draw_header("Share a Save", "Choose the console profile whose save you want to back up");
        int y0 = 150;
        for (int i = 0; i < g.profile_count && i < 6; i++) {
            int y = y0 + i * 84;
            bool sel = (i == g.up_profile_idx);
            gfx_rrect(288, y, 952, 72, 16, sel ? t->card_hi : t->card);
            if (sel) gfx_fill(288, y + 12, 4, 48, t->accent);
            gfx_text(316, y + 14, FONT_BODY, g.profiles[i].nickname, t->text);
            char uid[40];
            savefs_uid_hex(&g.profiles[i].uid, uid, sizeof uid);
            gfx_text(316, y + 42, FONT_SMALL, uid, t->muted);
        }
    } else if (g.up_step == 2) {
        draw_header("Share a Save", "Describe your save, then upload it to the community");
        gfx_rrect(288, 142, 952, 104, 20, t->card);
        gfx_text_ellipsis(316, 160, 880, FONT_HEAD, g.up_name, t->text);
        char line[640];
        snprintf(line, sizeof line, "Title: %s", g.up_title[0] ? g.up_title : g.up_name);
        gfx_text_ellipsis(316, 204, 880, FONT_SMALL, line, t->muted);

        int y = 266;
        /* Description field */
        bool f0 = (g.up_focus == 0);
        gfx_rrect(288, y, 952, 100, 18, f0 ? t->card_hi : t->card);
        if (f0) gfx_fill(288, y + 14, 4, 72, t->accent);
        gfx_text(316, y + 14, FONT_SMALL, "Description", t->muted);
        gfx_text_ellipsis(316, y + 42, 760, FONT_BODY, g.up_desc[0] ? g.up_desc : "Not set - press A to add a description", g.up_desc[0] ? t->text : t->muted);
        draw_pill(1130, y + 30, "A  Edit", t->card, t->accent2);
        y += 116;
        /* Tags field */
        bool f1 = (g.up_focus == 1);
        gfx_rrect(288, y, 952, 100, 18, f1 ? t->card_hi : t->card);
        if (f1) gfx_fill(288, y + 14, 4, 72, t->accent);
        gfx_text(316, y + 14, FONT_SMALL, "Tags", t->muted);
        gfx_text_ellipsis(316, y + 42, 760, FONT_BODY, g.up_tags[0] ? g.up_tags : "Not set - press A to add tags", g.up_tags[0] ? t->text : t->muted);
        draw_pill(1130, y + 30, "A  Edit", t->card, t->accent2);
        y += 116;
        /* Upload button */
        bool f2 = (g.up_focus == 2);
        if (f2) gfx_rrect(282, y - 6, 964, 84, 22, t->accent);
        gfx_rrect(288, y, 952, 72, 18, f2 ? t->accent : t->card_hi);
        gfx_text(330, y + 22, FONT_BODY, "A  Upload to SaveHub", f2 ? RGBA(255, 255, 255, 255) : t->text);
        gfx_text_ellipsis(720, y + 24, 500, FONT_SMALL, "Progress shows while the archive uploads", t->muted);

        if (g_cfg.token[0]) {
            snprintf(line, sizeof line, "Uploading as @%s. Personal console identifiers are not included.", g_cfg.username);
            gfx_text(316, 590, FONT_SMALL, line, t->success);
        } else {
            gfx_text(316, 590, FONT_SMALL, "SaveHub account not connected. Check the server URL in Settings.", t->danger);
        }
        draw_pill(288, 630, "Up/Down  Select field", t->card_hi, t->muted);
        draw_pill(560, 630, "B  Back", t->card_hi, t->text);
    } else if (g.up_step == 3) {
        /* legacy review step (unused) */
        draw_header("Share a Save", "Review before uploading");
    } else {
        draw_header("Share a Save", g.up_step == 4 ? (g.rs_ok ? "Upload complete" : "Upload failed") : "Share a Save");
        int env_y = 180;
        gfx_rrect(288, 150, 952, 220, 20, t->card);
        gfx_text_wrap(316, env_y, 880, FONT_BODY, g.up_msg, g.rs_ok ? t->success : t->danger, 5);
        draw_pill(288, 410, "A  OK", t->accent, RGBA(255, 255, 255, 255));
    }
}

static void render_restore(void)
{
    const Theme* t = &g.th;
    if (g.rs_step == 1) {
        draw_header("Restore Save", g.rs_title);
        gfx_rrect(288, 146, 952, 420, 20, t->card);
        int x = 316, y = 170;
        char line[640];
        gfx_text(x, y, FONT_BODY, g.rs_name[0] ? g.rs_name : g.rs_tid, t->text); y += 36;
        snprintf(line, sizeof line, "Source: %s", g.rs_mode == 0 ? "community archive" : (g.rs_mode == 1 ? "local backup" : "downloaded archive"));
        gfx_text(x, y, FONT_SMALL, line, t->muted); y += 28;
        snprintf(line, sizeof line, "Profile: %s", g.profiles[g.rs_profile_idx].nickname);
        gfx_text(x, y, FONT_SMALL, line, t->muted); y += 40;
        gfx_text(x, y, FONT_SMALL, "Destination", t->muted); y += 30;
        static const char* tdests[] = {"Auto", "SysNAND", "nx2-flow"};
        int tx = x;
        for (int i = 0; i < 3; i++) {
            bool on = (g.rs_target == i);
            draw_pill(tx, y, tdests[i], on ? t->accent : t->card_hi, on ? RGBA(255, 255, 255, 255) : t->text);
            tx += gfx_text_width(FONT_SMALL, tdests[i]) + 44;
        }
        y += 44;
        snprintf(line, sizeof line, "SysNAND save: %s    nx2-flow save: %s",
                 g.rs_has_nand ? "found" : "none", g.rs_has_nx2 ? "found" : "none");
        gfx_text(x, y, FONT_SMALL, line, t->muted); y += 28;
        gfx_text(x, y, FONT_SMALL, "Left/Right: change destination  -  Auto uses SysNAND if it has a save, otherwise nx2-flow", t->accent2); y += 36;
        if (g.rs_mode != 1) {
            gfx_rrect(x, y + 4, 26, 26, 6, g_cfg.auto_delete_dl ? t->accent : t->card_hi);
            if (g_cfg.auto_delete_dl) gfx_rrect(x + 6, y + 10, 14, 14, 3, RGBA(255, 255, 255, 255));
            snprintf(line, sizeof line, "Auto-delete downloaded archive after restore%s", g_cfg.auto_delete_dl ? " (on)" : " (off)");
            gfx_text(x + 40, y, FONT_BODY, line, t->text);
            draw_pill(x + 520, y - 4, "X  Toggle", t->card_hi, t->accent2);
            y += 40;
        }
        gfx_text(x, y, FONT_BODY, "The current save is backed up first. Nothing is overwritten until you confirm.", t->text); y += 36;
        gfx_text(x, y, FONT_BODY, "A: Continue    B: Cancel", t->accent2);
        draw_pill(288, 610, "A  Continue", t->accent, RGBA(255, 255, 255, 255));
        draw_pill(500, 610, "B  Cancel", t->card_hi, t->text);
    } else if (g.rs_step == 2) {
        draw_header("Restore Save", "Working...");
        gfx_text(316, 200, FONT_BODY, g.rs_msg, t->text);
    } else {
        draw_header("Restore Save", g.rs_ok ? "Restore complete" : "Restore failed");
        gfx_rrect(288, 146, 952, 420, 20, t->card);
        gfx_rrect(288, 146, 952, 6, 3, g.rs_ok ? t->success : t->danger);
        gfx_text(316, 176, FONT_HEAD, g.rs_ok ? "Save restored and verified" : "Operation did not complete", g.rs_ok ? t->success : t->danger);
        gfx_text_wrap(316, 232, 880, FONT_BODY, g.rs_msg, t->text, 5);
        if (!g.rs_ok && g.rs_backup_made) {
            char line[600];
            snprintf(line, sizeof line, "Original save preserved at: %s", g.rs_backup);
            gfx_text_wrap(316, 380, 880, FONT_SMALL, line, t->accent2, 3);
        }
        draw_pill(288, 610, "A  Done", t->accent, RGBA(255, 255, 255, 255));
    }
}

static void draw_all(void)
{
    static bool first_log = true;
    theme_set(g_cfg.theme);
    gfx_fill(0, 0, SCREEN_W, SCREEN_H, g.th.bg);
    if (first_log) sh_log("draw_all: bg");
    draw_sidebar();
    if (first_log) sh_log("draw_all: sidebar");
    switch (g.screen) {
        case SC_HOME: render_home(); break;
        case SC_INSTALLED: render_installed(); break;
        case SC_BROWSE: render_browse(); break;
        case SC_TRENDING: render_feed(true); break;
        case SC_RECENT: render_feed(false); break;
        case SC_GAME: render_game(); break;
        case SC_SAVE: render_save(); break;
        case SC_BACKUPS: render_backups(); break;
        case SC_DOWNLOADS: render_downloads(); break;
        case SC_PROFILE: render_profile(); break;
        case SC_SETTINGS: render_settings(); break;
        case SC_UPLOAD: render_upload(); break;
        case SC_RESTORE: render_restore(); break;
    }
    if (first_log) { sh_log("draw_all: screen=%d", (int)g.screen); first_log = false; }
    draw_confirm_modal();
    draw_toast();
    draw_busy_overlay();
    if (g.egg_active) draw_egg();
}

/* ------------------------------------------------------------------------- */
/* actions and flows                                                         */
/* ------------------------------------------------------------------------- */

static void open_game_library(const char* tid, const char* name, bool community_only)
{
    sh_strcpy(g.cur_tid, sizeof g.cur_tid, tid);
    sh_strcpy(g.cur_name, sizeof g.cur_name, name ? name : tid);
    g.game_community_only = community_only;
    g.save_sel = 0; g.save_scroll = 0; g.save_query[0] = 0;
    g.game_section = 0; g.gpage_sel = 0; g.lb_sel = 0; g.lb_scroll = 0;
    push_screen(SC_GAME);
    load_saves();
}

static bool make_backup_for_title(int title_idx, int profile_idx, int source, char* out_dir, size_t cap)
{
    TitleEntry* te = &g.titles[title_idx];
    u64 app_id = strtoull(te->id, NULL, 16);
    SaveSlot slot;
    memset(&slot, 0, sizeof slot);
    char nx2path[600] = "";
    int kind = 0; /* 1 standard, 2 nx2-flow */
    if (source == 2) {
        if (savefs_nx2flow_path(app_id, &g.profiles[profile_idx].uid, nx2path, sizeof nx2path) == 0) kind = 2;
    } else {
        slot = savefs_find_save(app_id, &g.profiles[profile_idx].uid);
        if (slot.valid) kind = 1;
        else if (source == 0 &&
                 savefs_nx2flow_path(app_id, &g.profiles[profile_idx].uid, nx2path, sizeof nx2path) == 0) kind = 2;
    }
    if (kind == 0) {
        snprintf(g.rs_msg, sizeof g.rs_msg, "No save data found for %s. Launch the game once first.", te->name);
        return false;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[32];
    strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", &tm);
    char dir[512];
    snprintf(dir, sizeof dir, SH_BACKUPS "/%s/%s", te->id, ts);
    busy_draw("Backing up save data...", 0, 0);
    int rc = kind == 2 ? savefs_nx2flow_backup(app_id, &g.profiles[profile_idx].uid, dir, progress_cb)
                       : savefs_backup(&slot, dir, progress_cb);
    busy_done();
    if (rc != 0) {
        snprintf(g.rs_msg, sizeof g.rs_msg, "Backup failed (code %d).", rc);
        return false;
    }
    /* metadata file */
    char mpath[600];
    snprintf(mpath, sizeof mpath, "%s/meta.json", dir);
    FILE* f = fopen(mpath, "wb");
    if (f) {
        char en[256];
        sh_json_escape(te->name, en, sizeof en);
        fprintf(f, "{\"game_title_id\":\"%s\",\"game_name\":\"%s\",\"profile\":\"%s\",\"created_at\":%lld,\"source\":\"%s\"}",
                te->id, en, g.profiles[profile_idx].nickname, (long long)sh_now(),
                kind == 2 ? "nx2-flow" : "savehub");
        fclose(f);
    }
    sh_strcpy(out_dir, cap, dir);
    load_backups();
    return true;
}

static void backup_all_saves(void)
{
    if (g.profile_count == 0) { toast("No console profiles found."); return; }
    int prof = active_profile_index();
    if (prof < 0 || prof >= g.profile_count) prof = 0;
    int ok = 0, skipped = 0, failed = 0;
    for (int i = 0; i < g.title_count; i++) {
        char line[160];
        snprintf(line, sizeof line, "Backing up all saves... %d/%d", i + 1, g.title_count);
        busy_draw(line, 0, 0);
        char dir[512];
        g.rs_msg[0] = 0;
        if (make_backup_for_title(i, prof, 0, dir, sizeof dir)) {
            ok++;
        } else if (strstr(g.rs_msg, "No save data found")) {
            skipped++;
        } else {
            failed++;
        }
    }
    busy_done();
    load_backups();
    char msg[160];
    snprintf(msg, sizeof msg, "Backup all complete: %d backed up, %d no save, %d failed.", ok, skipped, failed);
    toast(msg);
}

static void start_restore_common(int mode, const char* tid, const char* name, const char* title, const char* uploader,
                                 const char* sha, int save_id, const char* src)
{
    memset(&g.rs_slot, 0, sizeof g.rs_slot);
    g.rs_mode = mode;
    g.rs_step = 1;
    g.rs_ok = false;
    g.rs_backup_made = false;
    g.rs_backup[0] = 0;
    g.rs_msg[0] = 0;
    sh_strcpy(g.rs_tid, sizeof g.rs_tid, tid ? tid : "");
    sh_strcpy(g.rs_name, sizeof g.rs_name, name ? name : "");
    sh_strcpy(g.rs_title, sizeof g.rs_title, title ? title : "");
    sh_strcpy(g.rs_uploader, sizeof g.rs_uploader, uploader ? uploader : "");
    sh_strcpy(g.rs_sha, sizeof g.rs_sha, sha ? sha : "");
    sh_strcpy(g.rs_src, sizeof g.rs_src, src ? src : "");
    g.rs_save_id = save_id;
    g.rs_profile_idx = active_profile_index();
    if (g.rs_profile_idx < 0 || g.rs_profile_idx >= g.profile_count) g.rs_profile_idx = 0;
    g.rs_target = 0;
    g.rs_has_nand = false;
    g.rs_has_nx2 = false;
    if (g.profile_count > 0 && g.rs_profile_idx < g.profile_count) {
        u64 app_id = strtoull(g.rs_tid, NULL, 16);
        SaveSlot sl = savefs_find_save(app_id, &g.profiles[g.rs_profile_idx].uid);
        g.rs_has_nand = sl.valid;
        char pth[600];
        g.rs_has_nx2 = (savefs_nx2flow_dest(app_id, &g.profiles[g.rs_profile_idx].uid, pth, sizeof pth, false) == 0);
    }
    push_screen(SC_RESTORE);
}

static void restore_execute(void)
{
    g.rs_step = 2;
    g.rs_ok = false;
    char msg[400] = "";
    /* 1. prepare source directory (extract archive for community/downloads) */
    const char* src_dir = NULL;
    if (g.rs_mode == 1) {
        src_dir = g.rs_src;
    } else {
        snprintf(g.rs_zip, sizeof g.rs_zip, SH_STAGING "/%s/archive.zip", g.rs_tid);
        snprintf(g.rs_extract, sizeof g.rs_extract, SH_STAGING "/%s/extract", g.rs_tid);
        char sdir[512];
        snprintf(sdir, sizeof sdir, SH_STAGING "/%s", g.rs_tid);
        sh_rm_rf(sdir);
        sh_mkdir_p(sdir);
        if (g.rs_mode == 2) {
            if (sh_copy_file(g.rs_src, g.rs_zip) != 0) { snprintf(msg, sizeof msg, "Could not copy archive to staging."); goto done; }
        } else {
            int status = 0;
            if (api_download_save(g.rs_save_id, g.rs_zip, http_progress_cb) != 0 || status != 0) {
                snprintf(msg, sizeof msg, "Download failed. Check your connection and try again.");
                goto done;
            }
        }
        /* verify sha256 if known */
        char actual[65];
        uint64_t sz = 0;
        if (sha256_file(g.rs_zip, actual, &sz) != 0) { snprintf(msg, sizeof msg, "Cannot read downloaded archive."); goto done; }
        if (g.rs_sha[0] && strcasecmp(actual, g.rs_sha) != 0) {
            snprintf(msg, sizeof msg, "Archive checksum mismatch. Download was corrupted or tampered with; nothing was restored.");
            goto done;
        }
        g.rs_sha[0] = 0;
        sh_strcpy(g.rs_sha, sizeof g.rs_sha, actual);
        busy_draw("Validating archive structure...", 0, 0);
        ZipStats zs;
        if (zip_extract_safe(g.rs_zip, g.rs_extract, &zs) != 0) {
            busy_done();
            snprintf(msg, sizeof msg, "Archive rejected: %s", zs.error[0] ? zs.error : "unsafe or corrupt contents");
            goto done;
        }
        busy_done();
        /* save a copy in Downloads (best effort, avoid duplicate) */
        char dl_name[256];
        sh_sanitize_name(g.rs_title, dl_name, sizeof dl_name);
        char dl_path[512];
        snprintf(dl_path, sizeof dl_path, SH_DOWNLOADS "/save-%d-%s.zip", g.rs_save_id, dl_name);
        sh_mkdir_p(SH_DOWNLOADS);
        if (!g_cfg.auto_delete_dl && !sh_file_exists(dl_path)) sh_copy_file(g.rs_zip, dl_path);
        load_downloads();
        src_dir = g.rs_extract;
    }

    /* 2. pick destination: SysNAND save slot or nx2-flow save folder */
    u64 app_id = strtoull(g.rs_tid, NULL, 16);
    SaveSlot slot = savefs_find_save(app_id, &g.profiles[g.rs_profile_idx].uid);
    g.rs_slot = slot;
    int target = g.rs_target;
    if (target == 0) {
        if (slot.valid) target = 1;
        else if (g.rs_has_nx2) target = 2;
    }
    if (target == 0) {
        snprintf(msg, sizeof msg, "No existing save data found for this game/profile. Launch the game once to create save data, then try again.");
        goto done;
    }
    bool target_nx2 = (target == 2);
    char nx2path[600] = "";
    bool nx2_has_prev = false;
    if (target_nx2) {
        if (savefs_nx2flow_dest(app_id, &g.profiles[g.rs_profile_idx].uid, nx2path, sizeof nx2path, true) != 0) {
            snprintf(msg, sizeof msg, "nx2-flow save folder not found for this game. Launch it through nx2-flow once, then try again.");
            goto done;
        }
        if (savefs_nx2flow_path(app_id, &g.profiles[g.rs_profile_idx].uid, nx2path, sizeof nx2path) == 0) nx2_has_prev = true;
    } else if (!slot.valid) {
        snprintf(msg, sizeof msg, "No SysNAND save data found for this game/profile. Launch the game on the console once, then try again.");
        goto done;
    }

    /* 3. backup current save */
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[32];
    strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", &tm);
    snprintf(g.rs_backup, sizeof g.rs_backup, SH_BACKUPS "/%s/pre-restore-%s", g.rs_tid, ts);
    if (!target_nx2) {
        busy_draw("Backing up current save...", 0, 0);
        if (savefs_backup(&slot, g.rs_backup, progress_cb) != 0) {
            busy_done();
            snprintf(msg, sizeof msg, "Could not back up the current save. Restore aborted; nothing was changed.");
            goto done;
        }
        g.rs_backup_made = true;
        busy_done();
    } else if (nx2_has_prev) {
        busy_draw("Backing up current save...", 0, 0);
        if (savefs_nx2flow_backup(app_id, &g.profiles[g.rs_profile_idx].uid, g.rs_backup, progress_cb) != 0) {
            busy_done();
            snprintf(msg, sizeof msg, "Could not back up the current save. Restore aborted; nothing was changed.");
            goto done;
        }
        g.rs_backup_made = true;
        busy_done();
    } else {
        g.rs_backup[0] = 0;
    }

    /* 4. restore */
    busy_draw("Restoring save data...", 0, 0);
    int rc = target_nx2 ? savefs_nx2flow_restore(app_id, &g.profiles[g.rs_profile_idx].uid, src_dir, progress_cb)
                        : savefs_restore(&slot, src_dir, progress_cb);
    busy_done();
    if (rc != 0) {
        snprintf(msg, sizeof msg, "Restore failed (code %d). Original save backup preserved.", rc);
        goto done;
    }

    /* 5. verify restored files */
    busy_draw("Verifying restored files...", 0, 0);
    int mism = 0;
    int vrc = target_nx2 ? savefs_nx2flow_verify(app_id, &g.profiles[g.rs_profile_idx].uid, src_dir, &mism, progress_cb)
                         : savefs_verify(&slot, src_dir, &mism, progress_cb);
    busy_done();
    if (vrc != 0 || mism != 0) {
        snprintf(msg, sizeof msg, "Verification failed (%d file%s differ). Original save backup preserved.", mism, mism == 1 ? "" : "s");
        goto done;
    }
    g.rs_ok = true;
    bool auto_deleted = false;
    if (g_cfg.auto_delete_dl) {
        if (g.rs_mode == 0) auto_deleted = true;
        if (g.rs_mode == 2 && g.rs_src[0]) {
            if (unlink(g.rs_src) == 0) auto_deleted = true;
            g.rs_src[0] = 0;
            load_downloads();
        }
    }
    /* compute count for message */
    {
        int files = 0;
        savefs_dir_size(src_dir, &files);
        const char* dest_label = target_nx2 ? "nx2-flow" : "SysNAND";
        if (g.rs_backup_made)
            snprintf(msg, sizeof msg, "%d file%s restored and verified to %s. Previous save preserved at %s%s",
                     files, files == 1 ? "" : "s", dest_label, g.rs_backup,
                     auto_deleted ? ". Downloaded archive deleted." : "");
        else
            snprintf(msg, sizeof msg, "%d file%s restored and verified to %s.%s",
                     files, files == 1 ? "" : "s", dest_label,
                     auto_deleted ? " Downloaded archive deleted." : "");
    }
done:
    sh_strcpy(g.rs_msg, sizeof g.rs_msg, msg);
    g.rs_step = 3;
    load_backups();
}

static void upload_begin(int title_idx, int source)
{
    g.up_title_idx = title_idx;
    g.up_profile_idx = active_profile_index();
    g.up_source = source;
    g.up_focus = 0;
    g.up_msg[0] = 0;
    g.up_title[0] = g.up_desc[0] = g.up_tags[0] = 0;
    sh_strcpy(g.up_tid, sizeof g.up_tid, g.titles[title_idx].id);
    sh_strcpy(g.up_name, sizeof g.up_name, g.titles[title_idx].name);
    sh_strcpy(g.up_title, sizeof g.up_title, g.titles[title_idx].name);
    sh_strcpy(g.up_version, sizeof g.up_version, g.titles[title_idx].version);
    push_screen(SC_UPLOAD);
    /* Use the active Switch profile automatically and back up its save for upload. */
    if (g.profile_count == 0) {
        g.up_step = 4;
        g.rs_ok = false;
        snprintf(g.up_msg, sizeof g.up_msg, "No console profiles found.");
        return;
    }
    char dir[512];
    if (!make_backup_for_title(title_idx, g.up_profile_idx, g.up_source, dir, sizeof dir)) {
        g.up_step = 4;
        g.rs_ok = false;
        snprintf(g.up_msg, sizeof g.up_msg, "%s", g.rs_msg);
        return;
    }
    sh_strcpy(g.up_dir, sizeof g.up_dir, dir);
    g.up_step = 2;
}

/* Upload an existing local backup directory (no new backup made). */
static void upload_begin_existing(int title_idx, const char* dir)
{
    g.up_title_idx = title_idx;
    g.up_profile_idx = active_profile_index();
    g.up_focus = 0;
    g.up_msg[0] = 0;
    g.up_title[0] = g.up_desc[0] = g.up_tags[0] = 0;
    sh_strcpy(g.up_tid, sizeof g.up_tid, g.titles[title_idx].id);
    sh_strcpy(g.up_name, sizeof g.up_name, g.titles[title_idx].name);
    sh_strcpy(g.up_title, sizeof g.up_title, g.titles[title_idx].name);
    sh_strcpy(g.up_version, sizeof g.up_version, g.titles[title_idx].version);
    sh_strcpy(g.up_dir, sizeof g.up_dir, dir);
    g.up_step = 2;
    push_screen(SC_UPLOAD);
}

/* Packages the staged backup and computes SHA-256. No prompts; returns true on success. */
static bool upload_prepare_archive(void)
{
    snprintf(g.up_zip, sizeof g.up_zip, SH_STAGING "/upload-%s.zip", g.up_tid);
    sh_mkdir_p(SH_STAGING);
    busy_draw("Packaging and validating save...", 0, 0);
    ZipStats zs;
    if (zip_pack_dir(g.up_dir, g.up_zip, &zs) != 0) {
        busy_done();
        snprintf(g.up_msg, sizeof g.up_msg, "Packaging failed: %s", zs.error);
        g.up_step = 4;
        g.rs_ok = false;
        return false;
    }
    if (sha256_file(g.up_zip, g.up_sha, &g.up_zip_size) != 0) {
        busy_done();
        snprintf(g.up_msg, sizeof g.up_msg, "Could not hash archive.");
        g.up_step = 4;
        g.rs_ok = false;
        return false;
    }
    busy_done();
    return true;
}

static void upload_progress_cb(uint64_t cur, uint64_t total)
{
    progress_cb("Uploading archive to SaveHub...", cur, total);
}

static void upload_commit(void)
{
        if (!g_cfg.token[0]) { toast("SaveHub account not connected. Check Settings."); return; }
    char et[200], ed[1000], eg[200], tags_json[320];
    sh_json_escape(g.up_title, et, sizeof et);
    sh_json_escape(g.up_desc, ed, sizeof ed);
    sh_json_escape(g.up_name, eg, sizeof eg);
    /* tags -> JSON array */
    size_t o = 0;
    o += (size_t)snprintf(tags_json + o, sizeof tags_json - o, "[");
    char copy[200];
    sh_strcpy(copy, sizeof copy, g.up_tags);
    char* save = NULL;
    int first = 1;
    for (char* tok = strtok_r(copy, ",", &save); tok && o + 8 < sizeof tags_json; tok = strtok_r(NULL, ",", &save)) {
        sh_trim(tok);
        if (!tok[0]) continue;
        char etx[128];
        sh_json_escape(tok, etx, sizeof etx);
        o += (size_t)snprintf(tags_json + o, sizeof tags_json - o, "%s\"%s\"", first ? "" : ",", etx);
        first = 0;
    }
    snprintf(tags_json + o, sizeof tags_json - o, "]");
    char meta[2400];
    const char* compat = (g.up_tid[0] == '0' && g.up_tid[1] == '4')
                             ? "Switch 2 only" : "Switch 1 & Switch 2";
    snprintf(meta, sizeof meta,
        "{\"game_title_id\":\"%s\",\"game_name\":\"%s\",\"title\":\"%s\",\"description\":\"%s\","
        "\"tags\":%s,\"game_version\":\"%s\",\"required_dlc\":\"\",\"compatibility\":\"%s\"}",
        g.up_tid, eg, et, ed, tags_json, g.up_version, compat);
    int save_id = 0;
    char err[256] = "";
    busy_draw("Uploading archive to SaveHub...", 0, 0);
    http_set_upload_progress(upload_progress_cb);
    int rc = api_upload_save(g.up_zip, meta, g.up_sha, &save_id, err, sizeof err);
    http_set_upload_progress(NULL);
    busy_done();
    if (rc == 0) {
        /* best-effort icon upload */
        int ti = find_title(g.up_tid);
        if (ti >= 0) {
            NsApplicationControlData* acd = (NsApplicationControlData*)malloc(sizeof(NsApplicationControlData));
            bool sent = false;
            if (acd) {
                u64 actual = 0, id = strtoull(g.up_tid, NULL, 16);
                if (savefs_control_data(id, acd, &actual)) {
                    u64 icon_len = actual > sizeof(NacpStruct) ? actual - sizeof(NacpStruct) : 0;
                    if (icon_len > 0 && icon_len <= sizeof acd->icon) {
                        if (api_put_icon(g.up_tid, acd->icon, (size_t)icon_len) == 0) sent = true;
                    }
                }
                free(acd);
            }
            if (!sent) {
                char ipath[512];
                snprintf(ipath, sizeof ipath, "sdmc:/nx2-flow/cache/%s.jpg", g.up_tid);
                FILE* f = fopen(ipath, "rb");
                if (f) {
                    fseek(f, 0, SEEK_END);
                    long sz = ftell(f);
                    fseek(f, 0, SEEK_SET);
                    if (sz > 0 && sz <= 512 * 1024) {
                        uint8_t* buf = (uint8_t*)malloc((size_t)sz);
                        if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
                            api_put_icon(g.up_tid, buf, (size_t)sz);
                        }
                        free(buf);
                    }
                    fclose(f);
                }
            }
        }
        g.up_step = 4;
        snprintf(g.up_msg, sizeof g.up_msg, "Upload complete: %s", g.up_title[0] ? g.up_title : g.up_name);
        g.rs_ok = true;
        refresh_stats();
    } else {
        g.up_step = 4;
        snprintf(g.up_msg, sizeof g.up_msg, "Upload failed: %s", err[0] ? err : "unknown error");
        g.rs_ok = false;
    }
}

/* ------------------------------------------------------------------------- */
/* screen entry / input                                                      */
/* ------------------------------------------------------------------------- */

static void nav_to(int idx)
{
    g.nav_sel = idx;
    Screen sc = SC_HOME;
    switch (idx) {
        case 0: sc = SC_HOME; break;
        case 1: sc = SC_INSTALLED; break;
        case 2: sc = SC_BROWSE; break;
        case 3: sc = SC_TRENDING; break;
        case 4: sc = SC_RECENT; break;
        case 5: sc = SC_BACKUPS; break;
        case 6: sc = SC_DOWNLOADS; break;
        case 7: sc = SC_PROFILE; break;
        case 8: sc = SC_SETTINGS; break;
    }
    enter_screen(sc);
}

static void enter_screen(Screen sc)
{
    g.screen = sc;
    g.stack_top = 0;
    g.backup_select = false;
    memset(g.backup_mark, 0, sizeof g.backup_mark);
    switch (sc) {
        case SC_HOME: refresh_stats(); break;
        case SC_INSTALLED: load_installed(); break;
        case SC_BROWSE: load_games(g.game_query); break;
        case SC_TRENDING: {
            busy_draw("Loading trending saves...", 0, 0);
            reset_save_icons();
            g.save_count = api_fetch_feed("trending", g.saves, API_MAX_SAVES);
            if (g.save_count < 0) { g.save_count = 0; toast("Cannot reach SaveHub server."); }
            g.save_sel = 0; g.save_scroll = 0; busy_done();
            break;
        }
        case SC_RECENT: {
            busy_draw("Loading recent uploads...", 0, 0);
            reset_save_icons();
            g.save_count = api_fetch_my_recent(g_cfg.username, g.saves, API_MAX_SAVES);
            if (g.save_count < 0) { g.save_count = 0; toast("Cannot reach SaveHub server."); }
            g.save_sel = 0; g.save_scroll = 0; busy_done();
            break;
        }
        case SC_BACKUPS: load_backups(); break;
        case SC_DOWNLOADS: load_downloads(); break;
        case SC_SETTINGS: g.settings_sel = 0; break;
        default: break;
    }
}

static void backup_clear_marks(void)
{
    memset(g.backup_mark, 0, sizeof g.backup_mark);
    g.backup_select = false;
}

static int backup_marked_count(void)
{
    int n = 0;
    for (int i = 0; i < g.backup_count; i++) if (g.backup_mark[i]) n++;
    return n;
}

static void do_delete_marked_backups(void)
{
    int done = 0;
    for (int i = 0; i < g.backup_count; i++) {
        if (!g.backup_mark[i]) continue;
        sh_rm_rf(g.backups[i].path);
        done++;
    }
    backup_clear_marks();
    toast(done == 1 ? "1 backup deleted." : "Selected backups deleted.");
    load_backups();
}

static bool bulk_restore_one(const BackupEntry* b, int prof)
{
    if (prof < 0 || prof >= g.profile_count) return false;
    u64 app_id = strtoull(b->title_id, NULL, 16);
    AccountUid uid = g.profiles[prof].uid;
    SaveSlot slot = savefs_find_save(app_id, &uid);
    char nx2path[600] = "";
    bool has_nx2 = (savefs_nx2flow_path(app_id, &uid, nx2path, sizeof nx2path) == 0);
    bool target_nx2 = false;
    if (!slot.valid) {
        if (!has_nx2) return false;
        target_nx2 = true;
        if (savefs_nx2flow_dest(app_id, &uid, nx2path, sizeof nx2path, true) != 0) return false;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[32];
    strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", &tm);
    char pre[512];
    int k = 0;
    do {
        snprintf(pre, sizeof pre, SH_BACKUPS "/%s/pre-restore-%s%s%d", b->title_id, ts, k ? "-" : "", k);
        k++;
    } while (sh_dir_exists(pre) && k < 100);
    if (!target_nx2) {
        if (savefs_backup(&slot, pre, progress_cb) != 0) return false;
    } else if (has_nx2) {
        if (savefs_nx2flow_backup(app_id, &uid, pre, progress_cb) != 0) return false;
    }
    int rc = target_nx2 ? savefs_nx2flow_restore(app_id, &uid, b->path, progress_cb)
                        : savefs_restore(&slot, b->path, progress_cb);
    if (rc != 0) return false;
    int mism = 0;
    int vrc = target_nx2 ? savefs_nx2flow_verify(app_id, &uid, b->path, &mism, progress_cb)
                         : savefs_verify(&slot, b->path, &mism, progress_cb);
    return vrc == 0 && mism == 0;
}

static void do_bulk_restore(void)
{
    if (g.profile_count == 0) { toast("No console profiles found."); backup_clear_marks(); return; }
    int prof = active_profile_index();
    if (prof < 0 || prof >= g.profile_count) prof = 0;
    int total = backup_marked_count();
    int ok = 0, fail = 0, cur = 0;
    for (int i = 0; i < g.backup_count; i++) {
        if (!g.backup_mark[i]) continue;
        cur++;
        char line[160];
        snprintf(line, sizeof line, "Restoring selected backups... %d/%d", cur, total);
        busy_draw(line, 0, 0);
        if (bulk_restore_one(&g.backups[i], prof)) ok++;
        else fail++;
    }
    busy_done();
    backup_clear_marks();
    load_backups();
    char msg[160];
    snprintf(msg, sizeof msg, "Bulk restore complete: %d restored, %d failed.", ok, fail);
    toast(msg);
}

static void do_delete_backup(void)
{
    if (g.backup_sel >= g.backup_count) return;
    BackupEntry* b = &g.backups[g.backup_sel];
    sh_rm_rf(b->path);
    toast("Backup deleted.");
    load_backups();
}

static void do_delete_download(void)
{
    if (g.download_sel >= g.download_count) return;
    unlink(g.downloads[g.download_sel].path);
    toast("Download deleted.");
    load_downloads();
}

static void do_delete_community(void)
{
    if (g.save_sel >= g.save_count) return;
    int save_id = g.saves[g.save_sel].id;
    char err[128] = "";
    if (api_delete_save(save_id, err, sizeof err) == 0) {
        toast("Upload deleted.");
        reset_save_icons();
        g.save_count = api_fetch_my_recent(g_cfg.username, g.saves, API_MAX_SAVES);
        refresh_stats();
        if (g.save_count < 0) g.save_count = 0;
        if (g.save_sel >= g.save_count) g.save_sel = g.save_count > 0 ? g.save_count - 1 : 0;
        g.save_scroll = 0;
    } else {
        toast(err[0] ? err : "Delete failed.");
    }
}

static void do_logout(void)
{
    g_cfg.token[0] = g_cfg.username[0] = g_cfg.display_name[0] = 0;
    g_cfg.account_linked = 0;
    unlink(SH_ACCOUNT_FILE);
    cfg_save();
    toast("Signed out.");
}

static void ask_confirm(const char* msg, int action)
{
    sh_strcpy(g.confirm_msg, sizeof g.confirm_msg, msg);
    g.confirm_action = action;
    g.confirm_active = true;
}

static bool handle_content_input(u64 down)
{
    switch (g.screen) {
        case SC_HOME:
            if (down & HidNpadButton_Left) { if (g.home_sel % 4 > 0) g.home_sel--; }
            if (down & HidNpadButton_Right) { if (g.home_sel % 4 < 3) g.home_sel++; }
            if (down & HidNpadButton_Up) { if (g.home_sel >= 4) g.home_sel -= 4; }
            if (down & HidNpadButton_Down) { if (g.home_sel < 4) g.home_sel += 4; }
            if (down & HidNpadButton_A) nav_to(g.home_sel + 1);
            return true;
        case SC_INSTALLED:
            if (g.title_count > 0) {
                if (down & HidNpadButton_Up) g.title_sel = (g.title_sel + g.title_count - 1) % g.title_count;
                if (down & HidNpadButton_Down) g.title_sel = (g.title_sel + 1) % g.title_count;
                if (down & HidNpadButton_A) open_game_library(g.titles[g.title_sel].id, g.titles[g.title_sel].name, false);
                if (down & HidNpadButton_Y) backup_all_saves();
            }
            return true;
        case SC_BROWSE:
            if (g.game_count > 0) {
                if (down & HidNpadButton_Up) g.game_sel = (g.game_sel + g.game_count - 1) % g.game_count;
                if (down & HidNpadButton_Down) g.game_sel = (g.game_sel + 1) % g.game_count;
                if (down & HidNpadButton_A) open_game_library(g.games[g.game_sel].title_id, g.games[g.game_sel].name, true);
                if (down & HidNpadButton_ZL) {
                    char q[128] = "";
                    if (prompt_text("Search games", "Leave empty to show all", g.game_query, q, sizeof q, false, 80)) {
                        sh_trim(q);
                        sh_strcpy(g.game_query, sizeof g.game_query, q);
                        g.game_sel = 0; g.game_scroll = 0;
                        load_games(g.game_query);
                    }
                }
            } else if (down & HidNpadButton_ZL) {
                char q[128] = "";
                if (prompt_text("Search games", "Leave empty to show all", g.game_query, q, sizeof q, false, 80)) {
                    sh_trim(q);
                    sh_strcpy(g.game_query, sizeof g.game_query, q);
                    load_games(g.game_query);
                }
            }
            return true;
        case SC_TRENDING:
        case SC_RECENT:
            if (g.save_count > 0) {
                if (down & HidNpadButton_Up) g.save_sel = (g.save_sel + g.save_count - 1) % g.save_count;
                if (down & HidNpadButton_Down) g.save_sel = (g.save_sel + 1) % g.save_count;
                if (down & HidNpadButton_A) {
                    push_screen(SC_SAVE);
                }
                if (g.screen == SC_RECENT && (down & HidNpadButton_X) && g.save_sel < g.save_count) {
                    const ApiSave* s = &g.saves[g.save_sel];
                    if (!g_cfg.token[0]) { toast("SaveHub account not connected. Check Settings."); return true; }
                    if (!g_cfg.username[0] || strcmp(s->uploader, g_cfg.username) != 0) {
                        toast("You can only delete saves you uploaded.");
                        return true;
                    }
                    char msg[300];
                    snprintf(msg, sizeof msg, "Delete upload \"%s\"? This cannot be undone.", s->title);
                    ask_confirm(msg, 4);
                }
            }
            return true;
        case SC_GAME: {
            if (g.game_community_only) {
                int total = g.save_count;
                if (total > 0) {
                    if (down & HidNpadButton_Up) g.gpage_sel = (g.gpage_sel + total - 1) % total;
                    if (down & HidNpadButton_Down) g.gpage_sel = (g.gpage_sel + 1) % total;
                    if (g.gpage_sel >= total) g.gpage_sel = total - 1;
                    if (down & HidNpadButton_A) {
                        g.save_sel = g.gpage_sel;
                        if (g.save_sel < g.save_count) push_screen(SC_SAVE);
                    }
                    if (down & HidNpadButton_X) {
                        g.save_sort_idx = (g.save_sort_idx + 1) % 4;
                        g.gpage_sel = 0; g.save_sel = 0; g.save_scroll = 0;
                        load_saves();
                    }
                    if (down & HidNpadButton_Y) {
                        char q[128] = "";
                        if (prompt_text("Search saves", "Filter by title, description or uploader", g.save_query, q, sizeof q, false, 80)) {
                            sh_trim(q);
                            sh_strcpy(g.save_query, sizeof g.save_query, q);
                            g.gpage_sel = 0; g.save_sel = 0; g.save_scroll = 0;
                            load_saves();
                        }
                    }
                } else if (down & HidNpadButton_Y) {
                    char q[128] = "";
                    if (prompt_text("Search saves", "Filter by title, description or uploader", g.save_query, q, sizeof q, false, 80)) {
                        sh_trim(q);
                        sh_strcpy(g.save_query, sizeof g.save_query, q);
                        g.gpage_sel = 0; g.save_sel = 0; g.save_scroll = 0;
                        load_saves();
                    }
                }
                return true;
            }
            int cur_prof = active_profile_index();
            LocalSaveEntry local[2];
            int local_count = build_local_saves(g.cur_tid, cur_prof, local, 2);
            int local_rows = local_count > 0 ? local_count : 1;
            int lb_count = backups_for(g.cur_tid);
            int total = local_rows + lb_count + g.save_count;
            int ti = find_title(g.cur_tid);
            if (total > 0) {
                if (down & HidNpadButton_Up) g.gpage_sel = (g.gpage_sel + total - 1) % total;
                if (down & HidNpadButton_Down) g.gpage_sel = (g.gpage_sel + 1) % total;
            }
            if (g.gpage_sel >= total) g.gpage_sel = 0;
            if (g.gpage_sel < local_rows) {
                if (g.gpage_sel < local_count) {
                    int source = local[g.gpage_sel].kind == 2 ? 2 : 1;
                    if (down & HidNpadButton_A) {
                        if (ti < 0) { toast("Game is not installed on this console."); return true; }
                        if (g.profile_count == 0) { toast("No console profiles found."); return true; }
                        char dir[512];
                        if (make_backup_for_title(ti, cur_prof, source, dir, sizeof dir)) toast("Local backup created.");
                        else toast(g.rs_msg);
                    }
                    if (down & HidNpadButton_Y) {
                        if (ti < 0) { toast("Game is not installed on this console."); return true; }
                        upload_begin(ti, source);
                    }
                } else {
                    if (down & HidNpadButton_A) toast("No save data found. Launch the game once first.");
                    if (down & HidNpadButton_Y) toast("No save data found. Launch the game once first.");
                }
            } else if (g.gpage_sel < local_rows + lb_count) {
                int k = g.gpage_sel - local_rows;
                if (down & HidNpadButton_A) {
                    BackupEntry* b = local_backup_at(g.cur_tid, k);
                    if (b) {
                        if (g.profile_count == 0) { toast("No console profiles found."); return true; }
                        start_restore_common(1, b->title_id, backup_game_name(b), b->name, "", "", 0, b->path);
                    }
                }
                if (down & HidNpadButton_Y) {
                    BackupEntry* b = local_backup_at(g.cur_tid, k);
                    if (b) {
                        if (ti < 0) { toast("Game is not installed on this console."); return true; }
                        upload_begin_existing(ti, b->path);
                    }
                }
            } else {
                g.save_sel = g.gpage_sel - (local_rows + lb_count);
                if (down & HidNpadButton_A) {
                    if (g.save_sel < g.save_count) push_screen(SC_SAVE);
                }
                if (down & HidNpadButton_X) { g.save_sort_idx = (g.save_sort_idx + 1) % 4; g.gpage_sel = local_rows + lb_count; g.save_sel = 0; g.save_scroll = 0; load_saves(); }
                if (down & HidNpadButton_Y) {
                    char q[128] = "";
                    if (prompt_text("Search saves", "Filter by title, description or uploader", g.save_query, q, sizeof q, false, 80)) {
                        sh_trim(q);
                        sh_strcpy(g.save_query, sizeof g.save_query, q);
                        g.gpage_sel = local_rows + lb_count; g.save_sel = 0; g.save_scroll = 0;
                        load_saves();
                    }
                }
            }
            return true;
        }
        case SC_SAVE:
            if (g.save_count > 0 && g.save_sel < g.save_count) {
                const ApiSave* s = &g.saves[g.save_sel];
                if (down & HidNpadButton_A) {
                    if (g.profile_count == 0) { toast("No console profiles found."); return true; }
                    start_restore_common(0, s->game_title_id, s->game_name, s->title, s->uploader, s->sha256, s->id, "");
                }
                if (down & HidNpadButton_X) {
                    if (!g_cfg.token[0]) { toast("SaveHub account not connected. Check Settings."); return true; }
                    char val[8] = "5";
                    if (prompt_text("Rate this save (1-5)", "Enter a number from 1 to 5", val, val, sizeof val, false, 1)) {
                        int r = atoi(val);
                        if (r >= 1 && r <= 5) {
                            char err[128] = "";
                            if (api_rate(s->id, r, err, sizeof err) == 0) {
                                toast("Rating submitted.");
                                g.saves[g.save_sel].rating = (double)r; /* refresh approximate */
                                api_fetch_saves(g.cur_tid, "newest", g.save_query, g.saves, API_MAX_SAVES);
                            } else toast(err[0] ? err : "Rating failed.");
                        } else toast("Rating must be 1-5.");
                    }
                }
                if (down & HidNpadButton_Y) {
                    if (!g_cfg.token[0]) { toast("SaveHub account not connected. Check Settings."); return true; }
                    char reason[64] = "";
                    if (prompt_text("Report save", "Reason (e.g. malicious, wrong game, spam)", "malicious", reason, sizeof reason, false, 60)) {
                        char err[128] = "";
                        if (api_report(s->id, reason, "", err, sizeof err) == 0) toast("Report submitted for moderation.");
                        else toast(err[0] ? err : "Report failed.");
                    }
                }
            }
            return true;
        case SC_BACKUPS:
            if (down & HidNpadButton_Minus) {
                g.backup_select = !g.backup_select;
                if (!g.backup_select) memset(g.backup_mark, 0, sizeof g.backup_mark);
                return true;
            }
            if (g.backup_select) {
                if (g.backup_count > 0) {
                    if (down & HidNpadButton_Up) g.backup_sel = (g.backup_sel + g.backup_count - 1) % g.backup_count;
                    if (down & HidNpadButton_Down) g.backup_sel = (g.backup_sel + 1) % g.backup_count;
                    if (down & HidNpadButton_A) {
                        g.backup_mark[g.backup_sel] = !g.backup_mark[g.backup_sel];
                    }
                    if (down & HidNpadButton_X) {
                        int marked = backup_marked_count();
                        bool mark_all = marked < g.backup_count;
                        for (int i = 0; i < g.backup_count; i++) g.backup_mark[i] = mark_all;
                    }
                    if (down & HidNpadButton_Y) {
                        int marked = backup_marked_count();
                        if (marked == 0) { toast("Mark at least one backup first (A)."); return true; }
                        char msg[300];
                        snprintf(msg, sizeof msg, "Delete %d selected backup%s? This cannot be undone.",
                                 marked, marked == 1 ? "" : "s");
                        ask_confirm(msg, 5);
                    }
                    if (down & HidNpadButton_ZR) {
                        int marked = backup_marked_count();
                        if (marked == 0) { toast("Mark at least one backup first (A)."); return true; }
                        if (g.profile_count == 0) { toast("No console profiles found."); return true; }
                        char msg[300];
                        snprintf(msg, sizeof msg, "Restore %d selected backup%s? Current saves are backed up first.",
                                 marked, marked == 1 ? "" : "s");
                        ask_confirm(msg, 6);
                    }
                }
                return true;
            }
            if (g.backup_count > 0) {
                if (down & HidNpadButton_Up) g.backup_sel = (g.backup_sel + g.backup_count - 1) % g.backup_count;
                if (down & HidNpadButton_Down) g.backup_sel = (g.backup_sel + 1) % g.backup_count;
                BackupEntry* b = &g.backups[g.backup_sel];
                if (down & HidNpadButton_A) {
                    if (g.profile_count == 0) { toast("No console profiles found."); return true; }
                    start_restore_common(1, b->title_id, backup_game_name(b), b->name, "", "", 0, b->path);
                }
                if (down & HidNpadButton_X) {
                    char nm[128] = "";
                    if (prompt_text("Rename backup", "New backup name", b->name, nm, sizeof nm, false, 100)) {
                        sh_trim(nm);
                        if (nm[0]) {
                            char sanitized[128];
                            sh_sanitize_name(nm, sanitized, sizeof sanitized);
                            char newpath[600];
                            snprintf(newpath, sizeof newpath, "%s/%s", SH_BACKUPS, "");
                            char parent[512];
                            sh_strcpy(parent, sizeof parent, b->path);
                            char* slash = strrchr(parent, '/');
                            if (slash) {
                                *slash = 0;
                                snprintf(newpath, sizeof newpath, "%s/%s", parent, sanitized);
                                if (rename(b->path, newpath) == 0) { toast("Backup renamed."); load_backups(); }
                                else toast("Rename failed.");
                            }
                        }
                    }
                }
                if (down & HidNpadButton_Y) {
                    char msg[300];
                    snprintf(msg, sizeof msg, "Delete backup \"%s\"? This cannot be undone.", b->name);
                    ask_confirm(msg, 1);
                }
                if (down & HidNpadButton_ZR) {
                    /* share existing local backup: copy into a synthetic upload flow */
                    int ti = find_title(b->title_id);
                    if (ti < 0) { toast("Game is not installed on this console."); return true; }
                    upload_begin_existing(ti, b->path);
                }
            }
            return true;
        case SC_DOWNLOADS:
            if (down & HidNpadButton_Y) {
                g_cfg.auto_delete_dl = g_cfg.auto_delete_dl ? 0 : 1;
                cfg_save();
                toast(g_cfg.auto_delete_dl ? "Auto-delete archive enabled." : "Auto-delete archive disabled.");
            }
            if (g.download_count > 0) {
                if (down & HidNpadButton_Up) g.download_sel = (g.download_sel + g.download_count - 1) % g.download_count;
                if (down & HidNpadButton_Down) g.download_sel = (g.download_sel + 1) % g.download_count;
                if (down & HidNpadButton_A) {
                    DownloadEntry* d = &g.downloads[g.download_sel];
                    if (g.profile_count == 0) { toast("No console profiles found."); return true; }
                    ApiSave info;
                    memset(&info, 0, sizeof info);
                    if (d->save_id > 0 && api_fetch_save(d->save_id, &info) == 0 && info.game_title_id[0]) {
                        start_restore_common(2, info.game_title_id, info.game_name, info.title, info.uploader,
                                             info.sha256, d->save_id, d->path);
                    } else {
                        toast("Cannot look up this archive (server offline or save removed).");
                    }
                }
                if (down & HidNpadButton_X) ask_confirm("Delete this downloaded archive?", 2);
            }
            return true;
        case SC_PROFILE:
            if (down & HidNpadButton_A) profile_edit_username();
            if (down & HidNpadButton_X) {
                if (g_cfg.token[0]) profile_export_token();
                else toast("Not connected to SaveHub.");
            }
            if (down & HidNpadButton_Y) {
                if (g_cfg.token[0]) {
                    profile_import_token(false);
                } else {
                    busy_draw("Connecting SaveHub profile...", 0, 0);
                    int rc = profile_ensure(false);
                    busy_done();
                    toast(rc == 0 ? "SaveHub profile connected." : "Cannot reach SaveHub server.");
                }
            }
            return true;
        case SC_SETTINGS: {
            const int nsettings = 3;
            if (down & HidNpadButton_Up) g.settings_sel = (g.settings_sel + nsettings - 1) % nsettings;
            if (down & HidNpadButton_Down) g.settings_sel = (g.settings_sel + 1) % nsettings;
            if (down & HidNpadButton_A) {
                if (g.settings_sel == 0) {
                    char url[256] = "";
                    if (cfg_server_is_default()) {
                        if (prompt_text("Server URL", "Enter a custom URL, or leave empty for Community server",
                                        url, url, sizeof url, false, 200)) {
                            sh_trim(url);
                            if (url[0]) { sh_strcpy(g_cfg.server, sizeof g_cfg.server, url); cfg_save(); toast("Server URL saved."); }
                        }
                    } else {
                        sh_strcpy(url, sizeof url, g_cfg.server);
                        if (prompt_text("Server URL", "Edit URL, or leave empty to reset to Community server",
                                        url, url, sizeof url, false, 200)) {
                            sh_trim(url);
                            if (url[0]) { sh_strcpy(g_cfg.server, sizeof g_cfg.server, url); cfg_save(); toast("Server URL saved."); }
                            else { cfg_reset_server(); cfg_save(); toast("Reset to Community server."); }
                        }
                    }
                } else if (g.settings_sel == 1) {
                    g_cfg.theme = g_cfg.theme ? 0 : 1;
                    cfg_save();
                    toast(g_cfg.theme ? "Theme: Light" : "Theme: Dark");
                } else if (g.settings_sel == 2) {
                    static const char* sorts[] = {"popular", "rating", "newest", "downloads"};
                    g.save_sort_idx = (g.save_sort_idx + 1) % 4;
                    sh_strcpy(g_cfg.sort_mode, sizeof g_cfg.sort_mode, sorts[g.save_sort_idx % 4]);
                    cfg_save();
                    toast(sorts[g.save_sort_idx % 4]);
                }
            }
            return true;
        }
        case SC_UPLOAD:
            if (g.up_step == 0) {
                if (down & HidNpadButton_Up) g.up_profile_idx = (g.up_profile_idx + g.profile_count - 1) % (g.profile_count ? g.profile_count : 1);
                if (down & HidNpadButton_Down) g.up_profile_idx = (g.up_profile_idx + 1) % (g.profile_count ? g.profile_count : 1);
                if (down & HidNpadButton_A) {
                    if (g.profile_count == 0) { toast("No console profiles found."); return true; }
                    g.up_step = 1;
                    char dir[512];
                    if (!make_backup_for_title(g.up_title_idx, g.up_profile_idx, g.up_source, dir, sizeof dir)) {
                        g.up_step = 2;
                        snprintf(g.up_msg, sizeof g.up_msg, "%s", g.rs_msg);
                        toast(g.rs_msg);
                    } else {
                        sh_strcpy(g.up_dir, sizeof g.up_dir, dir);
                        g.up_step = 2;
                    }
                }
                if (down & HidNpadButton_B) pop_screen();
            } else if (g.up_step == 2) {
                if (down & HidNpadButton_Up) g.up_focus = (g.up_focus + 2) % 3;
                if (down & HidNpadButton_Down) g.up_focus = (g.up_focus + 1) % 3;
                if (down & HidNpadButton_A) {
                    if (g.up_focus == 0) {
                        char tmp[512];
                        sh_strcpy(tmp, sizeof tmp, g.up_desc);
                        if (prompt_text("Description", "Optional description: progress, notes, compatibility", tmp, g.up_desc, sizeof g.up_desc, false, 500)) {
                            sh_trim(g.up_desc);
                        }
                    } else if (g.up_focus == 1) {
                        char tmp[256];
                        sh_strcpy(tmp, sizeof tmp, g.up_tags);
                        if (prompt_text("Tags", "Comma separated, e.g. 100% completion, Endgame", tmp, g.up_tags, sizeof g.up_tags, false, 150)) {
                            sh_trim(g.up_tags);
                        }
                    } else if (g.up_focus == 2) {
                        if (upload_prepare_archive()) upload_commit();
                    }
                }
                if (down & HidNpadButton_B) pop_screen();
            } else {
                if (down & HidNpadButton_A) pop_screen();
            }
            return true;
        case SC_RESTORE:
            if (g.rs_step == 1) {
                if (down & HidNpadButton_Left) g.rs_target = (g.rs_target + 2) % 3;
                if (down & HidNpadButton_Right) g.rs_target = (g.rs_target + 1) % 3;
                if (down & HidNpadButton_Up) g.rs_target = (g.rs_target + 2) % 3;
                if (down & HidNpadButton_Down) g.rs_target = (g.rs_target + 1) % 3;
                if (down & HidNpadButton_X && g.rs_mode != 1) {
                    g_cfg.auto_delete_dl = g_cfg.auto_delete_dl ? 0 : 1;
                    cfg_save();
                    toast(g_cfg.auto_delete_dl ? "Auto-delete archive enabled." : "Auto-delete archive disabled.");
                }
                if (down & HidNpadButton_A) restore_execute();
                if (down & HidNpadButton_B) pop_screen();
            } else if (g.rs_step == 3) {
                if (down & HidNpadButton_A) pop_screen();
            }
            return true;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* public                                                                    */
/* ------------------------------------------------------------------------- */

int ui_init(void)
{
    memset(&g, 0, sizeof g);
    g.screen = SC_HOME;
    g.home_sel = 0;
    if (!strcmp(g_cfg.sort_mode, "rating")) g.save_sort_idx = 1;
    else if (!strcmp(g_cfg.sort_mode, "newest")) g.save_sort_idx = 2;
    else if (!strcmp(g_cfg.sort_mode, "downloads")) g.save_sort_idx = 3;
    else g.save_sort_idx = 0;
    g.profile_count = savefs_profiles(g.profiles, 8);
    g.title_count = 0;
    g.community_saves = -1;
    theme_set(g_cfg.theme);
    gfx_image_load_file("romfs:/icon.jpg", &g.app_icon);
    load_installed();
    load_backups();
    load_downloads();
    webui_init();
    sh_log("ui_init done titles=%d profiles=%d backups=%d", g.title_count, g.profile_count, g.backup_count);
    return 0;
}

int ui_run(void)
{
    sh_log("ui_run pad init");
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);
    sh_log("ui_run pad ok");
    /* Draw first frame before any network work so startup never shows a blank screen. */
    uint32_t* fbptr = gfx_begin();
    sh_log("ui_run fb acquired ptr=%p", (void*)fbptr);
    if (fbptr) {
        draw_all();
        sh_log("ui_run draw ok");
        gfx_end();
        sh_log("ui_run first frame drawn");
    } else {
        gfx_end();
        sh_log("ui_run first frame skipped (no framebuffer)");
    }
    if (g.profile_count > 0) {
        profile_ensure(false);
    }
    sh_log("ui_run profile_ensure done");
    refresh_stats();
    while (appletMainLoop()) {
        webui_poll();
        padUpdate(&g_pad);
        u64 down = padGetButtonsDown(&g_pad);
        u64 held = padGetButtons(&g_pad);
        (void)held;
        if (down & HidNpadButton_Plus) break;

        if (g.egg_active) {
            if (down & HidNpadButton_B) egg_close();
            gfx_begin();
            draw_all();
            gfx_end();
            continue;
        }
        if (g.screen == SC_HOME && !g.nav_focus && !g.confirm_active && !g.busy && konami_feed(down)) {
            egg_open();
            gfx_begin();
            draw_all();
            gfx_end();
            continue;
        }

        if (g.busy) { /* should not happen: input ignored while busy */ }
        if (g.confirm_active) {
            if (down & HidNpadButton_A) {
                int action = g.confirm_action;
                g.confirm_active = false;
                if (action == 1) do_delete_backup();
                else if (action == 2) do_delete_download();
                else if (action == 3) do_logout();
                else if (action == 4) do_delete_community();
                else if (action == 5) do_delete_marked_backups();
                else if (action == 6) do_bulk_restore();
            } else if (down & HidNpadButton_B) {
                g.confirm_active = false;
            }
        } else if (g.nav_focus) {
            if (down & HidNpadButton_Up) g.nav_sel = (g.nav_sel + 8) % 9;
            if (down & HidNpadButton_Down) g.nav_sel = (g.nav_sel + 1) % 9;
            if (down & HidNpadButton_A) { g.nav_focus = false; nav_to(g.nav_sel); }
            if ((down & HidNpadButton_B) || (down & HidNpadButton_L) || (down & HidNpadButton_Right)) g.nav_focus = false;
        } else {
            if (down & HidNpadButton_L) {
                g.nav_focus = true;
            } else if (down & HidNpadButton_B) {
                if (g.screen == SC_BACKUPS && g.backup_select) {
                    backup_clear_marks();
                } else {
                    if (!pop_screen()) { /* stay */ }
                }
            } else if (down & HidNpadButton_L) {
                nav_to((g.nav_sel + 8) % 9);
            } else if (down & HidNpadButton_R) {
                nav_to((g.nav_sel + 1) % 9);
            } else {
                handle_content_input(down);
            }
        }

        gfx_begin();
        draw_all();
        gfx_end();
    }
    return 0;
}

void ui_shutdown(void)
{
    webui_shutdown();
    gfx_gif_free(&g.egg_gif);
    for (int i = 0; i < g.title_count && i < 200; i++) gfx_image_free(&g.title_icons[i]);
    for (int i = 0; i < API_MAX_GAMES; i++) gfx_image_free(&g.game_icons[i]);
    gfx_image_free(&g.avatar);
    gfx_image_free(&g.app_icon);
}
