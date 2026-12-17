#include <switch.h>
#include <time.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_image.h>

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <ctype.h>
#include <stdarg.h>
#include <strings.h>
#include <errno.h>
#include <malloc.h>

#include <curl/curl.h>
#include <archive.h>
#include <archive_entry.h>

#define SCREEN_W 1280
#define SCREEN_H 720

#define TEXT_CACHE_SIZE 128
#define TEXT_CACHE_BYTES (16 * 1024 * 1024)   /* tran bo nho cho anh chu da luu */
#define ANALOG_DELAY 180
#define ANALOG_THRESHOLD 14000

/* The game kieu anh mau: 4 cot, bia lon, hang sau ho ra o cuoi man hinh */
/* Luoi Kho: 5 cot bia doc, 1 hang day du + hang sau ho ra mot phan */
#define CARD_COLS 5
#define VISIBLE_ROWS 1
#define CARD_W 220
#define CARD_H 326
#define CARD_COVER_H 250
#define CARD_GAP_X 22
#define CARD_GAP_Y 16

#define MAX_PATH_LEN 1024
#define MAX_ARCHIVE_PATH 1024
#define SEARCH_LEN 128
#define CATALOG_BUFFER_SIZE (4 * 1024 * 1024)
#define DOWNLOAD_TIMEOUT 1800L
#define PATCH_MAX_ATTEMPTS 8
#define THREAD_STACK_SIZE (512 * 1024)
#define EXTRACT_BUFFER_SIZE (64 * 1024)

#define CATALOG_URL \
"https://raw.githubusercontent.com/tranduyns2001/switch-viet-hoa-data/main/games.json"

#define STORE_DIR \
"sdmc:/switch/SWITCH-VIET-HOA-STORE"

#define PATCH_DIR \
"sdmc:/switch/SWITCH-VIET-HOA-STORE/patches"

#define EXTRACT_DIR \
"sdmc:/switch/SWITCH-VIET-HOA-STORE/extracted"

/* File chung chi CA de kiem tra HTTPS (xem huong dan: dat vao romfs/cacert.pem) */
#define COVER_DIR STORE_DIR "/covers"
#define COVER_MAX_BYTES (3 * 1024 * 1024)
#define COVER_MAX_DIM 320
#define COVER_CACHE_MAX 24   /* luoi 5x2 + 3 game moi o trang chu */

#define CA_BUNDLE_ROMFS "romfs:/cacert.pem"
#define CA_BUNDLE_SD STORE_DIR "/cacert.pem"

typedef struct {
    char id[100];
    char title[150];
    char status[80];
    char version[50];
    char description[250];
    char description_vi[500];
    char title_id[96];   /* 1 hoac nhieu Title ID (moi vung), cach nhau dau phay */
    char genre[32];      /* the loai (tieng Viet) tu games.json */
    char author[80];     /* tac gia viet hoa (khong bat buoc) */
    char cover[500];
    char patch_url[1000];

    /*
       1 = patch da tai ve VA da giai nen xong tren the SD.
       App tu kiem tra thu muc giai nen, KHONG lay trang thai tu JSON.
    */
    int hasPatch;

    /* Dung luong file patch tren may chu (byte), -1 = chua biet */
    long long patchSize;

    /*
       Cac ban patch theo phien ban game (lay tu GitHub Release cua game:
       moi file .zip/.rar trong release la 1 lua chon). Luong anh bia ghi,
       luong chinh chi doc. patchOptCount ghi SAU CUNG.
    */
    struct {
        char label[96];
        char dlc[48];     /* "DLC v1.2.0" neu ban patch can DLC, "" neu khong */
        char url[600];
        long long size;
        int parts;        /* so phan (.zip.001, .002...), 1 = file don */
        char tid[56];     /* Title ID ghi trong ten file (1-3 vung), "" = dung title_id */
    } patchOpts[12];
    volatile int patchOptCount;

    /* Ghi chu yeu cau chung (dong "Yeu cau: ..." trong mo ta release) */
    char requirement[1600];   /* Ghi chu / Yeu cau (mo ta Release), co the dai */

    /* Anh bia (chi dung o luong chinh, tru coverFetch do thread tai anh ghi) */
    SDL_Texture *coverTexture;
    int coverW;
    int coverH;
    int coverState;            /* 0 = chua tai, 1 = da nap, -1 = loi */
    Uint32 coverNextCheck;
    Uint32 coverUsed;
    volatile int coverFetch;   /* 0 = cho, 1 = da co file, -1 = tai loi */
    volatile int coverErrCurl; /* ma loi curl (-2 = loi ghi the SD) */
    volatile int coverErrHttp; /* ma HTTP (404 = khong co file) */

    /* Game ten la Title ID / thieu anh bia: lay ten + icon tu game da cai */
    int nsTried;
    SDL_Texture *nsIcon;

    /* Ten / mo ta tra tu Title ID qua mang (luong anh bia ghi, luong chinh chep) */
    char netName[150];
    char netDesc[500];
    volatile int netReady;
} Game;

typedef struct {
    char text[256];
    int size;
    SDL_Color color;
    SDL_Texture *texture;
    int width;
    int height;
    TTF_Font *font;
    unsigned int used;     /* so khung hinh dung gan nhat (de loai bo cai cu nhat) */
} TextCache;

typedef struct {
    char name[256];
    char path[MAX_PATH_LEN];
    bool isDirectory;
    long long size;

    /* 1 = da boi den (bam X de chon nhieu muc) */
    bool isMarked;

    /* Ten game khi ten thu muc la Title ID (giong DBI) */
    char label[96];
} BrowserItem;

/* ================= DỮ LIỆU GAME ĐỘNG ================= */

static Game *games = NULL;
static Game *downloadedGames = NULL;

static int gameCount = 0;
static int downloadedGameCount = 0;

static int gameCapacity = 0;
static int downloadedCapacity = 0;

/* Danh sach game tai tu GitHub - TACH RIENG voi danh sach game da giai nen */
static Game *catalogGames = NULL;
static int catalogCount = 0;
static int catalogCapacity = 0;

/* ================= DANH SÁCH FILE ================= */

static BrowserItem *browserItems = NULL;
static int browserCount = 0;
static int browserCapacity = 0;

/* ================= TRẠNG THÁI GIAO DIỆN ================= */

static int selected = 0;
static int scrollRow = 0;
static int browserSelected = 0;
static int browserScroll = 0;

/*
    TRANG THAI MO DUYET FILE (PAGE_BROWSER):
    0 = chuan, 1 = hien menu copy / xoa, 2 = nhap thu muc moi, 3 = da chon
    file de copy
*/
static int browserFileMode = 0;
static int pkMode = 0;   /* hop chon thu muc o Cai Dat: 0 tat, 1 patch, 2 giai nen */
static SDL_atomic_t updAvail;   /* 1 = tren GitHub co ban app moi hon */
static SDL_atomic_t updState;   /* 0 rong, 1 kiem tra, 2 dang tai, 3 moi nhat, 4 da cap nhat, -1 loi */
static bool vhSummaryDirty = true;   /* can dem lai so game bat / tat viet hoa */
static int fmMode = 0;   /* quan ly file: 0 danh sach, 1 menu lenh, 2 xac nhan xoa */
static char browserTargetPath[MAX_PATH_LEN] = "";

static int currentPage = 7;   /* mo app vao trang chu (PAGE_DASH) */

/*
    PAGE_HOME      = danh sách game
    PAGE_DETAIL    = chi tiết game
    PAGE_EXTRACTED = game đã giải nén
    PAGE_BROWSER   = duyệt file
    PAGE_SETTINGS  = cài đặt (patch dir, extracted dir)
*/

#define PAGE_HOME 0
#define PAGE_DETAIL 1
#define PAGE_EXTRACTED 2
#define PAGE_BROWSER 3
#define PAGE_SETTINGS 4
#define PAGE_GUIDE 5
#define PAGE_SHARE 6
#define PAGE_DASH 7   /* trang chu moi: o chuc nang + game moi */

static volatile bool running = true;
static bool searchMode = false;

static char searchText[SEARCH_LEN] = "";
static char browserPath[MAX_PATH_LEN] = "";
static char patchMessage[256] = "SẴN SÀNG TẢI PATCH";

/* Cach dat (settings): thuong co 1 file json o STORE_DIR/settings.json */
#define SETTINGS_FILE STORE_DIR "/settings.json"

static char userPatchDir[MAX_PATH_LEN] = "";
static char userExtractDir[MAX_PATH_LEN] = "";

/*
   Cach cai patch (Cai dat):
   0 = Tu dong: tai xong giai nen thang vao thu muc mod cua CFW
       (userExtractDir, mac dinh sdmc:/atmosphere/contents). Muc Da Tai chi
       hien phan "Da cai".
   1 = Thu cong: giai nen vao thu muc tai patch (<thu muc tai>/<id>/),
       nguoi dung tu chep tay. Muc Da Tai hien ca "Da tai" va "Da cai".
*/
#define CFW_CONTENTS_DIR "sdmc:/atmosphere/contents"
static int installMode = 0;

/* Muc Da Tai: 0 = phan "Da tai" (thu muc tai patch),
               1 = phan "Da cai" (thu muc giai nen) */
static int fmRootTab = 1;

static char patchGameId[100] = "";
static char patchGameTitle[150] = "";
static char patchGameUrl[1000] = "";

/* ================= SDL ================= */

static SDL_Window *window = NULL;
static SDL_Renderer *renderer = NULL;
static TTF_Font *font = NULL;
static TTF_Font *midFont = NULL;   /* co 21: ten game / tab */
static TTF_Font *titleFont = NULL; /* co 32: tieu de trang */

static SDL_Thread *githubThread = NULL;
static SDL_Thread *patchThread = NULL;

static PadState pad;
static Uint32 lastMove = 0;

/* ================= TEXT CACHE ================= */

static TextCache textCache[TEXT_CACHE_SIZE];
static int cacheCount = 0;

/* ================= CURL / SOCKET ================= */

static bool curlInitialized = false;
static bool socketInitialized = false;

/* ================= TRẠNG THÁI THREAD ================= */

static SDL_atomic_t githubDone;
static SDL_atomic_t githubStatus;

static SDL_atomic_t patchDone;
static SDL_atomic_t patchStatus;
static SDL_atomic_t patchProgress;
static SDL_atomic_t patchBusy;

/* So lieu hien thi thanh tien trinh (don vi KB de khong tran kieu int) */
static SDL_atomic_t patchDoneKb;
static SDL_atomic_t patchTotalKb;
static SDL_atomic_t patchSpeedKb;

/* Mau do toc do tai (chi ghi trong thread tai patch) */
static Uint32 patchSampleTick = 0;
static curl_off_t patchSampleBytes = 0;

/* So byte da tai duoc truoc do (tai tiep/Resume), chi dung trong thread tai patch */
static curl_off_t patchResumeBase = 0;

/* Tong dung luong ca patch khi tai nhieu phan (.zip.001, .002...), 0 = khong dung */
static curl_off_t patchTotalOverride = 0;

/* Bam B de huy tai patch giua chung (giu lai phan da tai) */
static volatile bool patchCancel = false;

static SDL_atomic_t githubCurlCode;
static SDL_atomic_t githubHttpCode;

static bool patchResultHandled = true;

/*
   Tai nen: tai patch van chay khi ra ngoai Kho. Tam dung = dung tai, giu
   phan da tai (A de tai tiep). Huy tai = dung va xoa phan tai do.
*/
static volatile bool patchDiscard = false;   /* dang huy: xoa phan tai do */
static bool patchDiscardDone = false;

/* ================= CATALOG BUFFER ================= */

static char *catalogBuffer = NULL;
static size_t catalogSize = 0;

/*
githubStatus:
 0 = dang ket noi
 1 = ket noi thanh cong
-1 = loi ket noi

patchStatus:
 0 = chua tai
 1 = tai va giai nen thanh cong
-1 = loi
 2 = dang tai
 3 = dang giai nen
*/

/* =====================================================
   CAP PHAT BO NHO DONG
   ===================================================== */

static bool reserveMemory(
    void **array,
    int *capacity,
    int needed,
    size_t itemSize
) {
    if (needed <= *capacity)
        return true;

    int newCapacity = (*capacity > 0) ? *capacity : 16;

    while (newCapacity < needed) {
        if (newCapacity > 100000 / 2)
            return false;

        newCapacity *= 2;
    }

    void *newArray = realloc(
        *array,
        (size_t)newCapacity * itemSize
    );

    if (!newArray)
        return false;

    *array = newArray;
    *capacity = newCapacity;

    return true;
}

static bool reserveGames(
    Game **array,
    int *capacity,
    int needed
) {
    return reserveMemory(
        (void **)array,
        capacity,
        needed,
        sizeof(Game)
    );
}

static bool reserveBrowserItems(int needed) {
    return reserveMemory(
        (void **)&browserItems,
        &browserCapacity,
        needed,
        sizeof(BrowserItem)
    );
}

/* =====================================================
   THU MUC
   ===================================================== */

static bool directoryExists(const char *path);

static bool makeDirectory(const char *path);

/*
   DUONG DAN DUNG (de thread download dung).
   Co the thay doi bang cach sua file settings.json hoac vao trang CAI DAT.
*/
static char patchDirLocal[MAX_PATH_LEN] = "";
static char extractDirLocal[MAX_PATH_LEN] = "";

static void updatePathMacros(void) {
    snprintf(patchDirLocal, sizeof(patchDirLocal), "%s", userPatchDir);
    snprintf(extractDirLocal, sizeof(extractDirLocal), "%s", userExtractDir);
}

/* Prototypes settings */
static void loadSettings(void);
static bool isCfwContentsDir(const char *path);
static void saveSettings(void);
static void updatePathMacros(void);

/* =====================================================
   DOC/LUU CAI DAT (patch dir, extract dir)
   ===================================================== */

static void loadSettings(void) {
    /* Khoi tao gia tri mac dinh truoc */
    snprintf(userPatchDir, sizeof(userPatchDir), "%s", PATCH_DIR);
    snprintf(userExtractDir, sizeof(userExtractDir), "%s", CFW_CONTENTS_DIR);
    installMode = 0;

    FILE *f = fopen(SETTINGS_FILE, "rb");

    if (!f) {
        /* File chua ton tai: dung mac dinh, luu lai */
        saveSettings();
        return;
    }

    char buffer[4096] = {0};
    size_t got = fread(buffer, 1, sizeof(buffer) - 1, f);
    fclose(f);

    buffer[got] = '\0';

    /*
       Doc "<key>": "<gia tri>". Truoc day lay dau " ngay sau ten khoa ->
       trung dau DONG cua chinh ten khoa ("patch_dir") nen doc ra ": " ->
       khong hop le -> luon ve mac dinh (cai dat khong duoc giu sau khi
       mo lai app). Gio: tim dau ':' roi moi lay dau " mo gia tri.
    */
    static const char *const keys[2] = {"\"patch_dir\"", "\"extract_dir\""};
    char *outs[2] = {userPatchDir, userExtractDir};
    size_t sizes[2] = {sizeof(userPatchDir), sizeof(userExtractDir)};

    for (int k = 0; k < 2; k++) {
        const char *p = strstr(buffer, keys[k]);

        if (!p)
            continue;

        p = strchr(p + strlen(keys[k]), ':');

        if (!p)
            continue;

        p = strchr(p, '"');

        if (!p)
            continue;

        p++;

        size_t i = 0;

        while (p[i] && p[i] != '"' && i + 1 < sizes[k]) {
            outs[k][i] = p[i];
            i++;
        }

        outs[k][i] = '\0';
    }

    {
        const char *k = strstr(buffer, "\"install_mode\"");

        if (k && (k = strchr(k, ':')) != NULL) {
            k++;

            while (*k == ' ')
                k++;

            installMode = atoi(k) == 1 ? 1 : 0;
        } else {
            /*
               settings.json cu (truoc v1.18): thu muc giai nen la thu muc mod
               cua CFW -> Tu dong. Con lai (thu muc rieng cua app) -> Thu cong,
               va thu muc "Da cai" chuyen ve atmosphere/contents.
            */
            if (isCfwContentsDir(userExtractDir)) {
                installMode = 0;
            } else {
                installMode = 1;
                snprintf(userExtractDir, sizeof(userExtractDir), "%s",
                         CFW_CONTENTS_DIR);
            }
        }
    }

    /*
       Kiem tra duong dan: thu muc chua co (bi xoa / the SD moi) thi TAO LAI
       thay vi bo lua chon cua nguoi dung; chi ve mac dinh khi khong tao
       duoc (duong dan hong).
    */
    if (userPatchDir[0] && !directoryExists(userPatchDir))
        makeDirectory(userPatchDir);

    if (userExtractDir[0] && !directoryExists(userExtractDir))
        makeDirectory(userExtractDir);

    if (!userPatchDir[0] || !directoryExists(userPatchDir))
        snprintf(userPatchDir, sizeof(userPatchDir), "%s", PATCH_DIR);
    if (!userExtractDir[0] || !directoryExists(userExtractDir))
        snprintf(userExtractDir, sizeof(userExtractDir), "%s", CFW_CONTENTS_DIR);
}

static bool settingsSaveOk = true;   /* lan luu gan nhat co thanh cong */

static void saveSettings(void) {
    makeDirectory(STORE_DIR);

    FILE *f = fopen(SETTINGS_FILE, "wb");

    settingsSaveOk = (f != NULL);

    if (!f)
        return;

    fprintf(
        f,
        "{\n"
        "  \"patch_dir\": \"%s\",\n"
        "  \"extract_dir\": \"%s\",\n"
        "  \"install_mode\": %d\n"
        "}\n",
        userPatchDir,
        userExtractDir,
        installMode
    );

    if (fclose(f) != 0)
        settingsSaveOk = false;
}

static bool makeDirectory(const char *path) {
    char temp[MAX_PATH_LEN];

    if (!path || !path[0])
        return false;

    if (strlen(path) >= sizeof(temp))
        return false;

    snprintf(temp, sizeof(temp), "%s", path);

    size_t len = strlen(temp);

    while (len > 1 && temp[len - 1] == '/') {
        temp[len - 1] = '\0';
        len--;
    }

    /*
       Bo qua phan "sdmc:" o dau duong dan.
       Khong goi mkdir("sdmc:") vi day la ten thiet bi, khong phai thu muc.
    */
    char *start = temp;
    char *colon = strchr(temp, ':');
    char *firstSlash = strchr(temp, '/');

    if (colon && (!firstSlash || colon < firstSlash))
        start = colon + 1;

    while (*start == '/')
        start++;

    for (char *p = start; *p; p++) {
        if (*p == '/') {
            *p = '\0';

            if (mkdir(temp, 0777) != 0 &&
                !directoryExists(temp)) {
                return false;
            }

            *p = '/';
        }
    }

    if (mkdir(temp, 0777) != 0 &&
        !directoryExists(temp)) {
        return false;
    }

    return true;
}

/*
   Luon tao thu muc covers, ke ca khi patchDirLocal / extractDirLocal con rong
   (ham nay chay TRUOC khi doc settings.json). Truoc day && dung som nen
   covers khong bao gio duoc tao -> anh bia bao "Loi ghi SD".
*/
static bool ensureStoreDirectories(void) {
    bool ok = makeDirectory(STORE_DIR);

    ok = makeDirectory(COVER_DIR) && ok;

    if (patchDirLocal[0])
        ok = makeDirectory(patchDirLocal) && ok;

    if (extractDirLocal[0])
        ok = makeDirectory(extractDirLocal) && ok;

    return ok;
}

/* =====================================================
   FALLBACK GAME
   ===================================================== */

static void addFallbackGames(void) {
    const char *ids[] = {
        "zelda-botw",
        "super-mario-odyssey",
        "animal-crossing",
        "pokemon-legends",
        "the-witcher-3",
        "dark-souls-remastered"
    };

    const char *titles[] = {
        "ZELDA: BREATH OF THE WILD",
        "SUPER MARIO ODYSSEY",
        "ANIMAL CROSSING",
        "POKEMON LEGENDS",
        "THE WITCHER 3",
        "DARK SOULS REMASTERED"
    };

    const int count = 6;

    if (!reserveGames(&games, &gameCapacity, count))
        return;

    gameCount = count;

    for (int i = 0; i < count; i++) {
        memset(&games[i], 0, sizeof(Game));

        snprintf(games[i].id, sizeof(games[i].id),
                 "%s", ids[i]);

        snprintf(games[i].title, sizeof(games[i].title),
                 "%s", titles[i]);

        snprintf(games[i].status, sizeof(games[i].status),
                 "Chưa có patch");

        snprintf(games[i].version, sizeof(games[i].version),
                 "-");

        snprintf(games[i].description,
                 sizeof(games[i].description),
                 "Bản dịch tiếng Việt");
    }
}

/* =====================================================
   DOC JSON STRING
   ===================================================== */

static int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parseHex4(const char *p, const char *end, uint32_t *value) {
    if (end - p < 4)
        return false;

    uint32_t v = 0;

    for (int k = 0; k < 4; k++) {
        int h = hexValue(p[k]);

        if (h < 0)
            return false;

        v = (v << 4) | (uint32_t)h;
    }

    *value = v;
    return true;
}

static bool appendUtf8(char *out, size_t *i, size_t outSize, uint32_t cp) {
    char tmp[4];
    size_t n;

    if (cp >= 0xD800 && cp <= 0xDFFF)
        cp = 0xFFFD;

    if (cp < 0x80) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }

    if (*i + n + 1 > outSize)
        return false;

    memcpy(out + *i, tmp, n);
    *i += n;

    return true;
}

static bool jsonGetString(
    const char *start,
    const char *end,
    const char *key,
    char *out,
    size_t outSize
) {
    char search[100];

    snprintf(search, sizeof(search), "\"%s\"", key);

    const char *p = start;

    while (p < end) {
        p = strstr(p, search);

        if (!p || p >= end)
            return false;

        p += strlen(search);

        while (p < end &&
               (*p == ' ' || *p == '\t' ||
                *p == '\r' || *p == '\n')) {
            p++;
        }

        if (p >= end || *p != ':') {
            if (p < end)
                p++;

            continue;
        }

        p++;

        while (p < end &&
               (*p == ' ' || *p == '\t' ||
                *p == '\r' || *p == '\n')) {
            p++;
        }

        if (p >= end)
            return false;

        size_t i = 0;

        /* Gia tri khong phai chuoi: so, true/false, null */
        if (*p != '"') {
            if (*p == '{' || *p == '[')
                return false;

            while (p < end &&
                   *p != ',' && *p != '}' && *p != ']' &&
                   *p != ' ' && *p != '\t' &&
                   *p != '\r' && *p != '\n' &&
                   i + 1 < outSize) {
                out[i++] = *p++;
            }

            out[i] = '\0';

            if (strcmp(out, "null") == 0) {
                out[0] = '\0';
                return false;
            }

            return i > 0;
        }

        p++;

        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
                p++;

                char e = *p;

                if (e == 'u') {
                    uint32_t cp;

                    if (parseHex4(p + 1, end, &cp)) {
                        p += 5;

                        /* Cap surrogate (ky tu ngoai BMP, vi du emoji) */
                        if (cp >= 0xD800 && cp <= 0xDBFF &&
                            p + 6 <= end &&
                            p[0] == '\\' && p[1] == 'u') {
                            uint32_t lo;

                            if (parseHex4(p + 2, end, &lo) &&
                                lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 +
                                     ((cp - 0xD800) << 10) +
                                     (lo - 0xDC00);
                                p += 6;
                            }
                        }

                        if (!appendUtf8(out, &i, outSize, cp))
                            break;

                        continue;
                    }
                }

                char c = e;

                if (e == 'n' || e == 'r' || e == 't' ||
                    e == 'b' || e == 'f')
                    c = ' ';

                if (i + 1 >= outSize)
                    break;

                out[i++] = c;
                p++;
            } else {
                if (i + 1 >= outSize)
                    break;

                out[i++] = *p++;
            }
        }

        out[i] = '\0';
        return true;
    }

    return false;
}

/* =====================================================
   TIM KET THUC JSON OBJECT
   ===================================================== */

static const char *findObjectEnd(const char *start) {
    int depth = 0;
    bool inString = false;
    bool escaped = false;

    for (const char *p = start; *p; p++) {
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (*p == '\\') {
                escaped = true;
            } else if (*p == '"') {
                inString = false;
            }

            continue;
        }

        if (*p == '"') {
            inString = true;
        } else if (*p == '{') {
            depth++;
        } else if (*p == '}') {
            depth--;

            if (depth == 0)
                return p;
        }
    }

    return NULL;
}

/* =====================================================
   PARSE CATALOG - KHONG GIOI HAN 20 GAME
   ===================================================== */

/* =====================================================
   TUY CHON CURL CHUNG (SSL, redirect, timeout)
   ===================================================== */

static bool fileIsReadable(const char *path) {
    FILE *f = fopen(path, "rb");

    if (!f)
        return false;

    fclose(f);
    return true;
}

static int catalogProgress(void *clientp, curl_off_t dltotal,
                           curl_off_t dlnow, curl_off_t ultotal,
                           curl_off_t ulnow);

static void applyCommonCurlOptions(CURL *curl) {
    /*
       Mac dinh: moi request deu kiem tra `running` ~1 lan/giay.
       Bam + thoat thi curl huy ngay, khong treo cho het timeout
       (truoc day app do 10-30 giay moi thoat duoc).
       Request nao can callback rieng se dat de len sau ham nay.
    */
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, catalogProgress);

    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     "Switch-Viet-Hoa-Store/2.0");

    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    /* Bat cookie trong bo nho (Google Drive can khi redirect) */
    curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");

    /*
       libcurl tren Switch (mbedTLS) KHONG co san danh sach CA.
       Neu khong chi duong dan toi cacert.pem thi moi ket noi HTTPS
       deu that bai (curl loi 60 / 77) -> "GitHub: Lỗi".
    */
    const char *caFile = NULL;

    if (fileIsReadable(CA_BUNDLE_ROMFS))
        caFile = CA_BUNDLE_ROMFS;
    else if (fileIsReadable(CA_BUNDLE_SD))
        caFile = CA_BUNDLE_SD;

    if (caFile) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, caFile);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    } else {
        /* Khong tim thay cacert.pem: tat kiem tra de app van chay duoc */
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    }
}

static int catalogProgress(
    void *clientp,
    curl_off_t dltotal,
    curl_off_t dlnow,
    curl_off_t ultotal,
    curl_off_t ulnow
) {
    (void)clientp;
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;

    /* Tra ve khac 0 = huy ket noi (khi nguoi dung thoat app) */
    return running ? 0 : 1;
}

/*
   Viet hoa chu cai dau moi tu cua ten game. Chi doi chu thuong a-z o dau tu
   (sau dau cach, -, :, (, /, [, &, +); khong ha chu hoa san co
   (HunterX, FIFA giu nguyen). So La Ma dung rieng (ii, iii, iv, x) viet hoa
   ca tu: "octopath traveler ii" -> "Octopath Traveler II".
*/
static void titleCaseInPlace(char *s)
{
    if (!s)
        return;

    size_t len = strlen(s);
    size_t i = 0;

    while (i < len)
    {
        /* bo qua ky tu ngan cach */
        while (i < len && (s[i] == ' ' || s[i] == '-' || s[i] == ':' ||
                           s[i] == '(' || s[i] == '/' || s[i] == '[' ||
                           s[i] == '&' || s[i] == '+' || s[i] == ','))
            i++;

        size_t start = i;

        while (i < len && s[i] != ' ' && s[i] != '-' && s[i] != ':' &&
               s[i] != '(' && s[i] != '/' && s[i] != '[' && s[i] != '&' &&
               s[i] != '+' && s[i] != ',' && s[i] != ')' && s[i] != ']')
            i++;

        size_t wlen = i - start;

        if (wlen == 0)
        {
            if (i < len)
                i++;

            continue;
        }

        /* So La Ma: toan i / v / x, toi da 4 ky tu */
        bool roman = wlen <= 4;

        for (size_t k = start; k < i && roman; k++)
        {
            char c = (char)tolower((unsigned char)s[k]);

            if (c != 'i' && c != 'v' && c != 'x')
                roman = false;
        }

        if (roman)
        {
            for (size_t k = start; k < i; k++)
                s[k] = (char)toupper((unsigned char)s[k]);
        }
        else if (s[start] >= 'a' && s[start] <= 'z')
        {
            s[start] = (char)(s[start] - 'a' + 'A');
        }
    }
}

static int parseCatalog(const char *json) {
    catalogCount = 0;

    const char *cursor = json;

    /* Bo BOM UTF-8 neu co */
    if ((unsigned char)cursor[0] == 0xEF &&
        (unsigned char)cursor[1] == 0xBB &&
        (unsigned char)cursor[2] == 0xBF) {
        cursor += 3;
    }

    while (*cursor && isspace((unsigned char)*cursor))
        cursor++;

    const char *gamesArray = NULL;

    if (*cursor == '[') {
        /* File JSON la mot mang [ {...}, {...} ] */
        gamesArray = cursor;
    } else {
        /* File JSON dang { "games": [ ... ] } */
        const char *key = strstr(json, "\"games\"");

        if (key)
            gamesArray = strchr(key, '[');
    }

    if (!gamesArray)
        return 0;

    const char *p = gamesArray + 1;

    while (*p) {
        while (*p == ' ' || *p == '\n' ||
               *p == '\r' || *p == '\t' ||
               *p == ',') {
            p++;
        }

        if (*p == ']' || !*p)
            break;

        if (*p != '{') {
            p++;
            continue;
        }

        const char *start = p;
        const char *end = findObjectEnd(start);

        if (!end)
            break;

        Game g = {0};

        jsonGetString(start, end, "id",
                      g.id, sizeof(g.id));

        if (!jsonGetString(start, end, "name",
                           g.title, sizeof(g.title))) {
            jsonGetString(start, end, "title",
                          g.title, sizeof(g.title));
        }

        /* Viet hoa chu cai dau moi tu ("dragon ball fighterz" ->
           "Dragon Ball Fighterz"), giu nguyen chu da viet hoa san */
        titleCaseInPlace(g.title);

        jsonGetString(start, end, "status",
                      g.status, sizeof(g.status));

        jsonGetString(start, end, "version",
                      g.version, sizeof(g.version));

        jsonGetString(start, end, "description",
                      g.description, sizeof(g.description));

        jsonGetString(start, end, "description_vi",
                      g.description_vi, sizeof(g.description_vi));

        jsonGetString(start, end, "title_id",
                      g.title_id, sizeof(g.title_id));

        jsonGetString(start, end, "genre",
                      g.genre, sizeof(g.genre));

        jsonGetString(start, end, "author",
                      g.author, sizeof(g.author));

        jsonGetString(start, end, "cover",
                      g.cover, sizeof(g.cover));

        jsonGetString(start, end, "patch_url",
                      g.patch_url, sizeof(g.patch_url));

        /* Dung luong file patch (byte) neu JSON co san */
        {
            char sizeStr[32] = "";

            if (jsonGetString(start, end, "patch_size",
                              sizeStr, sizeof(sizeStr))) {
                long long v = strtoll(sizeStr, NULL, 10);
                g.patchSize = (v > 0) ? v : -1;
            } else {
                g.patchSize = -1;
            }
        }

        if (g.title[0]) {
            if (!g.status[0])
                snprintf(g.status, sizeof(g.status),
                         "Chưa có patch");

            if (!g.version[0])
                snprintf(g.version, sizeof(g.version), "-");

            if (!g.description[0])
                snprintf(g.description, sizeof(g.description),
                         "Bản dịch tiếng Việt");

            if (!g.description_vi[0])
                snprintf(g.description_vi,
                         sizeof(g.description_vi), "%s",
                         g.description);

            if (!reserveGames(
                    &catalogGames,
                    &catalogCapacity,
                    catalogCount + 1)) {
                break;
            }

            catalogGames[catalogCount++] = g;
        }

        p = end + 1;
    }

    return catalogCount;
}

/* =====================================================
   CURL CATALOG CALLBACK
   ===================================================== */

static size_t curlWriteCallback(
    void *contents,
    size_t size,
    size_t nmemb,
    void *userp
) {
    (void)userp;

    size_t bytes = size * nmemb;

    if (!catalogBuffer ||
        catalogSize + bytes >= CATALOG_BUFFER_SIZE) {
        return 0;
    }

    memcpy(
        catalogBuffer + catalogSize,
        contents,
        bytes
    );

    catalogSize += bytes;
    catalogBuffer[catalogSize] = '\0';

    return bytes;
}

/* =====================================================
   THREAD TAI GAMES.JSON
   ===================================================== */

static int githubDownloadThread(void *unused) {
    (void)unused;

    SDL_AtomicSet(&githubCurlCode, 0);
    SDL_AtomicSet(&githubHttpCode, 0);

    catalogSize = 0;

    if (!catalogBuffer) {
        SDL_AtomicSet(&githubCurlCode, -1);
        SDL_AtomicSet(&githubStatus, -1);
        SDL_AtomicSet(&githubDone, 1);
        return 0;
    }

    catalogBuffer[0] = '\0';

    CURL *curl = curl_easy_init();

    if (!curl) {
        SDL_AtomicSet(&githubCurlCode, -1);
        SDL_AtomicSet(&githubStatus, -1);
        SDL_AtomicSet(&githubDone, 1);
        return 0;
    }

    curl_easy_setopt(curl, CURLOPT_URL, CATALOG_URL);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                     curlWriteCallback);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L);

    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
                     catalogProgress);

    CURLcode result = curl_easy_perform(curl);

    long httpCode = 0;

    curl_easy_getinfo(
        curl,
        CURLINFO_RESPONSE_CODE,
        &httpCode
    );

    curl_easy_cleanup(curl);

    SDL_AtomicSet(&githubCurlCode, (int)result);
    SDL_AtomicSet(&githubHttpCode, (int)httpCode);

    if (result == CURLE_OK &&
        httpCode == 200 &&
        parseCatalog(catalogBuffer) > 0) {
        SDL_AtomicSet(&githubStatus, 1);
    } else {
        SDL_AtomicSet(&githubStatus, -1);
    }

    SDL_AtomicSet(&githubDone, 1);

    return 0;
}

/* =====================================================
   NHAN KET QUA GITHUB
   ===================================================== */

static void checkGitHubResult(void) {
    if (!SDL_AtomicGet(&githubDone))
        return;

    if (SDL_AtomicGet(&githubStatus) != 1) {
        /* Loi mang: hien du lieu du phong de man hinh khong bi trong */
        if (gameCount == 0)
            addFallbackGames();

        return;
    }

    if (catalogCount <= 0)
        return;

    if (!reserveGames(
            &games,
            &gameCapacity,
            catalogCount)) {
        SDL_AtomicSet(&githubStatus, -1);
        return;
    }

    memcpy(
        games,
        catalogGames,
        (size_t)catalogCount * sizeof(Game)
    );

    gameCount = catalogCount;

    selected = 0;
    scrollRow = 0;
}
/* =====================================================
   PHẦN 2 - TẢI PATCH VÀ QUẢN LÝ FILE
   ===================================================== */

/* =====================================================
   THÔNG BÁO PATCH
   ===================================================== */

static void setPatchMessage(const char *message) {
    snprintf(
        patchMessage,
        sizeof(patchMessage),
        "%s",
        message ? message : ""
    );
}

static void setPatchMessagef(const char *format, ...) {
    va_list args;

    va_start(args, format);
    vsnprintf(patchMessage, sizeof(patchMessage), format, args);
    va_end(args);
}

/* =====================================================
   TIẾN TRÌNH TẢI PATCH
   ===================================================== */

static int downloadProgress(
    void *clientp,
    curl_off_t dltotal,
    curl_off_t dlnow,
    curl_off_t ultotal,
    curl_off_t ulnow
) {
    (void)clientp;
    (void)ultotal;
    (void)ulnow;

    /* Nguoi dung thoat app hoac bam B huy -> dung tai ngay */
    if (!running || patchCancel)
        return 1;

    /*
       Khi tai tiep (Resume): dlnow/dltotal chi la phan CON LAI cua file,
       cong them so byte da tai truoc do ra tien trinh cua ca file.
    */
    curl_off_t done = dlnow + patchResumeBase;
    curl_off_t total = (patchTotalOverride > 0)
        ? patchTotalOverride
        : ((dltotal > 0) ? (dltotal + patchResumeBase) : 0);

    if (total > 0) {
        int percent = (int)((done * 100) / total);

        if (percent < 0)
            percent = 0;

        if (percent > 100)
            percent = 100;

        SDL_AtomicSet(&patchProgress, percent);
    }

    SDL_AtomicSet(&patchDoneKb, (int)(done / 1024));
    SDL_AtomicSet(&patchTotalKb,
                  total > 0 ? (int)(total / 1024) : 0);

    /*
       Toc do tai: lay mau cach nhau ~300ms roi doi ra KB/giay.
       Lam vay de con so khong bi nhay loan theo tung goi du lieu.
    */
    {
        Uint32 now = SDL_GetTicks();

        if (patchSampleTick == 0) {
            patchSampleTick = now;
            patchSampleBytes = dlnow;
        } else {
            Uint32 elapsed = now - patchSampleTick;

            if (elapsed >= 300) {
                curl_off_t delta = dlnow - patchSampleBytes;

                if (delta < 0)
                    delta = 0;

                long long kbPerSec =
                    ((long long)delta / 1024) * 1000 /
                    (long long)elapsed;

                if (kbPerSec > 2000000000LL)
                    kbPerSec = 2000000000LL;

                SDL_AtomicSet(&patchSpeedKb, (int)kbPerSec);

                patchSampleTick = now;
                patchSampleBytes = dlnow;
            }
        }
    }

    return 0;
}

/* =====================================================
   CALLBACK GHI FILE TAI PATCH
   ===================================================== */

#define SD_WRITE_BUF (1024 * 1024)   /* khoi ghi the SD khi tai patch */

static size_t patchWriteCallback(
    void *data,
    size_t size,
    size_t nmemb,
    void *userp
) {
    FILE *file = (FILE *)userp;

    return fwrite(data, size, nmemb, file);
}

/* =====================================================
   KIEM TRA DUONG DAN TRONG ARCHIVE
   ===================================================== */

static bool safeArchivePath(
    const char *input,
    char *output,
    size_t outputSize
) {
    if (!input || !input[0])
        return false;

    if (input[0] == '/' || input[0] == '\\')
        return false;

    if (strlen(input) >= outputSize)
        return false;

    size_t j = 0;

    for (size_t i = 0; input[i]; i++) {
        char c = input[i];

        if (c == '\\')
            c = '/';

        output[j++] = c;
    }

    output[j] = '\0';

    if (strstr(output, "../") ||
        strcmp(output, "..") == 0 ||
        strstr(output, "/..") ||
        strchr(output, ':')) {
        return false;
    }

    return true;
}

/* =====================================================
   GIAI NEN ARCHIVE
   ===================================================== */

/*
   Thu muc Title ID: dung 16 ky tu hex, bat dau "01" (vd 0100F2C0115B6000).
   Tra ve vi tri (byte) cua thanh phan Title ID DAU TIEN trong duong dan,
   -1 neu khong co. "Game/atmosphere/contents/0100.../romfs/a" -> vi tri "0100".
*/
static int titleIdComponentPos(const char *path)
{
    const char *p = path;

    while (*p)
    {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);

        if (len == 16 && p[0] == '0' && p[1] == '1')
        {
            bool hex = true;

            for (size_t i = 0; i < 16; i++)
                if (!isxdigit((unsigned char)p[i]))
                    hex = false;

            if (hex)
                return (int)(p - path);
        }

        if (!end)
            break;

        p = end + 1;
    }

    return -1;
}

/* Quet nhanh ten cac file trong goi nen: co thu muc Title ID nao khong */
static bool archiveHasTitleIdDir(const char *archivePath)
{
    struct archive *a = archive_read_new();
    bool found = false;

    if (!a)
        return false;

    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);

    if (archive_read_open_filename(a, archivePath, 10240) == ARCHIVE_OK)
    {
        struct archive_entry *entry;

        while (!found && running && !patchCancel &&
               archive_read_next_header(a, &entry) == ARCHIVE_OK)
        {
            char safeName[MAX_ARCHIVE_PATH];
            const char *name = archive_entry_pathname(entry);

            if (name && safeArchivePath(name, safeName, sizeof(safeName)) &&
                titleIdComponentPos(safeName) >= 0)
                found = true;

            if (!found && archive_read_data_skip(a) != ARCHIVE_OK)
                break;
        }

        archive_read_close(a);
    }

    archive_read_free(a);
    return found;
}

/*
   Thu muc giai nen la thu muc mod cua CFW (".../atmosphere/contents" hoac
   ".../sxos/titles") -> "che do cai thang": giai nen thu muc Title ID vao
   thang do, khong tao thu muc ten game (tai xong la choi duoc).
*/
static bool isCfwContentsDir(const char *path)
{
    char p[MAX_PATH_LEN];

    snprintf(p, sizeof(p), "%s", path ? path : "");

    size_t len = strlen(p);

    while (len > 0 && p[len - 1] == '/')
        p[--len] = '\0';

    for (size_t i = 0; i < len; i++)
        p[i] = (char)tolower((unsigned char)p[i]);

    static const char *const tails[] = {"/atmosphere/contents", "/sxos/titles"};

    for (int k = 0; k < 2; k++) {
        size_t tl = strlen(tails[k]);

        if (len >= tl && strcmp(p + len - tl, tails[k]) == 0)
            return true;
    }

    return false;
}

/* Danh sach Title ID da cai thang cua 1 game (de hien nhan DA TAI) */
#define INSTALLED_DIR STORE_DIR "/installed"

static int removeDirAndContents(const char *path);

static bool extractArchive(
    const char *archivePath,
    const char *destination,
    const char *directRoot,     /* != NULL: che do cai thang vao day */
    char *tidsOut,              /* Title ID da giai nen, cach nhau '\n' */
    size_t tidsSize
) {
    struct archive *a = archive_read_new();

    if (!a)
        return false;

    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);

    if (archive_read_open_filename(
            a,
            archivePath,
            10240) != ARCHIVE_OK) {
        archive_read_free(a);
        return false;
    }

    /*
       Goi nen co thu muc Title ID -> chi giai nen tu thu muc Title ID tro
       di, bo cac thu muc phia truoc (ten game, atmosphere/contents...):
       "Ten Game/atmosphere/contents/0100.../romfs/x" -> "0100.../romfs/x".
       File nam ngoai thu muc Title ID (readme...) thi bo qua.
       Goi khong co Title ID nao -> giai nen nguyen nhu cu.
    */
    bool stripToTitleId = archiveHasTitleIdDir(archivePath);

    /* Cai thang chi khi goi co Title ID; khong co thi ve thu muc rieng */
    const char *root = (stripToTitleId && directRoot) ? directRoot
                                                      : destination;

    if (tidsOut && tidsSize)
        tidsOut[0] = '\0';

    if (!makeDirectory(root)) {
        archive_read_close(a);
        archive_read_free(a);
        return false;
    }

    struct archive_entry *entry;

    /* Bo dem 64KB dat tren heap, khong dat tren stack cua thread */
    char *buffer = malloc(EXTRACT_BUFFER_SIZE);

    if (!buffer) {
        archive_read_close(a);
        archive_read_free(a);
        return false;
    }

    bool success = true;
    int fileCount = 0;

    int archiveResult;

    while ((archiveResult =
            archive_read_next_header(a, &entry)) == ARCHIVE_OK) {

        /* Nguoi dung thoat app hoac bam B huy -> dung giai nen */
        if (!running || patchCancel) {
            success = false;
            break;
        }

        const char *entryName =
            archive_entry_pathname(entry);

        char safeName[MAX_ARCHIVE_PATH];

        if (!safeArchivePath(
                entryName,
                safeName,
                sizeof(safeName))) {
            success = false;
            break;
        }

        if (stripToTitleId) {
            int pos = titleIdComponentPos(safeName);

            /* Ngoai thu muc Title ID -> bo qua */
            if (pos < 0) {
                if (archive_read_data_skip(a) != ARCHIVE_OK) {
                    success = false;
                    break;
                }

                continue;
            }

            if (pos > 0)
                memmove(safeName, safeName + pos, strlen(safeName + pos) + 1);

            /* Ghi nho Title ID (16 ky tu dau) */
            if (tidsOut && tidsSize > 17) {
                char tid[18];

                memcpy(tid, safeName, 16);
                tid[16] = '\n';
                tid[17] = '\0';

                if (!strstr(tidsOut, tid) &&
                    strlen(tidsOut) + 17 < tidsSize)
                    strcat(tidsOut, tid);
            }
        }

        /* Bo qua symlink/hardlink (the SD FAT32 khong ho tro) */
        if (archive_entry_symlink(entry) ||
            archive_entry_hardlink(entry)) {
            if (archive_read_data_skip(a) != ARCHIVE_OK) {
                success = false;
                break;
            }

            continue;
        }

        char outputPath[MAX_ARCHIVE_PATH];

        int n = snprintf(
            outputPath,
            sizeof(outputPath),
            "%s/%s",
            root,
            safeName
        );

        if (n < 0 || (size_t)n >= sizeof(outputPath)) {
            success = false;
            break;
        }

        mode_t type = archive_entry_filetype(entry);

        if (type == AE_IFDIR) {
            if (!makeDirectory(outputPath)) {
                success = false;
                break;
            }

            if (archive_read_data_skip(a) != ARCHIVE_OK) {
                success = false;
                break;
            }

            continue;
        }

        if (type != AE_IFREG) {
            if (archive_read_data_skip(a) != ARCHIVE_OK) {
                success = false;
                break;
            }

            continue;
        }

        char parent[MAX_ARCHIVE_PATH];

        snprintf(
            parent,
            sizeof(parent),
            "%s",
            outputPath
        );

        char *lastSlash = strrchr(parent, '/');

        if (lastSlash) {
            *lastSlash = '\0';

            if (!makeDirectory(parent)) {
                success = false;
                break;
            }
        }

        FILE *out = fopen(outputPath, "wb");

        if (!out) {
            success = false;
            break;
        }

        la_ssize_t bytes;
        bool writeOK = true;

        while ((bytes = archive_read_data(
                    a,
                    buffer,
                    EXTRACT_BUFFER_SIZE)) > 0) {

            if (fwrite(
                    buffer,
                    1,
                    (size_t)bytes,
                    out) != (size_t)bytes) {
                writeOK = false;
                break;
            }
        }

        fclose(out);

        if (!writeOK || bytes < 0) {
            success = false;
            break;
        }

        fileCount++;
    }

    if (archiveResult != ARCHIVE_EOF)
        success = false;

    if (fileCount == 0)
        success = false;

    free(buffer);

    archive_read_close(a);
    archive_read_free(a);

    return success;
}

/* =====================================================
   TIEN ICH KIEM TRA FILE TAI VE
   ===================================================== */

static long long fileSizeOf(const char *path) {
    struct stat st;

    if (stat(path, &st) != 0)
        return 0;

    return (long long)st.st_size;
}

static void readFileHead(const char *path, char *out, size_t outSize) {
    if (!out || outSize == 0)
        return;

    out[0] = '\0';

    FILE *f = fopen(path, "rb");

    if (!f)
        return;

    size_t got = fread(out, 1, outSize - 1, f);

    fclose(f);

    out[got] = '\0';
}

/* File bat dau bang '<' -> la trang web, khong phai file nen */
static bool headIsHtml(const char *head) {
    if (!head)
        return false;

    const char *h = head;

    while (*h == ' ' || *h == '\n' ||
           *h == '\r' || *h == '\t')
        h++;

    return h[0] == '<';
}

/*
   Doc trang xac nhan cua Google Drive (file lon) va lay gia tri cua
   input an theo name, vi du name="uuid". Tra ve false neu khong thay.
*/
static bool htmlHiddenValue(
    const char *path,
    const char *name,
    char *out,
    size_t outSize
) {
    if (!path || !out || outSize == 0)
        return false;

    bool found = false;

    FILE *f = fopen(path, "rb");

    if (!f)
        return false;

    size_t bufSize = 64 * 1024;

    char *buf = malloc(bufSize + 1);

    if (!buf) {
        fclose(f);
        return false;
    }

    size_t got = fread(buf, 1, bufSize, f);

    fclose(f);

    buf[got] = '\0';

    char pattern[64];

    snprintf(pattern, sizeof(pattern), "name=\"%s\"", name);

    const char *p = strstr(buf, pattern);

    if (p) {
        const char *v = strstr(p, "value=\"");

        if (v && (size_t)(v - p) < 300) {
            v += strlen("value=\"");

            size_t i = 0;

            while (v[i] &&
                   v[i] != '"' &&
                   v[i] != '<' &&
                   i + 1 < outSize) {
                out[i] = v[i];
                i++;
            }

            out[i] = '\0';

            found = i > 0;
        }
    }

    free(buf);

    return found;
}

/*
   Trang loi Google Drive (file qua nhieu luot tai trong ngay) co cau
   "Too many users..." hoac "quota" -> bao ro nguyen nhan cho nguoi dung.
*/
static bool driveQuotaExceeded(const char *path) {
    FILE *f = fopen(path, "rb");

    if (!f)
        return false;

    size_t bufSize = 32 * 1024;

    char *buf = malloc(bufSize + 1);

    if (!buf) {
        fclose(f);
        return false;
    }

    size_t got = fread(buf, 1, bufSize, f);

    fclose(f);

    buf[got] = '\0';

    for (size_t i = 0; i < got; i++)
        buf[i] = (char)tolower((unsigned char)buf[i]);

    bool quota =
        strstr(buf, "too many users") != NULL ||
        strstr(buf, "quota") != NULL ||
        strstr(buf, "cannot be downloaded") != NULL;

    free(buf);

    return quota;
}

/* =====================================================
   THREAD TAI VA GIAI NEN PATCH
   ===================================================== */

/* Tai patch nhieu phan - dinh nghia phia sau (can SizeProbe) */
static bool isMultiPartUrl(const char *url);
static long long probePartSize(const char *url, long *httpCode);
static int parallelFetch(const char *url, const char *path, long long base,
                         long long size, const char *segPath);

#define PAR_MIN_SIZE (8LL * 1024 * 1024)   /* nho hon: tai 1 ket noi */
static int downloadMultiPart(const char *firstUrl,
                             const char *archivePath,
                             const char *statePath);

static int patchDownloadThread(void *unused) {
    (void)unused;

    char url[1200];
    char id[100];
    char title[150];

    /*
       Sao chep thong tin game truoc khi tai.
       Khong doc lai games[selected] trong luc tai.
    */

    snprintf(url, sizeof(url), "%s", patchGameUrl);
    snprintf(id, sizeof(id), "%s", patchGameId);
    snprintf(title, sizeof(title), "%s", patchGameTitle);

    (void)title;

    char archivePath[MAX_ARCHIVE_PATH];
    char destination[MAX_ARCHIVE_PATH];
    char okPath[MAX_ARCHIVE_PATH];

    snprintf(
        archivePath,
        sizeof(archivePath),
        "%s/%s.archive",
        patchDirLocal,
        id
    );

    snprintf(
        destination,
        sizeof(destination),
        "%s/%s",
        extractDirLocal,
        id
    );

    snprintf(
        okPath,
        sizeof(okPath),
        "%s/%s.ok",
        patchDirLocal,
        id
    );

    SDL_AtomicSet(&patchProgress, 0);
    SDL_AtomicSet(&patchDoneKb, 0);
    SDL_AtomicSet(&patchTotalKb, 0);
    SDL_AtomicSet(&patchSpeedKb, 0);

    patchSampleTick = 0;
    patchSampleBytes = 0;
    patchResumeBase = 0;
    patchTotalOverride = 0;

    SDL_AtomicSet(&patchStatus, 2);

    if (!ensureStoreDirectories()) {
        setPatchMessage("Không tạo được thư mục trên thẻ SD");

        SDL_AtomicSet(&patchStatus, -1);
        SDL_AtomicSet(&patchDone, 1);
        SDL_AtomicSet(&patchBusy, 0);

        return 0;
    }

    /*
       Google Drive thuong tai rat cham hoac dut ket noi giua chung,
       nen khong coi mot lan tai la ca van de thanh bai:
         - Giu lai phan da tai trong thu muc patch, lan sau TAI TIEP
           (Range) tu dung cho dut thay vi tai lai tu dau.
         - Ket noi dau lai (nhan duoc it hon 1 KB/s lien tuc 60 giay)
           -> coi nhu loi va thu lai, khong doi ca 30 phut.
         - File lon: Google tra ve trang xac nhan kem so "uuid" ->
           tu dong tai lai kem uuid (GET, van loi thi POST).
         - File da tai xong nhung giai nen loi -> tao file .ok de
           lan sau giai nen lai, khong tai lai nua.
    */

    char fileId[128] = "";
    char driveUuid[128] = "";
    bool usePost = false;
    bool downloaded = false;

    /* Rut id file Google Drive ra khoi link da chuan hoa */
    {
        const char *p = strstr(
            url,
            "drive.usercontent.google.com/download?id="
        );

        if (p) {
            p += strlen("drive.usercontent.google.com/download?id=");

            size_t i = 0;

            while (p[i] &&
                   i + 1 < sizeof(fileId) &&
                   (isalnum((unsigned char)p[i]) ||
                    p[i] == '-' || p[i] == '_')) {
                fileId[i] = p[i];
                i++;
            }

            fileId[i] = '\0';
        }
    }

    if (fileSizeOf(archivePath) > 0 && fileIsReadable(okPath)) {
        /* Lan truoc da tai xong file nen -> tai bo qua, giai nen lai */
        downloaded = true;

        setPatchMessage("Đã có file nén trên SD - giải nén lại...");
    }

    /*
       Patch tach nhieu phan tren GitHub Release (file > 2 GB):
       link ket thuc bang ".001" -> tai lan luot .001, .002, ... noi vao
       cung 1 file nen, co tai tiep tung phan.
    */
    char partStatePath[MAX_ARCHIVE_PATH];

    snprintf(
        partStatePath,
        sizeof(partStatePath),
        "%s/%s.parts",
        patchDirLocal,
        id
    );

    if (!downloaded && isMultiPartUrl(url)) {
        int r = downloadMultiPart(url, archivePath, partStatePath);

        patchTotalOverride = 0;

        if (r != 1) {
            if (r < 0)
                setPatchMessage(
                    "Đã hủy tải - giữ phần đã tải, nhấn A để tải tiếp"
                );

            SDL_AtomicSet(&patchStatus, -1);
            SDL_AtomicSet(&patchDone, 1);
            SDL_AtomicSet(&patchBusy, 0);

            return 0;
        }

        downloaded = true;
    }

    /*
       File tren GitHub Release (>= 8 MB): tai song song nhieu ket noi.
       Dang tai do kieu song song (co file .seg) thi BAT BUOC tai tiep kieu
       nay (file da duoc dat san du kich thuoc, khong dung cach cu duoc).
    */
    if (!downloaded && !driveUuid[0] &&
        strstr(url, "github.com/") && strstr(url, "/releases/download/")) {
        char segPath[MAX_ARCHIVE_PATH + 8];

        snprintf(segPath, sizeof(segPath), "%s.seg", archivePath);

        bool segExists = fileSizeOf(segPath) > 0;
        long long have0 = fileSizeOf(archivePath);

        if (segExists || have0 <= 0) {
            long code = 0;
            long long sz = -1;

            setPatchMessage("Đang kiểm tra file patch...");

            for (int t = 0; t < 3 && sz <= 0 && running && !patchCancel; t++) {
                sz = probePartSize(url, &code);

                if (sz <= 0)
                    SDL_Delay(800);
            }

            if (sz >= PAR_MIN_SIZE) {
                int r = 0;

                patchTotalOverride = (curl_off_t)sz;

                for (int a = 1;
                     a <= PATCH_MAX_ATTEMPTS && running && !patchCancel;
                     a++) {
                    r = parallelFetch(url, archivePath, 0, sz, segPath);

                    if (r != 0)
                        break;

                    SDL_Delay(500);
                }

                patchTotalOverride = 0;

                if (r == 1) {
                    downloaded = true;
                } else if (r != 2) {
                    if (r == -1 || !running || patchCancel)
                        setPatchMessage(
                            "Đã hủy tải - giữ phần đã tải, nhấn A để tải tiếp");
                    else
                        setPatchMessage(
                            "Tải chưa xong - giữ phần đã tải, nhấn A để tải tiếp");

                    SDL_AtomicSet(&patchStatus, -1);
                    SDL_AtomicSet(&patchDone, 1);
                    SDL_AtomicSet(&patchBusy, 0);

                    return 0;
                }
                /* r == 2: may chu khong ho tro tai tung doan -> cach cu */
            } else if (segExists) {
                if (sz > 0) {
                    /* File tren GitHub da doi (nho hon) -> tai lai tu dau */
                    remove(segPath);
                    remove(archivePath);
                } else {
                    setPatchMessagef(
                        "Không kết nối được file patch (HTTP %ld) - nhấn A để thử lại",
                        code);

                    SDL_AtomicSet(&patchStatus, -1);
                    SDL_AtomicSet(&patchDone, 1);
                    SDL_AtomicSet(&patchBusy, 0);

                    return 0;
                }
            }
        }
    }

    for (int attempt = 1;
         !downloaded &&
         attempt <= PATCH_MAX_ATTEMPTS &&
         running && !patchCancel;
         attempt++) {

        long long have = fileSizeOf(archivePath);

        /* Phan tai duoc lan truoc ma la trang web -> xoa di tai lai */
        if (have > 0) {
            char head[64];

            readFileHead(archivePath, head, sizeof(head));

            if (headIsHtml(head)) {
                remove(archivePath);
                remove(okPath);
                have = 0;
            }
        }

        patchResumeBase = (curl_off_t)have;
        patchSampleTick = 0;
        patchSampleBytes = 0;

        if (have > 0)
            setPatchMessagef(
                "Tải tiếp phần còn lại (lần %d/%d)...",
                attempt,
                PATCH_MAX_ATTEMPTS
            );
        else if (attempt > 1)
            setPatchMessagef(
                "Đang thử tải lại (lần %d/%d)...",
                attempt,
                PATCH_MAX_ATTEMPTS
            );
        else
            setPatchMessage("Đang tải patch...");

        FILE *file = fopen(archivePath, have > 0 ? "ab" : "wb");

        if (!file) {
            setPatchMessage("Không mở được file trên thẻ SD");

            SDL_AtomicSet(&patchStatus, -1);
            SDL_AtomicSet(&patchDone, 1);
            SDL_AtomicSet(&patchBusy, 0);

            return 0;
        }

        CURL *curl = curl_easy_init();

        if (!curl) {
            fclose(file);

            if (have == 0)
                remove(archivePath);

            setPatchMessage("Không khởi tạo được CURL");

            SDL_AtomicSet(&patchStatus, -1);
            SDL_AtomicSet(&patchDone, 1);
            SDL_AtomicSet(&patchBusy, 0);

            return 0;
        }

        char effectiveUrl[1400];
        char postFields[512];

        postFields[0] = '\0';

        if (driveUuid[0] && fileId[0]) {
            snprintf(
                effectiveUrl,
                sizeof(effectiveUrl),
                "https://drive.usercontent.google.com/download"
                "?id=%s&export=download&confirm=t&uuid=%s",
                fileId,
                driveUuid
            );
        } else {
            snprintf(effectiveUrl, sizeof(effectiveUrl), "%s", url);
        }

        curl_easy_setopt(curl, CURLOPT_URL, effectiveUrl);

        if (usePost && driveUuid[0] && fileId[0]) {
            snprintf(
                postFields,
                sizeof(postFields),
                "id=%s&export=download&confirm=t&uuid=%s",
                fileId,
                driveUuid
            );

            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, postFields);
        }

        curl_easy_setopt(
            curl,
            CURLOPT_WRITEFUNCTION,
            patchWriteCallback
        );

        curl_easy_setopt(
            curl,
            CURLOPT_WRITEDATA,
            file
        );

        applyCommonCurlOptions(curl);

        if (have > 0) {
            curl_easy_setopt(
                curl,
                CURLOPT_RESUME_FROM_LARGE,
                (curl_off_t)have
            );
        }

        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, DOWNLOAD_TIMEOUT);

        /*
           Ket noi "dau" (nhan duoc it hon 1 KB/s lien tuc 60 giay)
           -> coi nhu loi va thu lai, khong cho doi 30 phut.
        */
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);

        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

        curl_easy_setopt(
            curl,
            CURLOPT_XFERINFOFUNCTION,
            downloadProgress
        );

        CURLcode result = curl_easy_perform(curl);

        long httpCode = 0;

        curl_easy_getinfo(
            curl,
            CURLINFO_RESPONSE_CODE,
            &httpCode
        );

        curl_easy_cleanup(curl);

        bool fileOK = (fclose(file) == 0);

        /* Thoat app hoac bam B huy: giu lai phan da tai duoc */
        if (!running || patchCancel) {
            setPatchMessage(
                "Đã hủy tải - giữ phần đã tải, nhấn A để tải tiếp"
            );

            SDL_AtomicSet(&patchStatus, -1);
            SDL_AtomicSet(&patchDone, 1);
            SDL_AtomicSet(&patchBusy, 0);

            return 0;
        }

        /* The SD day hoac loi ghi -> tai lai cung loi, dung luon */
        if (result == CURLE_WRITE_ERROR || !fileOK) {
            remove(archivePath);
            remove(okPath);

            setPatchMessage("Tải thất bại: lỗi ghi file trên thẻ SD");

            SDL_AtomicSet(&patchStatus, -1);
            SDL_AtomicSet(&patchDone, 1);
            SDL_AtomicSet(&patchBusy, 0);

            return 0;
        }

        long long nowSize = fileSizeOf(archivePath);

        /*
           Google Drive tra ve trang web (HTTP 200) thay vi file nen.
           Trang xac nhan file lon co kem input "uuid" -> tai lai kem
           uuid; trang bao gioi han luot tai thi bao ro nguyen nhan.
        */
        if (nowSize > 0 && nowSize < 1024 * 1024) {
            char head[64];

            readFileHead(archivePath, head, sizeof(head));

            if (headIsHtml(head)) {
                char uuid[128];

                if (!driveUuid[0] &&
                    htmlHiddenValue(
                        archivePath,
                        "uuid",
                        uuid,
                        sizeof(uuid))) {
                    snprintf(
                        driveUuid,
                        sizeof(driveUuid),
                        "%s",
                        uuid
                    );

                    remove(archivePath);
                    remove(okPath);

                    setPatchMessage(
                        "Google Drive cần xác nhận - đang tải lại..."
                    );

                    continue;
                }

                if (driveUuid[0] && !usePost) {
                    usePost = true;

                    remove(archivePath);
                    remove(okPath);

                    setPatchMessage("Đang thử tải lại kiểu POST...");

                    continue;
                }

                bool quota = driveQuotaExceeded(archivePath);

                remove(archivePath);
                remove(okPath);

                setPatchMessage(quota
                    ? "Google Drive giới hạn lượt tải file này - thử lại sau vài giờ"
                    : "Link trả về trang web, không phải file nén");

                SDL_AtomicSet(&patchStatus, -1);
                SDL_AtomicSet(&patchDone, 1);
                SDL_AtomicSet(&patchBusy, 0);

                return 0;
            }
        }

        /* Server bo qua Range, gui lai ca file -> du lieu cu bi trung */
        if (result == CURLE_OK && have > 0 && httpCode == 200) {
            remove(archivePath);
            remove(okPath);

            continue;
        }

        /* Range khong khop voi file tren server -> xoa, tai lai tu dau */
        if (result == CURLE_OK && httpCode == 416) {
            remove(archivePath);
            remove(okPath);

            continue;
        }

        if (result == CURLE_OK &&
            (httpCode == 200 || httpCode == 206)) {
            downloaded = true;
            break;
        }

        /*
           Loi mang (mat song, qua cham, vuot 30 phut): GIU lai phan
           da tai de thu tiep o vong lap sau.
        */

        int nextAttempt = attempt + 1;

        if (nextAttempt > PATCH_MAX_ATTEMPTS)
            nextAttempt = PATCH_MAX_ATTEMPTS;

        setPatchMessagef(
            "%s - thử lại lần %d/%d (đã tải %lld KB)",
            curl_easy_strerror(result),
            nextAttempt,
            PATCH_MAX_ATTEMPTS,
            nowSize / 1024
        );

        SDL_Delay(500);
    }

    if (!downloaded) {
        long long kept = fileSizeOf(archivePath);

        if (kept > 0)
            setPatchMessagef(
                "Tải chưa xong - giữ %lld KB, nhấn A để tải tiếp",
                kept / 1024
            );
        else
            setPatchMessage("Tải thất bại - không tải được file");

        SDL_AtomicSet(&patchStatus, -1);
        SDL_AtomicSet(&patchDone, 1);
        SDL_AtomicSet(&patchBusy, 0);

        return 0;
    }

    /* Danh dau da tai xong de lan sau chi giai nen, khong tai lai */
    {
        FILE *ok = fopen(okPath, "wb");

        if (ok) {
            fputc('1', ok);
            fclose(ok);
        }

        /* Da tai du cac phan -> bo file ghi tien do tung phan */
        remove(partStatePath);
    }

    SDL_AtomicSet(&patchProgress, 100);
    SDL_AtomicSet(&patchStatus, 3);

    setPatchMessage("Đang giải nén...");

    /*
       Cach cai (Cai dat):
       - Tu dong: giai nen thang thu muc Title ID vao thu muc mod cua CFW
         (atmosphere/contents hoac sxos/titles) -> tai xong la choi.
       - Thu cong: giai nen vao <thu muc tai>/<id>/ (bat dau tu Title ID),
         nguoi dung tu chep tay o muc Da Tai > Da tai.
       Goi khong co thu muc Title ID: luon giai nen vao <thu muc tai>/<id>/.
    */
    bool autoInstall = (installMode == 0);
    char installedTids[512] = "";
    char manualDir[MAX_ARCHIVE_PATH];

    snprintf(manualDir, sizeof(manualDir), "%s/%s", patchDirLocal, id);

    /* Ban giai nen cu cua game nay (thu cong) -> xoa de khong lan file cu */
    if (directoryExists(manualDir))
        removeDirAndContents(manualDir);

    if (!extractArchive(archivePath, manualDir,
                        autoInstall ? extractDirLocal : NULL,
                        installedTids, sizeof(installedTids))) {

        if (!running || patchCancel) {
            setPatchMessage(
                "Đã hủy - giữ file nén, nhấn A để giải nén lại"
            );
        } else {
            /*
               Giai nen that bai:
               GIU file archive de khong phai tai lai.
            */

            setPatchMessage(
                "Giải nén thất bại - đã giữ file nén"
            );
        }

        SDL_AtomicSet(&patchStatus, -1);
        SDL_AtomicSet(&patchDone, 1);
        SDL_AtomicSet(&patchBusy, 0);

        return 0;
    }

    /* Cai tu dong: ghi lai cac Title ID cua game nay (nhan "DA TAI") */
    bool installedOk = autoInstall && installedTids[0];

    {
        char marker[MAX_ARCHIVE_PATH];

        snprintf(marker, sizeof(marker), "%s/%s.txt", INSTALLED_DIR, id);

        if (installedOk) {
            /* Cai lai patch: bo ban "dang tat" cu cua cac Title ID nay */
            char tl[512];

            snprintf(tl, sizeof(tl), "%s", installedTids);

            char *sv = NULL;

            for (char *t = strtok_r(tl, "\n", &sv); t; t = strtok_r(NULL, "\n", &sv)) {
                char dp[MAX_ARCHIVE_PATH];

                snprintf(dp, sizeof(dp), "%s/disabled/%s", STORE_DIR, t);

                if (directoryExists(dp))
                    removeDirAndContents(dp);
            }

            makeDirectory(INSTALLED_DIR);

            FILE *mf = fopen(marker, "wb");

            if (mf) {
                fputs(installedTids, mf);
                fclose(mf);
            }
        } else {
            remove(marker);
        }
    }

    /* Xong: bo file nen tam (da co ban cai / ban giai nen) */
    remove(okPath);
    remove(archivePath);

    if (installedOk)
        setPatchMessage("Đã tải và cài xong - mở game để chơi");
    else if (autoInstall)
        setPatchMessage("Gói không có thư mục Title ID nên chưa tự cài được - "
                        "đã giải nén vào thư mục tải để chép tay");
    else
        setPatchMessage("Đã tải xong - vào Đã Tải > Đã tải để chép tay");


    SDL_AtomicSet(&patchStatus, 1);
    SDL_AtomicSet(&patchDone, 1);
    SDL_AtomicSet(&patchBusy, 0);

    return 0;
}

/* =====================================================
   BAT DAU TAI PATCH
   ===================================================== */

/*
   id lay tu JSON tren mang -> dung lam ten thu muc tren SD.
   Chi cho phep chu, so, '-', '_', '.' de tranh ghi ra ngoai thu muc
   (vi du id = "../../atmosphere").
*/
static void makeSafeFolderName(
    const char *source,
    char *dest,
    size_t destSize
) {
    size_t j = 0;

    if (source) {
        for (size_t i = 0; source[i] && j + 1 < destSize; i++) {
            unsigned char c = (unsigned char)source[i];

            if (isalnum(c) || c == '-' || c == '_' || c == '.')
                dest[j++] = (char)c;
            else
                dest[j++] = '_';
        }
    }

    dest[j] = '\0';

    for (size_t k = 0; dest[k] == '.'; k++)
        dest[k] = '_';

    if (dest[0] == '\0')
        snprintf(dest, destSize, "game");
}

/*
   Doi link Google Drive dang
     https://drive.google.com/uc?export=download&id=XXXX
     https://drive.google.com/file/d/XXXX/view
   sang link tai truc tiep (co confirm=t) de file lon khong bi tra ve
   trang canh bao "khong quet duoc virus" (HTML) thay vi file that.
*/
static void normalizeDownloadUrl(
    const char *input,
    char *output,
    size_t outputSize
) {
    const char *idStart = NULL;

    if (strstr(input, "drive.google.com/")) {
        const char *p = strstr(input, "/file/d/");

        if (p) {
            idStart = p + strlen("/file/d/");
        } else {
            p = strstr(input, "id=");

            if (p && (p == input || p[-1] == '?' || p[-1] == '&'))
                idStart = p + 3;
        }
    }

    if (idStart) {
        char id[128];
        size_t n = 0;

        while (idStart[n] &&
               n + 1 < sizeof(id) &&
               (isalnum((unsigned char)idStart[n]) ||
                idStart[n] == '-' || idStart[n] == '_')) {
            id[n] = idStart[n];
            n++;
        }

        id[n] = '\0';

        if (n > 0) {
            snprintf(
                output, outputSize,
                "https://drive.usercontent.google.com/download"
                "?id=%s&export=download&confirm=t",
                id
            );
            return;
        }
    }

    snprintf(output, outputSize, "%s", input);
}

static const char *patchChosenUrl = NULL;

static bool nsReady;
static bool isTitleIdToken(const char *t, size_t len);

/* =====================================================
   KIEM TRA MAY DA CAI GAME (DUNG VUNG) TRUOC KHI TAI PATCH
   Chi xet Title ID (moi vung 1 Title ID), khong xet phien ban / DLC.
   ===================================================== */

static bool gateOpen = false;               /* hop thong bao "chua cai game" */
static char gateTids[96] = "";

static struct { u64 tid; int state; Uint32 tick; } gateCache[32];
static int gateCacheCount = 0;

/* 1 = da cai, 0 = chua cai, -1 = khong kiem tra duoc */
static int gameInstalledState(u64 tid)
{
    if (!nsReady || !tid)
        return -1;

    Uint32 now = SDL_GetTicks();

    for (int i = 0; i < gateCacheCount; i++)
        if (gateCache[i].tid == tid && now - gateCache[i].tick < 5000)
            return gateCache[i].state;

    NsApplicationContentMetaStatus st[8];
    s32 cnt = 0;
    Result rc = nsListApplicationContentMetaStatus(tid, 0, st, 8, &cnt);
    int state = (R_SUCCEEDED(rc) && cnt > 0) ? 1 : 0;

    int slot = -1;

    for (int i = 0; i < gateCacheCount; i++)
        if (gateCache[i].tid == tid)
            slot = i;

    if (slot < 0)
        slot = gateCacheCount < 32 ? gateCacheCount++ : (int)(tid % 32);

    gateCache[slot].tid = tid;
    gateCache[slot].state = state;
    gateCache[slot].tick = now;
    return state;
}

/* Title ID can cho 1 lua chon: ghi trong ten file, khong thi title_id */
static void optionRequiredTids(const Game *g, int opt, char *out, size_t size)
{
    if (opt >= 0 && opt < g->patchOptCount && g->patchOpts[opt].tid[0])
        snprintf(out, size, "%s", g->patchOpts[opt].tid);
    else
        snprintf(out, size, "%s", g->title_id);
}

/* 1 = co game, 0 = chua co game, -1 = khong kiem tra duoc (cho tai) */
static int optionGameState(const Game *g, int opt)
{
    char list[96];
    bool anyTid = false;
    bool unknown = false;

    optionRequiredTids(g, opt, list, sizeof(list));

    for (const char *p = list; *p;)
    {
        while (*p && !isxdigit((unsigned char)*p))
            p++;

        const char *e = p;

        while (isxdigit((unsigned char)*e))
            e++;

        if (isTitleIdToken(p, (size_t)(e - p)))
        {
            anyTid = true;

            int st = gameInstalledState(strtoull(p, NULL, 16));

            if (st == 1)
                return 1;

            if (st < 0)
                unknown = true;
        }

        p = e;
    }

    return (!anyTid || unknown) ? -1 : 0;
}

static bool fileExists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* Ten thu muc / file luu tru cua game (giong luong tai patch) */
static void gameStoreId(const Game *g, char *out, size_t size)
{
    makeSafeFolderName(g->id[0] ? g->id
                                : (g->title_id[0] ? g->title_id : g->title),
                       out, size);
}

/* Game nay dang duoc tai (luong tai nen) */
static bool isDownloadingGame(const Game *g)
{
    if (!SDL_AtomicGet(&patchBusy))
        return false;

    char id[100];

    gameStoreId(g, id, sizeof(id));
    return strcmp(id, patchGameId) == 0;
}

/* Game co phan tai do (da tam dung): co file .archive, chua co .ok */
static bool gameHasPartial(const Game *g)
{
    char id[100];
    char path[MAX_ARCHIVE_PATH];

    gameStoreId(g, id, sizeof(id));

    if (isDownloadingGame(g))
        return false;

    snprintf(path, sizeof(path), "%s/%s.ok", patchDirLocal, id);

    if (fileExists(path))
        return false;

    snprintf(path, sizeof(path), "%s/%s.archive", patchDirLocal, id);
    return fileExists(path);
}

/* Xoa phan tai do cua 1 game (file nen, .seg, .parts, .ok) */
static void deletePartialFiles(const char *id)
{
    static const char *const fmts[] = {
        "%s/%s.archive", "%s/%s.archive.seg", "%s/%s.parts", "%s/%s.ok"
    };
    char path[MAX_ARCHIVE_PATH];

    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++)
    {
        snprintf(path, sizeof(path), fmts[i], patchDirLocal, id);
        remove(path);
    }
}

static int dlQueueFind(const char *id);
static void dlQueueRemove(int i);

/* Bat dau luong tai patch voi thong tin da chuan bi san */
static void startDownloadRaw(const char *id, const char *title, const char *url)
{
    if (SDL_AtomicGet(&patchBusy))
        return;

    if (patchThread) {
        SDL_WaitThread(patchThread, NULL);
        patchThread = NULL;
    }

    snprintf(patchGameId, sizeof(patchGameId), "%s", id);
    snprintf(patchGameTitle, sizeof(patchGameTitle), "%s", title);
    snprintf(patchGameUrl, sizeof(patchGameUrl), "%s", url);

    /* Bat dau tai game dang nam trong hang cho -> bo khoi hang cho */
    dlQueueRemove(dlQueueFind(id));

    SDL_AtomicSet(&patchDone, 0);
    SDL_AtomicSet(&patchStatus, 2);
    SDL_AtomicSet(&patchProgress, 0);
    SDL_AtomicSet(&patchDoneKb, 0);
    SDL_AtomicSet(&patchTotalKb, 0);
    SDL_AtomicSet(&patchSpeedKb, 0);

    patchSampleTick = 0;
    patchSampleBytes = 0;

    patchCancel = false;
    patchDiscard = false;

    SDL_AtomicSet(&patchBusy, 1);
    patchResultHandled = false;

    patchThread = SDL_CreateThreadWithStackSize(
        patchDownloadThread,
        "PatchDownload",
        THREAD_STACK_SIZE,
        NULL
    );

    if (!patchThread) {
        SDL_AtomicSet(&patchBusy, 0);
        SDL_AtomicSet(&patchStatus, -1);
        SDL_AtomicSet(&patchDone, 1);

        setPatchMessage("KHONG TAO DUOC DOWNLOAD THREAD");
    }
}

/* =====================================================
   HANG CHO TAI: dang tai 1 game ma bam tai game khac -> xep hang,
   tai xong (hoac huy) game dang tai thi tu tai game tiep theo.
   ===================================================== */
#define DLQ_MAX 20

typedef struct {
    char id[100];
    char title[sizeof(patchGameTitle)];
    char url[sizeof(patchGameUrl)];
} DlQueueItem;

static DlQueueItem dlQueue[DLQ_MAX];
static int dlQueueCount = 0;

/* Vi tri trong hang cho (0 = tiep theo), -1 neu khong co */
static int dlQueueFind(const char *id)
{
    for (int i = 0; i < dlQueueCount; i++)
        if (strcmp(dlQueue[i].id, id) == 0)
            return i;

    return -1;
}

static void dlQueueRemove(int i)
{
    if (i < 0 || i >= dlQueueCount)
        return;

    memmove(&dlQueue[i], &dlQueue[i + 1],
            sizeof(DlQueueItem) * (size_t)(dlQueueCount - i - 1));
    dlQueueCount--;
}

/* Tai game tiep theo trong hang cho (neu co) */
static void dlQueueStartNext(void)
{
    if (dlQueueCount <= 0 || SDL_AtomicGet(&patchBusy))
        return;

    DlQueueItem it = dlQueue[0];

    dlQueueRemove(0);
    startDownloadRaw(it.id, it.title, it.url);
}

static void startPatchDownload(void) {
    if (selected < 0 || selected >= gameCount)
        return;

    /* Chi cho tai khi may da cai dung game (dung vung) */
    {
        const Game *g = &games[selected];
        const char *want = (patchChosenUrl && patchChosenUrl[0])
                               ? patchChosenUrl : g->patch_url;
        int opt = -1;

        for (int i = 0; i < g->patchOptCount && i < 12; i++)
            if (strcmp(g->patchOpts[i].url, want) == 0)
                opt = i;

        if (opt < 0 && g->patchOptCount == 1)
            opt = 0;

        if (optionGameState(g, opt) == 0)
        {
            optionRequiredTids(g, opt, gateTids, sizeof(gateTids));
            patchChosenUrl = NULL;
            gateOpen = true;
            setPatchMessage("Máy chưa cài game này (đúng vùng)");
            return;
        }
    }

    if (!games[selected].patch_url[0]) {
        setPatchMessage("Game này chưa có patch");
        return;
    }

    /* Thong tin game nay (thu muc luu, ten, link phien ban da chon) */
    char qId[100];
    char qTitle[sizeof(patchGameTitle)];
    char qUrl[sizeof(patchGameUrl)];

    gameStoreId(&games[selected], qId, sizeof(qId));
    snprintf(qTitle, sizeof(qTitle), "%s", games[selected].title);
    normalizeDownloadUrl(patchChosenUrl && patchChosenUrl[0]
                             ? patchChosenUrl
                             : games[selected].patch_url,
                         qUrl, sizeof(qUrl));
    patchChosenUrl = NULL;

    /* Dang tai game khac: them vao hang cho */
    if (SDL_AtomicGet(&patchBusy)) {
        if (strcmp(qId, patchGameId) == 0)
            return;

        int pos = dlQueueFind(qId);

        if (pos >= 0) {
            setPatchMessage("Game này đã ở trong hàng chờ");
            return;
        }

        if (dlQueueCount >= DLQ_MAX) {
            setPatchMessage("Hàng chờ đã đầy");
            return;
        }

        DlQueueItem *it = &dlQueue[dlQueueCount++];

        snprintf(it->id, sizeof(it->id), "%s", qId);
        snprintf(it->title, sizeof(it->title), "%s", qTitle);
        snprintf(it->url, sizeof(it->url), "%s", qUrl);
        setPatchMessagef("Đã thêm vào hàng chờ (thứ %d)", dlQueueCount);
        return;
    }

    startDownloadRaw(qId, qTitle, qUrl);
}

/* =====================================================
   KIEM TRA GAME DA GIAI NEN
   ===================================================== */

static bool directoryExists(const char *path) {
    if (!path || !path[0])
        return false;

    /*
       Goc the SD: stat("sdmc:/") tren Switch co the bao loi du thu muc
       ton tai -> truoc day chon "sdmc:/" thi mo lai app bi ve mac dinh.
    */
    if (strcmp(path, "sdmc:/") == 0 || strcmp(path, "sdmc:") == 0)
        return true;

    char p[MAX_PATH_LEN];

    snprintf(p, sizeof(p), "%s", path);

    /* Bo "/" o cuoi (stat "abc/" co the loi) */
    size_t len = strlen(p);

    while (len > 6 && p[len - 1] == '/')
        p[--len] = '\0';

    struct stat st;

    if (stat(p, &st) == 0)
        return S_ISDIR(st.st_mode);

    /* stat loi: thu mo thu muc truc tiep */
    DIR *d = opendir(p);

    if (d) {
        closedir(d);
        return true;
    }

    return false;
}

static bool directoryHasContent(const char *path) {
    DIR *dir = opendir(path);

    if (!dir)
        return false;

    bool found = false;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        found = true;
        break;
    }

    closedir(dir);

    return found;
}

/* Game da "cai thang" (file installed/<id>.txt) va Title ID con tren the */
static bool installedMarkerPresent(const char *folder)
{
    char marker[MAX_PATH_LEN];
    char line[64];
    bool any = false;

    snprintf(marker, sizeof(marker), "%s/%s.txt", STORE_DIR "/installed",
             folder);

    FILE *mf = fopen(marker, "rb");

    if (!mf) {
        /* Goi khong co Title ID -> da giai nen vao thu muc mac dinh */
        if (!isCfwContentsDir(extractDirLocal))
            return false;

        char alt[MAX_PATH_LEN];

        snprintf(alt, sizeof(alt), "%s/%s", EXTRACT_DIR, folder);
        return directoryExists(alt) && directoryHasContent(alt);
    }

    while (!any && fgets(line, sizeof(line), mf)) {
        line[strcspn(line, "\r\n")] = '\0';

        if (strlen(line) != 16)
            continue;

        char tidPath[MAX_PATH_LEN];

        snprintf(tidPath, sizeof(tidPath), "%s/%s", extractDirLocal, line);

        if (directoryExists(tidPath))
            any = true;
    }

    fclose(mf);
    return any;
}

/*
   Chi bao "ĐÃ CÓ PATCH" khi patch da tai ve MAY va da giai nen xong:
   thu muc extracted/<id> ton tai va ben trong co file.
*/
static void refreshGamePatchState(void) {
    for (int i = 0; i < gameCount; i++) {
        Game *g = &games[i];

        g->hasPatch = 0;

        char folder[100];

        makeSafeFolderName(
            g->id[0]
                ? g->id
                : (g->title_id[0] ? g->title_id : g->title),
            folder,
            sizeof(folder)
        );

        if (!folder[0])
            continue;

        char path[MAX_PATH_LEN];

        int n = snprintf(
            path, sizeof(path), "%s/%s", extractDirLocal, folder
        );

        if (n < 0 || (size_t)n >= sizeof(path))
            continue;

        if (directoryExists(path) && directoryHasContent(path)) {
            g->hasPatch = 1;
            continue;
        }

        /* Cai tu dong: con it nhat 1 thu muc Title ID da ghi nho */
        if (installedMarkerPresent(folder)) {
            g->hasPatch = 1;
            continue;
        }

        /* Cai thu cong: ban giai nen trong thu muc tai patch */
        snprintf(path, sizeof(path), "%s/%s", patchDirLocal, folder);

        if (directoryExists(path) && directoryHasContent(path))
            g->hasPatch = 1;
    }
}

/* =====================================================
   QUET GAME DA GIAI NEN
   ===================================================== */

static int scanExtractedGames(void) {
    downloadedGameCount = 0;

    /*
       Che do cai thang (atmosphere/contents): thu muc nay con chua mod
       khac, nen dem theo danh sach game da cai (installed/<id>.txt).
    */
    bool direct = (installMode == 0) || isCfwContentsDir(extractDirLocal);
    const char *base = installMode == 1 ? patchDirLocal : extractDirLocal;

    /* Thu cong: dem thu muc game trong thu muc tai patch */
    if (installMode == 1)
        direct = false;

    DIR *dir = opendir(direct ? INSTALLED_DIR : base);

    if (!dir)
        return 0;

    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        char path[MAX_PATH_LEN];

        int n = snprintf(
            path,
            sizeof(path),
            "%s/%s",
            base,
            entry->d_name
        );

        if (n < 0 || (size_t)n >= sizeof(path))
            continue;

        char stem[sizeof(((Game *)0)->id)];

        snprintf(stem, sizeof(stem), "%s", entry->d_name);

        if (direct) {
            char *dot = strrchr(stem, '.');

            if (!dot || strcmp(dot, ".txt") != 0)
                continue;

            *dot = '\0';

            if (!installedMarkerPresent(stem))
                continue;
        } else if (!directoryExists(path)) {
            continue;
        }

        if (!reserveGames(
                &downloadedGames,
                &downloadedCapacity,
                downloadedGameCount + 1)) {
            break;
        }

        Game g = {0};

        snprintf(
            g.id,
            sizeof(g.id),
            "%s",
            stem
        );

        snprintf(
            g.title,
            sizeof(g.title),
            "%s",
            stem
        );

        snprintf(
            g.status,
            sizeof(g.status),
            "ĐÃ GIẢI NÉN"
        );

        snprintf(
            g.version,
            sizeof(g.version),
            "-"
        );

        snprintf(
            g.description,
            sizeof(g.description),
            "Patch đã có trên thẻ SD"
        );

        downloadedGames[downloadedGameCount++] = g;
    }

    closedir(dir);

    return downloadedGameCount;
}

/* =====================================================
   THEM MOT FILE VAO DANH SACH DUYET FILE
   ===================================================== */

static bool addBrowserItem(
    const char *name,
    const char *path,
    bool isDirectory
) {
    if (!reserveBrowserItems(browserCount + 1))
        return false;

    BrowserItem *item = &browserItems[browserCount];

    memset(item, 0, sizeof(BrowserItem));

    snprintf(
        item->name,
        sizeof(item->name),
        "%s",
        name
    );

    snprintf(
        item->path,
        sizeof(item->path),
        "%s",
        path
    );

    item->isDirectory = isDirectory;

    browserCount++;

    return true;
}

/* =====================================================
   MO THU MUC VA DOC DANH SACH FILE
   ===================================================== */

static int browserItemCompare(const void *pa, const void *pb) {
    const BrowserItem *a = (const BrowserItem *)pa;
    const BrowserItem *b = (const BrowserItem *)pb;

    if (a->isDirectory != b->isDirectory)
        return a->isDirectory ? -1 : 1;

    return strcasecmp(a->name, b->name);
}

/* ---- Ten game theo Title ID (thu muc dang 0100XXXXXXXXXXXX) ---- */

static bool nsReady = false;   /* khai bao truoc o phan kiem tra game */
static NsApplicationControlData *nsBuf = NULL;

typedef struct {
    u64 tid;
    char name[96];
} TidNameCache;

static TidNameCache tidCache[256];
static int tidCacheCount = 0;

static bool parseTitleIdName(const char *name, u64 *out)
{
    if (strlen(name) != 16)
        return false;

    for (int i = 0; i < 16; i++)
    {
        if (!isxdigit((unsigned char)name[i]))
            return false;
    }

    *out = strtoull(name, NULL, 16);

    return true;
}

static void lookupTitleName(u64 tid, char *out, size_t size)
{
    out[0] = '\0';

    for (int i = 0; i < tidCacheCount; i++)
    {
        if (tidCache[i].tid == tid)
        {
            snprintf(out, size, "%s", tidCache[i].name);
            return;
        }
    }

    char found[96] = "";

    /* 1) Game da cai trong may: hoi he thong (giong DBI) */
    if (nsReady)
    {
        if (!nsBuf)
            nsBuf = malloc(sizeof(NsApplicationControlData));

        if (nsBuf)
        {
            u64 actual = 0;

            if (R_SUCCEEDED(nsGetApplicationControlData(
                    NsApplicationControlSource_Storage, tid, nsBuf,
                    sizeof(NsApplicationControlData), &actual)) &&
                actual >= sizeof(nsBuf->nacp))
            {
                for (int l = 0; l < 16; l++)
                {
                    if (nsBuf->nacp.lang[l].name[0])
                    {
                        snprintf(found, sizeof(found), "%s",
                                 nsBuf->nacp.lang[l].name);
                        break;
                    }
                }
            }
        }
    }

    /* 2) Chua cai: lay ten trong danh sach Kho Viet Hoa */
    if (!found[0])
    {
        for (int i = 0; i < gameCount; i++)
        {
            if (games[i].title_id[0] &&
                strtoull(games[i].title_id, NULL, 16) == tid)
            {
                snprintf(found, sizeof(found), "%s", games[i].title);
                break;
            }
        }
    }

    if (tidCacheCount < 256 && found[0])
    {
        tidCache[tidCacheCount].tid = tid;
        snprintf(tidCache[tidCacheCount].name,
                 sizeof(tidCache[tidCacheCount].name), "%s", found);
        tidCacheCount++;
    }

    snprintf(out, size, "%s", found);
}

/* File phu cua trinh tai patch (khong hien trong phan "Da tai") */
static bool hasHelperExt(const char *name)
{
    const char *dot = strrchr(name, '.');

    return dot && (strcmp(dot, ".ok") == 0 || strcmp(dot, ".seg") == 0 ||
                   strcmp(dot, ".parts") == 0);
}

/* Cung quy tac dat ten thu muc / file luu tru nhu khi tai patch */
static void storeNameForGame(const Game *g, char *out, size_t size)
{
    makeSafeFolderName(g->id[0] ? g->id
                                : (g->title_id[0] ? g->title_id : g->title),
                       out, size);
}

/* "<id>.archive" (thu muc tai patch) hoac "<id>" (thu muc giai nen)
   -> ten game tuong ung, de hien canh ten file */
static void gameTitleForStoreName(const char *name, bool isDir, char *out,
                                  size_t size)
{
    char base[256];

    snprintf(base, sizeof(base), "%s", name);

    if (!isDir) {
        char *dot = strrchr(base, '.');

        if (!dot || strcmp(dot, ".archive") != 0)
            return;

        *dot = '\0';
    }

    for (int i = 0; i < gameCount; i++) {
        char safe[256];

        storeNameForGame(&games[i], safe, sizeof(safe));

        if (strcmp(safe, base) == 0) {
            snprintf(out, size, "%s", games[i].title);
            return;
        }
    }
}

static void scanBrowserDirectory(const char *pathIn) {
    char path[MAX_PATH_LEN];

    /* pathIn co the tro thang vao browserPath nen copy ra truoc */
    snprintf(path, sizeof(path), "%s", pathIn);

    browserCount = 0;
    browserSelected = 0;
    browserScroll = 0;

    DIR *dir = opendir(path);

    if (!dir) {
        return;
    }

    snprintf(browserPath, sizeof(browserPath), "%s", path);

    size_t plen = strlen(path);
    const char *sep = (plen > 0 && path[plen - 1] == '/') ? "" : "/";

    /* Dang xem dung thu muc tai patch / thu muc giai nen? */
    bool inPatchDir = patchDirLocal[0] && strcmp(path, patchDirLocal) == 0;
    bool inExtractDir = extractDirLocal[0] &&
                        strcmp(path, extractDirLocal) == 0;

    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        char fullPath[MAX_PATH_LEN];

        int n = snprintf(fullPath, sizeof(fullPath), "%s%s%s",
                         path, sep, entry->d_name);

        if (n < 0 || (size_t)n >= sizeof(fullPath))
            continue;

        struct stat st;

        if (stat(fullPath, &st) != 0)
            continue;

        bool isDir = S_ISDIR(st.st_mode);

        /* Thu muc tai patch: an file phu cua trinh tai (.ok .seg .parts) */
        if (!isDir && inPatchDir && hasHelperExt(entry->d_name))
            continue;

        if (!addBrowserItem(entry->d_name, fullPath, isDir)) {
            break;
        }

        browserItems[browserCount - 1].size =
            isDir ? 0 : (long long)st.st_size;

        u64 tidValue = 0;

        if (isDir && parseTitleIdName(entry->d_name, &tidValue))
            lookupTitleName(tidValue, browserItems[browserCount - 1].label,
                            sizeof(browserItems[0].label));
        else if (inPatchDir || inExtractDir)
            gameTitleForStoreName(entry->d_name, isDir,
                                  browserItems[browserCount - 1].label,
                                  sizeof(browserItems[0].label));
    }

    closedir(dir);

    if (browserCount > 1)
        qsort(browserItems, browserCount, sizeof(BrowserItem),
              browserItemCompare);
}

/* =====================================================
   MO THU MUC GAME DA GIAI NEN
   ===================================================== */

static void openExtractedGame(int index) {
    if (index < 0 || index >= downloadedGameCount)
        return;

    char path[MAX_PATH_LEN];

    snprintf(
        path,
        sizeof(path),
        "%s/%s",
        extractDirLocal,
        downloadedGames[index].id
    );

    if (!directoryExists(path))
        return;

    scanBrowserDirectory(path);

    currentPage = PAGE_BROWSER;
}

/* =====================================================
   MO THU MUC CON
   ===================================================== */

static void openBrowserFolder(int index) {
    if (index < 0 || index >= browserCount)
        return;

    if (!browserItems[index].isDirectory)
        return;

    char path[MAX_PATH_LEN];

    snprintf(
        path,
        sizeof(path),
        "%s",
        browserItems[index].path
    );

    scanBrowserDirectory(path);
}

/* =====================================================
   XOA THU MUC VA TAT CA NOI DUNG BEN TRONG
   ===================================================== */

/* Protoype de xoa thu muc (duoc goi o fileMenuHandleChoice) */
static int removeDirAndContents(const char *path);


/* =====================================================
   QUAY LAI THU MUC CHA
   ===================================================== */

static void browserGoBack(void) {
    if (strcmp(browserPath, extractDirLocal) == 0) {
        currentPage = PAGE_EXTRACTED;
        return;
    }

    char parent[MAX_PATH_LEN];

    snprintf(
        parent,
        sizeof(parent),
        "%s",
        browserPath
    );

    size_t len = strlen(parent);

    while (len > 0 && parent[len - 1] == '/') {
        parent[len - 1] = '\0';
        len--;
    }

    char *lastSlash = strrchr(parent, '/');

    if (!lastSlash)
        return;

    *lastSlash = '\0';

    if (strlen(parent) < strlen(extractDirLocal) ||
        strncmp(parent, extractDirLocal, strlen(extractDirLocal)) != 0) {
        currentPage = PAGE_EXTRACTED;
        return;
    }

    scanBrowserDirectory(parent);
}

/* =====================================================
   XOA THU MUC VA TAT CA NOI DUNG BEN TRONG
   ===================================================== */

/*
   Trieu hoai removeDirAndContents.
*/
static int removeDirAndContents(const char *path) {
    DIR *dir = opendir(path);

    if (!dir)
        return -1;

    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;

        char fullPath[MAX_PATH_LEN];

        if (snprintf(fullPath, sizeof(fullPath), "%s/%s",
                     path, entry->d_name) >= (int)sizeof(fullPath))
            continue;

        struct stat st;

        if (stat(fullPath, &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode)) {
            if (removeDirAndContents(fullPath) != 0) {
                closedir(dir);
                return -1;
            }
        }
        else {
            if (remove(fullPath) != 0) {
                closedir(dir);
                return -1;
            }
        }
    }

    closedir(dir);

    if (remove(path) != 0)
        return -1;

    return 0;
}

// ============================================================
// PART 3/3 - UI, SEARCH, SCROLL, TOUCH, MAIN
// ============================================================

static TTF_Font *smallFont = NULL;

static SDL_Color whiteColor = {255, 255, 255, 255};
static SDL_Color grayColor  = {180, 185, 195, 255};
static SDL_Color blueColor  = {55, 125, 220, 255};
static SDL_Color greenColor = {55, 180, 110, 255};
static SDL_Color redColor   = {220, 70, 70, 255};

static int screenW = 1280;
static int screenH = 720;

static int touchStartX = -1;
static int touchStartY = -1;
static int touchLastY = -1;
static bool touchMoved = false;

static bool resultChecked = false;

/*
   Bat dau (hoac thu lai) viec tai danh sach game tu GitHub.
   Dung ca luc mo app lan dau va khi nguoi dung bam L de thu lai.
*/
static void startCatalogDownload(void)
{
    if (githubThread)
    {
        SDL_WaitThread(githubThread, NULL);
        githubThread = NULL;
    }

    catalogSize = 0;
    resultChecked = false;

    SDL_AtomicSet(&githubDone, 0);
    SDL_AtomicSet(&githubStatus, 0);
    SDL_AtomicSet(&githubCurlCode, 0);
    SDL_AtomicSet(&githubHttpCode, 0);

    if (!catalogBuffer)
        catalogBuffer = malloc(CATALOG_BUFFER_SIZE);

    if (!catalogBuffer)
    {
        SDL_AtomicSet(&githubCurlCode, -1);
        SDL_AtomicSet(&githubStatus, -1);
        SDL_AtomicSet(&githubDone, 1);
        return;
    }

    githubThread = SDL_CreateThreadWithStackSize(
        githubDownloadThread,
        "GitHubCatalog",
        THREAD_STACK_SIZE,
        NULL
    );

    if (!githubThread)
    {
        SDL_AtomicSet(&githubCurlCode, -1);
        SDL_AtomicSet(&githubStatus, -1);
        SDL_AtomicSet(&githubDone, 1);
    }
}

// ------------------------------------------------------------
// TEXT DRAWING
// ------------------------------------------------------------

static void drawText(const char *text, int x, int y,
                     TTF_Font *useFont, SDL_Color color);

static int drawWrappedText(
    const char *text,
    int x,
    int y,
    int maxWidth,
    int lineHeight,
    int maxLines,
    TTF_Font *useFont,
    SDL_Color color
)
{
    if (!text || !useFont || maxWidth <= 0 || maxLines <= 0)
        return 0;

    char line[1024] = "";
    const char *p = text;
    int lineCount = 0;

    while (*p && lineCount < maxLines)
    {
        while (*p == ' ' || *p == '\t' ||
               *p == '\r' || *p == '\n')
            p++;

        if (!*p)
            break;

        const char *word = p;

        while (*p && *p != ' ' && *p != '\t' &&
               *p != '\r' && *p != '\n')
            p++;

        size_t wordLen = (size_t)(p - word);

        if (wordLen >= sizeof(line))
            wordLen = sizeof(line) - 1;

        char candidate[1024];

        if (line[0])
            snprintf(candidate, sizeof(candidate),
                     "%s %.*s", line, (int)wordLen, word);
        else
            snprintf(candidate, sizeof(candidate),
                     "%.*s", (int)wordLen, word);

        int width = 0;
        int height = 0;

        TTF_SizeUTF8(useFont, candidate, &width, &height);

        if (width > maxWidth && line[0])
        {
            drawText(line, x, y + lineCount * lineHeight,
                     useFont, color);

            lineCount++;

            if (lineCount >= maxLines)
                break;

            snprintf(line, sizeof(line),
                     "%.*s", (int)wordLen, word);
        }
        else
        {
            snprintf(line, sizeof(line), "%s", candidate);
        }
    }

    if (line[0] && lineCount < maxLines)
    {
        drawText(line, x, y + lineCount * lineHeight,
                 useFont, color);
        lineCount++;
    }

    return lineCount;
}


static unsigned int textFrame = 0;
static long textCacheBytes = 0;

/*
   Bo nho THAT ma 1 anh chu chiem tren GPU: driver cap theo khoi 64KB
   (anh chu nho 200x20 van ton 64KB, khong phai 16KB). Truoc day chi tinh
   w*h*4 nen bo dem chu tuong la con 6MB nhung thuc te tang len hang tram MB
   khi chu thay doi moi khung hinh (% tai, toc do...) -> het RAM, app crash.
*/
static long textCost(int w, int h)
{
    long raw = (long)w * h * 4;

    return ((raw + 0xFFFF) & ~0xFFFFL) + 0x10000;
}

/* Bo nho con trong (xap xi): tong bo nho cua tien trinh - dang cap phat - du phong.
   Dung de TU TRANH crash khi che do applet (RAM thap) sap het bo nho. */
/*
   So byte heap CON DUNG DUOC THAT: phan da cap trong malloc con trong
   + phan heap phia sau sbrk(0) ma kernel thuc su da map (doc bang
   svcQueryMemory). Log crash cho thay malloc chet ngay khi mo rong heap
   qua ~120MB du TotalMemorySize bao 3GB -> phai do truc tiep.
   Tra ve -1 neu khong do duoc.
*/
static void writeMemDebug(const char *tag);

static long heapRealFree(void)
{
    extern char *fake_heap_end;

    char *brk = (char *)sbrk(0);

    if (!brk || brk == (char *)-1 || !fake_heap_end)
        return -1;

    u64 addr = (u64)brk;
    u64 end = (u64)fake_heap_end;

    while (addr < end) {
        MemoryInfo mi;
        u32 pi = 0;

        if (R_FAILED(svcQueryMemory(&mi, &pi, addr)))
            break;

        if ((mi.type & 0xFF) != MemType_Heap ||
            (mi.perm & Perm_Rw) != Perm_Rw ||
            mi.size == 0)
            break;

        addr = mi.addr + mi.size;
    }

    if (addr > end)
        addr = end;

    struct mallinfo m = mallinfo();

    return (long)(addr - (u64)brk) + (long)m.fordblks;
}

static long memFreeBytes(void)
{
    u64 total = 0;

    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);

    struct mallinfo mi = mallinfo();

    long byTotal = (long)total - (long)mi.uordblks - 16L * 1024 * 1024;

    /* Gioi han that cua heap (newlib/libnx): co the nho hon TotalMemorySize */
    extern char *fake_heap_start;
    extern char *fake_heap_end;

    if (fake_heap_start && fake_heap_end > fake_heap_start)
    {
        long byHeap = (long)(fake_heap_end - fake_heap_start) -
                      (long)mi.uordblks - 16L * 1024 * 1024;

        if (byHeap < byTotal)
            byTotal = byHeap;
    }

    {
        long real = heapRealFree();

        if (real >= 0 && real - 16L * 1024 * 1024 < byTotal)
            byTotal = real - 16L * 1024 * 1024;
    }

    return byTotal;
}

/* Bo anh chu cu nhat ra khoi bo nho dem. false neu khong con gi de bo. */
static bool textCacheEvictOldest(void)
{
    int oldest = -1;

    for (int i = 0; i < TEXT_CACHE_SIZE; i++)
    {
        if (!textCache[i].texture)
            continue;

        if (oldest < 0 || textCache[i].used < textCache[oldest].used)
            oldest = i;
    }

    if (oldest < 0)
        return false;

    textCacheBytes -= textCost(textCache[oldest].width, textCache[oldest].height);

    SDL_DestroyTexture(textCache[oldest].texture);
    memset(&textCache[oldest], 0, sizeof(textCache[oldest]));

    return true;
}

/* Giai phong het anh chu da luu (goi truoc khi huy renderer) */
static void textCacheClear(void)
{
    for (int i = 0; i < TEXT_CACHE_SIZE; i++)
    {
        if (textCache[i].texture)
            SDL_DestroyTexture(textCache[i].texture);

        memset(&textCache[i], 0, sizeof(textCache[i]));
    }

    textCacheBytes = 0;
}

/*
   Ve chu: luu san anh chu da tao de KHONG tao / xoa hang chuc texture
   moi khung hinh. Truoc day moi dong chu la 1 texture moi moi khung hinh
   -> cang ve nhieu cang can kiet bo nho do hoa, app crash (nhat la trang Huong Dan).
*/
static void drawText(const char *text, int x, int y,
                     TTF_Font *useFont, SDL_Color color)
{
    if (!text || !text[0] || !useFont || !renderer)
        return;

    size_t len = strlen(text);
    TextCache *hit = NULL;

    if (len < sizeof(textCache[0].text))
    {
        int freeSlot = -1;
        int oldest = 0;

        for (int i = 0; i < TEXT_CACHE_SIZE; i++)
        {
            TextCache *c = &textCache[i];

            if (!c->texture)
            {
                if (freeSlot < 0)
                    freeSlot = i;

                continue;
            }

            if (c->font == useFont &&
                c->color.r == color.r && c->color.g == color.g &&
                c->color.b == color.b && c->color.a == color.a &&
                strcmp(c->text, text) == 0)
            {
                hit = c;
                break;
            }

            if (c->used < textCache[oldest].used || !textCache[oldest].texture)
                oldest = i;
        }

        if (!hit)
        {
            /* Sap het bo nho: nha bot anh chu cu, van thieu thi bo qua dong chu nay */
            while (memFreeBytes() < 8L * 1024 * 1024)
            {
                if (!textCacheEvictOldest())
                    return;
            }

            SDL_Surface *surface = TTF_RenderUTF8_Blended(useFont, text, color);

            if (!surface)
                return;

            /* Qua rong thi khong luu / khong ve (tranh texture khong lo) */
            if (surface->w > 2400 || surface->h > 400)
            {
                SDL_FreeSurface(surface);
                return;
            }

            SDL_Texture *texture =
                SDL_CreateTextureFromSurface(renderer, surface);

            int w = surface->w;
            int h = surface->h;

            SDL_FreeSurface(surface);

            if (!texture)
                return;

            (void)freeSlot;
            (void)oldest;

            long need = textCost(w, h);

            while (textCacheBytes + need > TEXT_CACHE_BYTES &&
                   textCacheEvictOldest())
                ;

            int slot = -1;

            for (int i = 0; i < TEXT_CACHE_SIZE; i++)
            {
                if (!textCache[i].texture)
                {
                    slot = i;
                    break;
                }
            }

            if (slot < 0)
            {
                textCacheEvictOldest();

                for (int i = 0; i < TEXT_CACHE_SIZE; i++)
                {
                    if (!textCache[i].texture)
                    {
                        slot = i;
                        break;
                    }
                }
            }

            if (slot < 0)
            {
                /* Khong con cho: ve thang roi bo */
                SDL_Rect rect = {x, y, w, h};

                SDL_RenderCopy(renderer, texture, NULL, &rect);
                SDL_DestroyTexture(texture);
                return;
            }

            textCacheBytes += need;

            hit = &textCache[slot];

            hit->texture = texture;
            hit->width = w;
            hit->height = h;
            hit->font = useFont;
            hit->color = color;
            snprintf(hit->text, sizeof(hit->text), "%s", text);
        }

        hit->used = ++textFrame;

        SDL_Rect rect = {x, y, hit->width, hit->height};

        SDL_RenderCopy(renderer, hit->texture, NULL, &rect);
        return;
    }

    /* Chuoi rat dai: ve thang, khong luu */
    if (memFreeBytes() < 24L * 1024 * 1024)
        return;

    SDL_Surface *surface = TTF_RenderUTF8_Blended(useFont, text, color);

    if (!surface)
        return;

    if (surface->w <= 2400 && surface->h <= 400)
    {
        SDL_Texture *texture = SDL_CreateTextureFromSurface(renderer, surface);

        if (texture)
        {
            SDL_Rect rect = {x, y, surface->w, surface->h};

            SDL_RenderCopy(renderer, texture, NULL, &rect);
            SDL_DestroyTexture(texture);
        }
    }

    SDL_FreeSurface(surface);
}

/* drawTextFit / drawTextMarquee dinh nghia o duoi (trang chi tiet) */
static void drawTextFit(const char *text, int x, int y, int maxW,
                        TTF_Font *useFont, SDL_Color color);
static void drawTextMarquee(const char *text, int x, int y, int maxW,
                            TTF_Font *useFont, SDL_Color color, bool active);

static void drawCenteredText(
    const char *text,
    int centerX,
    int y,
    TTF_Font *useFont,
    SDL_Color color
)
{
    if (!text || !useFont)
        return;

    int w = 0;
    int h = 0;

    TTF_SizeUTF8(useFont, text, &w, &h);

    drawText(text, centerX - w / 2, y, useFont, color);
}

static void fillRect(
    int x, int y, int w, int h,
    SDL_Color color
)
{
    SDL_SetRenderDrawColor(
        renderer,
        color.r,
        color.g,
        color.b,
        color.a
    );

    SDL_Rect rect = {x, y, w, h};
    SDL_RenderFillRect(renderer, &rect);
}

/* =====================================================
   GIAO DIEN TRANG CHU KIEU "KEM" (the game 4 cot, bia lon)
   Mau + ham ve bo goc dung chung cho trang chu
   ===================================================== */

/* Bang mau "son mai" (v1.17): nen giay nga am, the trang, diem nhan do son
   + vang dong. Ten bien giu nguyen de cac trang cu tu doi mau theo:
   uiGreen = mau nhan chinh (do son), uiGreenDark = do dam, uiPurple = vang dong. */
static SDL_Color uiBg        = {246, 242, 236, 255};
static SDL_Color uiHeaderBg  = {246, 242, 236, 255};
static SDL_Color uiPanel     = {251, 248, 244, 255};
static SDL_Color uiLine      = {228, 219, 208, 255};
static SDL_Color uiCardBg    = {255, 255, 255, 255};
static SDL_Color uiInk       = {36, 34, 48, 255};
static SDL_Color uiMuted     = {128, 118, 112, 255};
static SDL_Color uiGreen     = {196, 44, 52, 255};
static SDL_Color uiGreenDark = {150, 28, 38, 255};
static SDL_Color uiPurple    = {206, 146, 34, 255};
static SDL_Color uiRed       = {214, 64, 56, 255};
static SDL_Color uiOk        = {44, 150, 98, 255};    /* xanh la: da tai */
static SDL_Color uiSelBg     = {253, 238, 234, 255};  /* nen the dang chon */
static SDL_Color uiKey       = {48, 44, 60, 255};     /* vong tron nut A/B/X/Y */
static SDL_Color uiGold      = {214, 158, 46, 255};   /* vang dong */

static int uiIsqrt(int v)
{
    int r = 0;

    if (v <= 0)
        return 0;

    while ((r + 1) * (r + 1) <= v)
        r++;

    return r;
}

/* Hinh chu nhat bo goc (ho tro mau trong suot) */
static void fillRound(int x, int y, int w, int h, int r, SDL_Color c)
{
    if (w <= 0 || h <= 0)
        return;

    if (r * 2 > h)
        r = h / 2;

    if (r * 2 > w)
        r = w / 2;

    SDL_SetRenderDrawBlendMode(
        renderer,
        c.a < 255 ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE
    );

    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);

    if (r <= 0)
    {
        SDL_Rect all = {x, y, w, h};
        SDL_RenderFillRect(renderer, &all);
        return;
    }

    /* Goc bo khu rang cua: moi dong tinh do phu theo tung diem anh */
    for (int i = 0; i < r; i++)
    {
        float d = (float)r - ((float)i + 0.5f);
        float v = (float)(r * r) - d * d;
        float sq = v > 0.0f ? v : 0.0f;

        if (sq > 0.0f)
        {
            float g = (float)r;

            for (int it = 0; it < 8; it++)
                g = 0.5f * (g + sq / g);

            sq = g;
        }

        float off = (float)r - sq;
        int whole = (int)off;

        if ((float)whole < off)
            whole++;
        float cov = (float)whole - off;      /* phan phu cua diem anh bien */

        SDL_Rect top = {x + whole, y + i, w - 2 * whole, 1};
        SDL_Rect bot = {x + whole, y + h - 1 - i, w - 2 * whole, 1};

        if (top.w > 0)
        {
            SDL_RenderFillRect(renderer, &top);
            SDL_RenderFillRect(renderer, &bot);
        }

        if (whole > 0 && cov > 0.02f)
        {
            Uint8 al = (Uint8)(c.a * cov);

            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, al);

            SDL_Rect e[4] = {
                {x + whole - 1, y + i, 1, 1},
                {x + w - whole, y + i, 1, 1},
                {x + whole - 1, y + h - 1 - i, 1, 1},
                {x + w - whole, y + h - 1 - i, 1, 1}
            };

            SDL_RenderFillRects(renderer, e, 4);

            SDL_SetRenderDrawBlendMode(
                renderer,
                c.a < 255 ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE
            );
            SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
        }
    }

    SDL_Rect mid = {x, y + r, w, h - 2 * r};

    if (mid.h > 0)
        SDL_RenderFillRect(renderer, &mid);
}

/* Thanh tien trinh sang mau (dung o trang chu) */
static void drawLightProgress(int x, int y, int w, int h, int percent)
{
    if (w < 8 || h < 4)
        return;

    fillRound(x, y, w, h, h / 2, uiLine);

    if (percent < 0)
    {
        int chunk = w / 3;
        int span = w + chunk;
        int pos = (int)((SDL_GetTicks() / 6) % (Uint32)span);
        int start = pos - chunk;
        int a = start < 0 ? 0 : start;
        int b = start + chunk;

        if (b > w)
            b = w;

        if (b > a)
            fillRound(x + a, y, b - a, h, h / 2, uiGreen);

        return;
    }

    if (percent > 100)
        percent = 100;

    int barW = w * percent / 100;

    if (barW >= h)
        fillRound(x, y, barW, h, h / 2, uiGreenDark);
    else if (barW > 0)
        fillRound(x, y, h, h, h / 2, uiGreenDark);
}

// ------------------------------------------------------------
// TRANG THAI PATCH (lay tu the SD) + THANH TIEN TRINH TAI
// ------------------------------------------------------------

static const char *gameStatusText(const Game *g)
{
    return (g && g->hasPatch) ? "Đã có patch" : "Chưa có patch";
}

/* "1.1.0__v1.1.1" -> "v1.1.0, v1.1.1"; trong / "-" / "Chua xac dinh" -> "Khong ro" */
/* Chu "vnew" trong ten file (ten-game__vnew.zip; cung nhan new, moi-nhat,
   latest; khong phan biet hoa thuong) = ban patch moi nhat,
   dung khi khong biet so phien ban. */
#define LATEST_LABEL "Bản mới nhất"

static bool isLatestToken(const char *t, size_t len)
{
    char buf[32];
    size_t n = 0;

    for (size_t i = 0; i < len && t[i]; i++)
    {
        char c = (char)tolower((unsigned char)t[i]);

        if (c == '-' || c == '_' || c == ' ' || c == '.')
            continue;

        if (n + 1 >= sizeof(buf))
            return false;

        buf[n++] = c;
    }

    buf[n] = '\0';

    return strcmp(buf, "vnew") == 0 || strcmp(buf, "new") == 0 ||
           strcmp(buf, "moinhat") == 0 || strcmp(buf, "banmoinhat") == 0 ||
           strcmp(buf, "latest") == 0 || strcmp(buf, "vmoinhat") == 0;
}

/* "vunknown" / "unknown" / "khong-ro" trong ten file = khong biet phien ban */
#define UNKNOWN_LABEL "Không rõ"

static bool isUnknownToken(const char *t, size_t len)
{
    char buf[32];
    size_t n = 0;

    for (size_t i = 0; i < len && t[i]; i++)
    {
        char c = (char)tolower((unsigned char)t[i]);

        if (c == '-' || c == '_' || c == ' ' || c == '.')
            continue;

        if (n + 1 >= sizeof(buf))
            return false;

        buf[n++] = c;
    }

    buf[n] = '\0';

    return strcmp(buf, "vunknown") == 0 || strcmp(buf, "unknown") == 0 ||
           strcmp(buf, "khongro") == 0 || strcmp(buf, "vkhongro") == 0;
}

/* Chu vung trong ten file -> nhan de doc (NULL neu khong phai vung) */
static const char *regionLabel(const char *t, size_t len)
{
    char buf[24];
    size_t n = 0;

    for (size_t i = 0; i < len && t[i]; i++)
    {
        char c = (char)tolower((unsigned char)t[i]);

        if (c == '-' || c == '_' || c == ' ' || c == '.')
            continue;

        if (n + 1 >= sizeof(buf))
            return NULL;

        buf[n++] = c;
    }

    buf[n] = '\0';

    if (!strcmp(buf, "us") || !strcmp(buf, "usa") || !strcmp(buf, "na"))
        return "Bản US (Mỹ)";

    if (!strcmp(buf, "eu") || !strcmp(buf, "eur") || !strcmp(buf, "europe"))
        return "Bản EU (Châu Âu)";

    if (!strcmp(buf, "asia") || !strcmp(buf, "as") || !strcmp(buf, "chaua") ||
        !strcmp(buf, "hk"))
        return "Bản Châu Á";

    if (!strcmp(buf, "jp") || !strcmp(buf, "jpn") || !strcmp(buf, "japan"))
        return "Bản JP (Nhật)";

    if (!strcmp(buf, "kr") || !strcmp(buf, "kor") || !strcmp(buf, "korea"))
        return "Bản KR (Hàn)";

    if (!strcmp(buf, "cn") || !strcmp(buf, "chn") || !strcmp(buf, "china"))
        return "Bản CN (Trung)";

    if (!strcmp(buf, "global") || !strcmp(buf, "all") || !strcmp(buf, "world"))
        return "Mọi vùng";

    return NULL;
}

static void normalizeVersionText(const char *in, char *out, size_t size)
{
    if (!in || !in[0] || strcmp(in, "-") == 0 ||
        strcmp(in, "Chưa xác định") == 0 || strcasecmp(in, "unknown") == 0 ||
        strcasecmp(in, "vunknown") == 0)
    {
        snprintf(out, size, "Không rõ");
        return;
    }

    size_t o = 0;

    if (isLatestToken(in, strlen(in)))
    {
        snprintf(out, size, "Mới nhất");
        return;
    }

    if (isdigit((unsigned char)in[0]) && o + 1 < size)
        out[o++] = 'v';

    for (const char *c = in; *c && o + 3 < size; c++)
    {
        /* Doan "moi-nhat" giua cac phien ban -> "Mới nhất" */
        {
            const char *e = strstr(c, "__");
            size_t seg = e ? (size_t)(e - c) : strlen(c);
            bool atStart = (c == in) || (c >= in + 2 && c[-1] == '_' && c[-2] == '_');

            if (atStart && (isLatestToken(c, seg) || isUnknownToken(c, seg)))
            {
                const char *word = isLatestToken(c, seg) ? "Mới nhất" :
                                   UNKNOWN_LABEL;
                size_t wl = strlen(word);

                if (o + wl + 1 < size)
                {
                    memcpy(out + o, word, wl);
                    o += wl;
                }

                c += seg - 1;
                continue;
            }
        }

        if (c[0] == '_' && c[1] == '_')
        {
            out[o++] = ',';
            out[o++] = ' ';
            c++;
        }
        else
        {
            out[o++] = *c;
        }
    }

    out[o] = '\0';
}

static void formatVersionValue(const Game *g, char *out, size_t size)
{
    normalizeVersionText(g ? g->version : "", out, size);
}

static void formatVersionLabel(const Game *g, char *out, size_t size)
{
    char value[64];

    formatVersionValue(g, value, sizeof(value));

    snprintf(out, size, "Phiên bản hỗ trợ: %s", value);
}

/* 850 KB / 12.3 MB / 2.1 GB - khong dung so thuc cho an toan tren newlib */
static void formatDataSize(char *out, size_t size, int kb)
{
    if (kb < 0)
        kb = 0;

    if (kb >= 1024 * 1024) {
        int whole = kb / (1024 * 1024);
        int frac = (int)(((long long)(kb % (1024 * 1024)) * 10) /
                         (1024 * 1024));

        snprintf(out, size, "%d.%d GB", whole, frac);
    } else if (kb >= 1024) {
        int whole = kb / 1024;
        int frac = (int)(((long long)(kb % 1024) * 10) / 1024);

        snprintf(out, size, "%d.%d MB", whole, frac);
    } else {
        snprintf(out, size, "%d KB", kb);
    }
}

/* percent < 0: chua biet tong dung luong -> thanh chay qua chay lai */
__attribute__((unused))

/* =====================================================
   BAN PATCH MOI NHAT: tu so phien ban trong ten file (phan sau "__"),
   tim lua chon co so phien ban CAO NHAT de gan nhan "MOI NHAT".
   Khong can doi ten file tren GitHub.
   ===================================================== */

/* Tim so phien ban lon nhat trong 1 nhan ("v1.0.2, v1.0.3" -> 1.0.3).
   Tra ve false neu nhan khong co so. text = chuoi so goc ("1.0.3"). */
static bool labelMaxVersion(const char *label, int best[3], char *text,
                            size_t textSize)
{
    bool found = false;
    const char *p = label;

    best[0] = best[1] = best[2] = -1;

    if (text && textSize)
        text[0] = '\0';

    while (p && *p)
    {
        bool startOk = isdigit((unsigned char)*p) &&
                       (p == label || (!isdigit((unsigned char)p[-1]) &&
                                       p[-1] != '.'));

        if (!startOk)
        {
            p++;
            continue;
        }

        int v[3] = {0, 0, 0};
        const char *q = p;

        for (int i = 0; i < 3; i++)
        {
            v[i] = atoi(q);

            while (isdigit((unsigned char)*q))
                q++;

            if (*q != '.' || !isdigit((unsigned char)q[1]))
                break;

            q++;
        }

        bool bigger = !found;

        for (int i = 0; i < 3 && !bigger; i++)
        {
            if (v[i] != best[i])
            {
                bigger = v[i] > best[i];
                break;
            }
        }

        if (bigger)
        {
            memcpy(best, v, sizeof(v));
            found = true;

            if (text && textSize)
            {
                size_t n = (size_t)(q - p);

                if (n >= textSize)
                    n = textSize - 1;

                memcpy(text, p, n);
                text[n] = '\0';
            }
        }

        p = q;
    }

    return found;
}

/* Chi so ban patch moi nhat (-1 = chi 1 ban hoac khong doc duoc so).
   verText (neu co) nhan dang "v1.0.3". */
static int patchNewestIndex(const Game *g, char *verText, size_t verSize)
{
    int n = g ? g->patchOptCount : 0;
    int bestIdx = -1;
    int best[3] = {-1, -1, -1};
    char bestText[32] = "";

    if (verText && verSize)
        verText[0] = '\0';

    if (n < 2)
        return -1;

    /* File dat ten "moi-nhat" thang luon (khong can so phien ban).
       verText = so phien ban neu ten co ghi them, khong thi de trong. */
    for (int i = n - 1; i >= 0; i--)
    {
        if (i < 12 && strstr(g->patchOpts[i].label, LATEST_LABEL))
        {
            int v[3];
            char t[32];

            if (verText && verSize &&
                labelMaxVersion(g->patchOpts[i].label, v, t, sizeof(t)))
                snprintf(verText, verSize, "v%s", t);

            return i;
        }
    }

    for (int i = 0; i < n && i < 12; i++)
    {
        int v[3];
        char t[32];

        if (!labelMaxVersion(g->patchOpts[i].label, v, t, sizeof(t)))
            continue;

        bool bigger = bestIdx < 0;

        for (int k = 0; k < 3 && !bigger; k++)
        {
            if (v[k] != best[k])
            {
                bigger = v[k] > best[k];
                break;
            }
        }

        /* Bang nhau: lay ban dang sau (thuong la ban tai len sau) */
        if (bigger || (v[0] == best[0] && v[1] == best[1] && v[2] == best[2]))
        {
            memcpy(best, v, sizeof(best));
            bestIdx = i;
            snprintf(bestText, sizeof(bestText), "%s", t);
        }
    }

    if (bestIdx >= 0 && verText && verSize)
        snprintf(verText, verSize, "v%s", bestText);

    return bestIdx;
}

static void drawProgressBar(int x, int y, int w, int h, int percent)
{
    if (w < 8 || h < 6)
        return;

    fillRect(x, y, w, h, (SDL_Color){62, 70, 88, 255});
    fillRect(x + 2, y + 2, w - 4, h - 4, (SDL_Color){24, 29, 42, 255});

    const int innerW = w - 4;
    const int innerH = h - 4;

    if (percent < 0) {
        int chunk = innerW / 3;

        if (chunk < 24)
            chunk = 24;

        int span = innerW + chunk;
        int pos = (int)((SDL_GetTicks() / 6) % (Uint32)span);
        int start = pos - chunk;

        int a = start < 0 ? 0 : start;
        int b = start + chunk;

        if (b > innerW)
            b = innerW;

        if (b > a)
            fillRect(x + 2 + a, y + 2, b - a, innerH, blueColor);

        return;
    }

    if (percent > 100)
        percent = 100;

    int barW = innerW * percent / 100;

    if (barW > 0) {
        fillRect(
            x + 2, y + 2, barW, innerH,
            percent >= 100 ? greenColor : blueColor
        );
    }
}

/* Bang day du o trang chi tiet: % + dung luong + toc do */
__attribute__((unused))
static void drawPatchProgressPanel(int x, int y, int w)
{
    int status = SDL_AtomicGet(&patchStatus);

    if (status == 3) {
        drawText("Đang giải nén patch...", x, y, smallFont, blueColor);
        drawProgressBar(x, y + 28, w, 24, -1);

        return;
    }

    int percent = SDL_AtomicGet(&patchProgress);
    int totalKb = SDL_AtomicGet(&patchTotalKb);

    char doneText[32];
    char totalText[32];
    char speedText[32];
    char line[256];

    formatDataSize(doneText, sizeof(doneText),
                   SDL_AtomicGet(&patchDoneKb));
    formatDataSize(totalText, sizeof(totalText), totalKb);
    formatDataSize(speedText, sizeof(speedText),
                   SDL_AtomicGet(&patchSpeedKb));

    if (totalKb > 0)
        snprintf(line, sizeof(line),
                 "Đang tải patch... %d%%  -  %s/s",
                 percent, speedText);
    else
        snprintf(line, sizeof(line),
                 "Đang tải patch... %s  -  %s/s",
                 doneText, speedText);

    drawText(line, x, y, smallFont, blueColor);

    drawProgressBar(x, y + 28, w, 24,
                    totalKb > 0 ? percent : -1);

    if (totalKb > 0) {
        char pct[16];

        snprintf(pct, sizeof(pct), "%d%%", percent);

        drawCenteredText(pct, x + w / 2, y + 31,
                         smallFont, whiteColor);
    }

    if (totalKb > 0)
        snprintf(line, sizeof(line),
                 "Đã tải %s / %s  -  Tốc độ %s/s",
                 doneText, totalText, speedText);
    else
        snprintf(line, sizeof(line),
                 "Đã tải %s  -  Tốc độ %s/s",
                 doneText, speedText);

    drawText(line, x, y + 58, smallFont, grayColor);
}

/* Ban gon o trang chu: van thay tien trinh khi da quay ra ngoai */
static __attribute__((unused)) void drawHomePatchProgress(void)
{
    const int px = 30;
    const int py = 604;
    const int pw = 580;
    const int ph = 62;

    fillRound(px, py, pw, ph, 14, uiGreenDark);
    fillRound(px + 2, py + 2, pw - 4, ph - 4, 12, uiCardBg);

    int status = SDL_AtomicGet(&patchStatus);

    if (status == 3) {
        drawText("Đang giải nén patch...", px + 18, py + 10,
                 smallFont, uiGreenDark);

        drawLightProgress(px + 18, py + 40, pw - 36, 10, -1);

        return;
    }

    int percent = SDL_AtomicGet(&patchProgress);
    int totalKb = SDL_AtomicGet(&patchTotalKb);

    char speedText[32];
    char line[192];

    formatDataSize(speedText, sizeof(speedText),
                   SDL_AtomicGet(&patchSpeedKb));

    if (totalKb > 0)
        snprintf(line, sizeof(line),
                 "Đang tải patch: %d%%  -  %s/s", percent, speedText);
    else
        snprintf(line, sizeof(line),
                 "Đang tải patch: %s/s", speedText);

    drawText(line, px + 18, py + 10, smallFont, uiGreenDark);

    {
        const char *cancel = "B: Hủy tải";
        int w = 0;
        int h = 0;

        TTF_SizeUTF8(smallFont, cancel, &w, &h);
        drawText(cancel, px + pw - 18 - w, py + 10, smallFont, uiMuted);
    }

    drawLightProgress(px + 18, py + 40, pw - 36, 10,
                      totalKb > 0 ? percent : -1);
}

// ------------------------------------------------------------
// ANH BIA GAME
// ------------------------------------------------------------

static SDL_Thread *coverThread = NULL;
static int loadedCovers = 0;
static int coversLoadedThisFrame = 0;

typedef struct {
    FILE *file;
    size_t total;
} CoverWriteContext;

static unsigned int hashString(const char *s)
{
    unsigned int h = 5381;

    while (*s)
        h = (h * 33) ^ (unsigned char)*s++;

    return h;
}

/* Ten file cache co hash cua URL: doi link anh -> tu dong tai lai */
static void coverPathFor(const Game *g, char *out, size_t size)
{
    char name[100];

    makeSafeFolderName(
        g->id[0] ? g->id : g->title,
        name,
        sizeof(name)
    );

    snprintf(
        out, size, "%s/%s-%08x.img",
        COVER_DIR, name, hashString(g->cover)
    );
}

/*
   Tim file anh bia theo thu tu:
     1. Anh chep tay vao the SD:  covers/<id>.jpg | .jpeg | .png
     2. Anh da tai ve (cache):     covers/<id>-<hash>.img
   Tra ve false neu chua co; luc do `out` la duong dan cache de tai ve.
*/
static bool findCoverFile(const Game *g, char *out, size_t size)
{
    char name[100];

    makeSafeFolderName(
        g->id[0] ? g->id : g->title,
        name,
        sizeof(name)
    );

    static const char *extensions[] = { "jpg", "jpeg", "png" };

    for (int i = 0; i < 3; i++) {
        snprintf(out, size, "%s/%s.%s", COVER_DIR, name, extensions[i]);

        if (fileIsReadable(out))
            return true;
    }

    coverPathFor(g, out, size);

    return fileIsReadable(out);
}

static size_t coverWriteCallback(
    void *data,
    size_t size,
    size_t nmemb,
    void *userp
)
{
    CoverWriteContext *ctx = (CoverWriteContext *)userp;
    size_t bytes = size * nmemb;

    if (ctx->total + bytes > COVER_MAX_BYTES)
        return 0;

    ctx->total += bytes;

    return fwrite(data, size, nmemb, ctx->file);
}

static bool downloadCover(Game *g, const char *path)
{
    char tmp[MAX_PATH_LEN];

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *f = fopen(tmp, "wb");

    if (!f) {
        g->coverErrCurl = -2;
        return false;
    }

    CURL *curl = curl_easy_init();

    if (!curl) {
        g->coverErrCurl = -1;
        fclose(f);
        remove(tmp);
        return false;
    }

    CoverWriteContext ctx = { f, 0 };

    curl_easy_setopt(curl, CURLOPT_URL, g->cover);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, coverWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, catalogProgress);

    CURLcode result = curl_easy_perform(curl);

    long httpCode = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    g->coverErrCurl = (int)result;
    g->coverErrHttp = (int)httpCode;

    bool ok = (fclose(f) == 0) &&
              result == CURLE_OK &&
              httpCode == 200 &&
              ctx.total > 0;

    if (ok) {
        remove(path);
        ok = (rename(tmp, path) == 0);
    }

    if (!ok)
        remove(tmp);

    return ok;
}

/* Thread tai anh bia lan luot theo thu tu danh sach (anh da co thi bo qua) */
/* =====================================================
   DUNG LUONG FILE PATCH TREN MANG
   =====================================================
   Truoc day dung HEAD. GitHub Releases chuyen huong sang link S3 da ky
   chi cho phep GET -> HEAD bi 403, khong co Content-Length -> khong hien
   dung luong. Gio dung GET "Range: bytes=0-0" (chi tai 1 byte) va doc
   tong dung luong tu header Content-Range (hoac Content-Length).
*/
typedef struct {
    long long rangeTotal;
    long long contentLength;
    long httpCode;
} SizeProbe;

static size_t sizeProbeHeader(char *buf, size_t size, size_t n, void *ud)
{
    SizeProbe *p = (SizeProbe *)ud;
    size_t len = size * n;
    char line[256];
    size_t c = len < sizeof(line) - 1 ? len : sizeof(line) - 1;

    memcpy(line, buf, c);
    line[c] = '\0';

    /* Moi lan chuyen huong la 1 bo header moi: dat lai */
    if (strncmp(line, "HTTP/", 5) == 0) {
        const char *sp = strchr(line, ' ');

        p->rangeTotal = -1;
        p->contentLength = -1;
        p->httpCode = sp ? strtol(sp + 1, NULL, 10) : 0;
    } else if (strncasecmp(line, "content-range:", 14) == 0) {
        const char *slash = strchr(line, '/');

        if (slash && slash[1] != '*')
            p->rangeTotal = strtoll(slash + 1, NULL, 10);
    } else if (strncasecmp(line, "content-length:", 15) == 0) {
        p->contentLength = strtoll(line + 15, NULL, 10);
    }

    return len;
}

static size_t sizeProbeBody(char *buf, size_t size, size_t n, void *ud)
{
    (void)buf; (void)size; (void)n; (void)ud;

    /* Da co header, khong can noi dung: tra 0 de dung tai ngay */
    return 0;
}

static long long fetchRemoteSize(const char *url)
{
    char normUrl[1200];
    SizeProbe probe = {-1, -1, 0};

    normalizeDownloadUrl(url, normUrl, sizeof(normUrl));

    CURL *curl = curl_easy_init();

    if (!curl)
        return -1;

    curl_easy_setopt(curl, CURLOPT_URL, normUrl);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_RANGE, "0-0");
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, sizeProbeHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &probe);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, sizeProbeBody);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    /* Ket qua se la CURLE_WRITE_ERROR (do minh dung tai) -> van binh thuong */
    curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (probe.httpCode == 206 && probe.rangeTotal > 1)
        return probe.rangeTotal;

    /* May chu khong ho tro Range: tra ve ca file voi Content-Length */
    if (probe.httpCode == 200 && probe.contentLength > 1024)
        return probe.contentLength;

    return -1;
}

/* =====================================================
   TAI PATCH NHIEU PHAN (.zip.001, .zip.002, ...)
   =====================================================
   GitHub Release gioi han moi file 2 GB, nen patch lon duoc tach bang
   7-Zip ("Split to volumes") thanh <ten>.zip.001, <ten>.zip.002, ...
   Cac phan chi la 1 file zip bi cat ra -> tai lan luot va GHI NOI TIEP
   vao cung file <id>.archive la duoc file zip hoan chinh.

   Tien do luu o <id>.parts: "<so phan da xong> <so byte sau phan do>"
   de bam B / mat mang thi lan sau tai tiep dung phan dang do.
*/
#define MAX_PATCH_PARTS 20

static bool isMultiPartUrl(const char *url)
{
    size_t n = strlen(url);

    return n > 4 && strcmp(url + n - 4, ".001") == 0;
}

static void makePartUrl(const char *firstUrl, int part,
                        char *out, size_t size)
{
    size_t n = strlen(firstUrl);

    snprintf(out, size, "%.*s%03d", (int)(n - 3), firstUrl, part);
}

/* Kich thuoc 1 phan; *httpCode = 404 khi phan do khong ton tai */
static long long probePartSize(const char *url, long *httpCode)
{
    SizeProbe probe = {-1, -1, 0};
    CURL *curl = curl_easy_init();

    *httpCode = 0;

    if (!curl)
        return -1;

    curl_easy_setopt(curl, CURLOPT_URL, url);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_RANGE, "0-0");
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, sizeProbeHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &probe);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, sizeProbeBody);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    *httpCode = probe.httpCode;

    if (probe.httpCode == 206 && probe.rangeTotal > 0)
        return probe.rangeTotal;

    if (probe.httpCode == 200 && probe.contentLength > 0)
        return probe.contentLength;

    return -1;
}

/* Cat file ve dung `size` byte (bo phan tai hong / trung) */
static bool truncateFileTo(const char *path, long long size)
{
    FILE *f = fopen(path, "r+b");

    if (!f)
        return size == 0;

    bool ok = ftruncate(fileno(f), (off_t)size) == 0;

    fclose(f);

    return ok;
}

static bool readPartState(const char *path, int *done, long long *offset)
{
    FILE *f = fopen(path, "rb");

    if (!f)
        return false;

    int d = 0;
    long long o = 0;
    bool ok = fscanf(f, "%d %lld", &d, &o) == 2 && d >= 0 && o >= 0;

    fclose(f);

    if (ok) {
        *done = d;
        *offset = o;
    }

    return ok;
}

static void writePartState(const char *path, int done, long long offset)
{
    FILE *f = fopen(path, "wb");

    if (!f)
        return;

    fprintf(f, "%d %lld\n", done, offset);
    fclose(f);
}

/* 1 = tai du tat ca cac phan, 0 = loi (giu phan da tai), -1 = huy */
/* =====================================================
   TAI SONG SONG (nhieu ket noi cung luc cho 1 file)
   =====================================================
   GitHub gioi han toc do tung ket noi -> chia file thanh PAR_CONN doan,
   moi doan 1 ket noi rieng (HTTP Range), chay chung 1 luong bang
   curl_multi (khong can khoa). Moi doan co bo dem 1 MB rieng, day thi
   ghi thang vao dung vi tri trong file (ghi khoi lon -> the SD nhanh).
   Tien do tung doan luu o <file>.seg -> mat mang / tat app van tai tiep.

   Ghi vao file `path` tai vi tri [base, base + size).
   Tra ve: 1 xong, 0 loi (giu tien do, lan sau tai tiep),
           -1 nguoi dung huy, 2 may chu khong ho tro Range (dung cach cu).
*/

#define PAR_CONN 4
#define PAR_BUF (1024 * 1024)
#define PAR_RETRY 8                         /* so lan thu lai moi doan */

typedef struct {
    long long start;      /* vi tri dau doan (tinh tu dau du lieu tai) */
    long long len;        /* do dai doan */
    long long written;    /* da ghi xuong the SD */
    long long recv;       /* da nhan (written + dang trong bo dem) */
    char *buf;
    size_t bufLen;
    int retries;
    bool finished;
    bool badRange;        /* may chu tra 200 thay vi 206 */
    bool overflow;        /* nhan qua do dai doan */
    CURL *easy;
    FILE *file;
    long long base;
    char range[64];
} ParSeg;

static bool parFlush(ParSeg *s)
{
    if (s->bufLen == 0)
        return true;

    if (fseeko(s->file, (off_t)(s->base + s->start + s->written),
               SEEK_SET) != 0)
        return false;

    if (fwrite(s->buf, 1, s->bufLen, s->file) != s->bufLen)
        return false;

    s->written += (long long)s->bufLen;
    s->bufLen = 0;
    return true;
}

static size_t parWrite(void *data, size_t size, size_t nmemb, void *userp)
{
    ParSeg *s = (ParSeg *)userp;
    size_t bytes = size * nmemb;
    long code = 0;

    /* Range bi bo qua (HTTP 200) -> dung doan nay, bao ve file */
    curl_easy_getinfo(s->easy, CURLINFO_RESPONSE_CODE, &code);

    if (code == 200 && s->len > 0)
    {
        s->badRange = true;
        return 0;
    }

    if (code != 206)
        return bytes;   /* trang loi / chuyen huong: bo qua noi dung */

    if (s->recv + (long long)bytes > s->len)
    {
        s->overflow = true;
        return 0;
    }

    const char *p = (const char *)data;
    size_t left = bytes;

    while (left > 0)
    {
        size_t room = PAR_BUF - s->bufLen;
        size_t n = left < room ? left : room;

        memcpy(s->buf + s->bufLen, p, n);
        s->bufLen += n;
        s->recv += (long long)n;
        p += n;
        left -= n;

        if (s->bufLen == PAR_BUF && !parFlush(s))
            return 0;
    }

    return bytes;
}

static void parSaveState(const char *segPath, long long base, long long size,
                         ParSeg *seg)
{
    FILE *f = fopen(segPath, "wb");

    if (!f)
        return;

    fprintf(f, "VHSEG1 %lld %lld %d\n", base, size, PAR_CONN);

    for (int i = 0; i < PAR_CONN; i++)
        fprintf(f, "%lld\n", seg[i].written);

    fclose(f);
}

static bool parLoadState(const char *segPath, long long base, long long size,
                         ParSeg *seg)
{
    FILE *f = fopen(segPath, "rb");

    if (!f)
        return false;

    long long b = -1;
    long long sz = -1;
    int n = 0;
    bool ok = fscanf(f, "VHSEG1 %lld %lld %d", &b, &sz, &n) == 3 &&
              b == base && sz == size && n == PAR_CONN;

    for (int i = 0; ok && i < PAR_CONN; i++)
    {
        long long w = -1;

        ok = fscanf(f, "%lld", &w) == 1 && w >= 0 && w <= seg[i].len;

        if (ok)
            seg[i].written = w;
    }

    fclose(f);
    return ok;
}

static void parStartEasy(CURLM *multi, ParSeg *s, const char *url)
{
    s->recv = s->written;
    s->bufLen = 0;
    s->badRange = false;
    s->overflow = false;

    snprintf(s->range, sizeof(s->range), "%lld-%lld",
             s->start + s->written, s->start + s->len - 1);

    s->easy = curl_easy_init();

    if (!s->easy)
        return;

    curl_easy_setopt(s->easy, CURLOPT_URL, url);
    applyCommonCurlOptions(s->easy);
    curl_easy_setopt(s->easy, CURLOPT_RANGE, s->range);
    curl_easy_setopt(s->easy, CURLOPT_WRITEFUNCTION, parWrite);
    curl_easy_setopt(s->easy, CURLOPT_WRITEDATA, s);
    curl_easy_setopt(s->easy, CURLOPT_BUFFERSIZE, 256L * 1024L);
    curl_easy_setopt(s->easy, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(s->easy, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(s->easy, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(s->easy, CURLOPT_PRIVATE, s);

    curl_multi_add_handle(multi, s->easy);
}

static int parallelFetch(const char *url, const char *path, long long base,
                         long long size, const char *segPath)
{
    ParSeg seg[PAR_CONN];

    memset(seg, 0, sizeof(seg));

    for (int i = 0; i < PAR_CONN; i++)
    {
        seg[i].start = size * i / PAR_CONN;
        seg[i].len = size * (i + 1) / PAR_CONN - seg[i].start;
        seg[i].base = base;
    }

    /* Tien do lan truoc (neu khop file nay). File tai bi xoa / bi cat
       ngan ma .seg van con -> .seg khong con dung, tai lai tu dau */
    bool resumed = parLoadState(segPath, base, size, seg) &&
                   fileSizeOf(path) >= base + size;

    if (!resumed)
        for (int i = 0; i < PAR_CONN; i++)
            seg[i].written = 0;

    /* Mo file, dat dung kich thuoc base + size (cho phep ghi lung tung) */
    FILE *probe = fopen(path, "rb");

    if (probe)
        fclose(probe);

    FILE *file = fopen(path, probe ? "r+b" : "w+b");

    if (!file)
    {
        setPatchMessage("Không mở được file trên thẻ SD");
        return 0;
    }

    setvbuf(file, NULL, _IONBF, 0);   /* tu gom khoi 1 MB, khong dem them */

    if (ftruncate(fileno(file), (off_t)(base + size)) != 0)
    {
        fclose(file);
        setPatchMessage("Không đủ chỗ trên thẻ SD cho file patch");
        return 0;
    }

    CURLM *multi = curl_multi_init();

    if (!multi)
    {
        fclose(file);
        return 2;
    }

    for (int i = 0; i < PAR_CONN; i++)
    {
        seg[i].file = file;
        seg[i].buf = malloc(PAR_BUF);

        if (!seg[i].buf)
        {
            for (int k = 0; k < i; k++)
                free(seg[k].buf);

            curl_multi_cleanup(multi);
            fclose(file);
            return 2;   /* thieu RAM -> tai kieu cu */
        }
    }

    parSaveState(segPath, base, size, seg);

    for (int i = 0; i < PAR_CONN; i++)
    {
        if (seg[i].written >= seg[i].len)
            seg[i].finished = true;
        else
            parStartEasy(multi, &seg[i], url);
    }

    patchSampleTick = 0;
    patchSampleBytes = 0;

    setPatchMessagef(resumed ? "Tải tiếp (%d kết nối song song)..."
                             : "Đang tải (%d kết nối song song)...",
                     PAR_CONN);

    int ret = -3;   /* dang chay */
    Uint32 lastSave = SDL_GetTicks();

    while (ret == -3)
    {
        int stillRunning = 0;

        curl_multi_perform(multi, &stillRunning);

        /* Tien do chung (dung lai ham hien % / toc do co san) */
        {
            long long got = 0;

            for (int i = 0; i < PAR_CONN; i++)
                got += seg[i].recv;

            patchResumeBase = (curl_off_t)base;

            if (downloadProgress(NULL, 0, (curl_off_t)got, 0, 0) != 0)
            {
                ret = -1;
                break;
            }
        }

        /* Doan nao xong / loi */
        CURLMsg *msg;
        int left = 0;

        while ((msg = curl_multi_info_read(multi, &left)) != NULL)
        {
            if (msg->msg != CURLMSG_DONE)
                continue;

            ParSeg *s = NULL;
            CURL *e = msg->easy_handle;
            CURLcode res = msg->data.result;
            long code = 0;

            curl_easy_getinfo(e, CURLINFO_PRIVATE, (char **)&s);
            curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &code);
            curl_multi_remove_handle(multi, e);
            curl_easy_cleanup(e);

            if (!s)
                continue;

            s->easy = NULL;

            bool wroteOk = parFlush(s);

            if (!wroteOk)
            {
                setPatchMessage("Lỗi ghi thẻ SD (đầy thẻ?) - nhấn A để tải tiếp");
                ret = 0;
                break;
            }

            if (s->badRange)
            {
                ret = 2;
                break;
            }

            if (res == CURLE_OK && code == 206 && s->written == s->len)
            {
                s->finished = true;
                parSaveState(segPath, base, size, seg);
                continue;
            }

            /* Loi mang / doan chua du: tai tiep doan nay tu cho dang do */
            if (s->overflow || ++s->retries > PAR_RETRY)
            {
                setPatchMessagef("Một đoạn tải lỗi nhiều lần (%s, HTTP %ld)"
                                 " - nhấn A để tải tiếp",
                                 curl_easy_strerror(res), code);
                ret = 0;
                break;
            }

            parSaveState(segPath, base, size, seg);
            SDL_Delay(300);
            parStartEasy(multi, s, url);
        }

        if (ret != -3)
            break;

        bool all = true;

        for (int i = 0; i < PAR_CONN; i++)
            if (!seg[i].finished)
                all = false;

        if (all)
        {
            ret = 1;
            break;
        }

        /* Luu tien do dinh ky (moi 2 giay) */
        if (SDL_GetTicks() - lastSave > 2000)
        {
            parSaveState(segPath, base, size, seg);
            lastSave = SDL_GetTicks();
        }

        int numfds = 0;

        curl_multi_wait(multi, NULL, 0, 200, &numfds);
    }

    /* Don dep: ghi not phan dem, luu tien do */
    for (int i = 0; i < PAR_CONN; i++)
    {
        if (seg[i].easy)
        {
            curl_multi_remove_handle(multi, seg[i].easy);
            curl_easy_cleanup(seg[i].easy);
            seg[i].easy = NULL;
        }

        parFlush(&seg[i]);
    }

    curl_multi_cleanup(multi);

    bool closeOk = fclose(file) == 0;

    for (int i = 0; i < PAR_CONN; i++)
        free(seg[i].buf);

    if (ret == 1 && !closeOk)
        ret = 0;

    if (ret == 1)
    {
        remove(segPath);
    }
    else if (ret == 2)
    {
        /* Bo cach tai song song: tra file ve truoc doan nay */
        remove(segPath);
        truncateFileTo(path, base);
    }
    else
    {
        parSaveState(segPath, base, size, seg);
    }

    return ret;
}

static int downloadMultiPart(const char *firstUrl,
                             const char *archivePath,
                             const char *statePath)
{
    long long partSize[MAX_PATCH_PARTS + 1];
    long long total = 0;
    int parts = 0;

    /* 1. Dem so phan va dung luong tung phan (dung khi gap HTTP 404) */
    setPatchMessage("Đang kiểm tra các phần của patch...");

    for (int i = 1; i <= MAX_PATCH_PARTS; i++) {
        char u[1200];
        long code = 0;
        long long s = -1;

        makePartUrl(firstUrl, i, u, sizeof(u));

        for (int t = 0; t < 3 && running && !patchCancel; t++) {
            s = probePartSize(u, &code);

            if (s > 0 || code == 404)
                break;

            SDL_Delay(1000);
        }

        if (!running || patchCancel)
            return -1;

        if (s > 0) {
            partSize[i] = s;
            total += s;
            parts = i;
            continue;
        }

        if (code == 404 && i > 1)
            break;   /* het phan */

        if (code == 404)
            setPatchMessage("Không tìm thấy phần 1 của patch (HTTP 404)");
        else
            setPatchMessagef(
                "Không kiểm tra được phần %d (HTTP %ld) - nhấn A để thử lại",
                i, code);

        return 0;
    }

    /* 2. Doc tien do lan truoc; khong hop le thi tai lai tu dau */
    int done = 0;
    long long offset = 0;
    long long have = fileSizeOf(archivePath);

    if (have < 0)
        have = 0;

    bool stateOk = readPartState(statePath, &done, &offset) &&
                   done <= parts && offset <= have;

    if (stateOk) {
        /* Release da bi thay file khac -> so byte khong con khop */
        long long expect = 0;

        for (int i = 1; i <= done; i++)
            expect += partSize[i];

        stateOk = (expect == offset);
    }

    char segPath[MAX_ARCHIVE_PATH + 8];

    snprintf(segPath, sizeof(segPath), "%s.seg", archivePath);

    /*
       Chua co file .parts nhung da co du lieu: dang tai do PHAN 1 (file
       .parts chi duoc ghi khi xong tron 1 phan). Giu lai de tai tiep,
       chi xoa khi du lieu lon hon ca phan 1 (khong the la phan 1).
    */
    if (!stateOk && !fileIsReadable(statePath) && have > 0 &&
        have <= partSize[1]) {
        done = 0;
        offset = 0;
    } else if (!stateOk) {
        done = 0;
        offset = 0;

        if (have > 0)
            remove(archivePath);

        remove(segPath);
    }

    patchTotalOverride = (curl_off_t)total;

    /* 3. Tai lan luot tung phan, ghi noi tiep */
    for (int part = done + 1; part <= parts; part++) {
        char u[1200];
        bool partOk = false;

        makePartUrl(firstUrl, part, u, sizeof(u));

        for (int attempt = 1;
             attempt <= PATCH_MAX_ATTEMPTS && running && !patchCancel;
             attempt++) {

            /* Phan lon (>= 8 MB) hoac dang tai do kieu song song */
            {
                long long f0 = fileSizeOf(archivePath);
                bool segExists = fileSizeOf(segPath) > 0;

                if (f0 < 0)
                    f0 = 0;

                if (segExists ||
                    (f0 == offset && partSize[part] >= PAR_MIN_SIZE)) {
                    setPatchMessagef("Đang tải phần %d/%d...", part, parts);

                    int r = parallelFetch(u, archivePath, offset,
                                          partSize[part], segPath);

                    if (r == 1) {
                        partOk = true;
                        break;
                    }

                    if (r == -1 || !running || patchCancel)
                        return -1;

                    if (r == 0) {
                        SDL_Delay(500);
                        continue;
                    }

                    /* r == 2: tai kieu cu ben duoi (file da cat ve offset) */
                }
            }

            long long fileNow = fileSizeOf(archivePath);

            if (fileNow < 0)
                fileNow = 0;

            long long got = fileNow - offset;

            /* Du lieu thua / hong -> cat ve dau phan nay */
            if (got < 0 || got > partSize[part]) {
                if (!truncateFileTo(archivePath, offset)) {
                    setPatchMessage("Không sửa được file trên thẻ SD");
                    return 0;
                }

                fileNow = offset;
                got = 0;
            }

            if (got == partSize[part]) {
                partOk = true;
                break;
            }

            patchResumeBase = (curl_off_t)fileNow;
            patchSampleTick = 0;
            patchSampleBytes = 0;

            if (got > 0)
                setPatchMessagef("Tải tiếp phần %d/%d (lần %d/%d)...",
                                 part, parts, attempt, PATCH_MAX_ATTEMPTS);
            else if (attempt > 1)
                setPatchMessagef("Đang thử tải lại phần %d/%d (lần %d/%d)...",
                                 part, parts, attempt, PATCH_MAX_ATTEMPTS);
            else
                setPatchMessagef("Đang tải phần %d/%d...", part, parts);

            FILE *file = fopen(archivePath, fileNow > 0 ? "ab" : "wb");

            if (!file) {
                setPatchMessage("Không mở được file trên thẻ SD");
                return 0;
            }

            /*
               Ghi the SD theo khoi lon (1 MB) thay vi tung manh ~16 KB curl
               dua vao: the SD tren Switch ghi manh nho rat cham, day la
               nut that lon nhat cua toc do tai. Thieu RAM thi bo qua.
            */
            char *sdBuf = malloc(SD_WRITE_BUF);

            if (sdBuf)
                setvbuf(file, sdBuf, _IOFBF, SD_WRITE_BUF);

            CURL *curl = curl_easy_init();

            if (!curl) {
                fclose(file);
                free(sdBuf);
                setPatchMessage("Không khởi tạo được CURL");
                return 0;
            }

            curl_easy_setopt(curl, CURLOPT_URL, u);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, patchWriteCallback);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);

            applyCommonCurlOptions(curl);

            /* Bo dem nhan cua curl lon hon (mac dinh 16 KB) */
            curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 512L * 1024L);

            if (got > 0)
                curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                                 (curl_off_t)got);

            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, DOWNLOAD_TIMEOUT);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, downloadProgress);

            CURLcode result = curl_easy_perform(curl);
            long httpCode = 0;

            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
            curl_easy_cleanup(curl);

            bool fileOK = (fclose(file) == 0);   /* fclose ghi not phan dem */

            free(sdBuf);

            if (!running || patchCancel)
                return -1;

            if (result == CURLE_WRITE_ERROR || !fileOK) {
                setPatchMessage(
                    "Lỗi ghi thẻ SD (đầy thẻ?) - giữ phần đã tải, nhấn A để tải tiếp");
                return 0;
            }

            /* Trang loi (404, 403...) da bi ghi vao file -> cat bo */
            if (httpCode >= 400 || httpCode == 416) {
                truncateFileTo(archivePath, fileNow);

                setPatchMessagef("Phần %d/%d: lỗi HTTP %ld - thử lại...",
                                 part, parts, httpCode);
                SDL_Delay(1000);
                continue;
            }

            /* May chu bo qua Range, gui lai ca phan -> cat ve dau phan */
            if (result == CURLE_OK && got > 0 && httpCode == 200) {
                truncateFileTo(archivePath, offset);
                continue;
            }

            if (fileSizeOf(archivePath) - offset == partSize[part]) {
                partOk = true;
                break;
            }

            /* Mat mang / qua cham: giu phan da tai, vong sau tai tiep */
            setPatchMessagef("%s - thử lại phần %d/%d",
                             curl_easy_strerror(result), part, parts);
            SDL_Delay(500);
        }

        if (!partOk) {
            if (!running || patchCancel)
                return -1;

            setPatchMessagef(
                "Tải phần %d/%d chưa xong - nhấn A để tải tiếp",
                part, parts);
            return 0;
        }

        offset += partSize[part];
        writePartState(statePath, part, offset);
    }

    return 1;
}

/* =====================================================
   DANH SACH PHIEN BAN PATCH TU GITHUB RELEASE
   =====================================================
   patch_url dang: https://github.com/<owner>/<repo>/releases/download/<tag>/<file>
   -> goi API https://api.github.com/repos/<owner>/<repo>/releases/tags/<tag>
   -> moi asset .zip/.rar/.7z la 1 phien ban. Ten file dang
      "<game>__v1.1.0__v1.1.1.zip" -> nhan "v1.1.0, v1.1.1".
*/
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} RelBuf;

static size_t relBufWrite(void *p, size_t size, size_t nmemb, void *ud)
{
    RelBuf *b = (RelBuf *)ud;
    size_t bytes = size * nmemb;

    if (b->len + bytes + 1 > b->cap)
        return 0;

    memcpy(b->data + b->len, p, bytes);
    b->len += bytes;
    b->data[b->len] = '\0';

    return bytes;
}

static bool parseReleaseUrl(const char *url, char *api, size_t apiSize)
{
    const char *p = strstr(url, "github.com/");

    if (!p)
        return false;

    p += strlen("github.com/");

    const char *rel = strstr(p, "/releases/download/");

    if (!rel)
        return false;

    const char *tag = rel + strlen("/releases/download/");
    const char *tagEnd = strchr(tag, '/');

    if (!tagEnd || tagEnd == tag)
        return false;

    snprintf(api, apiSize,
             "https://api.github.com/repos/%.*s/releases/tags/%.*s",
             (int)(rel - p), p, (int)(tagEnd - tag), tag);

    return true;
}

/*
   Ten file: <game>__v1.2.0__v1.2.1__dlc-v1.2.0.zip
   -> nhan "v1.2.0, v1.2.1", dlc "DLC v1.2.0".
   Phan dau (truoc "__" dau tien) la ten game, bo qua.
   Phan bat dau bang "dlc" (khong phan biet hoa thuong) la yeu cau DLC.
*/
/* 16 ky tu hex bat dau "01" = Title ID */
static bool isTitleIdToken(const char *t, size_t len)
{
    if (len != 16 || t[0] != '0' || t[1] != '1')
        return false;

    for (size_t i = 0; i < 16; i++)
        if (!isxdigit((unsigned char)t[i]))
            return false;

    return true;
}

static void makePatchLabel(const char *fileName, char *out, size_t size,
                           char *dlc, size_t dlcSize, char *tidOut,
                           size_t tidSize)
{
    char name[256];

    snprintf(name, sizeof(name), "%s", fileName);

    char *dot = strrchr(name, '.');

    if (dot)
        *dot = '\0';

    out[0] = '\0';
    dlc[0] = '\0';

    if (tidOut && tidSize)
        tidOut[0] = '\0';

    char *p = strstr(name, "__");

    /* Ten file chi la Title ID: "0100XXXXXXXXX000.zip" */
    if (!p && isTitleIdToken(name, strlen(name)))
    {
        if (tidOut && tidSize > 16)
            snprintf(tidOut, tidSize, "%s", name);

        snprintf(out, size, "%s", UNKNOWN_LABEL);
        return;
    }

    if (!p)
    {
        snprintf(out, size, "%s",
                 isLatestToken(name, strlen(name)) ? LATEST_LABEL :
                 (isUnknownToken(name, strlen(name)) ? UNKNOWN_LABEL : name));
        return;
    }

    /* Phan dau la Title ID (khong ghi ten game): "0100...__v1.0.2.zip" */
    if (isTitleIdToken(name, (size_t)(p - name)) && tidOut && tidSize > 17)
        snprintf(tidOut, tidSize, "%.16s", name);

    p += 2;

    while (p && *p)
    {
        char *next = strstr(p, "__");

        if (next)
            *next = '\0';

        if (isTitleIdToken(p, strlen(p)))
        {
            /* "__0100XXXXXXXXX000": ban nay can game co Title ID nay */
            if (tidOut && strlen(tidOut) + 18 < tidSize)
            {
                if (tidOut[0])
                    strcat(tidOut, ",");
                strcat(tidOut, p);
            }
        }
        else if (strncasecmp(p, "dlc", 3) == 0)
        {
            const char *v = p + 3;

            while (*v == '-' || *v == '_' || *v == ' ')
                v++;

            if (*v)
                snprintf(dlc, dlcSize, "DLC %s%s",
                         isdigit((unsigned char)*v) ? "v" : "", v);
            else
                snprintf(dlc, dlcSize, "DLC");
        }
        else if (*p)
        {
            if (out[0])
                strncat(out, ", ", size - strlen(out) - 1);

            /* "moi-nhat" -> nhan "Ban moi nhat" (app gan nhan MOI NHAT) */
            const char *rl = regionLabel(p, strlen(p));

            strncat(out, isLatestToken(p, strlen(p)) ? LATEST_LABEL :
                         (isUnknownToken(p, strlen(p)) ? UNKNOWN_LABEL :
                          (rl ? rl : p)),
                    size - strlen(out) - 1);
        }

        p = next ? next + 2 : NULL;
    }

    /* Chi co Title ID (khong ghi phien ban) -> "Khong ro" */
    if (!out[0] && tidOut && tidOut[0])
        snprintf(out, size, "%s", UNKNOWN_LABEL);

    if (!out[0])
        snprintf(out, size, "%s", fileName);
}

/* Gia tri chuoi "key":"..." xuat hien CUOI CUNG trong [from, to) */
static bool lastJsonString(const char *from, const char *to,
                           const char *key, char *out, size_t size)
{
    char pat[64];
    const char *found = NULL;

    snprintf(pat, sizeof(pat), "\"%s\":\"", key);

    for (const char *p = from; (p = strstr(p, pat)) != NULL && p < to; p++)
        found = p;

    if (!found)
        return false;

    found += strlen(pat);

    size_t o = 0;

    while (found < to && *found && *found != '"' && o + 1 < size)
        out[o++] = *found++;

    out[o] = '\0';

    return o > 0;
}

static long long lastJsonNumber(const char *from, const char *to,
                                const char *key)
{
    char pat[64];
    const char *found = NULL;

    snprintf(pat, sizeof(pat), "\"%s\":", key);

    for (const char *p = from; (p = strstr(p, pat)) != NULL && p < to; p++)
        found = p;

    if (!found)
        return -1;

    return strtoll(found + strlen(pat), NULL, 10);
}

/*
   Bo khoang trang / xuong dong NGOAI chuoi trong JSON (giu nguyen noi dung
   chuoi). GitHub API tra JSON dang "dep" ("body": "...", co dau cach sau
   dau hai cham) -> cac cho tim "\"body\":\"" khong khop. Nen lai truoc khi doc.
*/
static size_t jsonMinifyInPlace(char *s)
{
    char *w = s;
    bool inStr = false;
    bool esc = false;

    for (char *r = s; *r; r++)
    {
        char c = *r;

        if (inStr)
        {
            *w++ = c;

            if (esc)
                esc = false;
            else if (c == '\\')
                esc = true;
            else if (c == '"')
                inStr = false;

            continue;
        }

        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            continue;

        if (c == '"')
            inStr = true;

        *w++ = c;
    }

    *w = '\0';
    return (size_t)(w - s);
}

/*
   Tim dong "<tu khoa> : gia tri" trong mo ta release (chuoi JSON).
   Cho phep dau cach truoc / sau dau hai cham ("Ghi chú : abc", "Ghi chú:abc")
   va dau hai cham toan goc (：). Lay den het dong.
*/
/* Dong bat dau bang "Tac gia" (dong khac, khong noi vao ghi chu) */
static bool lineStartsWithAuthorKey(const char *p, const char *end)
{
    static const char *const ak[] = {
        "Tác giả", "Tác Giả", "TÁC GIẢ", "tác giả", "Tac gia", "Tac Gia",
        "TAC GIA", "tac gia", "Author", "AUTHOR"
    };

    while (p < end && (*p == ' ' || *p == '-' || *p == '*'))
        p++;

    for (size_t i = 0; i < sizeof(ak) / sizeof(ak[0]); i++)
    {
        size_t l = strlen(ak[i]);

        if ((size_t)(end - p) >= l && strncmp(p, ak[i], l) == 0)
            return true;
    }

    return false;
}

/*
   multiLine = true (ghi chu): lay ca cac dong tiep theo (noi bang dau cach)
   cho den het mo ta hoac dong "Tac gia:". false (tac gia): chi 1 dong.
*/
static bool releaseBodyValueEx(const char *body, const char *bodyEnd,
                               const char *const *keys, size_t nkeys,
                               char *out, size_t size, bool multiLine);

static bool releaseBodyValue(const char *body, const char *bodyEnd,
                             const char *const *keys, size_t nkeys,
                             char *out, size_t size)
{
    return releaseBodyValueEx(body, bodyEnd, keys, nkeys, out, size, false);
}

static bool releaseBodyValueEx(const char *body, const char *bodyEnd,
                               const char *const *keys, size_t nkeys,
                               char *out, size_t size, bool multiLine)
{
    for (size_t k = 0; k < nkeys; k++)
    {
        const char *hit = body;
        size_t kl = strlen(keys[k]);

        while ((hit = strstr(hit, keys[k])) != NULL && hit < bodyEnd)
        {
            const char *q = hit + kl;

            while (q < bodyEnd && (*q == ' ' || *q == '\t'))
                q++;

            if (q < bodyEnd && *q == ':')
                q++;
            else if (q + 2 < bodyEnd && (unsigned char)q[0] == 0xEF &&
                     (unsigned char)q[1] == 0xBC && (unsigned char)q[2] == 0x9A)
                q += 3;
            else
            {
                hit += kl;
                continue;
            }

            while (q < bodyEnd && (*q == ' ' || *q == '\t'))
                q++;

            size_t o = 0;

            /* Cuoi dong: \r\n trong JSON la ky tu \\ + r / n */
            while (q < bodyEnd && *q != '"' && o + 1 < size)
            {
                if (*q != '\\')
                {
                    out[o++] = *q++;
                    continue;
                }

                char e = q + 1 < bodyEnd ? q[1] : '\0';

                if (e == '"' || e == '/' || e == '\\')
                {
                    out[o++] = e;
                    q += 2;
                }
                else if (e == 't')
                {
                    out[o++] = ' ';
                    q += 2;
                }
                else if (e == 'r' || e == 'n')
                {
                    if (!multiLine)
                        break;

                    q += 2;

                    /* Bo qua cac \r \n lien tiep (dong trong) */
                    while (q + 1 < bodyEnd && q[0] == '\\' &&
                           (q[1] == 'r' || q[1] == 'n'))
                        q += 2;

                    if (q >= bodyEnd || *q == '"' ||
                        lineStartsWithAuthorKey(q, bodyEnd))
                        break;

                    if (o > 0 && out[o - 1] != ' ')
                        out[o++] = ' ';
                }
                else
                {
                    break;
                }
            }

            while (o > 0 && out[o - 1] == ' ')
                o--;

            out[o] = '\0';

            if (out[0])
                return true;

            hit += kl;
        }
    }

    out[0] = '\0';
    return false;
}

static bool recentCopyRelease(const char *tag, char *out, size_t cap);

static void fetchPatchOptions(Game *g)
{
    char api[700];

    if (!parseReleaseUrl(g->patch_url, api, sizeof(api)))
        return;

    RelBuf b;

    b.cap = 256 * 1024;
    b.len = 0;
    b.data = malloc(b.cap);

    if (!b.data)
        return;

    b.data[0] = '\0';

    /*
       Uu tien: lay Release tu danh sach chung (1 lan goi API cho TAT CA
       game, xem recentDownloadThread). Chi khi khong co trong danh sach
       moi goi API rieng cho game nay (co gioi han 60 lan / gio).
    */
    {
        const char *ts = strstr(api, "/releases/tags/");

        if (ts && recentCopyRelease(ts + strlen("/releases/tags/"),
                                    b.data, b.cap))
        {
            b.len = strlen(b.data);
            goto haveReleaseJson;
        }
    }

    /*
       Bo nho dem tren the SD: GitHub chi cho 60 lan goi API / gio / mang.
       12 game x moi lan mo app se het luot rat nhanh (luc do khong hien
       phien ban / tac gia). Luu ket qua 1 gio; loi mang thi dung ban cu.
    */
    char cachePath[MAX_PATH_LEN];
    char tagSafe[128];
    const char *tagStart = strstr(api, "/releases/tags/");

    makeSafeFolderName(tagStart ? tagStart + strlen("/releases/tags/") : "x",
                       tagSafe, sizeof(tagSafe));
    makeDirectory(STORE_DIR "/cache");
    snprintf(cachePath, sizeof(cachePath), "%s/cache/rel_%s.json",
             STORE_DIR, tagSafe);

    struct stat cst;
    bool haveCache = stat(cachePath, &cst) == 0 && cst.st_size > 0 &&
                     cst.st_size < (off_t)b.cap;
    bool fresh = haveCache && (time(NULL) - cst.st_mtime) < 60 * 60;
    bool gotData = false;

    if (!fresh)
    {
        CURL *curl = curl_easy_init();

        if (curl)
        {
            struct curl_slist *hdr = curl_slist_append(
                NULL, "Accept: application/vnd.github+json");

            curl_easy_setopt(curl, CURLOPT_URL, api);

            applyCommonCurlOptions(curl);

            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, relBufWrite);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &b);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

            CURLcode res = curl_easy_perform(curl);
            long code = 0;

            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
            curl_easy_cleanup(curl);
            curl_slist_free_all(hdr);

            if (res == CURLE_OK && code == 200 && b.len > 0)
            {
                gotData = true;

                FILE *cf = fopen(cachePath, "wb");

                if (cf)
                {
                    fwrite(b.data, 1, b.len, cf);
                    fclose(cf);
                }
            }
        }
    }

    if (!gotData && haveCache)
    {
        FILE *cf = fopen(cachePath, "rb");

        if (cf)
        {
            b.len = fread(b.data, 1, b.cap - 1, cf);
            b.data[b.len] = '\0';
            fclose(cf);
            gotData = b.len > 0;
        }
    }

    if (!gotData)
    {
        free(b.data);
        return;
    }

haveReleaseJson:
    b.len = jsonMinifyInPlace(b.data);

    /*
       Tac gia viet hoa: neu games.json chua co "author", doc trong mo ta
       release mot dong "Tac gia: ..." (hoac "Author: ...").
    */
    if (!g->author[0])
    {
        const char *body = strstr(b.data, "\"body\":\"");

        if (body)
        {
            body += strlen("\"body\":\"");

            static const char *const keys[] = {
                "Tác giả việt hóa", "Tác giả Việt hóa", "Tác giả Việt Hóa",
                "Tác giả", "Tác Giả", "TÁC GIẢ", "tác giả",
                "Tac gia viet hoa", "Tac gia", "Tac Gia", "TAC GIA", "tac gia",
                "Author", "author", "AUTHOR"
            };

            const char *bodyEnd = body;

            /* Cuoi chuoi body: dau " khong bi escape */
            while (*bodyEnd && !(*bodyEnd == '"' && bodyEnd[-1] != '\\'))
                bodyEnd++;

            char tmp[sizeof(g->author)];

            if (releaseBodyValue(body, bodyEnd, keys,
                                 sizeof(keys) / sizeof(keys[0]),
                                 tmp, sizeof(tmp)))
                snprintf(g->author, sizeof(g->author), "%s", tmp);
        }
    }

    /* Dong "Yeu cau: ..." / "Ghi chu: ..." trong mo ta release */
    {
        const char *body = strstr(b.data, "\"body\":\"");

        if (body)
        {
            body += strlen("\"body\":\"");

            const char *bodyEnd = body;

            while (*bodyEnd && !(*bodyEnd == '"' && bodyEnd[-1] != '\\'))
                bodyEnd++;

            static const char *const rkeys[] = {
                "Yêu cầu", "Yêu Cầu", "YÊU CẦU", "yêu cầu",
                "Yeu cau", "Yeu Cau", "YEU CAU", "yeu cau",
                "Ghi chú", "Ghi Chú", "GHI CHÚ", "ghi chú",
                "Ghi chu", "Ghi Chu", "GHI CHU", "ghi chu",
                "Lưu ý", "Lưu Ý", "LƯU Ý", "Luu y",
                "Requires", "Require", "Note", "NOTE"
            };

            char tmp[sizeof(g->requirement)];

            if (releaseBodyValueEx(body, bodyEnd, rkeys,
                                   sizeof(rkeys) / sizeof(rkeys[0]),
                                   tmp, sizeof(tmp), true))
                snprintf(g->requirement, sizeof(g->requirement), "%s", tmp);
        }
    }

    const char *assets = strstr(b.data, "\"assets\":[");
    int n = 0;

    /*
       Luot 0: file don (.zip/.rar/.7z) va phan dau cua patch nhieu phan
               (<ten>.zip.001) -> moi file la 1 lua chon.
       Luot 1: cac phan sau (.002, .003...) -> cong dung luong vao lua
               chon .001 tuong ung, khong hien thanh lua chon rieng.
    */
    for (int pass = 0; assets && pass < 2; pass++)
    {
        const char *segStart = assets;
        const char *key = "\"browser_download_url\":\"";
        const char *p = assets;

        while ((p = strstr(p, key)) != NULL)
        {
            char url[600];
            char name[256];
            const char *u = p + strlen(key);
            size_t o = 0;

            while (*u && *u != '"' && o + 1 < sizeof(url))
                url[o++] = *u++;

            url[o] = '\0';

            if (lastJsonString(segStart, p, "name", name, sizeof(name)))
            {
                const char *ext = strrchr(name, '.');
                int partNo = 0;
                char baseName[256];

                /* <ten>.zip.001 / .rar.002 / .7z.003 ... */
                if (ext && strlen(ext) == 4 &&
                    isdigit((unsigned char)ext[1]) &&
                    isdigit((unsigned char)ext[2]) &&
                    isdigit((unsigned char)ext[3]))
                {
                    snprintf(baseName, sizeof(baseName), "%.*s",
                             (int)(ext - name), name);

                    const char *ext2 = strrchr(baseName, '.');

                    if (ext2 &&
                        (strcasecmp(ext2, ".zip") == 0 ||
                         strcasecmp(ext2, ".rar") == 0 ||
                         strcasecmp(ext2, ".7z") == 0))
                        partNo = atoi(ext + 1);
                }

                bool single = partNo == 0 && ext &&
                    (strcasecmp(ext, ".zip") == 0 ||
                     strcasecmp(ext, ".rar") == 0 ||
                     strcasecmp(ext, ".7z") == 0);

                if (pass == 0 && n < 12 && (single || partNo == 1))
                {
                    makePatchLabel(single ? name : baseName,
                                   g->patchOpts[n].label,
                                   sizeof(g->patchOpts[n].label),
                                   g->patchOpts[n].dlc,
                                   sizeof(g->patchOpts[n].dlc),
                                   g->patchOpts[n].tid,
                                   sizeof(g->patchOpts[n].tid));
                    snprintf(g->patchOpts[n].url,
                             sizeof(g->patchOpts[n].url), "%s", url);
                    g->patchOpts[n].size =
                        lastJsonNumber(segStart, p, "size");
                    g->patchOpts[n].parts = 1;
                    n++;
                }
                else if (pass == 1 && partNo >= 2)
                {
                    /* Link phan 1 tuong ung: doi 3 so cuoi thanh 001 */
                    char first[600];
                    size_t ul = strlen(url);

                    if (ul > 3)
                    {
                        snprintf(first, sizeof(first), "%.*s001",
                                 (int)(ul - 3), url);

                        for (int j = 0; j < n; j++)
                        {
                            if (strcmp(g->patchOpts[j].url, first) != 0)
                                continue;

                            long long sz = lastJsonNumber(segStart, p, "size");

                            if (sz > 0 && g->patchOpts[j].size > 0)
                                g->patchOpts[j].size += sz;

                            g->patchOpts[j].parts++;
                            break;
                        }
                    }
                }
            }

            segStart = u;
            p = u;
        }
    }

    free(b.data);

    if (n <= 0)
        return;

    /* Ghi so phan vao nhan, vd "Xenoblade2_VH_v2.1.0 (2 phần)" */
    for (int i = 0; i < n; i++)
    {
        if (g->patchOpts[i].parts > 1)
        {
            char extra[32];
            size_t len = strlen(g->patchOpts[i].label);

            snprintf(extra, sizeof(extra), " (%d phần)",
                     g->patchOpts[i].parts);

            if (len + strlen(extra) < sizeof(g->patchOpts[i].label))
                strcat(g->patchOpts[i].label, extra);
        }
    }

    /* Dung luong hien tren the: lay dung ban trong patch_url neu co */
    if (g->patchSize <= 0)
    {
        long long sz = g->patchOpts[0].size;

        for (int i = 0; i < n; i++)
        {
            if (strcmp(g->patchOpts[i].url, g->patch_url) == 0)
                sz = g->patchOpts[i].size;
        }

        if (sz > 0)
            g->patchSize = sz;
    }

    g->patchOptCount = n;
}

/* =====================================================
   GAME MOI DANG GAN DAY (hang "Moi cap nhat" o trang chu)
   Goi 1 lan API danh sach Release cua repo, lay thoi diem file (asset)
   moi nhat cua tung Release -> 3 game co file dang gan nhat.
   Luu tam 10 phut tren the SD (GitHub gioi han 60 lan goi / gio).
   Luong nen chi ghi danh sach (tag, thoi gian); luong chinh moi
   ghep voi mang games (an toan khi danh sach game duoc tai lai).
   ===================================================== */

#define RECENT_API \
"https://api.github.com/repos/tranduyns2001/switch-viet-hoa-data/releases?per_page=100"
#define RECENT_MAX 120

static char recentTag[RECENT_MAX][96];
static char recentWhen[RECENT_MAX][24];   /* "2026-11-11T22:58:00Z" */
static int recentCount = 0;
static SDL_atomic_t recentReady;          /* 0 dang tai, 1 xong, -1 loi */
static char *recentJson = NULL;           /* toan bo danh sach Release (da nen) */
static SDL_Thread *recentThread = NULL;

static void recentParse(const char *json)
{
    int n = 0;
    const char *p = json;

    while (p && *p && *p != '[')
        p++;

    if (!p || *p != '[')
        return;

    p++;

    while (*p && n < RECENT_MAX)
    {
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' ||
               *p == ',')
            p++;

        if (*p != '{')
            break;

        const char *start = p;
        const char *end = findObjectEnd(start);

        if (!end)
            break;

        char tag[96] = "";
        char best[24] = "";

        jsonGetString(start, end, "tag_name", tag, sizeof(tag));

        /* Thoi diem lon nhat trong Release: tao release + tung file tai len.
           Chuoi ISO 8601 so sanh duoc bang strcmp. */
        static const char *keys[] = {
            "\"created_at\"", "\"published_at\"", "\"updated_at\""
        };

        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
        {
            const char *q = start;
            size_t kl = strlen(keys[k]);

            while ((q = strstr(q, keys[k])) != NULL && q < end)
            {
                q += kl;

                /* cho phep khoang trang: "created_at" : "..." */
                while (*q == ' ' || *q == ':')
                    q++;

                if (*q != '"')
                    continue;

                q++;

                char when[24];
                size_t o = 0;

                while (q[o] && q[o] != '"' && o + 1 < sizeof(when))
                {
                    when[o] = q[o];
                    o++;
                }

                when[o] = '\0';

                if (o >= 10 && strcmp(when, best) > 0)
                    snprintf(best, sizeof(best), "%s", when);
            }
        }

        if (tag[0] && best[0])
        {
            snprintf(recentTag[n], sizeof(recentTag[0]), "%s", tag);
            snprintf(recentWhen[n], sizeof(recentWhen[0]), "%s", best);
            n++;
        }

        p = end + 1;   /* findObjectEnd tra ve dau '}' */
    }

    recentCount = n;
}

static int recentDownloadThread(void *data)
{
    (void)data;

    char cachePath[MAX_PATH_LEN];
    RelBuf b;

    b.cap = 1536 * 1024;
    b.len = 0;
    b.data = malloc(b.cap);

    if (!b.data)
    {
        SDL_AtomicSet(&recentReady, -1);
        return 0;
    }

    b.data[0] = '\0';

    makeDirectory(STORE_DIR "/cache");
    snprintf(cachePath, sizeof(cachePath), "%s/cache/recent.json", STORE_DIR);

    struct stat cst;
    bool haveCache = stat(cachePath, &cst) == 0 && cst.st_size > 0 &&
                     cst.st_size < (off_t)b.cap;
    bool fresh = haveCache && (time(NULL) - cst.st_mtime) < 10 * 60;
    bool gotData = false;

    if (!fresh)
    {
        CURL *curl = curl_easy_init();

        if (curl)
        {
            struct curl_slist *hdr = curl_slist_append(
                NULL, "Accept: application/vnd.github+json");

            curl_easy_setopt(curl, CURLOPT_URL, RECENT_API);
            applyCommonCurlOptions(curl);
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, relBufWrite);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &b);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);

            CURLcode res = curl_easy_perform(curl);
            long code = 0;

            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
            curl_easy_cleanup(curl);
            curl_slist_free_all(hdr);

            if (res == CURLE_OK && code == 200 && b.len > 0)
            {
                gotData = true;

                FILE *cf = fopen(cachePath, "wb");

                if (cf)
                {
                    fwrite(b.data, 1, b.len, cf);
                    fclose(cf);
                }
            }
        }
    }

    /* Mang loi / het luot goi API: dung ban luu cu (neu co) */
    if (!gotData && haveCache)
    {
        FILE *cf = fopen(cachePath, "rb");

        if (cf)
        {
            b.len = fread(b.data, 1, b.cap - 1, cf);
            b.data[b.len] = '\0';
            fclose(cf);
            gotData = b.len > 0;
        }
    }

    if (gotData)
    {
        b.len = jsonMinifyInPlace(b.data);
        recentParse(b.data);

        /* Giu lai de fetchPatchOptions doc mo ta / file cua tung game */
        char *keep = realloc(b.data, b.len + 1);

        recentJson = keep ? keep : b.data;
    }
    else
    {
        free(b.data);
    }

    SDL_AtomicSet(&recentReady, (gotData && recentCount > 0) ? 1 : -1);
    return 0;
}

/* Chep doan JSON cua Release co tag `tag` (tu danh sach chung) vao out */
static bool recentCopyRelease(const char *tag, char *out, size_t cap)
{
    if (!recentJson || !tag || !tag[0])
        return false;

    const char *p = strchr(recentJson, '[');

    if (!p)
        return false;

    p++;

    while (*p)
    {
        while (*p == ',')
            p++;

        if (*p != '{')
            break;

        const char *end = findObjectEnd(p);

        if (!end)
            break;

        char t[128] = "";

        jsonGetString(p, end, "tag_name", t, sizeof(t));

        if (strcmp(t, tag) == 0)
        {
            size_t n = (size_t)(end - p + 1);

            if (n + 1 > cap)
                return false;

            memcpy(out, p, n);
            out[n] = '\0';
            return true;
        }

        p = end + 1;
    }

    return false;
}


/* Tag release cua game (lay tu patch_url .../releases/download/<tag>/...) */
static bool gameReleaseTag(const Game *g, char *tag, size_t size)
{
    const char *r = strstr(g->patch_url, "/releases/download/");

    if (!r)
        return false;

    r += strlen("/releases/download/");

    const char *e = strchr(r, '/');

    if (!e || e == r)
        return false;

    snprintf(tag, size, "%.*s", (int)(e - r), r);
    return true;
}

/* Thoi diem file moi nhat cua game (chuoi rong = khong biet) */
static const char *gameRecentWhen(const Game *g)
{
    char tag[96];

    if (SDL_AtomicGet(&recentReady) != 1 || !gameReleaseTag(g, tag, sizeof(tag)))
        return "";

    for (int i = 0; i < recentCount; i++)
    {
        if (strcmp(recentTag[i], tag) == 0)
            return recentWhen[i];
    }

    return "";
}

/*
   Tra thong tin game theo Title ID (api.nlib.cc - co so du lieu game Switch):
   dung khi game tren kho co ten la Title ID, hoac khong co link anh bia /
   mo ta. Ket qua luu vao the SD (ten game khong doi nen giu mai).
*/
#define NLIB_API "https://api.nlib.cc/nx/"

/* Mo ta trong hoac chi la chu mac dinh */
static bool gameDescMissing(const Game *g)
{
    const char *d = g->description_vi[0] ? g->description_vi : g->description;

    return !d[0] || strcmp(d, "Bản dịch tiếng Việt") == 0;
}

static u64 gameFirstTid(const Game *g, bool *titleIsTid)
{
    u64 tid = 0;

    *titleIsTid = parseTitleIdName(g->title, &tid);

    if (*titleIsTid)
        return tid;

    const char *p = g->title_id;

    while (*p && !isxdigit((unsigned char)*p))
        p++;

    char one[17];
    size_t n = 0;

    while (n < 16 && isxdigit((unsigned char)p[n]))
    {
        one[n] = p[n];
        n++;
    }

    one[n] = '\0';

    return parseTitleIdName(one, &tid) ? tid : 0;
}

static void nlibFillGame(Game *g)
{
    bool titleIsTid = false;
    u64 tid = gameFirstTid(g, &titleIsTid);

    if (!tid)
        return;

    /* Anh bia: icon cua game theo Title ID */
    if (!g->cover[0])
    {
        char url[sizeof(g->cover)];

        snprintf(url, sizeof(url), NLIB_API "%016llX/icon/320/320",
                 (unsigned long long)tid);
        memcpy(g->cover + 1, url + 1, strlen(url));   /* ky tu dau ghi sau cung */
        g->cover[0] = url[0];
    }

    bool needDesc = gameDescMissing(g);

    if (!titleIsTid && !needDesc)
        return;

    char cachePath[MAX_PATH_LEN];

    makeDirectory(STORE_DIR "/cache");
    snprintf(cachePath, sizeof(cachePath), "%s/cache/nlib_%016llX.json",
             STORE_DIR, (unsigned long long)tid);

    RelBuf b;

    b.cap = 64 * 1024;
    b.len = 0;
    b.data = malloc(b.cap);

    if (!b.data)
        return;

    b.data[0] = '\0';

    FILE *cf = fopen(cachePath, "rb");

    if (cf)
    {
        b.len = fread(b.data, 1, b.cap - 1, cf);
        b.data[b.len] = '\0';
        fclose(cf);
    }

    if (b.len == 0)
    {
        char url[160];
        CURL *curl = curl_easy_init();

        snprintf(url, sizeof(url), NLIB_API "%016llX?fields=name,description",
                 (unsigned long long)tid);

        if (curl)
        {
            curl_easy_setopt(curl, CURLOPT_URL, url);
            applyCommonCurlOptions(curl);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, relBufWrite);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &b);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

            CURLcode res = curl_easy_perform(curl);
            long code = 0;

            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
            curl_easy_cleanup(curl);

            if (res != CURLE_OK || code != 200)
                b.len = 0;
            else if (b.len > 0 && strstr(b.data, "\"name\""))
            {
                FILE *wf = fopen(cachePath, "wb");

                if (wf)
                {
                    fwrite(b.data, 1, b.len, wf);
                    fclose(wf);
                }
            }
        }
    }

    if (b.len > 0)
    {
        const char *end = b.data + b.len;

        if (titleIsTid)
            jsonGetString(b.data, end, "name", g->netName, sizeof(g->netName));

        if (needDesc)
            jsonGetString(b.data, end, "description", g->netDesc,
                          sizeof(g->netDesc));

        if (g->netName[0] || g->netDesc[0])
            g->netReady = 1;
    }

    free(b.data);
}

static int coverDownloadThread(void *unused)
{
    (void)unused;

    /* 1 lan goi API lay moi Release (tac gia, ghi chu, cac ban patch,
       thoi gian dang) -> dung cho tat ca game ben duoi */
    if (SDL_AtomicGet(&recentReady) == 0 && !recentJson)
        recentDownloadThread(NULL);

    /* Luot 1: lay dung luong patch cho TAT CA game truoc (nhanh, hien ngay) */
    for (int i = 0; i < gameCount && running; i++) {
        Game *g = &games[i];

        /* Danh sach phien ban patch (GitHub Release) */
        if (g->patch_url[0] && g->patchOptCount == 0)
            fetchPatchOptions(g);

        /* Lay dung luong file patch (chi khi chua biet) */
        if (g->patch_url[0] && g->patchSize <= 0) {
            long long size = fetchRemoteSize(g->patch_url);

            if (size > 0)
                g->patchSize = size;
        }
    }

    /* Luot 1b: game dang bang Title ID / thieu anh bia -> tra theo Title ID */
    for (int i = 0; i < gameCount && running; i++)
        nlibFillGame(&games[i]);

    /* Luot 2: tai anh bia */
    for (int i = 0; i < gameCount && running; i++) {
        Game *g = &games[i];

        if (!g->cover[0]) {
            g->coverFetch = -1;
            continue;
        }

        char path[MAX_PATH_LEN];

        if (findCoverFile(g, path, sizeof(path))) {
            g->coverFetch = 1;
            continue;
        }

        /* `path` luc nay la duong dan cache de luu anh tai ve */
        g->coverFetch = downloadCover(g, path) ? 1 : -1;
    }

    return 0;
}

static void startCoverDownloads(void)
{
    if (coverThread || gameCount <= 0)
        return;

    coverThread = SDL_CreateThreadWithStackSize(
        coverDownloadThread,
        "CoverDownload",
        THREAD_STACK_SIZE,
        NULL
    );
}

static bool evictOldestCover(void)
{
    int oldest = -1;

    for (int i = 0; i < gameCount; i++) {
        if (!games[i].coverTexture)
            continue;

        if (oldest < 0 ||
            games[i].coverUsed < games[oldest].coverUsed)
            oldest = i;
    }

    if (oldest < 0)
        return false;

    SDL_DestroyTexture(games[oldest].coverTexture);

    games[oldest].coverTexture = NULL;
    games[oldest].coverState = 0;

    loadedCovers--;

    return true;
}

static SDL_Texture *loadCoverTexture(
    const char *path,
    int *outW,
    int *outH
)
{
    SDL_Surface *source = IMG_Load(path);

    if (!source)
        return NULL;

    SDL_Surface *use = source;
    SDL_Surface *scaled = NULL;

    int maxDim = source->w > source->h ? source->w : source->h;

    /* Thu nho anh qua lon de tiet kiem bo nho */
    if (maxDim > COVER_MAX_DIM) {
        int nw = source->w * COVER_MAX_DIM / maxDim;
        int nh = source->h * COVER_MAX_DIM / maxDim;

        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;

        scaled = SDL_CreateRGBSurfaceWithFormat(
            0, nw, nh, 32, SDL_PIXELFORMAT_RGBA32
        );

        if (scaled && SDL_BlitScaled(source, NULL, scaled, NULL) == 0) {
            use = scaled;

            /* Bo anh goc lon ngay de giam dinh bo nho khi tao texture */
            SDL_FreeSurface(source);
            source = NULL;
        }
    }

    SDL_Texture *texture =
        SDL_CreateTextureFromSurface(renderer, use);

    if (texture) {
        *outW = use->w;
        *outH = use->h;
    }

    if (source)
        SDL_FreeSurface(source);

    if (scaled)
        SDL_FreeSurface(scaled);

    return texture;
}

static SDL_Texture *getCoverTexture(Game *g)
{
    if (!g->cover[0])
        return NULL;

    Uint32 now = SDL_GetTicks();

    g->coverUsed = now;

    if (g->coverTexture)
        return g->coverTexture;

    if (g->coverState < 0)
        return NULL;

    /* Moi khung hinh chi nap toi da 1 anh de khong bi giat */
    if (coversLoadedThisFrame >= 1)
        return NULL;

    if (now < g->coverNextCheck)
        return NULL;

    g->coverNextCheck = now + 500;

    /* Sap het RAM: bo bot anh bia cu, van thieu thi doi lan sau (khong crash) */
    if (memFreeBytes() < 40L * 1024 * 1024) {
        evictOldestCover();

        if (memFreeBytes() < 40L * 1024 * 1024) {
            g->coverNextCheck = now + 2000;
            return NULL;
        }
    }

    char path[MAX_PATH_LEN];

    if (!findCoverFile(g, path, sizeof(path))) {
        if (g->coverFetch != 0)
            g->coverState = -1;

        return NULL;
    }

    while (loadedCovers >= COVER_CACHE_MAX) {
        if (!evictOldestCover())
            break;
    }

    /* Sap het bo nho (che do applet): khong nap them anh bia, thu lai sau.
       Khong danh dau loi vi day khong phai loi file anh. */
    if (memFreeBytes() < 30L * 1024 * 1024) {
        evictOldestCover();
        g->coverNextCheck = now + 3000;
        return NULL;
    }

    int w = 0;
    int h = 0;

    SDL_Texture *texture = loadCoverTexture(path, &w, &h);

    coversLoadedThisFrame++;

    if (!texture) {
        /* Chi xoa file cache hong, khong xoa anh nguoi dung chep vao */
        size_t len = strlen(path);

        if (len > 4 && strcmp(path + len - 4, ".img") == 0)
            remove(path);

        g->coverState = -1;
        return NULL;
    }

    g->coverTexture = texture;
    g->coverW = w;
    g->coverH = h;
    g->coverState = 1;

    loadedCovers++;

    return texture;
}

/*
   Game tren kho co ten la Title ID (nguoi chia se de ten thu muc 0100...)
   hoac khong co link anh bia: neu may da cai game do thi lay ten that va
   icon cua game tu he thong (chi lam 1 lan, o luong chinh).
*/
static void gameNsFill(Game *g)
{
    /* Ten / mo ta tra qua mang (luong anh bia) -> chep o luong chinh */
    if (g->netReady == 1)
    {
        u64 t = 0;

        if (g->netName[0] && parseTitleIdName(g->title, &t))
            snprintf(g->title, sizeof(g->title), "%s", g->netName);

        if (g->netDesc[0] && gameDescMissing(g))
            snprintf(g->description_vi, sizeof(g->description_vi), "%s",
                     g->netDesc);

        g->netReady = 2;
    }

    if (g->nsTried)
        return;

    g->nsTried = 1;

    u64 tid = 0;
    bool titleIsTid = parseTitleIdName(g->title, &tid);

    if (!titleIsTid && g->cover[0])
        return;

    if (!titleIsTid)
    {
        /* Lay Title ID dau tien trong title_id */
        const char *p = g->title_id;

        while (*p && !isxdigit((unsigned char)*p))
            p++;

        char one[17];
        size_t n = 0;

        while (n < 16 && isxdigit((unsigned char)p[n]))
        {
            one[n] = p[n];
            n++;
        }

        one[n] = '\0';

        if (!parseTitleIdName(one, &tid))
            return;
    }

    if (!nsReady)
        return;

    if (!nsBuf)
        nsBuf = malloc(sizeof(NsApplicationControlData));

    if (!nsBuf)
        return;

    u64 actual = 0;

    if (R_FAILED(nsGetApplicationControlData(
            NsApplicationControlSource_Storage, tid, nsBuf,
            sizeof(NsApplicationControlData), &actual)) ||
        actual < sizeof(nsBuf->nacp))
        return;

    if (titleIsTid)
    {
        for (int l = 0; l < 16; l++)
        {
            if (nsBuf->nacp.lang[l].name[0])
            {
                snprintf(g->title, sizeof(g->title), "%s",
                         nsBuf->nacp.lang[l].name);
                break;
            }
        }
    }

    if (!g->cover[0] && actual > sizeof(nsBuf->nacp) && !g->nsIcon)
    {
        SDL_RWops *rw = SDL_RWFromConstMem(nsBuf->icon,
                                           (int)(actual - sizeof(nsBuf->nacp)));
        SDL_Surface *surf = rw ? IMG_Load_RW(rw, 1) : NULL;

        if (surf)
        {
            g->nsIcon = SDL_CreateTextureFromSurface(renderer, surf);
            SDL_FreeSurface(surf);
        }
    }
}

static void drawCover(Game *g, int x, int y, int w, int h)
{
    fillRect(x, y, w, h, (SDL_Color){20, 25, 36, 255});

    gameNsFill(g);

    /* Khong co link anh bia nhung co icon cua game da cai */
    if (g->nsIcon && (!g->cover[0] || g->coverState < 0 || g->coverFetch < 0))
    {
        int s = w < h ? w : h;
        SDL_Rect rect = {x + (w - s) / 2, y + (h - s) / 2, s, s};

        SDL_RenderCopy(renderer, g->nsIcon, NULL, &rect);
        return;
    }

    SDL_Texture *texture = getCoverTexture(g);

    if (texture && g->coverW > 0 && g->coverH > 0) {
        float sx = (float)w / (float)g->coverW;
        float sy = (float)h / (float)g->coverH;
        float scale = sx < sy ? sx : sy;

        int dw = (int)(g->coverW * scale);
        int dh = (int)(g->coverH * scale);

        SDL_Rect rect = {
            x + (w - dw) / 2,
            y + (h - dh) / 2,
            dw,
            dh
        };

        SDL_RenderCopy(renderer, texture, NULL, &rect);
        return;
    }

    bool failed = (!g->cover[0] || g->coverState < 0);

    if (!failed) {
        drawCenteredText(
            "Đang tải", x + w / 2, y + h / 2 - 9,
            smallFont, grayColor
        );

        return;
    }

    drawCenteredText(
        "Không có ảnh", x + w / 2, y + h / 2 - 20,
        smallFont, grayColor
    );

    char code[32] = "";

    if (!g->cover[0])
        snprintf(code, sizeof(code), "Thiếu link");
    else if (g->coverErrCurl == -2)
        snprintf(code, sizeof(code), "Lỗi ghi SD");
    else if (g->coverErrCurl != 0)
        snprintf(code, sizeof(code), "curl %d", g->coverErrCurl);
    else if (g->coverErrHttp != 0 && g->coverErrHttp != 200)
        snprintf(code, sizeof(code), "HTTP %d", g->coverErrHttp);
    else if (g->coverFetch == 1)
        snprintf(code, sizeof(code), "Đọc ảnh lỗi");

    if (code[0])
        drawCenteredText(
            code, x + w / 2, y + h / 2 + 4,
            smallFont, redColor
        );
}

/*
   Ve anh bia LAP DAY khung (cat bot phan thua o giua), giong the game
   trong anh mau. Chua co anh / loi -> dung drawCover de hien thong bao.
*/
static void drawCoverFill(Game *g, int x, int y, int w, int h)
{
    gameNsFill(g);

    if (g->nsIcon && (!g->cover[0] || g->coverState < 0 || g->coverFetch < 0))
    {
        int s = w < h ? w : h;
        SDL_Rect rect = {x + (w - s) / 2, y + (h - s) / 2, s, s};

        fillRect(x, y, w, h, (SDL_Color){30, 34, 44, 255});
        SDL_RenderCopy(renderer, g->nsIcon, NULL, &rect);
        return;
    }

    SDL_Texture *texture = getCoverTexture(g);

    if (texture && g->coverW > 0 && g->coverH > 0) {
        fillRect(x, y, w, h, (SDL_Color){30, 34, 44, 255});

        SDL_Rect src;

        if ((long long)g->coverW * h > (long long)g->coverH * w) {
            /* Anh rong hon khung: cat hai ben */
            src.h = g->coverH;
            src.w = (int)((long long)g->coverH * w / h);
            src.x = (g->coverW - src.w) / 2;
            src.y = 0;
        } else {
            /* Anh cao hon khung: cat tren duoi */
            src.w = g->coverW;
            src.h = (int)((long long)g->coverW * h / w);
            src.x = 0;
            src.y = (g->coverH - src.h) / 2;
        }

        SDL_Rect dst = {x, y, w, h};

        SDL_RenderCopy(renderer, texture, &src, &dst);

        return;
    }

    drawCover(g, x, y, w, h);
}

static void drawBackground(void);

/* Ve duong dan dang dung o goc tren phai (moi trang) */
static void drawSystemStatus(void);

static void drawBackground(void)
{
    coversLoadedThisFrame = 0;

    SDL_SetRenderDrawColor(renderer, 17, 20, 29, 255);
    SDL_RenderClear(renderer);

    fillRect(
        0, 0, screenW, 78,
        (SDL_Color){25, 31, 45, 255}
    );

    drawText(
        "SWITCH VIET HOA STORE",
        35, 22, font, whiteColor
    );
}

// ------------------------------------------------------------
// SEARCH
// ------------------------------------------------------------

static bool containsIgnoreCase(
    const char *source,
    const char *search
)
{
    if (!source || !search)
        return false;

    if (search[0] == '\0')
        return true;

    size_t sourceLen = strlen(source);
    size_t searchLen = strlen(search);

    if (searchLen > sourceLen)
        return false;

    for (size_t i = 0; i <= sourceLen - searchLen; i++)
    {
        bool matched = true;

        for (size_t j = 0; j < searchLen; j++)
        {
            unsigned char a = (unsigned char)source[i + j];
            unsigned char b = (unsigned char)search[j];

            if (tolower(a) != tolower(b))
            {
                matched = false;
                break;
            }
        }

        if (matched)
            return true;
    }

    return false;
}

/* Bo loc the loai (chip tren trang chu). Dung ZL / ZR hoac cham de doi. */
#define GENRE_COUNT 7

static const char *kGenres[GENRE_COUNT] = {
    "Tất cả",
    "Hành động",
    "Nhập vai",
    "Mô phỏng",
    "Phiêu lưu",
    "Sinh tồn",
    "Khác"
};

static int genreFilter = 0;

/* Con tro trang chu: 0 = luoi game, 1 = thanh tim kiem + the loai */
static int homeFocus = 0;
static int homeBarIndex = 0;   /* 0 = o tim kiem, 1 = nut the loai */

static bool gameMatchesSearch(const Game *game)
{
    if (!game)
        return false;

    if (genreFilter > 0 && genreFilter < GENRE_COUNT)
    {
        if (genreFilter == GENRE_COUNT - 1)
        {
            /* "Khác": cac game chua co the loai cung nam o day */
            if (game->genre[0] != '\0' &&
                strcmp(game->genre, kGenres[genreFilter]) != 0)
                return false;
        }
        else if (strcmp(game->genre, kGenres[genreFilter]) != 0)
        {
            return false;
        }
    }

    if (!searchMode || searchText[0] == '\0')
        return true;

    return
        containsIgnoreCase(game->title, searchText) ||
        containsIgnoreCase(game->id, searchText) ||
        containsIgnoreCase(game->title_id, searchText) ||
        containsIgnoreCase(game->description, searchText);
}

static int getVisibleGameCount(void)
{
    int count = 0;

    for (int i = 0; i < gameCount; i++)
    {
        if (gameMatchesSearch(&games[i]))
            count++;
    }

    return count;
}

static int getGameIndexFromVisibleIndex(int visibleIndex)
{
    int count = 0;

    for (int i = 0; i < gameCount; i++)
    {
        if (!gameMatchesSearch(&games[i]))
            continue;

        if (count == visibleIndex)
            return i;

        count++;
    }

    return -1;
}

/* Nguoc lai: vi tri (trong luoi dang loc) cua game co chi so that gi */
static int getVisibleIndexOfGame(int gameIndex)
{
    int count = 0;

    for (int i = 0; i < gameCount; i++)
    {
        if (!gameMatchesSearch(&games[i]))
            continue;

        if (i == gameIndex)
            return count;

        count++;
    }

    return -1;
}

static void openSearchKeyboard(void)
{
    SwkbdConfig config;

    Result rc = swkbdCreate(
        &config,
        SwkbdType_Normal
    );

    if (R_FAILED(rc))
        return;

    swkbdConfigMakePresetDefault(&config);

    swkbdConfigSetGuideText(
        &config,
        "Nhap ten game can tim"
    );

    char input[SEARCH_LEN] = {0};

    if (searchText[0] != '\0')
        snprintf(input, sizeof(input), "%s", searchText);

    rc = swkbdShow(
        &config,
        input,
        sizeof(input)
    );

    swkbdClose(&config);

    if (R_SUCCEEDED(rc))
    {
        snprintf(
            searchText,
            sizeof(searchText),
            "%s",
            input
        );

        searchMode = (searchText[0] != '\0');
        selected = 0;
        scrollRow = 0;
    }
}

static void clearSearch(void)
{
    searchText[0] = '\0';
    searchMode = false;
    selected = 0;
    scrollRow = 0;
}

// ------------------------------------------------------------
// SCROLL HELPERS
// ------------------------------------------------------------

static int getHomeTotalRows(void)
{
    int count = getVisibleGameCount();

    return (count + CARD_COLS - 1) / CARD_COLS;
}

static void clampHomeSelection(void)
{
    int count = getVisibleGameCount();

    if (count <= 0)
    {
        selected = 0;
        scrollRow = 0;
        return;
    }

    if (selected < 0)
        selected = 0;

    if (selected >= count)
        selected = count - 1;

    int selectedRow = selected / CARD_COLS;
    int totalRows = getHomeTotalRows();

    if (selectedRow < scrollRow)
        scrollRow = selectedRow;

    if (selectedRow >= scrollRow + VISIBLE_ROWS)
        scrollRow = selectedRow - VISIBLE_ROWS + 1;

    int maxScroll = totalRows - VISIBLE_ROWS;

    if (maxScroll < 0)
        maxScroll = 0;

    if (scrollRow < 0)
        scrollRow = 0;

    if (scrollRow > maxScroll)
        scrollRow = maxScroll;
}

static void clampListSelection(
    int count,
    int *selection,
    int *scroll,
    int visibleRows
)
{
    if (count <= 0)
    {
        *selection = 0;
        *scroll = 0;
        return;
    }

    if (*selection < 0)
        *selection = 0;

    if (*selection >= count)
        *selection = count - 1;

    if (*selection < *scroll)
        *scroll = *selection;

    if (*selection >= *scroll + visibleRows)
        *scroll = *selection - visibleRows + 1;

    int maxScroll = count - visibleRows;

    if (maxScroll < 0)
        maxScroll = 0;

    if (*scroll < 0)
        *scroll = 0;

    if (*scroll > maxScroll)
        *scroll = maxScroll;
}

// ------------------------------------------------------------
// HOME PAGE
// ------------------------------------------------------------

// ------------------------------------------------------------
// NUT TREN THANH TIEU DE (cam ung hoac phim Minus / Plus)
// ------------------------------------------------------------

/* Bo cuc trang chu (toa do 1280x720) */
#define UI_VERSION_TEXT "v1.0"

/* Phien ban dang chay (co the cao hon UI_VERSION_TEXT sau khi tu cap nhat) */
static char appVerText[24] = UI_VERSION_TEXT;
static char updAvailVer[24] = "";
static bool updPopup = false;        /* hop thoai co ban moi */
static bool updPopupShown = false;
static bool ramNotice = false;       /* canh bao che do applet (RAM thap) */
static int updSel = 0;               /* 0 = Cap nhat ngay, 1 = De sau */

#define UI_TAB_Y 60
#define UI_TAB_H 40

#define UI_SEARCH_X 46
#define UI_SEARCH_Y 114
#define UI_SEARCH_W 560
#define UI_SEARCH_H 34

#define UI_GRID_X 46
#define UI_GRID_Y 164
#define UI_FOOTER_Y 676

/* Hai nut "-" va "+" o goc duoi phai (cam ung hoac phim Minus / Plus) */
#define BTN_Y 684
#define BTN_H 30
#define BTN_EXIT_W 110
#define BTN_FILES_W 190
#define BTN_EXIT_X (SCREEN_W - 30 - BTN_EXIT_W)
#define BTN_FILES_X (BTN_EXIT_X - 12 - BTN_FILES_W)

static bool pointInRect(int px, int py, int x, int y, int w, int h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void fmOpenPath(const char *pathIn);
static void fmOpenRootTab(int tab);

static void openExtractedPage(void)
{
    scanExtractedGames();

    selected = 0;
    scrollRow = 0;

    fmMode = 0;

    /* Mo thu muc cua phan dang chon: "Da tai" (patch) / "Da cai" (giai nen) */
    fmOpenRootTab(fmRootTab);

    currentPage = PAGE_EXTRACTED;
}

/* Chuyen phan trong muc Da Tai: 0 = Da tai (thu muc tai patch),
   1 = Da cai (thu muc giai nen). Mo dung thu muc goc cua phan do. */
static bool fmDlTabVisible = true;   /* hien phan "Da tai" */

/* Thu muc tai patch co thu muc con (ban giai nen can chep tay) */
static bool patchDirHasSubdir(void)
{
    DIR *d = opendir(patchDirLocal);

    if (!d)
        return false;

    struct dirent *e;
    bool found = false;

    while (!found && (e = readdir(d)) != NULL)
    {
        if (e->d_name[0] == '.')
            continue;

        char p[MAX_PATH_LEN];

        snprintf(p, sizeof(p), "%s/%s", patchDirLocal, e->d_name);
        found = directoryExists(p);
    }

    closedir(d);
    return found;
}

static void fmOpenRootTab(int tab)
{
    /*
       Cai tu dong: chi co phan "Da cai". Ngoai le: thu muc tai patch con
       ban giai nen can chep tay (goi khong co Title ID, hoac patch phai doi
       ten theo Title ID) -> van hien phan "Da tai".
    */
    fmDlTabVisible = installMode == 1 || patchDirHasSubdir();

    if (!fmDlTabVisible)
        tab = 1;

    const char *root = tab == 0 ? patchDirLocal : extractDirLocal;

    fmRootTab = tab == 0 ? 0 : 1;

    if (root[0] && !directoryExists(root))
        makeDirectory(root);

    if (root[0] && directoryExists(root))
        fmOpenPath(root);
    else
        fmOpenPath("sdmc:/");
}

static struct {
    Uint32 next;

    bool sdOk;
    int sdUsedKb;
    int sdTotalKb;
    int sdPercent;

    bool batOk;
    u32 charge;
    bool charging;

    bool wifiOk;
    bool connected;
    char ip[24];

    char clock[16];
} homeStat;

/*
   Goi y phim o thanh duoi: cac trang goi drawKeyHint() theo thu tu cu
   (A truoc). Ham chi XEP HANG, cuoi khung hinh flushFooterHints() ve tat ca
   canh PHAI: muc goi dau tien nam ngoai cung ben phai (giong anh mau),
   them "+ Thoat" o ben trai cung.
*/
#define FOOTER_HINT_MAX 10

static struct {
    char key[8];
    char label[48];
} footerHints[FOOTER_HINT_MAX];

static int footerHintCount = 0;
static bool footerActive = false;   /* trang nay co ve thanh duoi */

/* Vung cham cua "+ Thoat" (cap nhat moi khung hinh) */
static int exitHintX = SCREEN_W - 140;
static int exitHintW = 120;

static int drawKeyHint(int x, const char *key, const char *label,
                       SDL_Color keyColor)
{
    (void)keyColor;

    if (footerHintCount < FOOTER_HINT_MAX && key && label)
    {
        snprintf(footerHints[footerHintCount].key,
                 sizeof(footerHints[0].key), "%s", key);
        snprintf(footerHints[footerHintCount].label,
                 sizeof(footerHints[0].label), "%s", label);
        footerHintCount++;
    }

    return x + 120;
}

/* Ve 1 nut tron toi mau + chu, canh phai tai `right`. Tra ve x ben trai. */
static TTF_Font *hintFont = NULL;   /* midFont, qua nhieu goi y thi smallFont */

static int hintWidth(const char *key, const char *label)
{
    int kw = 0;
    int kh = 0;
    int lw = 0;

    TTF_SizeUTF8(smallFont, key, &kw, &kh);
    TTF_SizeUTF8(hintFont, label, &lw, &kh);

    return (kw + 14 < 30 ? 30 : kw + 14) + 8 + lw;
}

static int drawHintAt(int right, const char *key, const char *label)
{
    int kw = 0;
    int kh = 0;
    int lw = 0;

    TTF_SizeUTF8(smallFont, key, &kw, &kh);
    TTF_SizeUTF8(hintFont, label, &lw, &kh);

    int bw = kw + 14;

    if (bw < 30)
        bw = 30;

    int x = right - lw - 8 - bw;
    const int cy = UI_FOOTER_Y + (SCREEN_H - UI_FOOTER_Y) / 2;

    fillRound(x, cy - 15, bw, 30, 15, uiKey);
    drawCenteredText(key, x + bw / 2, cy - 11, smallFont, whiteColor);
    drawText(label, x + bw + 8, cy - (hintFont == midFont ? 13 : 11),
             hintFont, uiInk);

    return x;
}

static void flushFooterHints(void)
{
    if (!footerActive)
    {
        footerHintCount = 0;
        return;
    }

    int right = SCREEN_W - 34;
    int gap = 26;

    /* Do tong do rong: tran sang vung dong ho / RAM thi dung chu nho hon */
    hintFont = midFont;

    for (int pass = 0; pass < 2; pass++)
    {
        int total = hintWidth("+", "Thoát");

        for (int i = 0; i < footerHintCount; i++)
            total += hintWidth(footerHints[i].key, footerHints[i].label) + gap;

        if (right - total >= 500)
            break;

        hintFont = smallFont;
        gap = 18;
    }

    for (int i = 0; i < footerHintCount; i++)
        right = drawHintAt(right, footerHints[i].key, footerHints[i].label) - gap;

    int exitRight = right;

    right = drawHintAt(right, "+", "Thoát");

    exitHintX = right;
    exitHintW = exitRight - right;

    footerHintCount = 0;
    footerActive = false;
}

/* Bieu tuong pin nho (khung + muc pin) */
static void drawBatteryIcon(int x, int y, int percent, bool charging)
{
    fillRound(x, y, 34, 18, 4, uiInk);
    fillRound(x + 2, y + 2, 30, 14, 3, uiBg);
    fillRect(x + 34, y + 5, 3, 8, uiInk);

    if (percent < 0)
        percent = 0;

    if (percent > 100)
        percent = 100;

    int fw = 26 * percent / 100;

    if (fw < 2 && percent > 0)
        fw = 2;

    if (fw > 0)
        fillRect(x + 4, y + 4, fw, 10,
                 charging ? uiOk : (percent <= 15 ? uiRed : uiInk));
}

/* Bieu tuong Wi-Fi: 3 cung tron + cham (ve bang diem anh, rat nhe) */
static void drawWifiIcon(int cx, int by, bool connected)
{
    SDL_Color c = connected ? uiInk : uiLine;

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, 255);

    for (int ring = 0; ring < 3; ring++)
    {
        int r0 = 6 + ring * 7;
        int r1 = r0 + 3;

        for (int dy = -r1; dy <= 0; dy++)
        {
            for (int dx = -r1; dx <= r1; dx++)
            {
                int d2 = dx * dx + dy * dy;

                /* chi lay phan hinh quat 90 do huong len */
                if (d2 < r0 * r0 || d2 > r1 * r1)
                    continue;

                if (abs(dx) > -dy)
                    continue;

                SDL_RenderDrawPoint(renderer, cx + dx, by + dy);
            }
        }
    }

    fillRound(cx - 3, by - 3, 6, 6, 3, c);

    if (!connected)
    {
        /* gach cheo do */
        for (int i = 0; i < 3; i++)
            SDL_RenderDrawLine(renderer, cx - 14 + i, by - 22,
                               cx + 14 + i, by);
    }
}

/* Thanh duoi: pin | wifi | gio (trai) - goi y phim (phai, ve o flushFooterHints) */
static void refreshHomeStatus(void);

static void drawFooterBar(bool withFilesButton)
{
    refreshHomeStatus();

    fillRect(0, UI_FOOTER_Y, SCREEN_W, SCREEN_H - UI_FOOTER_Y, uiBg);
    fillRect(30, UI_FOOTER_Y, SCREEN_W - 60, 1, uiLine);

    (void)withFilesButton;

    /* Moi lan ve thanh duoi = bat dau bo goi y moi (lop phu ve lai thi
       khong bi chong goi y cua trang ben duoi) */
    footerActive = true;
    footerHintCount = 0;

    {
        const int cy = UI_FOOTER_Y + (SCREEN_H - UI_FOOTER_Y) / 2;
        int x = 40;

        if (homeStat.batOk)
        {
            char pct[16];
            int w = 0;
            int h = 0;

            drawBatteryIcon(x, cy - 9, (int)homeStat.charge, homeStat.charging);
            snprintf(pct, sizeof(pct), "%u%%", (unsigned)homeStat.charge);
            TTF_SizeUTF8(smallFont, pct, &w, &h);
            drawText(pct, x + 44, cy - 11, smallFont, uiMuted);
            x += 44 + w + 26;
        }

        drawWifiIcon(x + 16, cy + 9, homeStat.wifiOk && homeStat.connected);
        x += 32 + 24;

        drawText(homeStat.clock, x, cy - 13, midFont, uiInk);
    }

    /* RAM dang dung / tong RAM cua app (cap nhat 2 lan moi giay), canh trai nut Thoat */
    {
        static Uint32 ramStamp = 0;
        static char ramText[48] = "";
        static bool ramLow = false;
        Uint32 now = SDL_GetTicks();

        if (!ramText[0] || now - ramStamp > 500)
        {
            u64 total = 0;
            struct mallinfo mi = mallinfo();

            svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);

            /* Hien gioi han heap that neu nho hon tong RAM cua tien trinh */
            {
                extern char *fake_heap_start;
                extern char *fake_heap_end;

                if (fake_heap_start && fake_heap_end > fake_heap_start &&
                    (u64)(fake_heap_end - fake_heap_start) < total)
                    total = (u64)(fake_heap_end - fake_heap_start);

                /* Gioi han that = dang dung + con dung duoc that */
                long real = heapRealFree();

                if (real >= 0 &&
                    (u64)mi.uordblks + (u64)real < total)
                    total = (u64)mi.uordblks + (u64)real;
            }

            snprintf(ramText, sizeof(ramText), "RAM: %d / %d MB",
                     (int)((unsigned)mi.uordblks >> 20), (int)(total >> 20));
            ramLow = memFreeBytes() < 40L * 1024 * 1024;

            /* Ghi lai ban do bo nho moi khi heap tang them 8MB (de bat crash) */
            {
                static int lastArenaMB = 0;
                int arenaMB = (int)((unsigned)mi.arena >> 20);

                if (arenaMB >= lastArenaMB + 8) {
                    char tag[32];

                    snprintf(tag, sizeof(tag), "arena %dMB", arenaMB);
                    writeMemDebug(tag);
                    lastArenaMB = arenaMB;
                }
            }
            ramStamp = now;
        }

        /* RAM: chu nho mau nhat ngay sau dong ho (do khi sap het) */
        drawText(ramText, 330,
                 UI_FOOTER_Y + (SCREEN_H - UI_FOOTER_Y) / 2 - 11,
                 smallFont, ramLow ? uiRed : uiMuted);
    }
}

static void drawHomeButtons(void)
{
    drawFooterBar(true);

    int x = 30;

    x = drawKeyHint(x, "A", homeFocus ? "Chọn" : "Chi tiết", uiGreen);
    x = drawKeyHint(x, "B", "Trang chủ", uiGreen);
    x = drawKeyHint(x, "Y", "Tìm kiếm", uiGreen);
    x = drawKeyHint(x, "X", "Thể loại", uiGreen);

    if (searchText[0])
        x = drawKeyHint(x, "ZL", "Xóa tìm", uiGreen);

    x = drawKeyHint(x, "−", "Đã tải", uiGreen);

    (void)x;
}

/* =====================================================
   THANH TRANG THAI HE THONG (gio / pin / wifi)
   ve duoi thanh tieu de, trai qua nut "- +" ben phai
   ===================================================== */

static void drawSystemStatus(void)
{
    char line[128];
    int n = 0;

    /* Ngay gio hien tai */
    {
        time_t nowT = time(NULL);
        struct tm *tmNow = localtime(&nowT);

        if (tmNow && nowT > 0x30000000) {  // sau nam 1971 -> hop le
            n += snprintf(line + n, sizeof(line) - n,
                          "%02d/%02d/%04d %02d:%02d",
                          tmNow->tm_mday, tmNow->tm_mon + 1,
                          tmNow->tm_year + 1900,
                          tmNow->tm_hour, tmNow->tm_min);
        }
    }

    /* Ty le pin (psm:u) + dang sac */
    {
        u32 charge = 0;
        PsmChargerType charger = PsmChargerType_Unconnected;

        if (R_SUCCEEDED(psmGetBatteryChargePercentage(&charge))) {
            psmGetChargerType(&charger);

            if (n > 0)
                n += snprintf(line + n, sizeof(line) - n, "  |  ");

            n += snprintf(line + n, sizeof(line) - n,
                          "Pin %u%%%s",
                          charge,
                          charger == PsmChargerType_Unconnected ? "" : " +");
        }
    }

    /* Trang thai ket noi internet (nifm) */
    {
        NifmInternetConnectionType connType;
        u32 wifiStrength = 0;
        NifmInternetConnectionStatus connStatus;

        if (R_SUCCEEDED(nifmGetInternetConnectionStatus(
                &connType, &wifiStrength, &connStatus))) {
            if (n > 0)
                n += snprintf(line + n, sizeof(line) - n, "  |  ");

            if (connStatus == NifmInternetConnectionStatus_Connected)
                n += snprintf(line + n, sizeof(line) - n, "WiFi: đã kết nối");
            else
                n += snprintf(line + n, sizeof(line) - n, "WiFi: chưa kết nối");
        }
    }

    if (n <= 0)
        return;

    /* Ve canh phai nhung dung ngay DUOI 2 nut "- Xem file đã tải" va "+ Thoát"
       (nut nam y=17..61 trong thanh header cao 78px).
       Xac dinh do dai text that de khong bi lech. */
    int w = 0;
    int h = 0;

    TTF_SizeUTF8(smallFont, line, &w, &h);

    if (w <= 0)
        w = 460;

    drawText(line, screenW - 35 - w, 84, smallFont, grayColor);
}

/* =====================================================
   TRANG CHU - bo cuc giong anh mau:
   tieu de + trang thai may | tab | tim kiem + the loai |
   luoi the game 4 cot | thanh phim tat
   ===================================================== */

/* ---- Trang thai may (SD / Wi-Fi / pin / gio), lam moi moi giay ---- */


static void refreshHomeStatus(void)
{
    Uint32 now = SDL_GetTicks();

    /* Gio: cap nhat moi lan goi (re, de giay chay deu) */
    {
        time_t nowT = time(NULL);
        struct tm *tmNow = localtime(&nowT);

        if (tmNow && nowT > 0x30000000)
            snprintf(homeStat.clock, sizeof(homeStat.clock),
                     "%02d:%02d:%02d", tmNow->tm_hour, tmNow->tm_min,
                     tmNow->tm_sec);
        else
            snprintf(homeStat.clock, sizeof(homeStat.clock), "--:--:--");
    }

    if (now < homeStat.next)
        return;

    homeStat.next = now + 1000;

    /* Dung luong the SD */
    {
        s64 freeSpace = 0;
        s64 totalSpace = 0;
        FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");

        homeStat.sdOk = false;

        if (sd &&
            R_SUCCEEDED(fsFsGetFreeSpace(sd, "/", &freeSpace)) &&
            R_SUCCEEDED(fsFsGetTotalSpace(sd, "/", &totalSpace)) &&
            totalSpace > 0)
        {
            long long used = (long long)(totalSpace - freeSpace);

            homeStat.sdOk = true;
            homeStat.sdUsedKb = (int)(used / 1024);
            homeStat.sdTotalKb = (int)((long long)totalSpace / 1024);
            homeStat.sdPercent = (int)(used * 100 / totalSpace);

            if (homeStat.sdPercent < 0)
                homeStat.sdPercent = 0;

            if (homeStat.sdPercent > 100)
                homeStat.sdPercent = 100;
        }
    }

    /* Pin */
    {
        u32 charge = 0;
        PsmChargerType charger = PsmChargerType_Unconnected;

        homeStat.batOk = false;

        if (R_SUCCEEDED(psmGetBatteryChargePercentage(&charge))) {
            psmGetChargerType(&charger);

            homeStat.batOk = true;
            homeStat.charge = charge;
            homeStat.charging = (charger != PsmChargerType_Unconnected);
        }
    }

    /* Wi-Fi + dia chi IP */
    {
        NifmInternetConnectionType connType;
        u32 wifiStrength = 0;
        NifmInternetConnectionStatus connStatus;

        homeStat.wifiOk = false;
        homeStat.connected = false;
        homeStat.ip[0] = '\0';

        if (R_SUCCEEDED(nifmGetInternetConnectionStatus(
                &connType, &wifiStrength, &connStatus))) {
            homeStat.wifiOk = true;
            homeStat.connected =
                (connStatus == NifmInternetConnectionStatus_Connected);

            if (homeStat.connected) {
                u32 ip = 0;

                if (R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)))
                    snprintf(homeStat.ip, sizeof(homeStat.ip),
                             "%u.%u.%u.%u",
                             ip & 0xFF, (ip >> 8) & 0xFF,
                             (ip >> 16) & 0xFF, (ip >> 24) & 0xFF);
            }
        }
    }
}

/* =====================================================
   TAB (bam L / R de doi tab) + TRANG HUONG DAN
   Huong dan duoc tai tu GitHub (guide.txt). Khong tai duoc thi
   hien noi dung co san ben duoi.
   Cu phap guide.txt: "# " tieu de, "## " muc, "- " gach dau dong,
   dong trong = cach dong, con lai la doan van thuong.
   ===================================================== */

#define HOME_TAB_COUNT 5

static const char *kHomeTabs[HOME_TAB_COUNT] = {
    "Kho Việt Hóa",
    "Đã Tải",
    "Chia Sẻ Việt Hóa",
    "Hướng Dẫn",
    "Cài Đặt"
};

static const int kTabPages[HOME_TAB_COUNT] = {
    PAGE_HOME,
    PAGE_EXTRACTED,
    PAGE_SHARE,
    PAGE_GUIDE,
    PAGE_SETTINGS
};

#define GUIDE_URL \
"https://raw.githubusercontent.com/tranduyns2001/switch-viet-hoa-data/main/guide.txt"

#define GUIDE_BUFFER_SIZE (192 * 1024)
#define GUIDE_MAX_LINES 700
#define GUIDE_TEXT_W 1100
#define GUIDE_VIEW_H 540

typedef struct {
    char text[192];
    unsigned char style;   /* 0 van ban, 1 tieu de, 2 muc, 3 dong trong, 4 gach dau dong */
} GuideLine;

static const char kGuideDefault[] =
"# Hướng Dẫn Sử Dụng SWITCH VIỆT HÓA\n"
"\n"
"## 1. Trang chủ và cách di chuyển\n"
"- Mở app sẽ vào Trang chủ. Ô lớn màu đỏ là Kho Việt Hóa, bốn ô bên phải là Đã Tải, Chia Sẻ, Hướng Dẫn, Cài Đặt.\n"
"- Dùng D-pad hoặc cần trái để chọn ô, bấm A để mở.\n"
"- Hàng Mới cập nhật ở dưới hiện các game vừa có bản việt hóa. Chọn một game rồi bấm A để xem chi tiết ngay.\n"
"- Trong từng mục, bấm L hoặc R để chuyển sang mục bên cạnh. Chấm đỏ ở góc trên bên phải cho biết bạn đang ở mục nào.\n"
"- Bấm B để quay về Trang chủ. Đang ở thư mục con trong Đã Tải thì B là lên thư mục cha.\n"
"- Ở Trang chủ: bấm Y để tìm game ngay, bấm - để mở Đã Tải.\n"
"- Màn hình cảm ứng: chạm một lần để chọn, chạm lần nữa để mở. Chạm vào tên mục ở góc trên bên trái để về Trang chủ.\n"
"- Góc trên bên phải hiện thông báo khi app đang tải danh sách game hoặc đang tải patch, kèm phần trăm và tốc độ.\n"
"- Thanh dưới cùng: pin, Wi-Fi, giờ và RAM đang dùng ở bên trái, các nút bấm được ở bên phải.\n"
"\n"
"## 2. Tìm và lọc game\n"
"- Vào Kho Việt Hóa, game hiện dạng lưới ảnh bìa 5 cột. Hàng dưới ló ra một phần để biết còn game phía sau.\n"
"- Nhãn xanh ĐÃ TẢI trên ảnh bìa: patch đã tải và giải nén trên thẻ SD. Nhãn xám SẮP CÓ: game chưa có file patch.\n"
"- Dưới ảnh bìa là dung lượng patch và phiên bản. Game có nhiều bản patch sẽ ghi số bản, ví dụ 3 bản.\n"
"- Bấm Y (hoặc chạm ô tìm kiếm) để gõ tên game hoặc Title ID cần tìm. Bấm ZL để xóa tìm kiếm.\n"
"- Bấm X (hoặc chạm nút Thể loại) để mở bảng chọn thể loại. Mỗi ô ghi sẵn số game của thể loại đó.\n"
"- Trong bảng thể loại: dùng D-pad chọn ô, bấm A để lọc, bấm B để đóng. Thể loại đang lọc có dấu tick.\n"
"- Đang lọc thì nút Thể loại chuyển màu đỏ và ghi tên thể loại. Chọn Tất cả để bỏ lọc.\n"
"- Game chưa có thể loại sẽ nằm ở nhóm Khác.\n"
"- Góc phải hàng tìm kiếm cho biết vị trí game đang chọn, ví dụ 12 / 340.\n"
"\n"
"## 3. Chọn phiên bản và tải patch\n"
"- Chọn game trong Kho Việt Hóa rồi bấm A để mở trang chi tiết.\n"
"- Một game có thể có nhiều bản patch cho từng phiên bản game khác nhau.\n"
"- Kiểm tra phiên bản game của bạn: ở màn hình chính Switch, bấm + trên game, xem dòng phiên bản.\n"
"- Game có nhiều bản: bấm A sẽ hiện bảng Chọn phiên bản game của bạn.\n"
"- Dùng lên/xuống để chọn đúng phiên bản, bấm A để tải, bấm B để đóng bảng.\n"
"- Có thể chạm vào một dòng để chọn, chạm lần nữa để tải.\n"
"- Bản có nhãn cam Cần DLC nghĩa là phải cài DLC đúng phiên bản đó thì patch mới chạy.\n"
"- Bản có nhãn đỏ CHƯA CÓ GAME nghĩa là máy chưa cài game đó đúng vùng (US, EU, Châu Á...), app sẽ không cho tải. Dùng thẻ game thì cắm thẻ vào máy rồi thử lại.\n"
"- Dòng Yêu cầu màu cam trong trang chi tiết là lưu ý chung của game, đọc kỹ trước khi tải.\n"
"- Tải sai phiên bản có thể làm game lỗi hoặc không hiện tiếng Việt.\n"
"- Đang tải vẫn bấm B ra ngoài xem game khác được, patch tiếp tục tải. Góc trên bên phải hiện thẻ Đang tải, chạm vào thẻ để quay lại game đang tải.\n"
"- Tạm dừng: vào trang game đang tải, bấm A. Phần đã tải được giữ lại, bấm A lần nữa để tải tiếp từ chỗ dừng.\n"
"- Hủy tải: bấm X. App dừng tải và xóa phần đã tải dở. Game đang tạm dừng cũng bấm X để hủy.\n"
"- Hàng chờ: đang tải mà bấm tải game khác thì game đó vào hàng chờ, tải xong game này app tự tải game tiếp theo. Thẻ Đang tải ghi số game đang chờ.\n"
"- Game trong hàng chờ: bấm X để bỏ khỏi hàng chờ. Tạm dừng game đang tải thì hàng chờ cũng dừng, tải tiếp thì hàng chờ chạy lại. Hủy tải thì app chuyển sang game tiếp theo.\n"
"- Có thể về Trang chủ trong lúc tải, tiến trình vẫn hiện ở góc trên bên phải.\n"
"- Patch tải xong sẽ được giải nén tự động.\n"
"\n"
"## 4. Cài việt hóa vào game\n"
"- Yêu cầu: máy Switch đã chạy CFW (Atmosphère hoặc SX OS). Máy chưa mod thì không cài được.\n"
"- Thư mục mod của CFW: Atmosphère là sdmc:/atmosphere/contents, SX OS là sdmc:/sxos/titles. Chọn đúng thư mục này ở Cài Đặt.\n"
"- App có 2 cách cài, đổi ở Cài Đặt > Cách cài.\n"
"- Tự động (mặc định): tải xong app tự chép thư mục Title ID vào thư mục mod của CFW. Thoát app, mở game là có tiếng Việt. Nếu chưa thấy thì khởi động lại máy.\n"
"- Khi cài tự động, mục Đã Tải chỉ hiện phần Đã cài (thư mục mod của CFW).\n"
"- Thủ công: tải xong app giải nén vào thư mục tải patch, mỗi game 1 thư mục, bên trong là thư mục Title ID. Bạn tự chép vào máy.\n"
"- Khi cài thủ công, mục Đã Tải có 2 phần: Đã tải (bản giải nén để chép) và Đã cài (thư mục mod của CFW). Bấm ZL/ZR để đổi phần.\n"
"- Chép tay bước 1: vào Đã Tải > Đã tải, mở thư mục của game vừa tải.\n"
"- Bước 2: đưa con trỏ tới thư mục Title ID (16 ký tự, ví dụ 0100F2C0115B6000), bấm Y chọn Copy.\n"
"- Bước 3: bấm ZL/ZR sang phần Đã cài (thư mục mod của CFW), bấm Y chọn Dán. Đã có bản cũ thì cứ dán đè.\n"
"- Bước 4: thoát app, tắt game nếu đang mở rồi mở lại game. Nếu chưa thấy tiếng Việt thì khởi động lại máy.\n"
"- Khi giải nén, app tự bỏ các thư mục thừa phía trước (tên game, atmosphere/contents...) và các file ngoài lề như readme, chỉ giữ từ thư mục Title ID trở đi.\n"
"- Gói patch không có thư mục Title ID thì app không tự cài được, bản giải nén nằm ở thư mục tải patch để bạn tự xem và chép.\n"
"- Lưu ý: phiên bản game phải đúng với phiên bản patch. Cập nhật game lên bản mới có thể làm patch không chạy, khi đó tải lại patch đúng phiên bản.\n"
"- Patch có nhãn Cần DLC thì phải cài DLC đúng phiên bản đó trước.\n"
"- Bật / tắt việt hóa: muốn chơi bản gốc mà không xóa patch thì tắt việt hóa. Ở trang game bấm ZR (hoặc chạm công tắc Việt hóa trên máy), hoặc vào Cài Đặt > Bật / tắt / xóa việt hóa từng game để bật tắt nhiều game. Mặc định game nào đã cài cũng bật. App nhớ lựa chọn, tắt game đang chạy rồi mở lại game để áp dụng.\n"
"- Khi tắt, app chỉ cất thư mục romfs / exefs của game vào sdmc:/switch/SWITCH-VIET-HOA-STORE/disabled, cheat và mod khác của game vẫn giữ nguyên. Tải lại patch mới thì việt hóa tự bật lại.\n"
"- Xóa việt hóa: trong Cài Đặt > Bật / tắt / xóa việt hóa từng game, chọn game rồi bấm X (hoặc chạm thùng rác), bấm A để xác nhận. App xóa bản việt hóa khỏi máy và bản đã tải của game đó, game về bản gốc. Cheat và mod khác vẫn giữ.\n"
"- Gỡ việt hóa: vào sdmc:/atmosphere/contents, xóa thư mục Title ID của game rồi mở lại game.\n"
"- Cẩn thận: không xóa nhầm thư mục Title ID của mod hoặc cheat khác.\n"
"\n"
"## 5. Máy chạy SX OS (v2 hoặc Lite)\n"
"- Chép thư mục Title ID của game vào sdmc:/sxos/titles (thay cho atmosphere/contents).\n"
"- SX OS bản beta chưa hỗ trợ LayeredFS (trình nạp mod game), nên phải mở mục Cheats một lần để SX OS nhận thư mục titles của game.\n"
"- Game dạng XCI: chép game và chép việt hóa vào máy, rồi mở game.\n"
"- Nếu chưa thấy tiếng Việt: bấm Home ra màn hình chính, vào Album, chọn Cheats, rồi bấm Home ra màn hình chính lần nữa.\n"
"- Tắt hẳn game (bấm X trên game, chọn Đóng), khởi động lại máy rồi mở game, lúc này sẽ có tiếng Việt.\n"
"- Game dạng NSP: cài game trước, CHƯA chép việt hóa.\n"
"- Mở game một lần rồi làm như dạng XCI ở trên (Home, Album, Cheats, Home, tắt game).\n"
"- Làm xong các bước đó mới chép việt hóa vào sdmc:/sxos/titles, khởi động lại máy rồi mở game.\n"
"\n"
"## 6. Tránh crash khi chơi game việt hóa\n"
"- Patch việt hóa thay đổi file game nên dễ xung đột với ứng dụng chạy ngầm (sysmodule) và ép xung (OC).\n"
"- Bị crash, đơ, màn hình đen hoặc báo lỗi Atmosphère thì làm lần lượt các bước dưới đây.\n"
"- Tắt ép xung: nếu dùng sys-clk, mở overlay (thường bấm L + D-pad xuống + R3) hoặc app sys-clk manager, đưa CPU/GPU/RAM về mặc định (Do not override) hoặc tắt sys-clk.\n"
"- Tắt sysmodule bằng overlay: mở Tesla/Ultrahand (L + D-pad xuống + R3), vào mục Sysmodules, tắt các mục không cần như sys-clk, MissionControl, ldn_mitm, emuiibo, sys-con, sys-ftpd.\n"
"- Tắt sysmodule bằng tay: vào mục Đã Tải, mở sdmc:/atmosphere/contents. Mỗi sysmodule là một thư mục Title ID có chứa thư mục flags.\n"
"- Mở thư mục flags, đổi tên file boot2.flag thành boot2.flag.bak (bấm Y, chọn Đổi tên). Muốn bật lại thì đổi tên về như cũ.\n"
"- Không đổi tên hay xóa thư mục Title ID của game (thư mục có romfs hoặc exefs), đó là chính bản việt hóa.\n"
"- Tắt cheat: không bật cheat (EdiZon, Breeze, thư mục cheats) cùng lúc với bản việt hóa.\n"
"- Tắt sysmodule xong phải khởi động lại máy (Restart) thì mới có tác dụng.\n"
"- Đóng hẳn game trước khi chép hoặc xóa patch: bấm Home, bấm X trên game, chọn Đóng.\n"
"- Vẫn crash thì kiểm tra lại phiên bản game, DLC, hoặc thử tải lại patch vì file có thể bị hỏng khi tải.\n"
"\n"
"## 7. Quản lý file (mục Đã Tải)\n"
"- Mục Đã Tải duyệt được toàn bộ thẻ SD: A mở thư mục, B lên thư mục cha, X chọn hoặc bỏ chọn một mục.\n"
"- Bấm Y để mở menu lệnh: Copy, Cắt / Di chuyển, Dán, Xóa, Đổi tên, Sao chép tên, Đổi tên thành Title ID game trên máy, Tạo thư mục mới, Chọn tất cả.\n"
"- Chọn nhiều mục bằng X rồi bấm Y để copy, di chuyển hoặc xóa cùng lúc.\n"
"- Sao chép tên: chọn 1 mục, bấm Y chọn Sao chép tên. Sang mục khác bấm Y chọn Đổi tên thành: <tên đã chép> (bàn phím mở sẵn tên đó, sửa thêm nếu cần).\n"
"- Patch yêu cầu đổi tên thư mục theo Title ID game trên máy: chọn thư mục đó, bấm Y chọn Đổi tên thành Title ID game trên máy, rồi chọn đúng game trong danh sách. App đổi tên ngay.\n"
"- Khi cài tự động, nếu thư mục tải patch còn bản giải nén cần chép tay (gói không có thư mục Title ID) thì mục Đã Tải vẫn hiện phần Đã tải.\n"
"- Ở thư mục gốc thẻ SD, bấm B để về Trang chủ.\n"
"\n"
"## 8. Chia sẻ bản việt hóa\n"
"- Ở Trang chủ chọn ô Chia Sẻ, điền lần lượt từng mục rồi bấm Gửi.\n"
"- Tên game: bấm A để gõ. Nên gõ chữ không dấu, đúng tên gốc của game.\n"
"- Bỏ trống tên game thì app tự lấy tên file hoặc thư mục bạn đã chọn.\n"
"- Ví dụ đúng: Super Mario Odyssey. Ví dụ sai: Mario Odyssey Viet Hoa v1.\n"
"- Chỉ gõ tên game, không thêm chữ việt hóa, số phiên bản hay dấu đặc biệt vào tên.\n"
"- Phiên bản: gõ số phiên bản game mà bản việt hóa hỗ trợ, ví dụ 1.0 hoặc 1.2.3.\n"
"- Phiên bản chỉ gồm số, chữ cái và dấu chấm. Không gõ chữ v ở đầu.\n"
"- Thể loại: bấm A để đổi qua lại giữa các thể loại, chọn đúng thể loại của game. Thể loại này dùng cho bảng lọc ở Kho Việt Hóa.\n"
"- Chọn Tự động thì thể loại lấy theo dữ liệu IGDB, có thể không chính xác.\n"
"- Tác giả việt hóa (không bắt buộc): gõ tên bạn nếu muốn, tên sẽ hiện trên kho game và hàng Mới cập nhật cho mọi người.\n"
"- Các ô nhập xếp 2 cột: dùng lên/xuống/trái/phải để chọn ô, bấm A để nhập. Ô có dấu * là bắt buộc.\n"
"- Thẻ bên trái cho xem trước tên game và chữ sẽ hiện trên nút tải. Nút Gửi lên kho nằm dưới thẻ này, hoặc bấm X ở bất kỳ ô nào để gửi ngay.\n"
"- Title ID (không bắt buộc): gồm đúng 16 ký tự số 0-9 và chữ A-F, ví dụ 01006BB00C6F0000.\n"
"- Không biết Title ID thì để trống. Gõ sai độ dài thì app sẽ báo lỗi và xóa đi.\n"
"- Vùng của bản game: bấm A để mở bảng chọn vùng (Không ghi, US, EU, US + EU, Châu Á, JP, Mọi vùng), chọn đúng vùng của bản game bạn đã việt hóa.\n"
"- Ghi chú cho người tải (không bắt buộc): 1 dòng lưu ý, ví dụ: Cần tải đủ DLC. Ghi chú hiện ở dòng Yêu cầu trong trang chi tiết game.\n"
"- Mô tả ngắn (không bắt buộc): 1-2 câu về bản việt hóa, ví dụ: Việt hóa toàn bộ hội thoại và menu.\n"
"- Để trống mô tả thì app tự lấy mô tả của game từ IGDB.\n"
"- File patch: chọn file .zip, .7z hoặc .rar trên thẻ SD, tối đa 1 GB.\n"
"- Nếu bản việt hóa là thư mục: di chuyển con trỏ tới thư mục đó rồi bấm X để chọn.\n"
"- App tự nén thư mục thành .zip rồi gửi, bạn không cần nén trước. Đừng chọn cả thẻ SD.\n"
"- Tên file trên thẻ SD đặt gì cũng được, app tự đổi thành tên chuẩn khi gửi.\n"
"- Tên chuẩn có dạng: ten-game__v1.0.zip (ví dụ: super-mario-odyssey__v1.0.zip).\n"
"- Bên trong file nén nên giữ đúng cấu trúc thư mục cần chép vào thẻ SD.\n"
"- Game đã có trên Kho hoặc đang chờ duyệt thì không gửi lại được.\n"
"- Đang gửi mà muốn hủy thì bấm B.\n"
"- Gửi xong, bản việt hóa sẽ hiện ở Kho Việt Hóa sau khi được duyệt.\n"
"\n"
"## 9. Cài đặt\n"
"- Cách cài: bấm A để đổi giữa Tự động (tải xong tự cài) và Thủ công (tải về để tự chép tay). Xem mục 4.\n"
"- Thư mục mod của CFW (Đã cài): mặc định sdmc:/atmosphere/contents. Máy SX OS thì chọn sdmc:/sxos/titles.\n"
"- Thư mục tải patch (Đã tải): nơi lưu file đang tải. Khi cài thủ công, bản giải nén để chép tay cũng nằm ở đây.\n"
"- File nén tải về được xóa sau khi giải nén xong cho đỡ tốn thẻ SD.\n"
"- Thẻ bên trái hiện phiên bản app, dung lượng thẻ SD, số game trên kho và số game đã cài (cài thủ công thì là số game đã tải).\n"
"- Chọn thư mục bằng hộp duyệt thẻ SD: A mở thư mục, X chọn thư mục đang mở, Y tạo thư mục mới, B lên thư mục cha.\n"
"- Mục Cập nhật ứng dụng dùng để tải bản mới nhất của app, xong cần mở lại app.\n"
"- Có bản mới thì ô Cài Đặt ở Trang chủ ghi Có bản cập nhật mới, và app hỏi bạn có muốn cập nhật ngay không.\n"
"- Thông tin phiên bản, tác giả được lưu tạm 1 giờ. Mới cập nhật trên kho thì có thể chờ tối đa 1 giờ mới thấy.\n"
"\n"
"## 10. Thoát ứng dụng\n"
"- Bấm + ở bất kỳ màn hình nào (hoặc chạm nút + Thoát ở thanh dưới), rồi chọn Có để thoát.\n";

static GuideLine *guideLines = NULL;
static int guideLineCount = 0;
static int guideTotalH = 0;
static int guideScroll = 0;

static char *guideBuffer = NULL;
static size_t guideBufferSize = 0;
static SDL_Thread *guideThread = NULL;
static SDL_atomic_t guideDone;     /* 1 = luong tai da xong */
static SDL_atomic_t guideStatus;   /* 1 = tai duoc tu GitHub, -1 = loi */
static bool guideStarted = false;
static bool guideBuilt = false;

static int homeSavedSelected = 0;
static int homeSavedScroll = 0;

static int currentTabIndex(void)
{
    for (int i = 0; i < HOME_TAB_COUNT; i++)
    {
        if (currentPage == kTabPages[i])
            return i;
    }

    return -1;
}

static size_t guideWriteCallback(void *contents, size_t size,
                                 size_t nmemb, void *userp)
{
    (void)userp;

    size_t bytes = size * nmemb;

    if (!guideBuffer || guideBufferSize + bytes >= GUIDE_BUFFER_SIZE)
        return 0;

    memcpy(guideBuffer + guideBufferSize, contents, bytes);

    guideBufferSize += bytes;
    guideBuffer[guideBufferSize] = '\0';

    return bytes;
}

static int guideDownloadThread(void *unused)
{
    (void)unused;

    CURL *curl = curl_easy_init();

    if (!curl)
    {
        SDL_AtomicSet(&guideStatus, -1);
        SDL_AtomicSet(&guideDone, 1);
        return 0;
    }

    curl_easy_setopt(curl, CURLOPT_URL, GUIDE_URL);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, guideWriteCallback);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode result = curl_easy_perform(curl);

    long httpCode = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (result == CURLE_OK && httpCode == 200 && guideBufferSize > 0)
        SDL_AtomicSet(&guideStatus, 1);
    else
        SDL_AtomicSet(&guideStatus, -1);

    SDL_AtomicSet(&guideDone, 1);

    return 0;
}

static void startGuideDownload(void)
{
    if (guideThread)
    {
        SDL_WaitThread(guideThread, NULL);
        guideThread = NULL;
    }

    guideBufferSize = 0;
    guideBuilt = false;

    SDL_AtomicSet(&guideDone, 0);
    SDL_AtomicSet(&guideStatus, 0);

    if (!guideBuffer)
        guideBuffer = malloc(GUIDE_BUFFER_SIZE);

    if (!guideBuffer)
    {
        SDL_AtomicSet(&guideStatus, -1);
        SDL_AtomicSet(&guideDone, 1);
        return;
    }

    guideBuffer[0] = '\0';

    guideThread = SDL_CreateThreadWithStackSize(
        guideDownloadThread,
        "GuideDownload",
        THREAD_STACK_SIZE,
        NULL
    );

    if (!guideThread)
    {
        SDL_AtomicSet(&guideStatus, -1);
        SDL_AtomicSet(&guideDone, 1);
    }
}

static bool shareIsBusy(void);

/* Vao tab Huong Dan: tai lan dau, hoac tai lai neu lan truoc bi loi.
   Dang gui file chia se thi KHONG mo them ket noi HTTPS thu hai (de tranh crash):
   se tai sau khi gui xong. */
static void guideOpen(void)
{
    if (shareIsBusy())
    {
        guideScroll = 0;
        return;
    }

    if (!guideStarted ||
        (SDL_AtomicGet(&guideDone) && SDL_AtomicGet(&guideStatus) != 1))
    {
        guideStarted = true;
        startGuideDownload();
    }

    guideScroll = 0;
}

static TTF_Font *guideFontFor(unsigned char style)
{
    if (style == 1)
        return font;

    if (style == 2)
        return midFont;

    return smallFont;
}

static int guideLineHeight(unsigned char style)
{
    switch (style)
    {
        case 1:  return 42;
        case 2:  return 34;
        case 3:  return 12;
        default: return 27;
    }
}

static void guideAppend(const char *text, unsigned char style)
{
    if (!guideLines || guideLineCount >= GUIDE_MAX_LINES)
        return;

    GuideLine *line = &guideLines[guideLineCount++];

    snprintf(line->text, sizeof(line->text), "%s", text);
    line->style = style;
}

/* Cat mot doan van thanh nhieu dong vua khung hien thi */
static void guideWrapParagraph(const char *para, unsigned char style)
{
    TTF_Font *f = guideFontFor(style == 4 ? 0 : style);

    const char *prefixFirst = (style == 4) ? "• " : "";
    const char *prefixNext = (style == 4) ? "   " : "";

    char line[192];
    bool hasWord = false;

    snprintf(line, sizeof(line), "%s", prefixFirst);

    const char *p = para;

    while (*p)
    {
        while (*p == ' ' || *p == '\t')
            p++;

        if (!*p)
            break;

        const char *word = p;

        while (*p && *p != ' ' && *p != '\t')
            p++;

        size_t wordLen = (size_t)(p - word);

        if (wordLen > 120)
            wordLen = 120;

        char candidate[320];

        snprintf(candidate, sizeof(candidate), "%s%s%.*s",
                 line, hasWord ? " " : "", (int)wordLen, word);

        int cw = 0;
        int ch = 0;

        TTF_SizeUTF8(f, candidate, &cw, &ch);

        if (cw > GUIDE_TEXT_W && hasWord)
        {
            guideAppend(line, style);

            snprintf(line, sizeof(line), "%s%.*s",
                     prefixNext, (int)wordLen, word);
        }
        else
        {
            snprintf(line, sizeof(line), "%s", candidate);
        }

        hasWord = true;
    }

    if (hasWord)
        guideAppend(line, style);
}

static int guideMaxScroll(void)
{
    int m = guideTotalH + 28 - GUIDE_VIEW_H;

    return m > 0 ? m : 0;
}

static void guideClampScroll(void)
{
    int m = guideMaxScroll();

    if (guideScroll > m)
        guideScroll = m;

    if (guideScroll < 0)
        guideScroll = 0;
}

static void guideBuild(const char *text)
{
    if (!guideLines)
        guideLines = malloc(sizeof(GuideLine) * GUIDE_MAX_LINES);

    guideLineCount = 0;
    guideTotalH = 0;

    if (!guideLines || !text)
        return;

    /* Bo BOM UTF-8 neu co */
    if ((unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF)
        text += 3;

    const char *p = text;

    while (*p && guideLineCount < GUIDE_MAX_LINES)
    {
        const char *e = p;

        while (*e && *e != '\n')
            e++;

        char para[512];
        size_t len = (size_t)(e - p);

        if (len >= sizeof(para))
            len = sizeof(para) - 1;

        memcpy(para, p, len);
        para[len] = '\0';

        while (len > 0 && (para[len - 1] == '\r' || para[len - 1] == ' '))
            para[--len] = '\0';

        if (len == 0)
            guideAppend("", 3);
        else if (strncmp(para, "### ", 4) == 0)
            guideWrapParagraph(para + 4, 2);   /* muc con: hien nhu muc */
        else if (strncmp(para, "## ", 3) == 0)
            guideWrapParagraph(para + 3, 2);
        else if (strncmp(para, "# ", 2) == 0)
            guideWrapParagraph(para + 2, 1);
        else if (strncmp(para, "- ", 2) == 0 || strncmp(para, "* ", 2) == 0)
            guideWrapParagraph(para + 2, 4);
        else
            guideWrapParagraph(para, 0);

        p = *e ? e + 1 : e;
    }

    for (int i = 0; i < guideLineCount; i++)
        guideTotalH += guideLineHeight(guideLines[i].style);

    guideClampScroll();
}

/* 1 = trang chi tiet duoc mo tu muc "Mới cập nhật" o trang chu */
static bool detailFromDash = false;

/* Bang chon phien ban patch o trang chi tiet */
static bool detailPickOpen = false;
static int detailPickIndex = 0;
static int detailPickTop = 0;

static void switchToTab(int index)
{
    detailPickOpen = false;
    detailFromDash = false;

    if (index < 0 || index >= HOME_TAB_COUNT)
        return;

    int cur = currentTabIndex();

    if (cur == index)
        return;

    if (cur == 0)
    {
        homeSavedSelected = selected;
        homeSavedScroll = scrollRow;
    }
    else if (currentPage == PAGE_DETAIL)
    {
        /* Tu trang chi tiet: luu vi tri trong luoi, khong luu chi so that */
        int v = getVisibleIndexOfGame(selected);

        homeSavedSelected = v >= 0 ? v : 0;
        homeSavedScroll = scrollRow;
    }

    switch (index)
    {
        case 0:
            currentPage = PAGE_HOME;
            selected = homeSavedSelected;
            scrollRow = homeSavedScroll;
            clampHomeSelection();
            break;

        case 1:
            openExtractedPage();
            break;

        case 2:
            currentPage = PAGE_SHARE;
            selected = 0;
            scrollRow = 0;
            break;

        case 3:
            currentPage = PAGE_GUIDE;
            selected = 0;
            scrollRow = 0;
            guideOpen();
            break;

        default:
            currentPage = PAGE_SETTINGS;
            vhSummaryDirty = true;
            selected = 0;
            scrollRow = 0;
            break;
    }
}

static void cycleTab(int dir)
{
    int cur = currentTabIndex();

    /* Trang chi tiet game thuoc tab "Kho Viet Hoa" */
    if (cur < 0 && currentPage == PAGE_DETAIL)
        cur = 0;

    if (cur < 0)
        return;

    switchToTab((cur + dir + HOME_TAB_COUNT) % HOME_TAB_COUNT);
}

/* Ve trang chu (o chuc nang). Giu vi tri dang chon trong Kho de quay lai. */
static void goDashboard(void)
{
    detailPickOpen = false;

    if (currentPage == PAGE_HOME)
    {
        homeSavedSelected = selected;
        homeSavedScroll = scrollRow;
    }
    else if (currentPage == PAGE_DETAIL && !detailFromDash)
    {
        int v = getVisibleIndexOfGame(selected);

        homeSavedSelected = v >= 0 ? v : 0;
        homeSavedScroll = scrollRow;
    }

    detailFromDash = false;
    currentPage = PAGE_DASH;
    selected = 0;
    scrollRow = 0;
}

/* Vien thuoc nho o tieu de: ve tu phai sang trai, tra ve x moi */
static int drawStatusPill(int rightX, const char *text, SDL_Color color)
{
    int w = 0;
    int h = 0;

    TTF_SizeUTF8(smallFont, text, &w, &h);

    int pw = w + 24;

    fillRound(rightX - pw, 14, pw, 30, 15, uiPanel);
    drawText(text, rightX - pw + 12, 18, smallFont, color);

    return rightX - pw - 10;
}

/* =====================================================
   LOGO (canh tieu de): lay icon cua chinh app trong file .nro.
   Khong doc duoc thi thu romfs:/logo.png hoac
   sdmc:/switch/SWITCH-VIET-HOA-STORE/logo.png, cuoi cung tu ve
   o vuong do + sao vang.
   ===================================================== */

#define HOME_LOGO_SIZE 40

static char appPath[MAX_PATH_LEN] = "";   /* duong dan file .nro dang chay */

/*
   Doc chinh icon cua app tu file .nro (phan "ASET" gan sau file, la icon.jpg
   da dong goi khi build). Khong can them file nao.
*/
static SDL_Texture *loadNroIconTexture(void)
{
    if (!appPath[0])
        return NULL;

    FILE *f = fopen(appPath, "rb");

    if (!f)
        return NULL;

    SDL_Texture *texture = NULL;
    uint32_t nroSize = 0;
    unsigned char head[0x18];

    if (fseek(f, 0x18, SEEK_SET) == 0 &&
        fread(&nroSize, sizeof(nroSize), 1, f) == 1 &&
        nroSize > 0 &&
        fseek(f, (long)nroSize, SEEK_SET) == 0 &&
        fread(head, 1, sizeof(head), f) == sizeof(head) &&
        memcmp(head, "ASET", 4) == 0)
    {
        uint64_t iconOff = 0;
        uint64_t iconSize = 0;

        memcpy(&iconOff, head + 0x8, sizeof(iconOff));
        memcpy(&iconSize, head + 0x10, sizeof(iconSize));

        if (iconSize > 0 && iconSize <= 2 * 1024 * 1024 &&
            fseek(f, (long)(nroSize + iconOff), SEEK_SET) == 0)
        {
            unsigned char *buf = malloc((size_t)iconSize);

            if (buf && fread(buf, 1, (size_t)iconSize, f) == iconSize)
            {
                SDL_RWops *rw = SDL_RWFromConstMem(buf, (int)iconSize);
                SDL_Surface *surface = rw ? IMG_Load_RW(rw, 1) : NULL;

                if (surface)
                {
                    texture = SDL_CreateTextureFromSurface(renderer, surface);
                    SDL_FreeSurface(surface);
                }
            }

            free(buf);
        }
    }

    fclose(f);

    return texture;
}

static SDL_Texture *homeLogoTex = NULL;
static int homeLogoState = 0;   /* 0 = chua thu nap, 1 = co anh, -1 = tu ve */

static void drawStarShape(int cx, int cy, int radius, SDL_Color c)
{
    /* Dinh sao 5 canh (ban kinh ngoai = 1, trong = 0.382), xen ke ngoai/trong */
    static const float vx[10] = {
        0.0000f, 0.2245f, 0.9511f, 0.3633f, 0.5878f,
        0.0000f, -0.5878f, -0.3633f, -0.9511f, -0.2245f
    };
    static const float vy[10] = {
        -1.0000f, -0.3090f, -0.3090f, 0.1180f, 0.8090f,
        0.3820f, 0.8090f, 0.1180f, -0.3090f, -0.3090f
    };

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, 255);

    for (int py = -radius; py <= radius; py++)
    {
        int runStart = 0;
        bool inRun = false;

        for (int px = -radius; px <= radius + 1; px++)
        {
            bool inside = false;

            if (px <= radius)
            {
                float fx = (float)px / (float)radius;
                float fy = (float)py / (float)radius;

                for (int i = 0, j = 9; i < 10; j = i++)
                {
                    if (((vy[i] > fy) != (vy[j] > fy)) &&
                        (fx < (vx[j] - vx[i]) * (fy - vy[i]) /
                              (vy[j] - vy[i]) + vx[i]))
                        inside = !inside;
                }
            }

            if (inside && !inRun)
            {
                runStart = px;
                inRun = true;
            }
            else if (!inside && inRun)
            {
                SDL_Rect span = {cx + runStart, cy + py, px - runStart, 1};

                SDL_RenderFillRect(renderer, &span);
                inRun = false;
            }
        }
    }
}

static void drawHomeLogo(int x, int y)
{
    const int s = HOME_LOGO_SIZE;

    if (homeLogoState == 0)
    {
        const char *paths[4] = {
            "romfs:/logo.png",
            "romfs:/logo.jpg",
            STORE_DIR "/logo.png",
            STORE_DIR "/logo.jpg"
        };

        homeLogoState = -1;

        /* 1) File logo dong goi san trong app (romfs) hoac tren the SD */
        for (int i = 0; i < 4 && homeLogoState < 0; i++)
        {
            int w = 0;
            int h = 0;

            if (!fileIsReadable(paths[i]))
                continue;

            homeLogoTex = loadCoverTexture(paths[i], &w, &h);

            if (homeLogoTex)
                homeLogoState = 1;
        }

        /* 2) Khong co: lay icon nhung trong chinh file .nro */
        if (homeLogoState < 0)
        {
            homeLogoTex = loadNroIconTexture();

            if (homeLogoTex)
                homeLogoState = 1;
        }
    }

    if (homeLogoState == 1 && homeLogoTex)
    {
        SDL_Rect dst = {x, y, s, s};

        SDL_RenderCopy(renderer, homeLogoTex, NULL, &dst);
        return;
    }

    fillRound(x, y, s, s, 11, (SDL_Color){205, 48, 44, 255});
    fillRound(x + 2, y + 2, s - 4, s - 4, 9, (SDL_Color){214, 62, 52, 255});

    drawStarShape(x + s / 2, y + s / 2 + 1, 15,
                  (SDL_Color){255, 214, 64, 255});
}

/* Ten hien thi cua tung muc (dung cho tieu de trang + o chuc nang) */
static const char *kSectionTitles[HOME_TAB_COUNT] = {
    "Kho Việt Hóa",
    "Đã Tải",
    "Chia Sẻ",
    "Hướng Dẫn",
    "Cài Đặt"
};

/* Chu thich nho phia tren ben phai (trang thai nguon du lieu) */
static void sectionStatusText(int activeTab, char *text, size_t size,
                              SDL_Color *color)
{
    text[0] = '\0';
    *color = uiMuted;

    if (activeTab == 0)
    {
        int githubState = SDL_AtomicGet(&githubStatus);

        if (githubState == 0)
        {
            snprintf(text, size, "Đang tải danh sách game...");
        }
        else if (githubState == 1)
        {
            snprintf(text, size, "Kho: %d game", gameCount);
            *color = uiGreen;
        }
        else
        {
            int curlCode = SDL_AtomicGet(&githubCurlCode);
            int httpCode = SDL_AtomicGet(&githubHttpCode);

            if (curlCode != 0)
                snprintf(text, size, "Lỗi tải danh sách: curl %d", curlCode);
            else if (httpCode != 200)
                snprintf(text, size, "Lỗi tải danh sách: HTTP %d", httpCode);
            else
                snprintf(text, size, "Lỗi tải danh sách: JSON sai");

            *color = uiRed;
        }
    }
    else if (activeTab == 1)
    {
        snprintf(text, size, installMode == 1 ? "Đã tải: %d game" : "Đã cài: %d game",
                 downloadedGameCount);
    }
    else if (activeTab == 3)
    {
        if (!SDL_AtomicGet(&guideDone))
            snprintf(text, size, "Đang tải hướng dẫn...");
        else if (SDL_AtomicGet(&guideStatus) == 1)
        {
            snprintf(text, size, "Hướng dẫn: GitHub");
            *color = uiGreen;
        }
        else
            snprintf(text, size, "Dùng bản hướng dẫn có sẵn");
    }
}

/* Vung cham "quay ve trang chu" o tieu de cac trang con */
#define PAGE_BACK_X 20
#define PAGE_BACK_Y 18
#define PAGE_BACK_W 420
#define PAGE_BACK_H 64

/* Cham vao cham tron chuyen muc o goc phai tieu de */
#define SECTION_DOT_GAP 26
#define SECTION_DOT_Y 68

static int sectionDotX(int k)
{
    return SCREEN_W - 40 - (HOME_TAB_COUNT - 1 - k) * SECTION_DOT_GAP;
}

/*
   Tieu de trang con (kieu anh mau): ten muc lon ben trai,
   trang thai + "L / R" + cham chuyen muc ben phai, gach mo phia duoi.
*/
static void drawPageHeader(int activeTab)
{
    const char *title =
        currentPage == PAGE_DETAIL ? "Chi Tiết Game" :
        (activeTab >= 0 && activeTab < HOME_TAB_COUNT ?
         kSectionTitles[activeTab] : "");

    /* Mui ten "<" nho bao co the bam B / cham de ve trang chu */
    {
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(renderer, uiMuted.r, uiMuted.g, uiMuted.b, 255);

        for (int t = 0; t < 3; t++)
        {
            SDL_RenderDrawLine(renderer, 44 + t, 50, 34 + t, 40);
            SDL_RenderDrawLine(renderer, 34 + t, 40 + 1, 44 + t, 30 + 1);
        }
    }

    drawText(title, 60, 22, titleFont ? titleFont : font, uiInk);

    /* Cham chuyen muc (muc dang xem to + xanh) */
    for (int k = 0; k < HOME_TAB_COUNT; k++)
    {
        bool on = (k == activeTab);
        int r = on ? 6 : 4;

        fillRound(sectionDotX(k) - r, SECTION_DOT_Y - r, r * 2, r * 2, r,
                  on ? uiGreen : uiLine);
    }

    /* "L / R  Chuyển mục" ngay ben trai cac cham */
    int right = sectionDotX(0) - 20;

    {
        int lw = 0;
        int lh = 0;
        int kw = 0;

        TTF_SizeUTF8(smallFont, "Chuyển mục", &lw, &lh);
        TTF_SizeUTF8(smallFont, "L / R", &kw, &lh);

        drawText("Chuyển mục", right - lw, SECTION_DOT_Y - 11,
                 smallFont, uiMuted);

        int kx = right - lw - 10 - (kw + 18);

        fillRound(kx, SECTION_DOT_Y - 12, kw + 18, 24, 12, uiKey);
        drawText("L / R", kx + 9, SECTION_DOT_Y - 11, smallFont, whiteColor);
    }

    /* Trang thai nguon du lieu (dong tren) */
    {
        char text[128];
        SDL_Color color;

        sectionStatusText(activeTab, text, sizeof(text), &color);

        if (text[0])
        {
            int w = 0;
            int h = 0;

            TTF_SizeUTF8(smallFont, text, &w, &h);
            drawText(text, SCREEN_W - 32 - w, 24, smallFont, color);
        }
    }

    fillRect(30, UI_TAB_Y + UI_TAB_H - 2, SCREEN_W - 60, 1, uiLine);
}

/* Logo + ten app + phien ban (trang chu). Logo = icon cua chinh app. */
static void drawDashHeader(void)
{
    refreshHomeStatus();

    const int logoX = 36;
    const int logoY = 26;
    const char *title = "SWITCH VIỆT HÓA";
    TTF_Font *tf = titleFont ? titleFont : font;
    int tw = 0;
    int th = 0;
    int vw = 0;

    drawHomeLogo(logoX, logoY);

    TTF_SizeUTF8(tf, title, &tw, &th);

    const int titleX = logoX + HOME_LOGO_SIZE + 14;

    drawText(title, titleX, logoY + (HOME_LOGO_SIZE - th) / 2, tf, uiInk);

    /* Nhan "VH" xanh + so phien ban (giong "NX v2.22" o anh mau) */
    int px = titleX + tw + 14;

    fillRound(px, logoY + 7, 42, 28, 14, uiGold);
    drawCenteredText("VH", px + 21, logoY + 10, smallFont, whiteColor);

    TTF_SizeUTF8(smallFont, appVerText, &vw, &th);
    drawText(appVerText, px + 54, logoY + 11, smallFont, uiMuted);

    if (SDL_AtomicGet(&updAvail))
    {
        int uw = 0;
        const char *pill = "Có bản mới!";
        int ux = px + 54 + vw + 14;

        TTF_SizeUTF8(smallFont, pill, &uw, &th);
        fillRound(ux, logoY + 7, uw + 24, 28, 14, (SDL_Color){236, 140, 30, 255});
        drawText(pill, ux + 12, logoY + 11, smallFont, whiteColor);
    }

    /* Ben phai, dong 1 (xanh): so game + trang thai; dong 2: the SD */
    {
        char line1[128];
        SDL_Color c1;
        int w = 0;
        int h = 0;

        sectionStatusText(0, line1, sizeof(line1), &c1);

        if (SDL_AtomicGet(&githubStatus) == 1)
        {
            char date[24] = "";
            time_t nowT = time(NULL);
            struct tm *tmNow = localtime(&nowT);

            if (tmNow && nowT > 0x30000000)
                snprintf(date, sizeof(date), "%02d.%02d.%04d",
                         tmNow->tm_mday, tmNow->tm_mon + 1,
                         tmNow->tm_year + 1900);

            snprintf(line1, sizeof(line1), "Kho: %d game  •  Cập nhật: %s",
                     gameCount, date[0] ? date : "hôm nay");
        }

        TTF_SizeUTF8(smallFont, line1, &w, &h);
        drawText(line1, SCREEN_W - 40 - w, 26, smallFont, c1);
    }

    if (homeStat.sdOk)
    {
        char used[24];
        char total[24];
        char text[64];
        int w = 0;
        int h = 0;

        formatDataSize(used, sizeof(used), homeStat.sdUsedKb);
        formatDataSize(total, sizeof(total), homeStat.sdTotalKb);
        snprintf(text, sizeof(text), "Thẻ SD: %s / %s", used, total);

        TTF_SizeUTF8(smallFont, text, &w, &h);
        drawText(text, SCREEN_W - 40 - w, 50, smallFont,
                 homeStat.sdPercent >= 90 ? uiRed : uiMuted);
    }
}

/*
   Hop thong bao goc tren phai (toi, nhu anh mau "Updating database..."):
   dang tai danh sach game, hoac dang tai / giai nen patch.
*/
static void drawTopToast(void)
{
    char line1[160] = "";
    char line2[160] = "";
    int percent = -1;

    if (SDL_AtomicGet(&patchBusy))
    {
        int status = SDL_AtomicGet(&patchStatus);

        if (status == 3)
        {
            snprintf(line1, sizeof(line1), "Đang giải nén patch...");
            snprintf(line2, sizeof(line2), "%s", patchGameTitle);
        }
        else
        {
            int totalKb = SDL_AtomicGet(&patchTotalKb);
            char speed[32];
            char done[32];
            char total[32];

            formatDataSize(speed, sizeof(speed), SDL_AtomicGet(&patchSpeedKb));
            formatDataSize(done, sizeof(done), SDL_AtomicGet(&patchDoneKb));
            formatDataSize(total, sizeof(total), totalKb);

            if (dlQueueCount > 0)
                snprintf(line1, sizeof(line1), "Đang tải: %s  (+%d chờ)",
                         patchGameTitle, dlQueueCount);
            else
                snprintf(line1, sizeof(line1), "Đang tải: %s", patchGameTitle);

            if (totalKb > 0)
            {
                percent = SDL_AtomicGet(&patchProgress);
                snprintf(line2, sizeof(line2), "%s / %s (%d%%)  •  %s/s",
                         done, total, percent, speed);
            }
            else
                snprintf(line2, sizeof(line2), "%s  •  %s/s", done, speed);
        }
    }
    else if (SDL_AtomicGet(&githubStatus) == 0)
    {
        snprintf(line1, sizeof(line1), "Đang cập nhật danh sách game...");
        snprintf(line2, sizeof(line2), "Kết nối GitHub");
    }
    else
    {
        return;
    }

    const int w = 360;
    const int h = 78;
    const int x = SCREEN_W - w - 12;
    const int y = 10;

    /* The trang vien nhat, soc do son ben trai (khong dung hop toi) */
    fillRound(x, y + 3, w, h, 12, uiLine);
    fillRound(x, y, w, h, 12, uiCardBg);
    fillRound(x, y, 8, h, 4, uiGreen);
    fillRect(x + 4, y, 4, h, uiCardBg);

    SDL_Rect clip = {x + 14, y, w - 28, h};

    SDL_RenderSetClipRect(renderer, &clip);
    SDL_RenderSetClipRect(renderer, NULL);
    drawTextMarquee(line1, x + 18, y + 9, w - 36, smallFont, uiInk, true);
    SDL_RenderSetClipRect(renderer, &clip);
    drawText(line2, x + 18, y + 50, smallFont, uiMuted);
    SDL_RenderSetClipRect(renderer, NULL);

    /* Thanh tien trinh xanh */
    {
        const int bx = x + 18;
        const int by = y + 36;
        const int bw = w - 34;

        fillRound(bx, by, bw, 8, 4, uiLine);

        if (percent < 0)
        {
            int chunk = bw / 3;
            int span = bw + chunk;
            int pos = (int)((SDL_GetTicks() / 5) % (Uint32)span) - chunk;
            int a = pos < 0 ? 0 : pos;
            int b = pos + chunk > bw ? bw : pos + chunk;

            if (b > a)
                fillRound(bx + a, by, b - a, 8, 4, uiGreen);
        }
        else
        {
            int fw = bw * (percent > 100 ? 100 : percent) / 100;

            if (fw > 0)
                fillRound(bx, by, fw < 8 ? 8 : fw, 8, 4, uiGreen);
        }
    }
}


/* ---- Thanh tim kiem + nut "The loai" (bam mo bang chon) ---- */

/* O tim kiem (trai) va nut the loai (phai) */
#define UI_GENRE_BTN_W 300
#define UI_GENRE_BTN_X (UI_SEARCH_X + UI_SEARCH_W + 16)

/* Bang chon the loai bat len */
static bool genrePickOpen = false;
static int genrePickSel = 0;

#define GP_COLS 4
#define GP_TILE_W 168
#define GP_TILE_H 96
#define GP_GAP 14
#define GP_W (GP_COLS * GP_TILE_W + (GP_COLS - 1) * GP_GAP + 56)
#define GP_ROWS ((GENRE_COUNT + GP_COLS - 1) / GP_COLS)
#define GP_H (104 + GP_ROWS * GP_TILE_H + (GP_ROWS - 1) * GP_GAP + 34)
#define GP_X ((SCREEN_W - GP_W) / 2)
#define GP_Y (UI_GRID_Y - 10)

/* So game thuoc the loai k (khong tinh o tim kiem) */
static int genreGameCount(int k)
{
    int n = 0;

    for (int i = 0; i < gameCount; i++)
    {
        const char *g = games[i].genre;

        if (k <= 0)
            n++;
        else if (k == GENRE_COUNT - 1)
        {
            if (g[0] == '\0' || strcmp(g, kGenres[k]) == 0)
                n++;
        }
        else if (strcmp(g, kGenres[k]) == 0)
            n++;
    }

    return n;
}

static void genreTileRect(int k, int *x, int *y)
{
    *x = GP_X + 28 + (k % GP_COLS) * (GP_TILE_W + GP_GAP);
    *y = GP_Y + 104 + (k / GP_COLS) * (GP_TILE_H + GP_GAP);
}

static void openGenrePicker(void)
{
    genrePickOpen = true;
    genrePickSel = genreFilter;
}

static void applyGenre(int k)
{
    if (k < 0 || k >= GENRE_COUNT)
        return;

    genreFilter = k;
    genrePickOpen = false;
    homeFocus = 0;
    selected = 0;
    scrollRow = 0;
}

/* Kinh lup nho (vong tron + can) */
static void drawSearchGlyph(int cx, int cy, SDL_Color c)
{
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, 255);

    for (int dy = -8; dy <= 8; dy++)
        for (int dx = -8; dx <= 8; dx++)
        {
            int d2 = dx * dx + dy * dy;

            if (d2 >= 30 && d2 <= 56)
                SDL_RenderDrawPoint(renderer, cx + dx, cy + dy);
        }

    for (int t = 0; t < 3; t++)
        SDL_RenderDrawLine(renderer, cx + 5 + t, cy + 5, cx + 11 + t, cy + 11);
}

/* Tam giac nho chi xuong (nut mo bang) */
static void drawDownCaret(int cx, int cy, SDL_Color c)
{
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, 255);

    for (int i = 0; i < 6; i++)
        SDL_RenderDrawLine(renderer, cx - 6 + i, cy - 3 + i, cx + 6 - i, cy - 3 + i);
}

static void drawHomeFilterBar(void)
{
    bool onBar = (homeFocus == 1);
    const int r = UI_SEARCH_H / 2;

    /* ---- O tim kiem ---- */
    if (onBar && homeBarIndex == 0)
        fillRound(UI_SEARCH_X - 3, UI_SEARCH_Y - 3,
                  UI_SEARCH_W + 6, UI_SEARCH_H + 6, r + 3, uiGold);
    else
        fillRound(UI_SEARCH_X - 1, UI_SEARCH_Y - 1,
                  UI_SEARCH_W + 2, UI_SEARCH_H + 2, r + 1, uiLine);

    fillRound(UI_SEARCH_X, UI_SEARCH_Y, UI_SEARCH_W, UI_SEARCH_H, r, uiCardBg);

    drawSearchGlyph(UI_SEARCH_X + 22, UI_SEARCH_Y + UI_SEARCH_H / 2 - 2,
                    searchText[0] ? uiGreen : uiMuted);

    {
        SDL_Rect clip = {
            UI_SEARCH_X + 40, UI_SEARCH_Y,
            UI_SEARCH_W - 90, UI_SEARCH_H
        };

        SDL_RenderSetClipRect(renderer, &clip);

        if (searchMode && searchText[0])
            drawText(searchText, UI_SEARCH_X + 44, UI_SEARCH_Y + 7,
                     smallFont, uiInk);
        else
            drawText("Tìm tên game, Title ID...  (Y)",
                     UI_SEARCH_X + 44, UI_SEARCH_Y + 7,
                     smallFont, uiMuted);

        SDL_RenderSetClipRect(renderer, NULL);
    }

    /* Nut "x" xoa tim (cham duoc, hoac bam ZL) */
    if (searchText[0])
    {
        int bx = UI_SEARCH_X + UI_SEARCH_W - 40;

        fillRound(bx, UI_SEARCH_Y + 5, 28, 24, 12, uiPanel);
        drawCenteredText("ZL", bx + 14, UI_SEARCH_Y + 7, smallFont, uiMuted);
    }

    /* ---- Nut the loai ---- */
    {
        const int x = UI_GENRE_BTN_X;
        const int w = UI_GENRE_BTN_W;
        bool focus = onBar && homeBarIndex == 1;
        bool filtered = genreFilter > 0;
        char label[64];

        if (focus)
            fillRound(x - 3, UI_SEARCH_Y - 3, w + 6, UI_SEARCH_H + 6, r + 3,
                      uiGold);
        else if (!filtered)
            fillRound(x - 1, UI_SEARCH_Y - 1, w + 2, UI_SEARCH_H + 2, r + 1,
                      uiLine);

        fillRound(x, UI_SEARCH_Y, w, UI_SEARCH_H, r,
                  filtered ? uiGreen : uiCardBg);

        /* nhan phim X ben trai */
        fillRound(x + 6, UI_SEARCH_Y + 5, 24, 24, 12,
                  filtered ? whiteColor : uiKey);
        drawCenteredText("X", x + 18, UI_SEARCH_Y + 7, smallFont,
                         filtered ? uiGreen : whiteColor);

        snprintf(label, sizeof(label), "Thể loại: %s", kGenres[genreFilter]);
        drawTextFit(label, x + 40, UI_SEARCH_Y + 7, w - 76, smallFont,
                    filtered ? whiteColor : uiInk);

        drawDownCaret(x + w - 22, UI_SEARCH_Y + UI_SEARCH_H / 2,
                      filtered ? whiteColor : uiMuted);
    }
}

/* Bang chon the loai: luoi o lon, moi o co so game */
static void drawGenrePicker(void)
{
    if (!genrePickOpen)
        return;

    fillRound(0, 0, SCREEN_W, UI_FOOTER_Y, 0, (SDL_Color){30, 26, 34, 140});

    fillRound(GP_X, GP_Y + 4, GP_W, GP_H, 22, uiLine);
    fillRound(GP_X, GP_Y, GP_W, GP_H, 22, uiCardBg);
    fillRound(GP_X + GP_W / 2 - 40, GP_Y + 14, 80, 6, 3, uiGold);

    drawText("Chọn thể loại", GP_X + 28, GP_Y + 34,
             titleFont ? titleFont : font, uiInk);

    {
        char sub[64];
        int w = 0;
        int h = 0;

        snprintf(sub, sizeof(sub), "Đang xem: %s", kGenres[genreFilter]);
        TTF_SizeUTF8(smallFont, sub, &w, &h);
        drawText(sub, GP_X + GP_W - 28 - w, GP_Y + 46, smallFont, uiMuted);
    }

    for (int k = 0; k < GENRE_COUNT; k++)
    {
        int x = 0;
        int y = 0;
        bool sel = (k == genrePickSel);
        bool cur = (k == genreFilter);
        int n = genreGameCount(k);
        char cnt[32];

        genreTileRect(k, &x, &y);

        if (sel)
        {
            fillRound(x - 3, y - 3, GP_TILE_W + 6, GP_TILE_H + 6, 19, uiGold);
            fillRound(x, y, GP_TILE_W, GP_TILE_H, 16, uiGreen);
        }
        else
        {
            fillRound(x, y + 3, GP_TILE_W, GP_TILE_H, 16, uiLine);
            fillRound(x, y, GP_TILE_W, GP_TILE_H, 16,
                      cur ? uiSelBg : uiPanel);
        }

        /* vach mau nho ben trai o (dau hieu the loai dang loc) */
        if (cur && !sel)
            fillRound(x + 10, y + 18, 5, GP_TILE_H - 36, 2, uiGreen);

        drawTextFit(kGenres[k], x + 24, y + 20, GP_TILE_W - 36, midFont,
                    sel ? whiteColor : (n > 0 ? uiInk : uiMuted));

        snprintf(cnt, sizeof(cnt), "%d game", n);
        drawText(cnt, x + 24, y + 56, smallFont,
                 sel ? (SDL_Color){255, 226, 220, 255} : uiMuted);

        /* Dau tick ve bang net (font arial khong co ky tu tick) */
        if (cur)
        {
            SDL_Color c = sel ? whiteColor : uiGreen;
            int cx = x + GP_TILE_W - 34;
            int cy = y + 62;

            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, 255);

            for (int t = 0; t < 3; t++)
            {
                SDL_RenderDrawLine(renderer, cx, cy + t, cx + 6, cy + 6 + t);
                SDL_RenderDrawLine(renderer, cx + 6, cy + 6 + t, cx + 18, cy - 6 + t);
            }
        }
    }

    /* Goi y rieng cua bang (bo goi y cua trang ben duoi) */
    footerHintCount = 0;
    drawKeyHint(30, "A", "Chọn", uiGreen);
    drawKeyHint(30, "B", "Đóng", uiGreen);
}

static void genrePickerInput(bool up, bool down, bool left, bool right,
                             u64 buttonsDown)
{
    int s = genrePickSel;

    if (left && s % GP_COLS > 0)
        s--;

    if (right && s % GP_COLS < GP_COLS - 1 && s + 1 < GENRE_COUNT)
        s++;

    if (up && s - GP_COLS >= 0)
        s -= GP_COLS;

    if (down)
    {
        if (s + GP_COLS < GENRE_COUNT)
            s += GP_COLS;
        else if ((s / GP_COLS) < GP_ROWS - 1)
            s = GENRE_COUNT - 1;   /* hang duoi ngan hon: nhay o cuoi */
    }

    genrePickSel = s;

    if (buttonsDown & HidNpadButton_A)
        applyGenre(genrePickSel);
    else if (buttonsDown & (HidNpadButton_B | HidNpadButton_X))
        genrePickOpen = false;
}

static void genrePickerTap(int tx, int ty)
{
    if (!pointInRect(tx, ty, GP_X, GP_Y, GP_W, GP_H))
    {
        genrePickOpen = false;
        return;
    }

    for (int k = 0; k < GENRE_COUNT; k++)
    {
        int x = 0;
        int y = 0;

        genreTileRect(k, &x, &y);

        if (pointInRect(tx, ty, x, y, GP_TILE_W, GP_TILE_H))
        {
            applyGenre(k);
            return;
        }
    }
}

/* ---- The game (kieu bia doc) ---- */

/* Anh bia VUA khung (khong cat), nen nhat; chua co anh thi ghi chu */
static void drawCoverFit(Game *g, int x, int y, int w, int h)
{
    fillRound(x, y, w, h, 10, uiPanel);
    gameNsFill(g);

    if (g->nsIcon && (!g->cover[0] || g->coverState < 0 || g->coverFetch < 0))
    {
        int s = w < h ? w : h;
        SDL_Rect rect = {x + (w - s) / 2, y + (h - s) / 2, s, s};

        
        SDL_RenderCopy(renderer, g->nsIcon, NULL, &rect);
        return;
    }


    SDL_Texture *texture = getCoverTexture(g);

    if (texture && g->coverW > 0 && g->coverH > 0)
    {
        float sx = (float)w / (float)g->coverW;
        float sy = (float)h / (float)g->coverH;
        float scale = sx < sy ? sx : sy;
        int dw = (int)(g->coverW * scale);
        int dh = (int)(g->coverH * scale);
        SDL_Rect dst = {x + (w - dw) / 2, y + (h - dh) / 2, dw, dh};

        SDL_RenderCopy(renderer, texture, NULL, &dst);
        return;
    }

    bool failed = (!g->cover[0] || g->coverState < 0);

    drawCenteredText(failed ? "Không có ảnh" : "Đang tải ảnh...",
                     x + w / 2, y + h / 2 - 10, smallFont, uiMuted);
}

static void drawHomeCard(Game *g, int x, int y, bool isSelected)
{
    if (isSelected)
    {
        fillRound(x - 4, y - 4, CARD_W + 8, CARD_H + 8, 20, uiGreen);
        fillRound(x, y, CARD_W, CARD_H, 16, uiSelBg);
    }
    else
    {
        fillRound(x, y + 3, CARD_W, CARD_H, 16, uiLine);
        fillRound(x, y, CARD_W, CARD_H, 16, uiCardBg);
    }

    const int cx = x + 10;
    const int cy = y + 10;
    const int cw = CARD_W - 20;
    const int ch = CARD_COVER_H;

    drawCoverFit(g, cx, cy, cw, ch);

    /* Ruy bang trang thai goc tren trai anh bia */
    if (g->hasPatch || !g->patch_url[0])
    {
        const char *rb = g->hasPatch ? "ĐÃ TẢI" : "SẮP CÓ";
        int rw = 0;
        int rh = 0;

        TTF_SizeUTF8(smallFont, rb, &rw, &rh);

        fillRound(cx, cy + 12, rw + 22, 26, 6,
                  g->hasPatch ? uiOk : uiMuted);
        fillRect(cx, cy + 12, 8, 26, g->hasPatch ? uiOk : uiMuted);
        drawText(rb, cx + 10, cy + 14, smallFont, whiteColor);
    }

    /* The loai goc duoi trai anh bia */
    if (g->genre[0])
    {
        int gw = 0;
        int gh = 0;

        TTF_SizeUTF8(smallFont, g->genre, &gw, &gh);

        if (gw > cw - 28)
            gw = cw - 28;

        fillRound(cx + 8, cy + ch - 34, gw + 16, 26, 13,
                  (SDL_Color){36, 34, 48, 190});

        SDL_Rect gclip = {cx + 8, cy + ch - 34, gw + 16, 26};

        SDL_RenderSetClipRect(renderer, &gclip);
        drawText(g->genre, cx + 16, cy + ch - 32, smallFont, whiteColor);
        SDL_RenderSetClipRect(renderer, NULL);

        /* tra lai vung cat cua luoi */
        SDL_Rect gridClip = {
            0, UI_GRID_Y - 6, SCREEN_W, UI_FOOTER_Y - (UI_GRID_Y - 6)
        };

        SDL_RenderSetClipRect(renderer, &gridClip);
    }

    /* Ten game 1 dong + dung luong / phien ban */
    const int ty = cy + ch + 8;

    drawTextMarquee(g->title, cx + 2, ty, cw - 4, midFont,
                    isSelected ? uiGreenDark : uiInk, isSelected);

    {
        char sizeStr[32] = "";
        char ver[96] = "";
        int vw = 0;
        int vh = 0;

        if (g->patchSize > 0)
            formatDataSize(sizeStr, sizeof(sizeStr),
                           (int)(g->patchSize / 1024));

        char nv[40];

        if (patchNewestIndex(g, nv, sizeof(nv)) >= 0)
            snprintf(ver, sizeof(ver), nv[0] ? "%s mới" : "Mới nhất", nv);
        else if (g->patchOptCount > 1)
            snprintf(ver, sizeof(ver), "%d bản", (int)g->patchOptCount);
        else
        {
            normalizeVersionText(g->version, ver, sizeof(ver));

            /* chi lay phien ban dau tien cho gon */
            char *comma = strchr(ver, ',');

            if (comma)
                *comma = '\0';
        }

        TTF_SizeUTF8(smallFont, ver, &vw, &vh);

        if (vw > cw / 2)
            vw = cw / 2;

        drawTextFit(sizeStr[0] ? sizeStr : "—", cx + 2, ty + 28,
                    cw - vw - 12, smallFont, uiMuted);
        drawTextFit(ver, cx + cw - vw - 2, ty + 28, vw, smallFont,
                    g->hasPatch ? uiOk : uiGreen);
    }
}

static void drawHomeGrid(void)
{
    int visibleCount = getVisibleGameCount();

    clampHomeSelection();

    if (visibleCount == 0)
    {
        drawCenteredText(
            SDL_AtomicGet(&githubStatus) == 0 ? "Đang tải danh sách game..." :
            "Không tìm thấy game",
            screenW / 2, 360, font, uiMuted
        );

        return;
    }

    /* Hang ke tiep ho ra mot phan o cuoi man hinh (goi y con game ben duoi) */
    SDL_Rect clip = {
        0, UI_GRID_Y - 6,
        SCREEN_W, UI_FOOTER_Y - (UI_GRID_Y - 6)
    };

    SDL_RenderSetClipRect(renderer, &clip);

    int firstVisible = scrollRow * CARD_COLS;
    int lastVisible = (scrollRow + VISIBLE_ROWS + 1) * CARD_COLS;

    for (int i = firstVisible; i < visibleCount && i < lastVisible; i++)
    {
        int gameIndex = getGameIndexFromVisibleIndex(i);

        if (gameIndex < 0)
            continue;

        int row = i / CARD_COLS - scrollRow;
        int col = i % CARD_COLS;

        int x = UI_GRID_X + col * (CARD_W + CARD_GAP_X);
        int y = UI_GRID_Y + row * (CARD_H + CARD_GAP_Y);

        drawHomeCard(&games[gameIndex], x, y,
                     i == selected && homeFocus == 0);
    }

    SDL_RenderSetClipRect(renderer, NULL);

    /* Vi tri: "12 / 340" + thanh cuon mong ben phai */
    {
        int totalRows = getHomeTotalRows();

        if (totalRows > VISIBLE_ROWS)
        {
            int trackY = UI_GRID_Y;
            int trackH = UI_FOOTER_Y - UI_GRID_Y - 12;
            int thumbH = trackH * VISIBLE_ROWS / totalRows;

            if (thumbH < 36)
                thumbH = 36;

            if (thumbH > trackH)
                thumbH = trackH;

            int thumbY = trackY +
                (trackH - thumbH) * scrollRow / (totalRows - VISIBLE_ROWS);

            fillRound(SCREEN_W - 18, trackY, 6, trackH, 3, uiLine);
            fillRound(SCREEN_W - 18, thumbY, 6, thumbH, 3, uiGreen);
        }
    }

    {
        char pos[48];
        int w = 0;
        int h = 0;

        snprintf(pos, sizeof(pos), "%d / %d", selected + 1, visibleCount);
        TTF_SizeUTF8(smallFont, pos, &w, &h);
        drawText(pos, SCREEN_W - 40 - w, UI_SEARCH_Y + 7, smallFont, uiMuted);
    }
}

/* Nen + tieu de + hang tab (dung chung cho moi trang co tab) */
static void drawTabFrame(int activeTab)
{
    coversLoadedThisFrame = 0;

    SDL_SetRenderDrawColor(
        renderer, uiBg.r, uiBg.g, uiBg.b, 255
    );

    SDL_RenderClear(renderer);

    drawPageHeader(activeTab);
}

static void drawHomePage(void)
{
    drawTabFrame(0);
    drawHomeFilterBar();
    drawHomeGrid();
    drawHomeButtons();
    drawGenrePicker();
}

static void detailHandleTap(int tx, int ty);

/* Hop xem ghi chu (Yeu cau) day du o trang chi tiet */
static int detailToggleState = -1;   /* bat / tat viet hoa o trang chi tiet */
static int detailToggleX = -1;
static int detailToggleY = -1;
static bool detailToggleDirty = false;

static int detailBtnPauseX = -1;     /* nut Tam dung / Huy tai (de cham) */
static int detailBtnCancelX = -1;
static int detailBtnY = -1;

static bool noteOpen = false;
static bool noteIsLong = false;
static int noteRowY = -1;

/* Cham man hinh o trang chu: o tim kiem, the loai, the game */
static void homeHandleTap(int tx, int ty)
{
    if (genrePickOpen)
    {
        genrePickerTap(tx, ty);
        return;
    }

    if (pointInRect(tx, ty, UI_SEARCH_X, UI_SEARCH_Y,
                    UI_SEARCH_W - (searchText[0] ? 46 : 0), UI_SEARCH_H))
    {
        homeFocus = 0;
        openSearchKeyboard();
        return;
    }

    /* Nut "ZL" xoa tim trong o tim kiem */
    if (searchText[0] &&
        pointInRect(tx, ty, UI_SEARCH_X + UI_SEARCH_W - 46, UI_SEARCH_Y,
                    46, UI_SEARCH_H))
    {
        clearSearch();
        return;
    }

    if (pointInRect(tx, ty, UI_GENRE_BTN_X, UI_SEARCH_Y,
                    UI_GENRE_BTN_W, UI_SEARCH_H))
    {
        homeFocus = 0;
        openGenrePicker();
        return;
    }

    /* The game: cham lan 1 = chon, cham lan 2 = mo chi tiet */
    if (ty >= UI_GRID_Y && ty < UI_FOOTER_Y && tx >= UI_GRID_X)
    {
        int relX = tx - UI_GRID_X;
        int relY = ty - UI_GRID_Y;
        int colW = CARD_W + CARD_GAP_X;
        int rowH = CARD_H + CARD_GAP_Y;

        int col = relX / colW;
        int rowOff = relY / rowH;

        if (col < CARD_COLS &&
            rowOff < VISIBLE_ROWS + 1 &&
            (relX % colW) < CARD_W &&
            (relY % rowH) < CARD_H)
        {
            int index = (scrollRow + rowOff) * CARD_COLS + col;

            homeFocus = 0;

            if (index >= 0 && index < getVisibleGameCount())
            {
                if (index == selected)
                {
                    int gameIndex = getGameIndexFromVisibleIndex(index);

                    if (gameIndex >= 0)
                    {
                        selected = gameIndex;
                        currentPage = PAGE_DETAIL;
                    }
                }
                else
                {
                    selected = index;
                    clampHomeSelection();
                }
            }
        }
    }
}

/* Hoi xac nhan truoc khi thoat app (nut + hoac nut Thoat tren man hinh) */
static bool exitConfirm = false;
static int exitSel = 1;   /* 0 = Co (thoat), 1 = Huy */

#define EXIT_BOX_X 360
#define EXIT_BOX_Y 240
#define EXIT_BOX_W 560
#define EXIT_BOX_H 240
#define EXIT_BTN_W 200
#define EXIT_BTN_H 54
#define EXIT_BTN_Y (EXIT_BOX_Y + EXIT_BOX_H - 54 - 30)
#define EXIT_BTN0_X (EXIT_BOX_X + 60)
#define EXIT_BTN1_X (EXIT_BOX_X + EXIT_BOX_W - 60 - EXIT_BTN_W)

static void askExit(void)
{
    exitConfirm = true;
    exitSel = 1;
}

static void drawExitConfirm(void)
{
    if (!exitConfirm)
        return;

    SDL_Color dim = {0, 0, 0, 150};
    fillRound(0, 0, SCREEN_W, SCREEN_H, 0, dim);

    fillRound(EXIT_BOX_X, EXIT_BOX_Y, EXIT_BOX_W, EXIT_BOX_H, 22,
              (SDL_Color){255, 255, 255, 255});
    fillRound(EXIT_BOX_X + EXIT_BOX_W / 2 - 40, EXIT_BOX_Y + 14, 80, 6, 3,
              uiGold);

    drawCenteredText("Thoát ứng dụng?", EXIT_BOX_X + EXIT_BOX_W / 2,
                     EXIT_BOX_Y + 36, font, uiInk);
    drawCenteredText("Bạn có muốn thoát app không?",
                     EXIT_BOX_X + EXIT_BOX_W / 2, EXIT_BOX_Y + 92,
                     smallFont, uiMuted);

    for (int i = 0; i < 2; i++)
    {
        int bx = i == 0 ? EXIT_BTN0_X : EXIT_BTN1_X;
        SDL_Color base = i == 0 ? uiRed : uiMuted;

        if (exitSel == i)
            fillRound(bx - 4, EXIT_BTN_Y - 4, EXIT_BTN_W + 8, EXIT_BTN_H + 8,
                      24, uiGold);

        fillRound(bx, EXIT_BTN_Y, EXIT_BTN_W, EXIT_BTN_H, 20, base);
        drawCenteredText(i == 0 ? "Có (A)" : "Hủy (B)", bx + EXIT_BTN_W / 2,
                         EXIT_BTN_Y + 13, smallFont, whiteColor);
    }
}

static void exitConfirmTap(int tx, int ty)
{
    if (ty >= EXIT_BTN_Y && ty < EXIT_BTN_Y + EXIT_BTN_H)
    {
        if (tx >= EXIT_BTN0_X && tx < EXIT_BTN0_X + EXIT_BTN_W)
            running = false;
        else if (tx >= EXIT_BTN1_X && tx < EXIT_BTN1_X + EXIT_BTN_W)
            exitConfirm = false;
    }
}

/* Cham man hinh o moi trang co tab: tab, nut Thoat, roi tuy trang */
static void dashHandleTap(int tx, int ty);
static void fmTap(int tx, int ty);
static void pkTap(int tx, int ty);
static void shareTap(int tx, int ty);
static void settingsTap(int tx, int ty);

static void tabPageTap(int tx, int ty)
{
    if (exitConfirm)
    {
        exitConfirmTap(tx, ty);
        return;
    }

    if (pointInRect(tx, ty, exitHintX, UI_FOOTER_Y, exitHintW,
                    SCREEN_H - UI_FOOTER_Y))
    {
        askExit();
        return;
    }

    if (pkMode)
    {
        pkTap(tx, ty);
        return;
    }

    if (SDL_AtomicGet(&updState) == 4)
        return;

    /* Cham the "Dang tai" goc tren phai -> mo trang chi tiet game dang tai */
    if (SDL_AtomicGet(&patchBusy) &&
        pointInRect(tx, ty, SCREEN_W - 372, 10, 360, 80) &&
        !(currentPage == PAGE_DETAIL && selected >= 0 && selected < gameCount &&
          isDownloadingGame(&games[selected])))
    {
        for (int i = 0; i < gameCount; i++)
        {
            if (isDownloadingGame(&games[i]))
            {
                detailFromDash = (currentPage == PAGE_DASH);
                detailPickOpen = false;
                noteOpen = false;
                selected = i;
                currentPage = PAGE_DETAIL;
                break;
            }
        }

        return;
    }

    if (currentPage == PAGE_DASH)
    {
        dashHandleTap(tx, ty);
        return;
    }

    /* Tieu de trang con: cham ten trang = ve trang chu */
    if (pointInRect(tx, ty, PAGE_BACK_X, PAGE_BACK_Y, PAGE_BACK_W, PAGE_BACK_H) &&
        true)
    {
        if (currentPage == PAGE_DETAIL)
            detailPickOpen = false;

        goDashboard();
        return;
    }

    /* Cham chuyen muc o goc phai tieu de */
    for (int k = 0; k < HOME_TAB_COUNT; k++)
    {
        if (pointInRect(tx, ty, sectionDotX(k) - 13, SECTION_DOT_Y - 16, 26, 32))
        {
            switchToTab(k);
            return;
        }
    }

    if (currentPage == PAGE_HOME)
        homeHandleTap(tx, ty);
    else if (currentPage == PAGE_DETAIL)
        detailHandleTap(tx, ty);
    else if (currentPage == PAGE_EXTRACTED)
        fmTap(tx, ty);
    else if (currentPage == PAGE_SHARE)
        shareTap(tx, ty);
    else if (currentPage == PAGE_SETTINGS)
        settingsTap(tx, ty);
}

// ------------------------------------------------------------
// DETAIL PAGE
// ------------------------------------------------------------

/* Ve 1 dong chu, qua rong thi cat bot va them "..." (khong de chu tran ra ngoai) */
static void drawTextFit(const char *text, int x, int y, int maxW,
                        TTF_Font *useFont, SDL_Color color)
{
    if (!text || !text[0] || !useFont || maxW <= 0)
        return;

    char buf[512];
    int fw = 0;
    int fh = 0;

    snprintf(buf, sizeof(buf), "%s", text);

    if (TTF_SizeUTF8(useFont, buf, &fw, &fh) == 0 && fw > maxW)
    {
        size_t len = strlen(buf);

        while (len > 0)
        {
            len--;
            while (len > 0 && ((unsigned char)buf[len] & 0xC0) == 0x80)
                len--;

            if (len + 4 >= sizeof(buf))
                continue;

            memcpy(buf + len, "...", 4);

            if (TTF_SizeUTF8(useFont, buf, &fw, &fh) == 0 && fw <= maxW)
                break;
        }
    }

    SDL_Rect clip = {x, y - 2, maxW, fh + 6};

    SDL_RenderSetClipRect(renderer, &clip);
    drawText(buf, x, y, useFont, color);
    SDL_RenderSetClipRect(renderer, NULL);
}

/* =====================================================
   CHU CHAY (marquee): ten qua dai ma dang duoc chon thi chu tu chay
   sang trai de doc het, dung 1.2 giay o dau va cuoi roi lap lai.
   Khong chon / vua khung thi ve nhu drawTextFit (cat "...").
   ===================================================== */

#define MARQUEE_SLOTS 6
#define MARQUEE_PAUSE 1200   /* ms dung o dau / cuoi */
#define MARQUEE_SPEED 70     /* diem anh moi giay */

static struct {
    unsigned int key;
    Uint32 start;
    Uint32 seen;
} marquee[MARQUEE_SLOTS];

static unsigned int marqueeKey(const char *text, int x, int y)
{
    unsigned int h = 2166136261u;

    for (const unsigned char *p = (const unsigned char *)text; *p; p++)
        h = (h ^ *p) * 16777619u;

    return h ^ (unsigned int)(x * 7919) ^ (unsigned int)(y * 104729);
}

static void drawTextMarquee(const char *text, int x, int y, int maxW,
                            TTF_Font *useFont, SDL_Color color, bool active)
{
    if (!text || !text[0] || !useFont || maxW <= 0)
        return;

    int tw = 0;
    int th = 0;

    TTF_SizeUTF8(useFont, text, &tw, &th);

    if (!active || tw <= maxW)
    {
        drawTextFit(text, x, y, maxW, useFont, color);
        return;
    }

    /* Tim / cap o nho trang thai theo noi dung + vi tri */
    Uint32 now = SDL_GetTicks();
    unsigned int key = marqueeKey(text, x, y);
    int slot = -1;
    int oldest = 0;

    for (int i = 0; i < MARQUEE_SLOTS; i++)
    {
        if (marquee[i].key == key)
        {
            slot = i;
            break;
        }

        if (marquee[i].seen < marquee[oldest].seen)
            oldest = i;
    }

    /* Moi duoc chon (hoac lau khong ve) thi chay lai tu dau */
    if (slot < 0 || now - marquee[slot].seen > 300)
    {
        if (slot < 0)
            slot = oldest;

        marquee[slot].key = key;
        marquee[slot].start = now;
    }

    marquee[slot].seen = now;

    int travel = tw - maxW + 8;
    Uint32 runMs = (Uint32)travel * 1000u / MARQUEE_SPEED;
    Uint32 cycle = MARQUEE_PAUSE + runMs + MARQUEE_PAUSE;
    Uint32 t = (now - marquee[slot].start) % cycle;
    int offset = 0;

    if (t > MARQUEE_PAUSE)
    {
        Uint32 m = t - MARQUEE_PAUSE;

        offset = m >= runMs ? travel : (int)((long long)m * MARQUEE_SPEED / 1000);
    }

    /* Cat theo khung chu, giao voi vung cat dang co (luoi game...) */
    SDL_Rect old;
    bool hadClip = SDL_RenderIsClipEnabled(renderer);
    SDL_Rect box = {x, y - 2, maxW, th + 4};

    SDL_RenderGetClipRect(renderer, &old);

    if (hadClip)
    {
        int x0 = box.x > old.x ? box.x : old.x;
        int y0 = box.y > old.y ? box.y : old.y;
        int x1 = (box.x + box.w) < (old.x + old.w) ? box.x + box.w : old.x + old.w;
        int y1 = (box.y + box.h) < (old.y + old.h) ? box.y + box.h : old.y + old.h;

        box.x = x0;
        box.y = y0;
        box.w = x1 > x0 ? x1 - x0 : 0;
        box.h = y1 > y0 ? y1 - y0 : 0;
    }

    if (box.w > 0 && box.h > 0)
    {
        SDL_RenderSetClipRect(renderer, &box);
        drawText(text, x - offset, y, useFont, color);
    }

    SDL_RenderSetClipRect(renderer, hadClip ? &old : NULL);
}

/* Nhan bo tron (pill), tra ve vi tri x ke tiep */
static int drawDetailPill(int x, int y, const char *text,
                          SDL_Color bg, SDL_Color fg)
{
    int w = 0;
    int h = 0;

    TTF_SizeUTF8(smallFont, text, &w, &h);

    fillRound(x, y, w + 24, 30, 15, bg);
    drawText(text, x + 12, y + 5, smallFont, fg);

    return x + w + 24 + 10;
}

/* Dong thong tin "Nhan: gia tri" */
static void drawDetailInfoRow(int x, int y, int w, const char *label,
                              const char *value, SDL_Color valueColor)
{
    int lw = 0;
    int lh = 0;

    TTF_SizeUTF8(smallFont, label, &lw, &lh);

    drawText(label, x, y, smallFont, uiMuted);

    /* Trang chi tiet chi co 1 game: dong qua dai thi tu chay chu */
    drawTextMarquee(value, x + lw + 8, y, w - lw - 8, smallFont, valueColor,
                    true);
}

/* Tien trinh tai patch theo giao dien sang (trang chi tiet) */
static void drawDetailProgress(int x, int y, int w)
{
    int status = SDL_AtomicGet(&patchStatus);
    char line[256];

    if (status == 3)
    {
        drawText("Đang giải nén patch...", x, y, smallFont, uiGreenDark);
        drawLightProgress(x, y + 30, w, 16, -1);
        return;
    }

    int percent = SDL_AtomicGet(&patchProgress);
    int totalKb = SDL_AtomicGet(&patchTotalKb);
    char doneText[32];
    char totalText[32];
    char speedText[32];

    formatDataSize(doneText, sizeof(doneText), SDL_AtomicGet(&patchDoneKb));
    formatDataSize(totalText, sizeof(totalText), totalKb);
    formatDataSize(speedText, sizeof(speedText), SDL_AtomicGet(&patchSpeedKb));

    if (totalKb > 0)
        snprintf(line, sizeof(line), "Đang tải patch...  %d%%", percent);
    else
        snprintf(line, sizeof(line), "Đang tải patch...");

    drawText(line, x, y, smallFont, uiGreenDark);

    /* Toc do canh phai cung dong */
    {
        char sp[48];
        int sw = 0;
        int sh = 0;

        snprintf(sp, sizeof(sp), "%s/s", speedText);
        TTF_SizeUTF8(smallFont, sp, &sw, &sh);
        drawText(sp, x + w - sw, y, smallFont, uiMuted);
    }

    drawLightProgress(x, y + 30, w, 16, totalKb > 0 ? percent : -1);

    if (totalKb > 0)
        snprintf(line, sizeof(line), "Đã tải %s / %s", doneText, totalText);
    else
        snprintf(line, sizeof(line), "Đã tải %s", doneText);

    drawText(line, x, y + 54, smallFont, uiMuted);
}


#define PICK_VISIBLE 7
#define PICK_ITEM_H 52
#define PICK_W 760

static void detailPickGeom(int n, int *px, int *py, int *pw, int *ph)
{
    int vis = n < PICK_VISIBLE ? n : PICK_VISIBLE;

    *pw = PICK_W;
    *ph = 96 + vis * PICK_ITEM_H + 56;
    *px = (SCREEN_W - *pw) / 2;
    *py = (UI_FOOTER_Y - *ph) / 2 + 20;
}

static void detailPickClamp(int n)
{
    if (detailPickIndex < 0)
        detailPickIndex = 0;

    if (detailPickIndex >= n)
        detailPickIndex = n - 1;

    if (detailPickIndex < detailPickTop)
        detailPickTop = detailPickIndex;

    if (detailPickIndex >= detailPickTop + PICK_VISIBLE)
        detailPickTop = detailPickIndex - PICK_VISIBLE + 1;

    if (detailPickTop < 0)
        detailPickTop = 0;
}

static void detailPickOpenFor(Game *g)
{
    detailPickOpen = true;
    detailPickIndex = 0;
    detailPickTop = 0;

    /* Dat san o ban dang ghi trong games.json */
    for (int i = 0; i < g->patchOptCount; i++)
    {
        if (strcmp(g->patchOpts[i].url, g->patch_url) == 0)
            detailPickIndex = i;
    }

    detailPickClamp(g->patchOptCount);
}

static void detailPickChoose(Game *g, int index)
{
    if (index < 0 || index >= g->patchOptCount)
        return;

    detailPickOpen = false;
    patchChosenUrl = g->patchOpts[index].url;
    startPatchDownload();
}

static void drawDetailPicker(Game *g)
{
    int newestIdx = patchNewestIndex(g, NULL, 0);
    int n = g->patchOptCount;

    if (n <= 0)
        return;

    detailPickClamp(n);

    /* Lam mo nen phia sau */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 110);
    SDL_RenderFillRect(renderer, NULL);

    int x, y, w, h;

    detailPickGeom(n, &x, &y, &w, &h);

    fillRound(x + 2, y + 4, w, h, 18, uiLine);
    fillRound(x, y, w, h, 18, uiLine);
    fillRound(x + 1, y + 1, w - 2, h - 2, 17, uiCardBg);

    drawText("Chọn phiên bản game của bạn", x + 28, y + 22, font, uiInk);
    drawTextFit(g->title, x + 28, y + 58, w - 56, smallFont, uiMuted);

    int listY = y + 96;

    for (int k = 0; k < PICK_VISIBLE && detailPickTop + k < n; k++)
    {
        int i = detailPickTop + k;
        int iy = listY + k * PICK_ITEM_H;
        bool sel = (i == detailPickIndex);

        if (sel)
            fillRound(x + 16, iy, w - 32, PICK_ITEM_H - 6, 12, uiGreen);

        char sizeStr[32] = "";

        if (g->patchOpts[i].size > 0)
            formatDataSize(sizeStr, sizeof(sizeStr),
                           (int)(g->patchOpts[i].size / 1024));

        int sw = 0;
        int sh = 0;

        if (sizeStr[0])
            TTF_SizeUTF8(smallFont, sizeStr, &sw, &sh);

        int labelW = w - 72 - sw - 20;
        int pillRight = x + w - 36 - sw - 20;   /* nhan xep tu phai sang trai */

        if (g->patchOpts[i].dlc[0])
        {
            /* Nhan "Can DLC v1.2.0" mau cam ben phai ten phien ban */
            char need[64];
            int nw = 0;
            int nh = 0;

            snprintf(need, sizeof(need), "Cần %s", g->patchOpts[i].dlc);
            TTF_SizeUTF8(smallFont, need, &nw, &nh);

            int bx = pillRight - (nw + 20);

            fillRound(bx, iy + 8, nw + 20, 30, 15,
                      sel ? whiteColor : (SDL_Color){250, 225, 195, 255});
            drawText(need, bx + 10, iy + 12, smallFont,
                     (SDL_Color){200, 110, 30, 255});

            labelW -= nw + 30;
            pillRight = bx - 10;
        }

        /* Nhan do "CHUA CO GAME": may chua cai dung game / vung cua ban nay */
        if (optionGameState(g, i) == 0)
        {
            const char *nt = "CHƯA CÓ GAME";
            int nw = 0;
            int nh = 0;

            TTF_SizeUTF8(smallFont, nt, &nw, &nh);

            int bx = pillRight - (nw + 20);

            fillRound(bx, iy + 8, nw + 20, 30, 15, sel ? whiteColor : uiRed);
            drawText(nt, bx + 10, iy + 12, smallFont, sel ? uiRed : whiteColor);

            labelW -= nw + 30;
            pillRight = bx - 10;
        }

        /* Nhan xanh "MOI NHAT" cho ban co so phien ban cao nhat */
        if (i == newestIdx)
        {
            const char *nt = "MỚI NHẤT";
            int nw = 0;
            int nh = 0;

            TTF_SizeUTF8(smallFont, nt, &nw, &nh);

            int bx = pillRight - (nw + 20);

            fillRound(bx, iy + 8, nw + 20, 30, 15, sel ? whiteColor : uiOk);
            drawText(nt, bx + 10, iy + 12, smallFont, sel ? uiOk : whiteColor);

            labelW -= nw + 30;
        }

        drawTextMarquee(g->patchOpts[i].label, x + 36, iy + 11,
                        labelW, smallFont,
                        sel ? whiteColor : uiInk, sel);

        if (sizeStr[0])
            drawText(sizeStr, x + w - 36 - sw, iy + 11, smallFont,
                     sel ? whiteColor : uiMuted);
    }

    if (n > PICK_VISIBLE)
    {
        char more[48];

        snprintf(more, sizeof(more), "%d / %d", detailPickIndex + 1, n);
        drawText(more, x + w - 110, y + 26, smallFont, uiMuted);
    }

    int hx = x + 28;
    int hy = y + h - 44;

    footerHintCount = 0;   /* bang chon dang mo: chi hien goi y cua bang */
    hx = drawKeyHint(hx, "A", "Tải bản này", uiGreen);
    hx = drawKeyHint(hx, "B", "Đóng", uiMuted);
    (void)hx;
    (void)hy;
}

/* =====================================================
   TRANG CHU (PAGE_DASH) - bo cuc rieng cua SWITCH VIET HOA:
   o lon "Kho Viet Hoa" ben trai + luoi 2x2 o nho ben phai,
   hang "Moi cap nhat" (3 game dau trong games.json) phia duoi.
   Bieu tuong o chuc nang: romfs:/ui/tile_*.png (thieu thi ve chu cai).
   ===================================================== */

#define DASH_BIG_X 40
#define DASH_BIG_Y 112
#define DASH_BIG_W 420
#define DASH_BIG_H 300

#define DASH_SM_X 480
#define DASH_SM_W 370
#define DASH_SM_H 142
#define DASH_SM_GAP 20

#define DASH_NEW_LABEL_Y 432
#define DASH_NEW_Y 462
#define DASH_NEW_H 198
#define DASH_NEW_W 386
#define DASH_NEW_GAP 21
#define DASH_NEW_COUNT 3

static int dashRow = 0;    /* 0 = o chuc nang, 1 = hang game moi */
static int dashTile = 0;   /* 0 = Kho (o lon), 1..4 = o nho */
static int dashNew = 0;    /* 0..2 */

static const char *kTileIcons[HOME_TAB_COUNT] = {
    "romfs:/ui/tile_store.png",
    "romfs:/ui/tile_downloads.png",
    "romfs:/ui/tile_share.png",
    "romfs:/ui/tile_guide.png",
    "romfs:/ui/tile_settings.png"
};

static SDL_Texture *tileTex[HOME_TAB_COUNT];
static int tileTexState[HOME_TAB_COUNT];   /* 0 chua nap, 1 co, -1 khong co file */

static SDL_Texture *getTileIcon(int k)
{
    if (k < 0 || k >= HOME_TAB_COUNT)
        return NULL;

    if (tileTexState[k] == 0)
    {
        int w = 0;
        int h = 0;

        tileTexState[k] = -1;

        if (fileIsReadable(kTileIcons[k]))
        {
            tileTex[k] = loadCoverTexture(kTileIcons[k], &w, &h);

            if (tileTex[k])
                tileTexState[k] = 1;
        }
    }

    return tileTexState[k] == 1 ? tileTex[k] : NULL;
}

/* Ve bieu tuong o (anh 180x140) vao khung, thieu anh thi ve chu cai dau */
static void drawTileIcon(int k, int x, int y, int w, int h, bool onRed)
{
    SDL_Texture *t = getTileIcon(k);

    if (t)
    {
        SDL_Rect dst = {x, y, w, h};

        SDL_RenderCopy(renderer, t, NULL, &dst);
        return;
    }

    int d = h < w ? h : w;

    fillRound(x + (w - d) / 2, y, d, d, d / 2, onRed ? uiCardBg : uiSelBg);
    /* Chu cai dau (UTF-8, co the 2-3 byte nhu "Đ") */
    char first[8] = "";
    const unsigned char *t0 = (const unsigned char *)kSectionTitles[k];
    int n = (t0[0] < 0x80) ? 1 : (t0[0] < 0xE0 ? 2 : (t0[0] < 0xF0 ? 3 : 4));

    memcpy(first, t0, (size_t)n);
    first[n] = 0;

    drawCenteredText(first, x + w / 2, y + d / 2 - 18,
                     titleFont ? titleFont : font, uiGreen);
}

static void dashSmallRect(int k, int *x, int *y)
{
    int i = k - 1;   /* 0..3 */

    *x = DASH_SM_X + (i % 2) * (DASH_SM_W + DASH_SM_GAP);
    *y = DASH_BIG_Y + (i / 2) * (DASH_SM_H + 16);
}

static int dashNewCount(void)
{
    return gameCount < DASH_NEW_COUNT ? gameCount : DASH_NEW_COUNT;
}

/*
   Game thu i trong hang "Moi cap nhat": 3 game co file dang len GitHub
   gan nhat (theo danh sach Release). Chua tai duoc danh sach Release thi
   tam lay 3 game dau cua games.json. Tinh lai khi so game thay doi.
*/
static int dashNewList[DASH_NEW_COUNT] = {0, 1, 2};
static int dashNewBuiltFor = -1;      /* gameCount luc tinh */
static int dashNewBuiltReady = -2;    /* recentReady luc tinh */

static void buildDashNewList(void)
{
    int ready = SDL_AtomicGet(&recentReady);

    if (dashNewBuiltFor == gameCount && dashNewBuiltReady == ready)
        return;

    dashNewBuiltFor = gameCount;
    dashNewBuiltReady = ready;

    int count = 0;

    if (ready == 1)
    {
        /* chon lan luot game co thoi diem lon nhat (gameCount nho, du nhanh) */
        for (int pick = 0; pick < DASH_NEW_COUNT; pick++)
        {
            int best = -1;
            const char *bestWhen = "";

            for (int i = 0; i < gameCount; i++)
            {
                bool taken = false;

                for (int k = 0; k < count; k++)
                    if (dashNewList[k] == i)
                        taken = true;

                if (taken)
                    continue;

                const char *w = gameRecentWhen(&games[i]);

                if (w[0] && strcmp(w, bestWhen) > 0)
                {
                    best = i;
                    bestWhen = w;
                }
            }

            if (best < 0)
                break;

            dashNewList[count++] = best;
        }
    }

    /* Thieu (chua co danh sach / game khong co Release): bu bang game dau */
    for (int i = 0; i < gameCount && count < DASH_NEW_COUNT; i++)
    {
        bool taken = false;

        for (int k = 0; k < count; k++)
            if (dashNewList[k] == i)
                taken = true;

        if (!taken)
            dashNewList[count++] = i;
    }
}

static int dashNewGameIndex(int i)
{
    if (i < 0 || i >= dashNewCount())
        return -1;

    buildDashNewList();

    int gi = dashNewList[i];

    return (gi >= 0 && gi < gameCount) ? gi : -1;
}

static void drawDashSubtitle(int k, char *out, size_t size, SDL_Color *color)
{
    *color = uiMuted;

    switch (k)
    {
        case 1:
            snprintf(out, size, "%d game đã cài", downloadedGameCount);
            break;

        case 2:
            snprintf(out, size, "Gửi bản việt hóa");
            break;

        case 3:
            snprintf(out, size, "Cách tải và cài patch");
            break;

        default:
            if (SDL_AtomicGet(&updAvail))
            {
                snprintf(out, size, "Có bản cập nhật mới!");
                *color = uiPurple;
            }
            else
                snprintf(out, size, "Thư mục, cập nhật app");
            break;
    }
}

/* Nhan trang thai nho (bo tron), tra ve do rong */
static int drawSmallPill(int x, int y, const char *text, SDL_Color bg,
                         SDL_Color fg)
{
    int w = 0;
    int h = 0;

    TTF_SizeUTF8(smallFont, text, &w, &h);
    fillRound(x, y, w + 20, 26, 13, bg);
    drawText(text, x + 10, y + 3, smallFont, fg);

    return w + 20;
}

static void drawDashBigTile(bool sel)
{
    const int x = DASH_BIG_X;
    const int y = DASH_BIG_Y;
    const int w = DASH_BIG_W;
    const int h = DASH_BIG_H;

    if (sel)
        fillRound(x - 5, y - 5, w + 10, h + 10, 26, uiGold);

    fillRound(x, y + 4, w, h, 22, uiGreenDark);
    fillRound(x, y, w, h, 22, uiGreen);

    /* Hoa van: 2 vong tron mo goc phai tren */
    fillRound(x + w - 150, y - 0, 150, 150, 75, (SDL_Color){255, 255, 255, 18});
    fillRound(x + w - 96, y + 40, 150 - 54, 96, 48, (SDL_Color){255, 255, 255, 14});

    drawText("KHO", x + 30, y + 28, smallFont, (SDL_Color){255, 222, 160, 255});
    drawText("Việt Hóa", x + 28, y + 50, titleFont ? titleFont : font, whiteColor);

    {
        char sub[64];

        if (SDL_AtomicGet(&githubStatus) == 1)
            snprintf(sub, sizeof(sub), "%d game tiếng Việt", gameCount);
        else if (SDL_AtomicGet(&githubStatus) == 0)
            snprintf(sub, sizeof(sub), "Đang tải danh sách...");
        else
            snprintf(sub, sizeof(sub), "Chưa tải được danh sách");

        drawText(sub, x + 30, y + 94, smallFont, (SDL_Color){255, 232, 226, 255});
    }

    drawTileIcon(0, x + w - 250, y + h - 206, 234, 182, true);

    /* "Y  Tim game" o goc duoi trai */
    fillRound(x + 28, y + h - 58, 150, 34, 17, (SDL_Color){255, 255, 255, 40});
    fillRound(x + 34, y + h - 53, 24, 24, 12, whiteColor);
    drawCenteredText("Y", x + 46, y + h - 52, smallFont, uiGreen);
    drawText("Tìm game", x + 66, y + h - 52, smallFont, whiteColor);
}

static void drawDashSmallTile(int k, bool sel)
{
    int x = 0;
    int y = 0;

    dashSmallRect(k, &x, &y);

    fillRound(x, y + 3, DASH_SM_W, DASH_SM_H, 18, uiLine);

    if (sel)
    {
        fillRound(x - 3, y - 3, DASH_SM_W + 6, DASH_SM_H + 6, 21, uiGreen);
        fillRound(x, y, DASH_SM_W, DASH_SM_H, 18, uiSelBg);
    }
    else
    {
        fillRound(x, y, DASH_SM_W, DASH_SM_H, 18, uiCardBg);
    }

    /* Vach vang nho ben trai (dau hieu rieng cua app) */
    fillRound(x + 14, y + 22, 5, DASH_SM_H - 44, 2, sel ? uiGold : uiLine);

    drawTileIcon(k, x + 28, y + (DASH_SM_H - 98) / 2, 126, 98, false);

    drawText(kSectionTitles[k], x + 168, y + 40, midFont,
             sel ? uiGreenDark : uiInk);

    char sub[96];
    SDL_Color c;

    drawDashSubtitle(k, sub, sizeof(sub), &c);
    drawTextFit(sub, x + 168, y + 76, DASH_SM_W - 184, smallFont, c);

    /* So game da cai (o Da Tai) dang huy hieu tron goc phai */
    if (k == 1 && downloadedGameCount > 0)
    {
        char n[16];
        int w = 0;
        int h = 0;

        snprintf(n, sizeof(n), "%d", downloadedGameCount);
        TTF_SizeUTF8(smallFont, n, &w, &h);
        fillRound(x + DASH_SM_W - 26 - w, y + 14, w + 16, 24, 12, uiGreen);
        drawText(n, x + DASH_SM_W - 18 - w, y + 16, smallFont, whiteColor);
    }
}

static void drawDashNewCard(int i, bool sel)
{
    int gi = dashNewGameIndex(i);
    const int x = DASH_BIG_X + i * (DASH_NEW_W + DASH_NEW_GAP);
    const int y = DASH_NEW_Y;

    fillRound(x, y + 3, DASH_NEW_W, DASH_NEW_H, 16, uiLine);

    if (sel)
    {
        fillRound(x - 3, y - 3, DASH_NEW_W + 6, DASH_NEW_H + 6, 19, uiGreen);
        fillRound(x, y, DASH_NEW_W, DASH_NEW_H, 16, uiSelBg);
    }
    else
    {
        fillRound(x, y, DASH_NEW_W, DASH_NEW_H, 16, uiCardBg);
    }

    if (gi < 0)
    {
        drawCenteredText("Đang chờ danh sách...", x + DASH_NEW_W / 2,
                         y + DASH_NEW_H / 2 - 10, smallFont, uiMuted);
        return;
    }

    Game *g = &games[gi];
    const int cw = 112;
    const int ch = DASH_NEW_H - 28;

    drawCoverFill(g, x + 14, y + 14, cw, ch);

    const int tx = x + 14 + cw + 16;
    const int tw = DASH_NEW_W - (tx - x) - 14;
    int ty = y + 14;

    {
        int fullW = 0;
        int fullH = 0;

        TTF_SizeUTF8(midFont, g->title, &fullW, &fullH);

        /* Ten qua dai (hon 2 dong) + dang chon: 1 dong chu chay */
        if (sel && fullW > tw * 2 - 24)
        {
            drawTextMarquee(g->title, tx, ty, tw, midFont, uiGreenDark, true);
            ty += 26;
        }
        else
        {
            ty += 26 * drawWrappedText(g->title, tx, ty, tw, 26, 2, midFont,
                                       uiInk);
        }
    }

    ty += 6;

    {
        char line[160] = "";
        char size[32] = "";
        char ver[96];

        char nv[40];

        if (patchNewestIndex(g, nv, sizeof(nv)) >= 0)
            snprintf(ver, sizeof(ver), nv[0] ? "Mới nhất %s" : "Có bản mới nhất", nv);
        else
            normalizeVersionText(g->version, ver, sizeof(ver));

        if (g->patchSize > 0)
            formatDataSize(size, sizeof(size), (int)(g->patchSize / 1024));

        if (size[0])
            snprintf(line, sizeof(line), "%s  ·  %s", size, ver);
        else
            snprintf(line, sizeof(line), "%s", ver);

        drawTextFit(line, tx, ty, tw, smallFont, uiMuted);
        ty += 26;
    }

    if (g->genre[0])
    {
        drawTextFit(g->genre, tx, ty, tw, smallFont, uiMuted);
        ty += 26;
    }

    if (g->author[0])
    {
        char by[120];

        snprintf(by, sizeof(by), "Việt hóa: %s", g->author);
        drawTextFit(by, tx, ty, tw, smallFont, uiPurple);
    }

    if (g->hasPatch)
        drawSmallPill(tx, y + DASH_NEW_H - 40, "ĐÃ TẢI", uiOk, whiteColor);
    else if (g->patch_url[0])
        drawSmallPill(tx, y + DASH_NEW_H - 40, "SẴN SÀNG", uiGreen, whiteColor);
    else
        drawSmallPill(tx, y + DASH_NEW_H - 40, "SẮP CÓ", uiLine, uiMuted);
}

static void drawDashPage(void)
{
    coversLoadedThisFrame = 0;

    SDL_SetRenderDrawColor(renderer, uiBg.r, uiBg.g, uiBg.b, 255);
    SDL_RenderClear(renderer);

    drawDashHeader();

    if (dashNewCount() == 0 && dashRow == 1)
        dashRow = 0;

    drawDashBigTile(dashRow == 0 && dashTile == 0);

    for (int k = 1; k < HOME_TAB_COUNT; k++)
        drawDashSmallTile(k, dashRow == 0 && dashTile == k);

    /* Nhan hang "Moi cap nhat" */
    fillRound(DASH_BIG_X, DASH_NEW_LABEL_Y + 4, 18, 6, 3, uiGold);
    drawText("MỚI CẬP NHẬT", DASH_BIG_X + 28, DASH_NEW_LABEL_Y - 6,
             smallFont, uiGreen);

    {
        char total[64];
        int w = 0;
        int h = 0;

        snprintf(total, sizeof(total), "Tổng: %d game", gameCount);
        TTF_SizeUTF8(smallFont, total, &w, &h);
        drawText(total, SCREEN_W - 40 - w, DASH_NEW_LABEL_Y - 6, smallFont,
                 uiMuted);
    }

    for (int i = 0; i < DASH_NEW_COUNT; i++)
        drawDashNewCard(i, dashRow == 1 && dashNew == i);

    drawFooterBar(false);

    int x = 30;

    x = drawKeyHint(x, "A", "Mở", uiGreen);
    x = drawKeyHint(x, "Y", "Tìm game", uiGreen);
    x = drawKeyHint(x, "−", "Đã tải", uiGreen);
    (void)x;
}

static void dashOpenTile(int k)
{
    if (k < 0 || k >= HOME_TAB_COUNT)
        return;

    switchToTab(k);
}

static void dashOpenNew(int i)
{
    int gi = dashNewGameIndex(i);

    if (gi < 0)
        return;

    selected = gi;
    scrollRow = 0;
    detailFromDash = true;
    currentPage = PAGE_DETAIL;
}

static void dashHandleInput(bool up, bool down, bool left, bool right,
                            u64 buttonsDown)
{
    if (dashRow == 0)
    {
        /* O lon (0) ben trai; o nho 1 2 / 3 4 ben phai */
        if (dashTile == 0)
        {
            if (right)
                dashTile = 1;
            else if (down && dashNewCount() > 0)
            {
                dashRow = 1;
                dashNew = 0;
            }
        }
        else
        {
            int i = dashTile - 1;
            int col = i % 2;
            int row = i / 2;

            if (left)
            {
                if (col == 1)
                    dashTile--;
                else
                    dashTile = 0;
            }
            else if (right && col == 0)
            {
                dashTile++;
            }
            else if (up && row == 1)
            {
                dashTile -= 2;
            }
            else if (down)
            {
                if (row == 0)
                    dashTile += 2;
                else if (dashNewCount() > 0)
                {
                    dashRow = 1;
                    dashNew = col == 0 ? 1 : 2;

                    if (dashNew >= dashNewCount())
                        dashNew = dashNewCount() - 1;
                }
            }
        }
    }
    else
    {
        if (left && dashNew > 0)
            dashNew--;

        if (right && dashNew < dashNewCount() - 1)
            dashNew++;

        if (up)
        {
            dashRow = 0;
            dashTile = dashNew == 0 ? 0 : (dashNew == 1 ? 3 : 4);
        }
    }

    if (buttonsDown & HidNpadButton_A)
    {
        if (dashRow == 0)
            dashOpenTile(dashTile);
        else
            dashOpenNew(dashNew);

        return;
    }

    if (buttonsDown & HidNpadButton_Y)
    {
        switchToTab(0);
        openSearchKeyboard();
        return;
    }

    if (buttonsDown & HidNpadButton_Minus)
    {
        switchToTab(1);
        return;
    }
}

static void dashHandleTap(int tx, int ty)
{
    /* Cham lan 1 = chon, lan 2 = mo */
    if (pointInRect(tx, ty, DASH_BIG_X, DASH_BIG_Y, DASH_BIG_W, DASH_BIG_H))
    {
        if (dashRow == 0 && dashTile == 0)
            dashOpenTile(0);

        dashRow = 0;
        dashTile = 0;
        return;
    }

    for (int k = 1; k < HOME_TAB_COUNT; k++)
    {
        int x = 0;
        int y = 0;

        dashSmallRect(k, &x, &y);

        if (pointInRect(tx, ty, x, y, DASH_SM_W, DASH_SM_H))
        {
            if (dashRow == 0 && dashTile == k)
                dashOpenTile(k);

            dashRow = 0;
            dashTile = k;
            return;
        }
    }

    for (int i = 0; i < dashNewCount(); i++)
    {
        int x = DASH_BIG_X + i * (DASH_NEW_W + DASH_NEW_GAP);

        if (pointInRect(tx, ty, x, DASH_NEW_Y, DASH_NEW_W, DASH_NEW_H))
        {
            if (dashRow == 1 && dashNew == i)
                dashOpenNew(i);

            dashRow = 1;
            dashNew = i;
            return;
        }
    }
}

/* =====================================================
   BAT / TAT VIET HOA TUNG GAME
   Tat = chuyen romfs / exefs cua game tu thu muc mod cua CFW
   (atmosphere/contents/<TitleID>/) sang thu muc rieng cua app
   (STORE_DIR/disabled/<TitleID>/). Bat = chuyen nguoc lai.
   Chi chuyen romfs / exefs nen cheat (cheats/) va mod khac khong bi dong.
   Trang thai nam o vi tri thu muc -> mo lai app van giu nguyen.
   ===================================================== */
#define DISABLED_DIR STORE_DIR "/disabled"

static const char *const kModParts[] = {"romfs", "exefs"};

static bool tidPartExists(const char *base, const char *tid, const char *part)
{
    char p[MAX_PATH_LEN];

    snprintf(p, sizeof(p), "%s/%s/%s", base, tid, part);
    return directoryExists(p);
}

/* 1 = dang bat (co trong thu muc mod), 0 = dang tat, -1 = khong co patch */
static int tidPatchState(const char *tid)
{
    for (size_t k = 0; k < 2; k++)
        if (tidPartExists(extractDirLocal, tid, kModParts[k]))
            return 1;

    for (size_t k = 0; k < 2; k++)
        if (tidPartExists(DISABLED_DIR, tid, kModParts[k]))
            return 0;

    return -1;
}

/* Chuyen romfs/exefs cua 1 Title ID; tra ve true neu thanh cong */
static bool tidSetEnabled(const char *tid, bool on)
{
    const char *fromBase = on ? DISABLED_DIR : extractDirLocal;
    const char *toBase = on ? extractDirLocal : DISABLED_DIR;
    char toDir[MAX_PATH_LEN];
    bool ok = true;

    snprintf(toDir, sizeof(toDir), "%s/%s", toBase, tid);
    makeDirectory(toBase);
    makeDirectory(toDir);

    for (size_t k = 0; k < 2; k++)
    {
        char from[MAX_PATH_LEN];
        char to[MAX_PATH_LEN];

        snprintf(from, sizeof(from), "%s/%s/%s", fromBase, tid, kModParts[k]);
        snprintf(to, sizeof(to), "%s/%s/%s", toBase, tid, kModParts[k]);

        if (!directoryExists(from))
            continue;

        /* Ben dich da co (vd vua cai lai patch moi) -> giu ban o thu muc mod */
        if (directoryExists(to))
        {
            if (on)
            {
                removeDirAndContents(from);
                continue;
            }

            removeDirAndContents(to);
        }

        if (rename(from, to) != 0)
            ok = false;
    }

    /* Don thu muc rong o ben "tat" */
    if (on)
    {
        char d[MAX_PATH_LEN];

        snprintf(d, sizeof(d), "%s/%s", DISABLED_DIR, tid);
        rmdir(d);
    }

    return ok;
}

/* Title ID patch cua 1 game: theo danh sach da cai (installed/<id>.txt),
   khong co thi theo title_id. out = cac Title ID cach nhau '\n' */
static int gamePatchTids(const Game *g, char out[][17], int max)
{
    int n = 0;
    char id[100];
    char marker[MAX_PATH_LEN];
    char line[64];

    makeSafeFolderName(g->id[0] ? g->id : (g->title_id[0] ? g->title_id : g->title),
                       id, sizeof(id));
    snprintf(marker, sizeof(marker), "%s/%s.txt", STORE_DIR "/installed", id);

    FILE *mf = fopen(marker, "rb");

    if (mf)
    {
        while (n < max && fgets(line, sizeof(line), mf))
        {
            line[strcspn(line, "\r\n")] = '\0';

            if (isTitleIdToken(line, strlen(line)))
                snprintf(out[n++], 17, "%s", line);
        }

        fclose(mf);
    }

    for (const char *p = g->title_id; *p && n < max;)
    {
        while (*p && !isxdigit((unsigned char)*p))
            p++;

        const char *e = p;

        while (isxdigit((unsigned char)*e))
            e++;

        if (isTitleIdToken(p, (size_t)(e - p)))
        {
            char t[17];
            bool dup = false;

            for (int i = 0; i < 16; i++)
                t[i] = (char)toupper((unsigned char)p[i]);

            t[16] = '\0';

            for (int i = 0; i < n; i++)
                if (strcasecmp(out[i], t) == 0)
                    dup = true;

            if (!dup)
                snprintf(out[n++], 17, "%s", t);
        }

        p = e;
    }

    return n;
}

/* Trang thai viet hoa cua game: 1 bat, 0 tat, -1 chua cai tren may */
static int gamePatchState(const Game *g)
{
    char tids[4][17];
    int n = gamePatchTids(g, tids, 4);
    int st = -1;

    for (int i = 0; i < n; i++)
    {
        int s = tidPatchState(tids[i]);

        if (s == 1)
            return 1;

        if (s == 0)
            st = 0;
    }

    return st;
}

static bool gameSetPatchEnabled(const Game *g, bool on)
{
    char tids[4][17];
    int n = gamePatchTids(g, tids, 4);
    bool ok = true;

    for (int i = 0; i < n; i++)
        if (tidPatchState(tids[i]) == (on ? 0 : 1))
            ok = tidSetEnabled(tids[i], on) && ok;

    return ok;
}

/* ---- Bang danh sach bat / tat (mo tu Cai Dat) ---- */
typedef struct {
    char tid[17];
    char name[96];
    int state;      /* 1 bat, 0 tat */
} VhItem;

#define VH_MAX 200
#define VH_ROWS 8
#define VH_PW 960
#define VH_ROW_H 52
#define VH_PH (100 + VH_ROWS * VH_ROW_H + 16)
#define VH_PX ((SCREEN_W - VH_PW) / 2)
#define VH_PY ((UI_FOOTER_Y - VH_PH) / 2 + 4)

static VhItem *vhItems = NULL;
static int vhCount = 0;
static int vhSel = 0;
static int vhTop = 0;
static bool vhOpen = false;
static int vhConfirm = -1;        /* dang hoi xoa muc nay (-1 = khong) */
static char vhNotice[200] = "";
static Uint32 vhNoticeUntil = 0;


static void vhAdd(const char *tid, const char *name)
{
    for (int i = 0; i < vhCount; i++)
        if (strcasecmp(vhItems[i].tid, tid) == 0)
            return;

    int st = tidPatchState(tid);

    if (st < 0 || vhCount >= VH_MAX)
        return;

    VhItem *it = &vhItems[vhCount++];

    snprintf(it->tid, sizeof(it->tid), "%s", tid);
    it->state = st;

    if (name && name[0])
        snprintf(it->name, sizeof(it->name), "%s", name);
    else
    {
        u64 v = strtoull(tid, NULL, 16);

        lookupTitleName(v, it->name, sizeof(it->name));
    }
}

static int vhCmp(const void *a, const void *b)
{
    return strcasecmp(((const VhItem *)a)->name, ((const VhItem *)b)->name);
}

/* Gom cac game co patch tren may: game tren kho + game da cai + game dang tat */
static void vhBuild(void)
{
    if (!vhItems)
        vhItems = malloc(sizeof(VhItem) * VH_MAX);

    vhCount = 0;

    if (!vhItems)
        return;

    for (int i = 0; i < gameCount; i++)
    {
        char tids[4][17];
        int n = gamePatchTids(&games[i], tids, 4);

        for (int k = 0; k < n; k++)
            vhAdd(tids[k], games[i].title);
    }

    /* Game dang tat ma khong con tren kho */
    DIR *d = opendir(DISABLED_DIR);

    if (d)
    {
        struct dirent *e;

        while ((e = readdir(d)) != NULL)
            if (isTitleIdToken(e->d_name, strlen(e->d_name)))
                vhAdd(e->d_name, NULL);

        closedir(d);
    }

    qsort(vhItems, vhCount, sizeof(VhItem), vhCmp);

    if (vhSel >= vhCount)
        vhSel = vhCount > 0 ? vhCount - 1 : 0;
}

static void vhCounts(int *on, int *off)
{
    *on = *off = 0;

    for (int i = 0; i < vhCount; i++)
    {
        if (vhItems[i].state == 1)
            (*on)++;
        else
            (*off)++;
    }
}

/*
   Xoa han viet hoa cua 1 Title ID: romfs / exefs trong thu muc mod, ban
   dang tat, ban giai nen o "Da tai" va danh sach da cai cua game. Cheat va
   mod khac trong thu muc Title ID van giu.
*/
static bool tidDeletePatch(const char *tid)
{
    bool ok = true;
    char p[MAX_PATH_LEN];

    for (size_t k = 0; k < 2; k++)
    {
        snprintf(p, sizeof(p), "%s/%s/%s", extractDirLocal, tid, kModParts[k]);

        if (directoryExists(p) && removeDirAndContents(p) != 0)
            ok = false;
    }

    /* Thu muc Title ID rong -> xoa luon (con cheat thi rmdir that bai, giu) */
    snprintf(p, sizeof(p), "%s/%s", extractDirLocal, tid);
    rmdir(p);

    snprintf(p, sizeof(p), "%s/%s", DISABLED_DIR, tid);

    if (directoryExists(p))
        removeDirAndContents(p);

    /* Game tren kho dung Title ID nay: xoa ban o "Da tai" + danh sach da cai */
    for (int i = 0; i < gameCount; i++)
    {
        char tids[4][17];
        int n = gamePatchTids(&games[i], tids, 4);
        bool match = false;

        for (int k = 0; k < n; k++)
            if (strcasecmp(tids[k], tid) == 0)
                match = true;

        if (!match)
            continue;

        char id[100];

        makeSafeFolderName(games[i].id[0] ? games[i].id
                           : (games[i].title_id[0] ? games[i].title_id
                                                   : games[i].title),
                           id, sizeof(id));

        snprintf(p, sizeof(p), "%s/%s", patchDirLocal, id);

        if (directoryExists(p))
            removeDirAndContents(p);

        snprintf(p, sizeof(p), "%s/%s.txt", STORE_DIR "/installed", id);
        remove(p);

        games[i].hasPatch = 0;
    }

    return ok;
}

static void vhDelete(int i)
{
    if (i < 0 || i >= vhCount)
        return;

    char name[96];

    snprintf(name, sizeof(name), "%s", vhItems[i].name);

    bool ok = tidDeletePatch(vhItems[i].tid);

    memmove(&vhItems[i], &vhItems[i + 1], sizeof(VhItem) * (size_t)(vhCount - i - 1));
    vhCount--;

    if (vhSel >= vhCount)
        vhSel = vhCount > 0 ? vhCount - 1 : 0;

    if (vhTop > vhSel)
        vhTop = vhSel;

    snprintf(vhNotice, sizeof(vhNotice), ok ? "Đã xóa việt hóa: %s"
                                            : "Xóa chưa hết việt hóa: %s", name);
    vhNoticeUntil = SDL_GetTicks() + 3500;

    scanExtractedGames();
    refreshGamePatchState();
    vhSummaryDirty = true;
}

static void vhToggle(int i)
{
    if (i < 0 || i >= vhCount)
        return;

    bool on = vhItems[i].state != 1;

    if (tidSetEnabled(vhItems[i].tid, on))
        vhItems[i].state = on ? 1 : 0;
    else
        vhItems[i].state = tidPatchState(vhItems[i].tid);
}

static void vhOpenList(void)
{
    vhConfirm = -1;
    vhBuild();
    vhSel = 0;
    vhTop = 0;
    vhOpen = true;
}

static void vhHandleInput(bool up, bool down, bool left, bool right,
                          u64 buttonsDown)
{
    /* Hop hoi xoa */
    if (vhConfirm >= 0)
    {
        if (buttonsDown & HidNpadButton_A)
        {
            vhDelete(vhConfirm);
            vhConfirm = -1;
        }
        else if (buttonsDown & (HidNpadButton_B | HidNpadButton_X))
        {
            vhConfirm = -1;
        }

        return;
    }

    if ((buttonsDown & HidNpadButton_X) && vhSel >= 0 && vhSel < vhCount)
    {
        vhConfirm = vhSel;
        return;
    }

    if (up && vhSel > 0)
        vhSel--;

    if (down && vhSel < vhCount - 1)
        vhSel++;

    if (left)
        vhSel = vhSel > VH_ROWS ? vhSel - VH_ROWS : 0;

    if (right && vhCount > 0)
        vhSel = vhSel + VH_ROWS < vhCount ? vhSel + VH_ROWS : vhCount - 1;

    if (vhSel < vhTop)
        vhTop = vhSel;

    if (vhSel >= vhTop + VH_ROWS)
        vhTop = vhSel - VH_ROWS + 1;

    if (buttonsDown & HidNpadButton_B)
    {
        vhOpen = false;
        vhSummaryDirty = true;
    }
    else if (buttonsDown & HidNpadButton_A)
        vhToggle(vhSel);
}

#define VH_CF_W 640
#define VH_CF_H 250
#define VH_CF_X ((SCREEN_W - VH_CF_W) / 2)
#define VH_CF_Y ((SCREEN_H - VH_CF_H) / 2)

static void vhTap(int tx, int ty)
{
    if (vhConfirm >= 0)
    {
        int by = VH_CF_Y + VH_CF_H - 74;

        if (pointInRect(tx, ty, VH_CF_X + VH_CF_W / 2 + 10, by, 240, 52))
            vhDelete(vhConfirm);

        vhConfirm = -1;
        return;
    }

    /* Nut xoa (thung rac) o moi dong */
    {
        int ly0 = VH_PY + 100;

        if (ty >= ly0 && ty < ly0 + VH_ROWS * VH_ROW_H &&
            tx >= VH_PX + VH_PW - 200 && tx < VH_PX + VH_PW - 150 &&
            pointInRect(tx, ty, VH_PX, VH_PY, VH_PW, VH_PH))
        {
            int i = vhTop + (ty - ly0) / VH_ROW_H;

            if (i < vhCount)
            {
                vhSel = i;
                vhConfirm = i;
            }

            return;
        }
    }

    if (!pointInRect(tx, ty, VH_PX, VH_PY, VH_PW, VH_PH))
    {
        vhOpen = false;
        vhSummaryDirty = true;
        return;
    }

    int ly = VH_PY + 100;

    if (ty >= ly && ty < ly + VH_ROWS * VH_ROW_H)
    {
        int i = vhTop + (ty - ly) / VH_ROW_H;

        if (i < vhCount)
        {
            vhSel = i;

            /* Cham vao cong tac (ben phai) = bat / tat ngay */
            if (tx > VH_PX + VH_PW - 120)
                vhToggle(i);
            else if (i == vhSel)
                vhToggle(i);
        }
    }
}

static void drawToggle(int x, int y, bool on);

static void drawVhList(void)
{
    if (!vhOpen)
        return;

    fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){0, 0, 0, 120});
    fillRound(VH_PX, VH_PY, VH_PW, VH_PH, 20, uiLine);
    fillRound(VH_PX + 1, VH_PY + 1, VH_PW - 2, VH_PH - 2, 19, uiCardBg);

    drawText("Bật / tắt việt hóa", VH_PX + 26, VH_PY + 16, font, uiInk);

    int on = 0;
    int off = 0;
    char sub[160];

    vhCounts(&on, &off);
    snprintf(sub, sizeof(sub),
             "%d game đang bật, %d game đang tắt. Tắt = chơi bản gốc, bật lại lúc nào cũng được.",
             on, off);
    drawTextFit(sub, VH_PX + 26, VH_PY + 56, VH_PW - 52, smallFont, uiMuted);

    int ly = VH_PY + 100;

    if (vhCount == 0)
    {
        drawCenteredText("Chưa có game nào cài việt hóa trên máy", SCREEN_W / 2,
                         ly + 120, smallFont, uiMuted);
    }

    for (int r = 0; r < VH_ROWS; r++)
    {
        int i = vhTop + r;

        if (i >= vhCount)
            break;

        int ry = ly + r * VH_ROW_H;
        bool sel = (i == vhSel);
        const VhItem *it = &vhItems[i];

        if (sel)
        {
            fillRound(VH_PX + 14, ry, VH_PW - 28, VH_ROW_H - 4, 12, uiGreen);
            fillRound(VH_PX + 16, ry + 2, VH_PW - 32, VH_ROW_H - 8, 10, uiSelBg);
        }

        int tw = 0;
        int th = 0;

        TTF_SizeUTF8(smallFont, it->tid, &tw, &th);

        drawTextFit(it->name, VH_PX + 32, ry + 12, VH_PW - 320 - tw, smallFont,
                    it->state == 1 ? uiInk : uiMuted);
        drawText(it->tid, VH_PX + VH_PW - 210 - tw, ry + 12, smallFont, uiMuted);

        /* Nut xoa: thung rac nho */
        {
            int bx = VH_PX + VH_PW - 192;
            int by = ry + 7;
            SDL_Color rc = sel ? uiRed : (SDL_Color){205, 150, 150, 255};

            fillRound(bx, by, 34, 34, 10, sel ? (SDL_Color){252, 228, 228, 255}
                                              : uiPanel);
            fillRect(bx + 9, by + 9, 16, 3, rc);
            fillRect(bx + 14, by + 6, 6, 3, rc);
            fillRound(bx + 11, by + 13, 12, 14, 2, rc);
        }

        drawToggle(VH_PX + VH_PW - 100, ry + 7, it->state == 1);
    }

    if (vhCount > VH_ROWS)
    {
        char pg[32];

        snprintf(pg, sizeof(pg), "%d / %d", vhSel + 1, vhCount);
        drawText(pg, VH_PX + VH_PW - 120, VH_PY + 20, smallFont, uiMuted);
    }

    /* Thong bao sau khi xoa */
    if (vhNotice[0] && SDL_GetTicks() < vhNoticeUntil)
    {
        int nw = 0;
        int nh = 0;

        TTF_SizeUTF8(smallFont, vhNotice, &nw, &nh);

        if (nw > VH_PW - 80)
            nw = VH_PW - 80;

        int bx = VH_PX + (VH_PW - nw) / 2 - 20;

        fillRound(bx, VH_PY + VH_PH - 50, nw + 40, 38, 19, uiOk);
        drawTextFit(vhNotice, bx + 20, VH_PY + VH_PH - 43, nw, smallFont, whiteColor);
    }

    /* Hop hoi xoa */
    if (vhConfirm >= 0 && vhConfirm < vhCount)
    {
        const VhItem *it = &vhItems[vhConfirm];
        char line[200];

        fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){0, 0, 0, 110});
        fillRound(VH_CF_X, VH_CF_Y, VH_CF_W, VH_CF_H, 18, uiLine);
        fillRound(VH_CF_X + 1, VH_CF_Y + 1, VH_CF_W - 2, VH_CF_H - 2, 17, uiCardBg);

        drawCenteredText("Xóa việt hóa?", SCREEN_W / 2, VH_CF_Y + 20, font, uiRed);
        snprintf(line, sizeof(line), "%s", it->name);
        drawCenteredText(line, SCREEN_W / 2, VH_CF_Y + 66, smallFont, uiInk);
        drawCenteredText("Xóa bản việt hóa khỏi máy, game về bản gốc.",
                         SCREEN_W / 2, VH_CF_Y + 102, smallFont, uiMuted);
        drawCenteredText("Cheat và mod khác của game vẫn giữ.", SCREEN_W / 2,
                         VH_CF_Y + 132, smallFont, uiMuted);

        int by = VH_CF_Y + VH_CF_H - 74;

        fillRound(VH_CF_X + VH_CF_W / 2 - 250, by, 240, 52, 22, uiPanel);
        drawCenteredText("B  Không xóa", VH_CF_X + VH_CF_W / 2 - 130, by + 13,
                         smallFont, uiInk);
        fillRound(VH_CF_X + VH_CF_W / 2 + 10, by, 240, 52, 22, uiRed);
        drawCenteredText("A  Xóa", VH_CF_X + VH_CF_W / 2 + 130, by + 13, smallFont,
                         whiteColor);
    }

    footerHintCount = 0;

    int hx = VH_PX + 26;

    if (vhConfirm >= 0)
    {
        hx = drawKeyHint(hx, "A", "Xóa", uiRed);
        hx = drawKeyHint(hx, "B", "Không xóa", (SDL_Color){70, 110, 170, 255});
    }
    else
    {
        hx = drawKeyHint(hx, "A", "Bật / Tắt", uiGreen);
        hx = drawKeyHint(hx, "X", "Xóa việt hóa", uiRed);
        hx = drawKeyHint(hx, "B", "Đóng", (SDL_Color){70, 110, 170, 255});
    }

    (void)hx;
}

/* Hop ghi chu day du (mo ta Release dai) */
static void drawNotePopup(const Game *g)
{
    const int pw = 1060;
    const int ph = 600;
    const int px = (SCREEN_W - pw) / 2;
    const int py = (SCREEN_H - ph) / 2 - 10;
    const SDL_Color amber = {200, 110, 30, 255};

    fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){0, 0, 0, 130});
    fillRound(px, py, pw, ph, 20, uiLine);
    fillRound(px + 1, py + 1, pw - 2, ph - 2, 19, uiCardBg);
    fillRound(px + 1, py + 1, pw - 2, 70, 19, amber);
    fillRect(px + 1, py + 40, pw - 2, 31, amber);

    drawText("Ghi chú / Yêu cầu", px + 28, py + 18, font, whiteColor);

    int tw = 0;
    int th = 0;

    TTF_SizeUTF8(smallFont, g->title, &tw, &th);

    if (tw > 480)
        tw = 480;

    drawTextFit(g->title, px + pw - 28 - tw, py + 24, tw, smallFont,
                (SDL_Color){255, 236, 214, 255});

    drawWrappedText(g->requirement, px + 32, py + 92, pw - 64, 29, 16,
                    smallFont, uiInk);

    footerHintCount = 0;

    int hx = px + 28;

    hx = drawKeyHint(hx, "B", "Đóng", uiMuted);
    (void)hx;
}

static void drawDetailPage(void)
{
    /* Dung chung khung voi trang chu: header kem + thanh tab */
    drawTabFrame(0);

    if (selected < 0 || selected >= gameCount)
    {
        drawFooterBar(false);
        drawKeyHint(30, "B", "Quay lại", uiMuted);
        return;
    }

    Game *game = &games[selected];
    bool busyAny = SDL_AtomicGet(&patchBusy) != 0;
    bool busy = isDownloadingGame(game);          /* dang tai CHINH game nay */
    bool paused = !busyAny && gameHasPartial(game);
    int queuePos;

    {
        char qid[100];

        gameStoreId(game, qid, sizeof(qid));
        queuePos = dlQueueFind(qid);
    }

    /* ---- Khung the lon (giong the game o trang chu) ---- */
    const int px = 30;
    const int py = 114;
    const int pw = SCREEN_W - 60;
    const int ph = UI_FOOTER_Y - 12 - py;      /* 114 .. 664 */

    fillRound(px + 1, py + 3, pw, ph, 16, uiLine);
    fillRound(px, py, pw, ph, 16, uiLine);
    fillRound(px + 1, py + 1, pw - 2, ph - 2, 15, uiCardBg);

    /* ---- Anh bia doc ben trai ---- */
    const int cx = px + 20;
    const int cy = py + 20;
    const int cw = 320;
    const int ch = ph - 40;                    /* 510 */

    drawCoverFill(game, cx, cy, cw, ch);

    if (game->genre[0])
    {
        int gw = 0;
        int gh = 0;

        TTF_SizeUTF8(smallFont, game->genre, &gw, &gh);

        if (gw > cw - 40)
            gw = cw - 40;

        fillRound(cx + 10, cy + ch - 38, gw + 20, 28, 14,
                  (SDL_Color){0, 0, 0, 150});
        drawTextFit(game->genre, cx + 20, cy + ch - 34, gw,
                    smallFont, whiteColor);
    }

    /* ---- Cot thong tin ben phai ---- */
    const int tx = cx + cw + 30;               /* 400 */
    const int tw = px + pw - 24 - tx;          /* ~826 */
    int y = py + 22;

    /* Ten game: toi da 2 dong, dong sau tu day xuong theo so dong that */
    {
        int lines = drawWrappedText(game->title, tx, y, tw, 34, 2,
                                    font, uiInk);

        if (lines < 1)
            lines = 1;

        y += lines * 34 + 10;
    }

    /* Nhan trang thai + dung luong */
    {
        int x = tx;
        const char *badge =
            game->hasPatch ? "Đã tải" :
            (game->patch_url[0] ? "Sẵn sàng" : "Sắp có");

        x = drawDetailPill(x, y, badge,
                           game->hasPatch ? uiGreenDark : uiGreen,
                           whiteColor);

        x = drawDetailPill(x, y, gameStatusText(game),
                           uiPanel,
                           game->hasPatch ? uiGreenDark : uiMuted);

        if (game->patchSize > 0)
        {
            char sizeStr[32];

            formatDataSize(sizeStr, sizeof(sizeStr),
                           (int)(game->patchSize / 1024));
            x = drawDetailPill(x, y, sizeStr, uiPanel, uiInk);
        }

        /* Nhieu ban patch: nhan xanh "Moi nhat: v1.3.0" */
        {
            char nv[40];
            char pill[64];

            if (patchNewestIndex(game, nv, sizeof(nv)) >= 0)
            {
                if (nv[0])
                    snprintf(pill, sizeof(pill), "Mới nhất: %s", nv);
                else
                    snprintf(pill, sizeof(pill), "Có bản mới nhất");

                x = drawDetailPill(x, y, pill, uiOk, whiteColor);
            }
        }

        (void)x;
        y += 30 + 18;
    }

    /* Thong tin chi tiet, moi dong cach nhau 30px */
    {
        char value[128];

        if (game->patchOptCount > 0)
        {
            /* Liet ke tat ca phien ban co patch (tu GitHub Release) */
            char all[1024] = "";
            int newestIdx = patchNewestIndex(game, NULL, 0);

            for (int i = 0; i < game->patchOptCount; i++)
            {
                if (i > 0)
                    strncat(all, "   |   ", sizeof(all) - strlen(all) - 1);

                strncat(all, game->patchOpts[i].label,
                        sizeof(all) - strlen(all) - 1);

                if (i == newestIdx &&
                    !strstr(game->patchOpts[i].label, LATEST_LABEL))
                    strncat(all, " (mới nhất)", sizeof(all) - strlen(all) - 1);

                if (game->patchOpts[i].dlc[0])
                {
                    strncat(all, " (cần ", sizeof(all) - strlen(all) - 1);
                    strncat(all, game->patchOpts[i].dlc,
                            sizeof(all) - strlen(all) - 1);
                    strncat(all, ")", sizeof(all) - strlen(all) - 1);
                }
            }

            const char *lbl = "Phiên bản hỗ trợ:";
            int lw = 0;
            int lh = 0;

            TTF_SizeUTF8(smallFont, lbl, &lw, &lh);
            drawText(lbl, tx, y, smallFont, uiMuted);

            int lines = drawWrappedText(all, tx + lw + 8, y,
                                        tw - lw - 8, 26, 2,
                                        smallFont, uiInk);

            if (lines < 1)
                lines = 1;

            y += lines * 26 + 4;
        }
        else
        {
            formatVersionValue(game, value, sizeof(value));
            drawDetailInfoRow(tx, y, tw, "Phiên bản hỗ trợ:", value, uiInk);
            y += 30;
        }

        if (game->title_id[0])
        {
            drawDetailInfoRow(tx, y, tw, "Title ID:", game->title_id, uiInk);
            y += 30;
        }

        if (game->author[0])
        {
            drawDetailInfoRow(tx, y, tw, "Tác giả việt hóa:", game->author,
                              uiGreenDark);
            y += 30;
        }

        if (game->requirement[0])
        {
            /* Ghi chu dai: hien 2 dong, bam Y (hoac cham) de xem day du */
            const char *lbl = "Yêu cầu:";
            int lw = 0;
            int lh = 0;
            int fullW = 0;

            TTF_SizeUTF8(smallFont, lbl, &lw, &lh);
            TTF_SizeUTF8(smallFont, game->requirement, &fullW, &lh);
            drawText(lbl, tx, y, smallFont, uiMuted);

            int availW = tw - lw - 8;

            noteIsLong = fullW > availW * 2 - 60;
            noteRowY = y;

            int lines = drawWrappedText(game->requirement, tx + lw + 8, y,
                                        availW, 26, 2, smallFont,
                                        (SDL_Color){200, 110, 30, 255});

            if (lines < 1)
                lines = 1;

            y += lines * 26 + 4;

            if (noteIsLong)
            {
                fillRound(tx + lw + 8, y, 210, 28, 14, (SDL_Color){252, 236, 214, 255});
                fillRound(tx + lw + 14, y + 3, 22, 22, 11, (SDL_Color){200, 110, 30, 255});
                drawCenteredText("Y", tx + lw + 25, y + 3, smallFont, whiteColor);
                drawText("Xem ghi chú đầy đủ", tx + lw + 44, y + 3, smallFont,
                         (SDL_Color){200, 110, 30, 255});
                y += 34;
            }
        }
        else if (game->patchOptCount == 1 && game->patchOpts[0].dlc[0])
        {
            char need[96];

            snprintf(need, sizeof(need), "Cần %s", game->patchOpts[0].dlc);
            drawDetailInfoRow(tx, y, tw, "Yêu cầu:", need,
                              (SDL_Color){200, 110, 30, 255});
            y += 30;
        }

        /* Bat / tat viet hoa cua game nay (khi da cai tren may) */
        {
            static int cacheSel = -1;
            static Uint32 cacheTick = 0;
            static int cacheState = -1;

            if (cacheSel != selected || SDL_GetTicks() - cacheTick > 1500 ||
                detailToggleDirty)
            {
                cacheSel = selected;
                cacheTick = SDL_GetTicks();
                cacheState = gamePatchState(game);
                detailToggleDirty = false;
            }

            detailToggleState = cacheState;
            detailToggleY = -1;

            if (cacheState >= 0)
            {
                const char *lbl = "Việt hóa trên máy:";
                int lw = 0;
                int lh = 0;

                TTF_SizeUTF8(smallFont, lbl, &lw, &lh);
                drawText(lbl, tx, y + 4, smallFont, uiMuted);
                drawToggle(tx + lw + 12, y, cacheState == 1);
                drawText(cacheState == 1 ? "Đang bật" : "Đang tắt (chơi bản gốc)",
                         tx + lw + 86, y + 4, smallFont,
                         cacheState == 1 ? uiOk : uiMuted);

                detailToggleX = tx + lw + 12;
                detailToggleY = y;
                y += 42;
            }
        }

        if (game->cover[0] && game->coverState < 0)
        {
            const char *fileName = strrchr(game->cover, '/');
            char hint[256];

            fileName = fileName ? fileName + 1 : game->cover;

            if (game->coverErrHttp == 404)
                snprintf(hint, sizeof(hint),
                         "Lỗi 404: chưa có file %s trên GitHub", fileName);
            else
                snprintf(hint, sizeof(hint),
                         "Không tải được (%s)", fileName);

            drawDetailInfoRow(tx, y, tw, "Ảnh bìa:", hint, uiRed);
            y += 30;
        }
    }

    /* Vung thao tac luon nam o day khung -> mo ta khong bao gio de len */
    const int actionY = py + ph - 128;         /* 536 */

    /* Mo ta game */
    y += 8;
    fillRect(tx, y, tw, 1, uiLine);
    y += 14;

    drawText("Thông tin game", tx, y, font, uiGreenDark);
    y += 38;

    {
        const char *desc = game->description_vi[0]
            ? game->description_vi
            : game->description;

        if (!desc || !desc[0])
            desc = "Chưa có mô tả.";

        const int lineH = 26;
        int maxLines = (actionY - 14 - y) / lineH;

        if (maxLines > 0)
            drawWrappedText(desc, tx, y, tw, lineH, maxLines,
                            smallFont, uiInk);
    }

    /* ---- Vung thao tac ---- */
    fillRect(tx, actionY, tw, 1, uiLine);

    if (busy)
    {
        drawDetailProgress(tx, actionY + 16, tw);

        /* Nut Tam dung (A) / Huy tai (X) */
        const char *pt = patchCancel ? "Đang dừng..." : "Tạm dừng";
        int w1 = 0;
        int w2 = 0;
        int hh = 0;

        TTF_SizeUTF8(smallFont, pt, &w1, &hh);
        TTF_SizeUTF8(smallFont, "Hủy tải", &w2, &hh);

        int b2x = tx + tw - (w2 + 52);
        int b1x = b2x - 12 - (w1 + 52);
        int by = actionY + 90;

        fillRound(b1x, by, w1 + 52, 36, 18, (SDL_Color){214, 140, 40, 255});
        fillRound(b1x + 6, by + 6, 24, 24, 12, whiteColor);
        drawCenteredText("A", b1x + 18, by + 7, smallFont,
                         (SDL_Color){214, 140, 40, 255});
        drawText(pt, b1x + 38, by + 7, smallFont, whiteColor);

        fillRound(b2x, by, w2 + 52, 36, 18, uiRed);
        fillRound(b2x + 6, by + 6, 24, 24, 12, whiteColor);
        drawCenteredText("X", b2x + 18, by + 7, smallFont, uiRed);
        drawText("Hủy tải", b2x + 38, by + 7, smallFont, whiteColor);

        detailBtnPauseX = b1x;
        detailBtnCancelX = b2x;
        detailBtnY = by;

        drawTextFit(patchMessage, tx, actionY + 98, b1x - tx - 16, smallFont,
                    uiMuted);
    }
    else
    {
        const char *actionText;
        SDL_Color actionColor;

        bool many = game->patchOptCount > 1;

        detailBtnY = -1;

        static char other[200];

        if (queuePos >= 0)
        {
            snprintf(other, sizeof(other), "Đang chờ tải (thứ %d)", queuePos + 1);
            actionText = other;
            actionColor = (SDL_Color){70, 110, 170, 255};
        }
        else if (busyAny && game->patch_url[0])
        {
            actionText = many ? "Chọn phiên bản, thêm vào hàng chờ"
                              : "Thêm vào hàng chờ tải";
            actionColor = (SDL_Color){70, 110, 170, 255};
        }
        else if (paused)
        {
            actionText = "Tải tiếp (đã tạm dừng)";
            actionColor = (SDL_Color){214, 140, 40, 255};
        }
        else if (game->hasPatch)
        {
            actionText = many ? "Tải lại patch (chọn phiên bản)"
                              : "Tải lại patch (đã có trên thẻ SD)";
            actionColor = uiPurple;
        }
        else if (game->patch_url[0])
        {
            actionText = many ? "Chọn phiên bản và tải patch"
                              : "Tải và giải nén patch";
            actionColor = uiGreenDark;
        }
        else
        {
            actionText = "Game này chưa có link patch";
            actionColor = uiMuted;
        }

        /* Nut lon co phim A */
        int aw = 0;
        int ah = 0;

        TTF_SizeUTF8(font, actionText, &aw, &ah);

        int bw = aw + 90;

        if (bw > tw)
            bw = tw;

        fillRound(tx, actionY + 18, bw, 50, 25, actionColor);
        fillRound(tx + 10, actionY + 27, 32, 32, 16, whiteColor);
        drawCenteredText("A", tx + 26, actionY + 33, smallFont, actionColor);
        drawTextFit(actionText, tx + 56, actionY + 29, bw - 72,
                    font, whiteColor);

        if (paused || queuePos >= 0)
        {
            /* Huy phan tai do / bo khoi hang cho (X) */
            const char *xt = queuePos >= 0 ? "Bỏ khỏi hàng chờ" : "Hủy tải";
            int w2 = 0;
            int hh = 0;

            TTF_SizeUTF8(smallFont, xt, &w2, &hh);

            int b2x = tx + tw - (w2 + 52);
            int by = actionY + 25;

            fillRound(b2x, by, w2 + 52, 36, 18, uiRed);
            fillRound(b2x + 6, by + 6, 24, 24, 12, whiteColor);
            drawCenteredText("X", b2x + 18, by + 7, smallFont, uiRed);
            drawText(xt, b2x + 38, by + 7, smallFont, whiteColor);

            detailBtnPauseX = -1;
            detailBtnCancelX = b2x;
            detailBtnY = by;
        }

        char waitMsg[260];

        if (queuePos >= 0)
            snprintf(waitMsg, sizeof(waitMsg), "Tự tải sau khi %s tải xong",
                     queuePos == 0 ? patchGameTitle : "các game trước trong hàng chờ");
        else if (busyAny)
            snprintf(waitMsg, sizeof(waitMsg), "Đang tải %s - game này sẽ tải sau",
                     patchGameTitle);
        else
            snprintf(waitMsg, sizeof(waitMsg), "%s", patchMessage);

        if (!busyAny && queuePos >= 0)
            snprintf(waitMsg, sizeof(waitMsg),
                     "Hàng chờ đang dừng - tải tiếp game đã tạm dừng, hoặc bấm A tải ngay");

        drawTextFit(waitMsg, tx, actionY + 88, tw, smallFont, uiMuted);
    }

    /* ---- Thanh phim tat duoi cung (giong trang chu) ---- */
    drawFooterBar(false);

    {
        int x = 30;

        if (busy)
        {
            x = drawKeyHint(x, "A", "Tạm dừng", (SDL_Color){214, 140, 40, 255});
            x = drawKeyHint(x, "X", "Hủy tải", uiRed);
        }
        else if (queuePos >= 0)
        {
            if (!busyAny)
                x = drawKeyHint(x, "A", "Tải ngay", uiGreen);

            x = drawKeyHint(x, "X", "Bỏ khỏi hàng chờ", uiRed);
        }
        else if (busyAny)
        {
            if (game->patch_url[0])
                x = drawKeyHint(x, "A", "Thêm vào hàng chờ", uiGreen);
        }
        else
        {
            x = drawKeyHint(x, "A",
                            paused ? "Tải tiếp" :
                            game->hasPatch ? "Tải lại" :
                            (game->patch_url[0] ? "Tải patch" : "Chưa có patch"),
                            uiGreen);

            if (paused)
                x = drawKeyHint(x, "X", "Hủy tải", uiRed);
        }

        x = drawKeyHint(x, "B", busyAny ? "Quay lại (vẫn tải)" : "Quay lại",
                        uiMuted);

        if (noteIsLong && game->requirement[0])
            x = drawKeyHint(x, "Y", "Ghi chú", (SDL_Color){200, 110, 30, 255});

        if (detailToggleState >= 0 && !busy)
            x = drawKeyHint(x, "ZR", detailToggleState == 1 ? "Tắt việt hóa"
                                                           : "Bật việt hóa",
                            uiOk);

        (void)x;
    }

    if (!game->requirement[0])
        noteIsLong = false;

    if (detailPickOpen && !busy)
        drawDetailPicker(game);
    else
        detailPickOpen = false;

    if (noteOpen && game->requirement[0])
        drawNotePopup(game);
    else
        noteOpen = false;
}

/* Cham man hinh o trang chi tiet: bang chon phien ban + nut tai */
static void detailHandleTap(int tx, int ty)
{
    if (selected < 0 || selected >= gameCount)
        return;

    Game *g = &games[selected];

    if (noteOpen)
    {
        noteOpen = false;
        return;
    }

    /* Cham cong tac bat / tat viet hoa */
    if (!detailPickOpen && detailToggleY >= 0 && detailToggleState >= 0 &&
        pointInRect(tx, ty, detailToggleX - 10, detailToggleY - 6, 330, 46) &&
        !isDownloadingGame(g))
    {
        bool on = detailToggleState != 1;

        gameSetPatchEnabled(g, on);
        setPatchMessage(on ? "Đã bật việt hóa - mở game là có tiếng Việt"
                           : "Đã tắt việt hóa - mở game sẽ là bản gốc");
        detailToggleDirty = true;
        return;
    }

    /* Cham vao dong "Yeu cau" dai -> mo hop ghi chu */
    if (!detailPickOpen && noteIsLong && noteRowY >= 0 &&
        ty >= noteRowY && ty < noteRowY + 90 && tx > SCREEN_W / 2 - 200)
    {
        noteOpen = true;
        return;
    }

    if (detailPickOpen)
    {
        int x, y, w, h;
        int n = g->patchOptCount;

        detailPickGeom(n, &x, &y, &w, &h);

        if (!pointInRect(tx, ty, x, y, w, h))
        {
            detailPickOpen = false;
            return;
        }

        int listY = y + 96;

        if (ty >= listY && ty < listY + PICK_VISIBLE * PICK_ITEM_H)
        {
            int i = detailPickTop + (ty - listY) / PICK_ITEM_H;

            if (i >= 0 && i < n)
            {
                if (i == detailPickIndex)
                    detailPickChoose(g, i);
                else
                    detailPickIndex = i;
            }
        }

        return;
    }

    /* Nut tai lon (vung thao tac o day khung) */
    const int py = 114;
    const int ph = UI_FOOTER_Y - 12 - py;
    const int actionY = py + ph - 128;
    const int bx = 30 + 20 + 320 + 30;

    /* Nut Tam dung / Huy tai */
    if (detailBtnY >= 0 && ty >= detailBtnY && ty < detailBtnY + 36)
    {
        if (detailBtnCancelX >= 0 && tx >= detailBtnCancelX &&
            tx < detailBtnCancelX + 150)
        {
            char qid[100];

            gameStoreId(g, qid, sizeof(qid));

            if (isDownloadingGame(g))
            {
                patchDiscard = true;
                patchCancel = true;
            }
            else if (dlQueueFind(qid) >= 0)
            {
                dlQueueRemove(dlQueueFind(qid));
                setPatchMessage("Đã bỏ khỏi hàng chờ");
            }
            else if (gameHasPartial(g))
            {
                char id[100];

                gameStoreId(g, id, sizeof(id));
                deletePartialFiles(id);
                setPatchMessage("Đã hủy tải và xóa phần tải dở");
            }

            return;
        }

        if (detailBtnPauseX >= 0 && tx >= detailBtnPauseX &&
            tx < detailBtnPauseX + 170 && isDownloadingGame(g))
        {
            patchCancel = true;
            return;
        }
    }

    if (!isDownloadingGame(g) &&
        pointInRect(tx, ty, bx, actionY + 18, SCREEN_W - 54 - bx, 50))
    {
        if (g->patchOptCount > 1)
            detailPickOpenFor(g);
        else
            startPatchDownload();
    }
}

// ------------------------------------------------------------
// EXTRACTED GAMES PAGE
// ------------------------------------------------------------

/* =====================================================
   TRANG HUONG DAN (tab 3)
   ===================================================== */

static void drawGuidePage(void)
{
    drawTabFrame(3);

    /* Tai xong (hoac loi) thi dung dong chu 1 lan */
    if (!guideBuilt && SDL_AtomicGet(&guideDone))
    {
        if (SDL_AtomicGet(&guideStatus) == 1)
            guideBuild(guideBuffer);
        else
            guideBuild(kGuideDefault);

        guideBuilt = true;
    }

    fillRound(30, 112, 1196, 556, 16, uiLine);
    fillRound(31, 113, 1194, 554, 15, uiCardBg);

    if (!guideBuilt)
    {
        drawCenteredText(
            "Đang tải hướng dẫn từ GitHub...",
            SCREEN_W / 2, 370, font, uiMuted
        );
    }
    else
    {
        SDL_Rect clip = {40, 120, 1176, 540};

        SDL_RenderSetClipRect(renderer, &clip);

        int y = 128 - guideScroll;

        for (int i = 0; i < guideLineCount; i++)
        {
            GuideLine *line = &guideLines[i];
            int h = guideLineHeight(line->style);

            if (line->style != 3 && y + h > 120 && y < 660)
            {
                if (line->style == 1)
                    drawText(line->text, 56, y + 4, font, uiInk);
                else if (line->style == 2)
                    drawText(line->text, 56, y + 4, midFont, uiGreenDark);
                else
                    drawText(line->text, 56, y + 2, smallFont, uiInk);
            }

            y += h;
        }

        SDL_RenderSetClipRect(renderer, NULL);

        int maxScroll = guideMaxScroll();

        if (maxScroll > 0)
        {
            int trackY = 120;
            int trackH = 540;
            int thumbH = trackH * GUIDE_VIEW_H / (guideTotalH + 28);

            if (thumbH < 36)
                thumbH = 36;

            if (thumbH > trackH)
                thumbH = trackH;

            int thumbY = trackY +
                (trackH - thumbH) * guideScroll / maxScroll;

            fillRound(1240, trackY, 6, trackH, 3, uiLine);
            fillRound(1240, thumbY, 6, thumbH, 3, uiGreen);
        }
    }

    drawFooterBar(false);

    int x = 30;

    x = drawKeyHint(x, "D-pad", "Cuộn", uiGreen);
    x = drawKeyHint(x, "B", "Trang chủ", (SDL_Color){70, 110, 170, 255});

    (void)x;
}

/* =====================================================
   TRANG DA TAI (tab 2)
   ===================================================== */

/* =====================================================
   TRANG DA TAI = QUAN LY FILE (kieu DBI)
   Duyet ca the SD, chon nhieu muc, copy / cat / dan / xoa /
   doi ten / tao thu muc, co thanh tien trinh.
   ===================================================== */

#define FM_TAB_X 30
#define FM_TAB_W 130
#define FM_PATH_X (FM_TAB_X + 2 * FM_TAB_W + 8 + 12)
#define FM_ROWS 10
#define FM_ROW_H 44
#define FM_ROW_PITCH 48
#define FM_LIST_Y 156
#define FM_CLIP_MAX 128
#define FM_MENU_MAX 12

enum {
    FM_CMD_COPY = 1,
    FM_CMD_CUT,
    FM_CMD_PASTE,
    FM_CMD_DELETE,
    FM_CMD_RENAME,
    FM_CMD_NEWDIR,
    FM_CMD_SELALL,
    FM_CMD_SELNONE,
    FM_CMD_EXTRACT,
    FM_CMD_ROOT,
    FM_CMD_COPYNAME,     /* sao chep ten muc dang chon */
    FM_CMD_PASTENAME,    /* doi ten muc dang chon thanh ten da chep */
    FM_CMD_TIDNAME       /* doi ten thanh Title ID cua game tren may */
};

/* Danh sach game da cai tren may (de doi ten thu muc patch theo Title ID) */
#define FM_APP_MAX 400
#define FM_APP_ROWS 9

typedef struct {
    u64 tid;
    char name[96];
} FmApp;

static FmApp *fmApps = NULL;
static int fmAppCount = 0;
static int fmAppSel = 0;
static int fmAppTop = 0;

/* Ten da chep (de dan khi doi ten muc khac) */
static char fmNameClip[256] = "";

typedef struct {
    int id;
    char label[96];
} FmMenuItem;

static char fmMessage[220] = "";

static char fmClip[FM_CLIP_MAX][MAX_PATH_LEN];
static int fmClipCount = 0;
static int fmClipMode = 0;           /* 0 trong, 1 copy, 2 cat */

static FmMenuItem fmMenu[FM_MENU_MAX];
static int fmMenuCount = 0;
static int fmMenuSel = 0;

static bool fmBusy = false;
static bool fmCancel = false;
static char fmBusyTitle[64] = "";
static char fmBusyName[256] = "";
static long long fmBusyDone = 0;
static long long fmBusyTotal = 0;
static int fmBusyIndex = 0;
static int fmBusyCount = 0;
static Uint32 fmLastPump = 0;

static void drawExtractedPage(void);

static void fmSetMessage(const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vsnprintf(fmMessage, sizeof(fmMessage), format, args);
    va_end(args);
}

static bool fmJoin(char *out, size_t size, const char *dir, const char *name)
{
    size_t len = strlen(dir);

    int n = snprintf(out, size, "%s%s%s", dir,
                     (len > 0 && dir[len - 1] == '/') ? "" : "/", name);

    return n >= 0 && (size_t)n < size;
}

static bool fmPathExists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

/* Thu muc cha cua mot duong dan ("sdmc:/a/b" -> "sdmc:/a", "sdmc:/a" -> "sdmc:/") */
static void fmParentOf(const char *path, char *out, size_t size)
{
    snprintf(out, size, "%s", path);

    size_t len = strlen(out);

    while (len > 0 && out[len - 1] == '/')
        out[--len] = '\0';

    char *slash = strrchr(out, '/');

    if (!slash)
    {
        snprintf(out, size, "sdmc:/");
        return;
    }

    if (slash > out && slash[-1] == ':')
        slash[1] = '\0';
    else
        *slash = '\0';
}

static bool fmSamePath(const char *a, const char *b)
{
    char x[MAX_PATH_LEN];
    char y[MAX_PATH_LEN];

    snprintf(x, sizeof(x), "%s", a);
    snprintf(y, sizeof(y), "%s", b);

    size_t lx = strlen(x);
    size_t ly = strlen(y);

    while (lx > 0 && x[lx - 1] == '/')
        x[--lx] = '\0';

    while (ly > 0 && y[ly - 1] == '/')
        y[--ly] = '\0';

    return strcmp(x, y) == 0;
}

/* Tao duong dan dich khong trung: ten.ext -> ten_1.ext -> ten_2.ext ... */
static void fmUniquePath(const char *dir, const char *name,
                         char *out, size_t size)
{
    fmJoin(out, size, dir, name);

    if (!fmPathExists(out))
        return;

    char base[256];
    char ext[64] = "";

    snprintf(base, sizeof(base), "%s", name);

    char *dot = strrchr(base, '.');

    if (dot && dot != base)
    {
        snprintf(ext, sizeof(ext), "%s", dot);
        *dot = '\0';
    }

    for (int n = 1; n < 1000; n++)
    {
        char candidate[400];

        snprintf(candidate, sizeof(candidate), "%s_%d%s", base, n, ext);
        fmJoin(out, size, dir, candidate);

        if (!fmPathExists(out))
            return;
    }
}

static int fmMarkedCount(void)
{
    int n = 0;

    for (int i = 0; i < browserCount; i++)
    {
        if (browserItems[i].isMarked)
            n++;
    }

    return n;
}

/* Cac muc se bi tac dong: cac muc da chon, neu khong co thi muc dang tro */
static int fmTargets(int *indexes, int maxCount)
{
    int n = 0;

    for (int i = 0; i < browserCount && n < maxCount; i++)
    {
        if (browserItems[i].isMarked)
            indexes[n++] = i;
    }

    if (n == 0 && browserSelected >= 0 && browserSelected < browserCount)
        indexes[n++] = browserSelected;

    return n;
}

static void fmRefresh(void)
{
    char path[MAX_PATH_LEN];

    snprintf(path, sizeof(path), "%s", browserPath);

    int sel = browserSelected;
    int scr = browserScroll;

    scanBrowserDirectory(path);

    browserSelected = sel;
    browserScroll = scr;

    clampListSelection(browserCount, &browserSelected,
                       &browserScroll, FM_ROWS);
}

static void fmOpenPath(const char *pathIn)
{
    char path[MAX_PATH_LEN];

    snprintf(path, sizeof(path), "%s", pathIn);

    if (!directoryExists(path))
    {
        fmSetMessage("Không mở được: %s", path);
        return;
    }

    scanBrowserDirectory(path);
}

static void fmGoUp(void)
{
    char current[MAX_PATH_LEN];

    snprintf(current, sizeof(current), "%s", browserPath);

    size_t len = strlen(current);

    while (len > 0 && current[len - 1] == '/')
        current[--len] = '\0';

    /* Dang o goc the SD: B = ve trang chu */
    if (len == 0 || strcmp(current, "sdmc:") == 0)
    {
        goDashboard();
        return;
    }

    char childName[256];
    const char *slash = strrchr(current, '/');

    snprintf(childName, sizeof(childName), "%s", slash ? slash + 1 : "");

    char parent[MAX_PATH_LEN];

    fmParentOf(current, parent, sizeof(parent));
    fmOpenPath(parent);

    /* Tro lai dung thu muc vua thoat ra */
    for (int i = 0; i < browserCount; i++)
    {
        if (strcmp(browserItems[i].name, childName) == 0)
        {
            browserSelected = i;
            clampListSelection(browserCount, &browserSelected,
                               &browserScroll, FM_ROWS);
            break;
        }
    }
}

static void fmOpenSelected(void)
{
    if (browserSelected < 0 || browserSelected >= browserCount)
        return;

    const BrowserItem *item = &browserItems[browserSelected];

    if (item->isDirectory)
    {
        char path[MAX_PATH_LEN];

        snprintf(path, sizeof(path), "%s", item->path);
        fmOpenPath(path);
    }
    else
    {
        char sizeText[32];

        formatDataSize(sizeText, sizeof(sizeText),
                       (int)(item->size / 1024));

        fmSetMessage("%s  -  %s", item->name, sizeText);
    }
}

/* ---- Tien trinh (ve lai man hinh trong luc dang copy / xoa) ---- */

static void fmPump(bool force)
{
    Uint32 now = SDL_GetTicks();

    if (!force && now - fmLastPump < 80)
        return;

    fmLastPump = now;

    padUpdate(&pad);

    if (padGetButtonsDown(&pad) & HidNpadButton_B)
        fmCancel = true;

    SDL_Event ev;

    while (SDL_PollEvent(&ev))
    {
        if (ev.type == SDL_QUIT)
        {
            running = false;
            fmCancel = true;
        }
    }

    drawExtractedPage();
    SDL_RenderPresent(renderer);
}

static long long fmTreeSize(const char *path)
{
    struct stat st;

    if (stat(path, &st) != 0)
        return 0;

    if (!S_ISDIR(st.st_mode))
        return (long long)st.st_size;

    DIR *dir = opendir(path);

    if (!dir)
        return 0;

    long long total = 0;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL)
    {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;

        char child[MAX_PATH_LEN];

        if (!fmJoin(child, sizeof(child), path, entry->d_name))
            continue;

        total += fmTreeSize(child);

        if (fmCancel || !running)
            break;
    }

    closedir(dir);

    return total;
}

static bool fmCopyFile(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");

    if (!in)
        return false;

    FILE *out = fopen(dst, "wb");

    if (!out)
    {
        fclose(in);
        return false;
    }

    static char buffer[256 * 1024];

    const char *base = strrchr(src, '/');

    snprintf(fmBusyName, sizeof(fmBusyName), "%s", base ? base + 1 : src);

    bool ok = true;
    size_t bytes;

    while ((bytes = fread(buffer, 1, sizeof(buffer), in)) > 0)
    {
        if (fwrite(buffer, 1, bytes, out) != bytes)
        {
            ok = false;
            break;
        }

        fmBusyDone += (long long)bytes;

        fmPump(false);

        if (fmCancel || !running)
        {
            ok = false;
            break;
        }
    }

    fclose(in);
    fclose(out);

    if (!ok)
        remove(dst);

    return ok;
}

static bool fmCopyTree(const char *src, const char *dst)
{
    struct stat st;

    if (stat(src, &st) != 0)
        return false;

    if (!S_ISDIR(st.st_mode))
        return fmCopyFile(src, dst);

    if (!directoryExists(dst))
        makeDirectory(dst);

    if (!directoryExists(dst))
        return false;

    DIR *dir = opendir(src);

    if (!dir)
        return false;

    bool ok = true;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL)
    {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;

        char from[MAX_PATH_LEN];
        char to[MAX_PATH_LEN];

        if (!fmJoin(from, sizeof(from), src, entry->d_name) ||
            !fmJoin(to, sizeof(to), dst, entry->d_name))
        {
            ok = false;
            continue;
        }

        if (!fmCopyTree(from, to))
            ok = false;

        if (fmCancel || !running)
        {
            ok = false;
            break;
        }
    }

    closedir(dir);

    return ok;
}

static bool fmDeleteTree(const char *path)
{
    struct stat st;

    if (stat(path, &st) != 0)
        return false;

    if (!S_ISDIR(st.st_mode))
    {
        const char *base = strrchr(path, '/');

        snprintf(fmBusyName, sizeof(fmBusyName), "%s",
                 base ? base + 1 : path);

        bool removed = (remove(path) == 0);

        if (fmBusyTotal == 0)
            fmBusyDone++;

        fmPump(false);

        return removed;
    }

    /* Xoa ruot thu muc; lap toi da 3 luot vi readdir co the bo sot muc */
    for (int pass = 0; pass < 3; pass++)
    {
        DIR *dir = opendir(path);

        if (!dir)
            return false;

        struct dirent *entry;

        while ((entry = readdir(dir)) != NULL)
        {
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0)
                continue;

            char child[MAX_PATH_LEN];

            if (!fmJoin(child, sizeof(child), path, entry->d_name))
                continue;

            fmDeleteTree(child);

            if (fmCancel || !running)
                break;
        }

        closedir(dir);

        if (fmCancel || !running)
            return false;

        if (remove(path) == 0)
            return true;
    }

    return false;
}

/* ---- Cac lenh ---- */

static void fmBusyBegin(const char *title)
{
    fmBusy = true;
    fmCancel = false;
    fmBusyDone = 0;
    fmBusyTotal = 0;
    fmBusyIndex = 0;
    fmBusyCount = 0;
    fmBusyName[0] = '\0';

    snprintf(fmBusyTitle, sizeof(fmBusyTitle), "%s", title);
}

static void fmDoPaste(void)
{
    if (fmClipCount <= 0)
        return;

    char destDir[MAX_PATH_LEN];

    snprintf(destDir, sizeof(destDir), "%s", browserPath);

    fmBusyBegin(fmClipMode == 1 ? "Đang copy..." : "Đang di chuyển...");
    fmPump(true);

    for (int i = 0; i < fmClipCount; i++)
        fmBusyTotal += fmTreeSize(fmClip[i]);

    fmBusyCount = fmClipCount;

    int okCount = 0;
    int failCount = 0;
    bool selfPaste = false;

    for (int i = 0; i < fmClipCount; i++)
    {
        fmBusyIndex = i + 1;

        const char *src = fmClip[i];
        const char *base = strrchr(src, '/');
        const char *name = base ? base + 1 : src;

        snprintf(fmBusyName, sizeof(fmBusyName), "%s", name);

        struct stat st;

        if (stat(src, &st) != 0)
        {
            failCount++;
            continue;
        }

        bool isDir = S_ISDIR(st.st_mode);
        size_t srcLen = strlen(src);

        /* Khong dan thu muc vao chinh no */
        if (isDir &&
            strncmp(destDir, src, srcLen) == 0 &&
            (destDir[srcLen] == '/' || destDir[srcLen] == '\0'))
        {
            selfPaste = true;
            failCount++;
            continue;
        }

        char parent[MAX_PATH_LEN];

        fmParentOf(src, parent, sizeof(parent));

        /* Di chuyen ngay trong thu muc cu: khong can lam gi */
        if (fmClipMode == 2 && fmSamePath(parent, destDir))
        {
            okCount++;
            continue;
        }

        char dest[MAX_PATH_LEN];

        if (fmSamePath(parent, destDir))
        {
            /* Copy vao chinh thu muc dang chua no: tao ban sao ten_1 */
            fmUniquePath(destDir, name, dest, sizeof(dest));
        }
        else
        {
            /*
               Trung ten thi DAN DE:
               - file -> ghi de file cu
               - thu muc -> gop vao thu muc cu, file trung ten bi ghi de
               Neu mot ben la file, mot ben la thu muc thi xoa ban cu truoc.
            */
            fmJoin(dest, sizeof(dest), destDir, name);

            struct stat dst;

            if (stat(dest, &dst) == 0)
            {
                bool destIsDir = S_ISDIR(dst.st_mode);

                if (destIsDir != isDir || !isDir)
                {
                    long long keep = fmBusyTotal;

                    fmBusyTotal = 0;
                    fmDeleteTree(dest);
                    fmBusyTotal = keep;
                }
            }
        }

        bool ok;

        if (fmClipMode == 2)
        {
            ok = (rename(src, dest) == 0);

            if (!ok)
            {
                ok = fmCopyTree(src, dest);

                if (ok)
                {
                    long long keep = fmBusyTotal;

                    fmBusyTotal = 0;
                    ok = fmDeleteTree(src);
                    fmBusyTotal = keep;
                }
            }
        }
        else
        {
            ok = fmCopyTree(src, dest);
        }

        if (ok)
            okCount++;
        else
            failCount++;

        if (fmCancel || !running)
            break;
    }

    bool cancelled = fmCancel;

    fmBusy = false;

    if (fmClipMode == 2 && failCount == 0 && !cancelled)
    {
        fmClipCount = 0;
        fmClipMode = 0;
    }

    if (cancelled)
        fmSetMessage("Đã hủy (xong %d mục)", okCount);
    else if (selfPaste)
        fmSetMessage("Không thể dán thư mục vào chính nó");
    else if (failCount > 0)
        fmSetMessage("Xong %d mục, lỗi %d mục (thẻ SD đầy hoặc không có quyền?)",
                     okCount, failCount);
    else
        fmSetMessage("Đã %s %d mục", fmClipMode == 1 ? "copy" : "dán", okCount);

    fmRefresh();
}

static void fmDoDelete(void)
{
    int indexes[FM_CLIP_MAX];
    int n = fmTargets(indexes, FM_CLIP_MAX);

    if (n <= 0)
        return;

    /* Giu lai duong dan truoc khi danh sach thay doi */
    static char paths[FM_CLIP_MAX][MAX_PATH_LEN];

    for (int i = 0; i < n; i++)
        snprintf(paths[i], sizeof(paths[i]), "%s",
                 browserItems[indexes[i]].path);

    fmBusyBegin("Đang xóa...");
    fmBusyCount = n;
    fmPump(true);

    int okCount = 0;
    int failCount = 0;

    for (int i = 0; i < n; i++)
    {
        fmBusyIndex = i + 1;

        if (fmDeleteTree(paths[i]))
            okCount++;
        else
            failCount++;

        if (fmCancel || !running)
            break;
    }

    bool cancelled = fmCancel;

    fmBusy = false;

    if (cancelled)
        fmSetMessage("Đã hủy (đã xóa %d mục)", okCount);
    else if (failCount > 0)
        fmSetMessage("Đã xóa %d mục, lỗi %d mục", okCount, failCount);
    else
        fmSetMessage("Đã xóa %d mục", okCount);

    fmRefresh();
}

static bool fmAskText(const char *guide, char *text, size_t size)
{
    SwkbdConfig config;

    if (R_FAILED(swkbdCreate(&config, SwkbdType_Normal)))
    {
        fmSetMessage("Lỗi khi mở bàn phím");
        return false;
    }

    swkbdConfigMakePresetDefault(&config);
    swkbdConfigSetGuideText(&config, guide);

    Result rc = swkbdShow(&config, text, size);

    swkbdClose(&config);

    return R_SUCCEEDED(rc) && text[0] != '\0';
}

static bool fmRenameDirect = false;

/* initial != NULL: ban phim mo san ten nay (dan ten da chep) */
static void fmDoRename(const char *initial)
{
    int indexes[2];

    if (fmTargets(indexes, 2) != 1)
    {
        fmSetMessage("Chỉ đổi tên được từng mục một");
        return;
    }

    char oldPath[MAX_PATH_LEN];
    char oldName[256];

    snprintf(oldPath, sizeof(oldPath), "%s", browserItems[indexes[0]].path);
    snprintf(oldName, sizeof(oldName), "%s", browserItems[indexes[0]].name);

    char name[256];

    snprintf(name, sizeof(name), "%s",
             initial && initial[0] ? initial : oldName);

    /* direct: doi ten luon, khong mo ban phim (chon Title ID tu danh sach) */
    if (!fmRenameDirect &&
        !fmAskText(initial ? "Ten da chep - sua lai neu can roi bam OK"
                           : "Nhap ten moi",
                   name, sizeof(name)))
        return;

    fmRenameDirect = false;

    if (strcmp(name, oldName) == 0)
        return;

    if (strchr(name, '/'))
    {
        fmSetMessage("Tên không được chứa dấu /");
        return;
    }

    char parent[MAX_PATH_LEN];
    char dest[MAX_PATH_LEN];

    fmParentOf(oldPath, parent, sizeof(parent));

    if (!fmJoin(dest, sizeof(dest), parent, name))
    {
        fmSetMessage("Đường dẫn quá dài");
        return;
    }

    if (fmPathExists(dest))
    {
        fmSetMessage("Tên này đã tồn tại");
        return;
    }

    if (rename(oldPath, dest) == 0)
        fmSetMessage("Đã đổi tên thành %s", name);
    else
        fmSetMessage("Lỗi khi đổi tên");

    fmRefresh();
}

static void fmDoNewDir(void)
{
    char name[256] = "";

    if (!fmAskText("Nhap ten thu muc moi", name, sizeof(name)))
        return;

    if (strchr(name, '/'))
    {
        fmSetMessage("Tên không được chứa dấu /");
        return;
    }

    char dest[MAX_PATH_LEN];

    if (!fmJoin(dest, sizeof(dest), browserPath, name))
    {
        fmSetMessage("Đường dẫn quá dài");
        return;
    }

    if (fmPathExists(dest))
    {
        fmSetMessage("Tên này đã tồn tại");
        return;
    }

    if (mkdir(dest, 0777) != 0)
    {
        fmSetMessage("Không tạo được thư mục");
        return;
    }

    fmSetMessage("Đã tạo thư mục %s", name);
    fmRefresh();

    for (int i = 0; i < browserCount; i++)
    {
        if (strcmp(browserItems[i].name, name) == 0)
        {
            browserSelected = i;
            clampListSelection(browserCount, &browserSelected,
                               &browserScroll, FM_ROWS);
            break;
        }
    }
}

static void fmMenuAdd(int id, const char *label)
{
    if (fmMenuCount >= FM_MENU_MAX)
        return;

    fmMenu[fmMenuCount].id = id;
    snprintf(fmMenu[fmMenuCount].label, sizeof(fmMenu[fmMenuCount].label),
             "%s", label);

    fmMenuCount++;
}

static void fmOpenMenu(void)
{
    int indexes[FM_CLIP_MAX];
    int n = (browserCount > 0) ? fmTargets(indexes, FM_CLIP_MAX) : 0;
    int marked = fmMarkedCount();
    char label[96];

    fmMenuCount = 0;
    fmMenuSel = 0;

    if (n > 0)
    {
        snprintf(label, sizeof(label), "Copy (%d mục)", n);
        fmMenuAdd(FM_CMD_COPY, label);

        snprintf(label, sizeof(label), "Cắt / Di chuyển (%d mục)", n);
        fmMenuAdd(FM_CMD_CUT, label);
    }

    if (fmClipCount > 0)
    {
        snprintf(label, sizeof(label), "Dán vào đây (%d mục - %s)",
                 fmClipCount, fmClipMode == 1 ? "copy" : "di chuyển");
        fmMenuAdd(FM_CMD_PASTE, label);
    }

    if (n > 0)
    {
        snprintf(label, sizeof(label), "Xóa (%d mục)", n);
        fmMenuAdd(FM_CMD_DELETE, label);
    }

    if (n == 1)
    {
        fmMenuAdd(FM_CMD_RENAME, "Đổi tên");

        if (fmNameClip[0])
        {
            /* Nhan ngan gon: cat ten dai cho vua o menu */
            char shortName[60];
            size_t cut = strlen(fmNameClip);

            if (cut > 48)
            {
                cut = 48;

                while (cut > 0 && ((unsigned char)fmNameClip[cut] & 0xC0) == 0x80)
                    cut--;
            }

            snprintf(shortName, sizeof(shortName), "%.*s%s", (int)cut,
                     fmNameClip, cut < strlen(fmNameClip) ? "..." : "");
            snprintf(label, sizeof(label), "Đổi tên thành: %s", shortName);
            fmMenuAdd(FM_CMD_PASTENAME, label);
        }

        fmMenuAdd(FM_CMD_COPYNAME, "Sao chép tên");

        if (nsReady)
            fmMenuAdd(FM_CMD_TIDNAME, "Đổi tên thành Title ID game trên máy");
    }

    fmMenuAdd(FM_CMD_NEWDIR, "Tạo thư mục mới");

    if (browserCount > 0 && marked < browserCount)
        fmMenuAdd(FM_CMD_SELALL, "Chọn tất cả");

    if (marked > 0)
        fmMenuAdd(FM_CMD_SELNONE, "Bỏ chọn tất cả");

    fmMenuAdd(FM_CMD_ROOT, "Mở thẻ SD (sdmc:/)");

    fmMode = 1;
}

static int fmAppCmp(const void *a, const void *b)
{
    return strcasecmp(((const FmApp *)a)->name, ((const FmApp *)b)->name);
}

/* Doc danh sach game da cai (ten + Title ID), sap xep theo ten */
static void fmLoadApps(void)
{
    fmAppCount = 0;
    fmAppSel = 0;
    fmAppTop = 0;

    if (!nsReady)
        return;

    if (!fmApps)
        fmApps = malloc(sizeof(FmApp) * FM_APP_MAX);

    NsApplicationRecord *rec = malloc(sizeof(NsApplicationRecord) * 64);

    if (!fmApps || !rec)
    {
        free(rec);
        return;
    }

    for (s32 off = 0; fmAppCount < FM_APP_MAX;)
    {
        s32 got = 0;

        if (R_FAILED(nsListApplicationRecord(rec, 64, off, &got)) || got <= 0)
            break;

        for (s32 i = 0; i < got && fmAppCount < FM_APP_MAX; i++)
        {
            u64 tid = rec[i].application_id;
            bool dup = false;

            for (int k = 0; k < fmAppCount; k++)
                if (fmApps[k].tid == tid)
                    dup = true;

            if (dup || !tid)
                continue;

            fmApps[fmAppCount].tid = tid;
            lookupTitleName(tid, fmApps[fmAppCount].name,
                            sizeof(fmApps[fmAppCount].name));

            {
                u64 dummy = 0;

                if (!fmApps[fmAppCount].name[0] ||
                    parseTitleIdName(fmApps[fmAppCount].name, &dummy))
                    snprintf(fmApps[fmAppCount].name, sizeof(fmApps[0].name),
                             "(Không rõ tên)");
            }

            fmAppCount++;
        }

        off += got;

        if (got < 64)
            break;
    }

    free(rec);
    qsort(fmApps, fmAppCount, sizeof(FmApp), fmAppCmp);
}

/* Doi ten muc dang chon thanh Title ID cua game thu i trong danh sach */
static void fmAppChoose(int i)
{
    if (i < 0 || i >= fmAppCount)
        return;

    char tid[20];

    snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)fmApps[i].tid);
    fmMode = 0;
    fmRenameDirect = true;
    fmDoRename(tid);
    fmRenameDirect = false;
}

static void fmExec(int id)
{
    fmMode = 0;

    switch (id)
    {
        case FM_CMD_COPY:
        case FM_CMD_CUT:
        {
            int indexes[FM_CLIP_MAX];
            int n = fmTargets(indexes, FM_CLIP_MAX);

            fmClipCount = 0;

            for (int i = 0; i < n; i++)
            {
                snprintf(fmClip[fmClipCount++], MAX_PATH_LEN, "%s",
                         browserItems[indexes[i]].path);
            }

            fmClipMode = (id == FM_CMD_COPY) ? 1 : 2;

            for (int i = 0; i < browserCount; i++)
                browserItems[i].isMarked = false;

            fmSetMessage("Đã %s %d mục. Mở thư mục đích rồi bấm Y và chọn Dán.",
                         id == FM_CMD_COPY ? "chép" : "cắt", fmClipCount);
            break;
        }

        case FM_CMD_PASTE:
            fmDoPaste();
            break;

        case FM_CMD_DELETE:
            fmMode = 2;
            break;

        case FM_CMD_RENAME:
            fmDoRename(NULL);
            break;

        case FM_CMD_PASTENAME:
            fmDoRename(fmNameClip);
            break;

        case FM_CMD_TIDNAME:
            fmLoadApps();

            if (fmAppCount == 0)
                fmSetMessage("Không đọc được danh sách game trên máy");
            else
                fmMode = 3;
            break;

        case FM_CMD_COPYNAME:
        {
            int idx[2];

            if (fmTargets(idx, 2) == 1)
            {
                snprintf(fmNameClip, sizeof(fmNameClip), "%s",
                         browserItems[idx[0]].name);
                fmSetMessage("Đã chép tên: %s", fmNameClip);
            }
            break;
        }

        case FM_CMD_NEWDIR:
            fmDoNewDir();
            break;

        case FM_CMD_SELALL:
            for (int i = 0; i < browserCount; i++)
                browserItems[i].isMarked = true;
            break;

        case FM_CMD_SELNONE:
            for (int i = 0; i < browserCount; i++)
                browserItems[i].isMarked = false;
            break;

        case FM_CMD_EXTRACT:
            fmOpenPath(extractDirLocal);
            break;

        case FM_CMD_ROOT:
            fmOpenPath("sdmc:/");
            break;

        default:
            break;
    }
}

static void fmHandleInput(bool up, bool down, bool left, bool right,
                          u64 buttonsDown)
{
    if (fmMode == 3)
    {
        if (up && fmAppSel > 0)
            fmAppSel--;

        if (down && fmAppSel < fmAppCount - 1)
            fmAppSel++;

        if (left)
            fmAppSel = fmAppSel > FM_APP_ROWS ? fmAppSel - FM_APP_ROWS : 0;

        if (right)
            fmAppSel = fmAppSel + FM_APP_ROWS < fmAppCount ?
                       fmAppSel + FM_APP_ROWS : fmAppCount - 1;

        if (fmAppSel < fmAppTop)
            fmAppTop = fmAppSel;

        if (fmAppSel >= fmAppTop + FM_APP_ROWS)
            fmAppTop = fmAppSel - FM_APP_ROWS + 1;

        if (buttonsDown & (HidNpadButton_B | HidNpadButton_Y))
            fmMode = 0;
        else if (buttonsDown & HidNpadButton_A)
            fmAppChoose(fmAppSel);

        return;
    }

    if (fmMode == 1)
    {
        if (up && fmMenuSel > 0)
            fmMenuSel--;

        if (down && fmMenuSel < fmMenuCount - 1)
            fmMenuSel++;

        if (buttonsDown & (HidNpadButton_B | HidNpadButton_Y))
            fmMode = 0;
        else if ((buttonsDown & HidNpadButton_A) && fmMenuCount > 0)
            fmExec(fmMenu[fmMenuSel].id);

        return;
    }

    if (fmMode == 2)
    {
        if (buttonsDown & HidNpadButton_A)
        {
            fmMode = 0;
            fmDoDelete();
        }
        else if (buttonsDown & HidNpadButton_B)
        {
            fmMode = 0;
        }

        return;
    }

    if (up)
        browserSelected--;

    if (down)
        browserSelected++;

    if (left)
        browserSelected -= FM_ROWS;

    if (right)
        browserSelected += FM_ROWS;

    clampListSelection(browserCount, &browserSelected,
                       &browserScroll, FM_ROWS);

    if (buttonsDown & HidNpadButton_A)
        fmOpenSelected();

    if (buttonsDown & HidNpadButton_B)
        fmGoUp();

    /* X: chon / bo chon muc dang tro roi nhay xuong muc ke tiep */
    if ((buttonsDown & HidNpadButton_X) &&
        browserSelected >= 0 && browserSelected < browserCount)
    {
        browserItems[browserSelected].isMarked =
            !browserItems[browserSelected].isMarked;

        browserSelected++;

        clampListSelection(browserCount, &browserSelected,
                           &browserScroll, FM_ROWS);
    }

    if (buttonsDown & HidNpadButton_Y)
        fmOpenMenu();

    /* ZL / ZR: doi giua phan Da tai va Da cai */
    if ((buttonsDown & (HidNpadButton_ZL | HidNpadButton_ZR)) && fmDlTabVisible)
        fmOpenRootTab(fmRootTab == 0 ? 1 : 0);
}

static void fmScroll(int direction)
{
    if (fmMode != 0 || fmBusy)
        return;

    browserSelected += direction;

    clampListSelection(browserCount, &browserSelected,
                       &browserScroll, FM_ROWS);
}

#define FM_APP_PW 900
#define FM_APP_ROW_H 46
#define FM_APP_PH (96 + FM_APP_ROWS * FM_APP_ROW_H + 16)
#define FM_APP_PX ((SCREEN_W - FM_APP_PW) / 2)
#define FM_APP_PY ((UI_FOOTER_Y - FM_APP_PH) / 2 + 4)

static void fmTap(int tx, int ty)
{
    if (fmMode == 3)
    {
        if (!pointInRect(tx, ty, FM_APP_PX, FM_APP_PY, FM_APP_PW, FM_APP_PH))
        {
            fmMode = 0;
            return;
        }

        int ly = FM_APP_PY + 96;

        if (ty >= ly && ty < ly + FM_APP_ROWS * FM_APP_ROW_H)
        {
            int i = fmAppTop + (ty - ly) / FM_APP_ROW_H;

            if (i == fmAppSel)
                fmAppChoose(i);
            else if (i < fmAppCount)
                fmAppSel = i;
        }

        return;
    }

    if (fmMode != 0 || fmBusy)
        return;

    /* Cham nut "Da tai" / "Da cai" */
    if (ty >= 104 && ty < 150 && fmDlTabVisible)
    {
        for (int t = 0; t < 2; t++)
        {
            int bx = FM_TAB_X + t * (FM_TAB_W + 8);

            if (tx >= bx && tx < bx + FM_TAB_W)
            {
                if (fmRootTab != t)
                    fmOpenRootTab(t);

                return;
            }
        }
    }

    if (ty < FM_LIST_Y || ty >= FM_LIST_Y + FM_ROWS * FM_ROW_PITCH)
        return;

    if ((ty - FM_LIST_Y) % FM_ROW_PITCH >= FM_ROW_H)
        return;

    int index = browserScroll + (ty - FM_LIST_Y) / FM_ROW_PITCH;

    if (index < 0 || index >= browserCount)
        return;

    if (tx < 80)
    {
        browserItems[index].isMarked = !browserItems[index].isMarked;
        browserSelected = index;
        return;
    }

    if (index == browserSelected)
        fmOpenSelected();
    else
        browserSelected = index;
}

/* ---- Ve ---- */

static void drawFmDim(void)
{
    fillRound(0, 0, SCREEN_W, UI_FOOTER_Y, 0, (SDL_Color){30, 26, 34, 130});
}

static void drawFmIcon(int x, int y, bool isDir)
{
    if (isDir)
    {
        fillRound(x, y + 3, 14, 8, 3, (SDL_Color){214, 170, 60, 255});
        fillRound(x, y + 7, 30, 22, 5, (SDL_Color){230, 188, 76, 255});
    }
    else
    {
        fillRound(x + 4, y + 2, 22, 28, 4, (SDL_Color){160, 168, 180, 255});
        fillRound(x + 8, y + 9, 14, 3, 1, (SDL_Color){236, 240, 245, 255});
        fillRound(x + 8, y + 16, 14, 3, 1, (SDL_Color){236, 240, 245, 255});
        fillRound(x + 8, y + 23, 9, 3, 1, (SDL_Color){236, 240, 245, 255});
    }
}

static void drawExtractedPage(void)
{
    drawTabFrame(1);

    /* Hai phan: Da tai (file nen trong thu muc tai patch) /
                 Da cai (ban da giai nen) - ZL/ZR hoac cham de doi */
    for (int t = 0; t < 2; t++)
    {
        /* Cai tu dong: chi hien nut "Da cai" (o vi tri dau) */
        if (!fmDlTabVisible && t == 0)
            continue;

        int slot = !fmDlTabVisible ? 0 : t;
        int tx = FM_TAB_X + slot * (FM_TAB_W + 8);
        bool on = (fmRootTab == t);

        if (!on)
            fillRound(tx - 1, 107, FM_TAB_W + 2, 40, 20, uiLine);

        fillRound(tx, 108, FM_TAB_W, 38, 19, on ? uiGreen : uiCardBg);
        drawCenteredText(t == 0 ? "Đã tải" : "Đã cài",
                         tx + FM_TAB_W / 2, 115, smallFont,
                         on ? whiteColor : uiInk);
    }

    /* Thanh duong dan + so muc */
    fillRound(FM_PATH_X, 108, SCREEN_W - 30 - FM_PATH_X, 38, 12, uiLine);
    fillRound(FM_PATH_X + 1, 109, SCREEN_W - 32 - FM_PATH_X, 36, 11, uiPanel);

    {
        char info[64];
        int marked = fmMarkedCount();
        int iw = 0;
        int ih = 0;

        if (marked > 0)
            snprintf(info, sizeof(info), "Đã chọn %d / %d", marked,
                     browserCount);
        else
            snprintf(info, sizeof(info), "%d mục", browserCount);

        TTF_SizeUTF8(smallFont, info, &iw, &ih);

        drawText(info, SCREEN_W - 46 - iw, 117, smallFont,
                 marked > 0 ? uiGreenDark : uiMuted);

        SDL_Rect clip = {FM_PATH_X + 14, 109,
                         SCREEN_W - 46 - iw - 30 - (FM_PATH_X + 14), 36};

        SDL_RenderSetClipRect(renderer, &clip);
        drawText(browserPath[0] ? browserPath : "sdmc:/", FM_PATH_X + 16, 117,
                 smallFont, uiInk);
        SDL_RenderSetClipRect(renderer, NULL);
    }

    clampListSelection(browserCount, &browserSelected,
                       &browserScroll, FM_ROWS);

    if (browserCount == 0)
    {
        bool atRoot = strcmp(browserPath,
                             fmRootTab == 0 ? patchDirLocal
                                            : extractDirLocal) == 0;

        drawCenteredText(!atRoot ? "Thư mục trống" :
                         (fmRootTab == 0 ? "Chưa có patch nào đã tải"
                                         : "Chưa có game nào đã cài patch"),
                         SCREEN_W / 2, 340, font, uiMuted);
    }

    for (int i = 0; i < FM_ROWS; i++)
    {
        int index = browserScroll + i;

        if (index >= browserCount)
            break;

        const BrowserItem *item = &browserItems[index];

        int y = FM_LIST_Y + i * FM_ROW_PITCH;
        bool isSelected = (index == browserSelected);
        bool marked = item->isMarked;

        if (isSelected)
            fillRound(33, y - 3, 1196, FM_ROW_H + 6, 15, uiGreenDark);

        fillRound(36, y, 1190, FM_ROW_H, 12, uiLine);
        fillRound(37, y + 1, 1188, FM_ROW_H - 2, 11,
                  marked ? uiSelBg
                         : (isSelected ? uiCardBg : uiPanel));

        /* O chon */
        fillRound(50, y + 13, 18, 18, 9, marked ? uiGreenDark : uiMuted);

        if (!marked)
            fillRound(52, y + 15, 14, 14, 7, uiCardBg);

        drawFmIcon(82, y + 7, item->isDirectory);

        /* Kich thuoc (ben phai) */
        char sizeText[32];
        int sw = 0;
        int sh = 0;

        if (item->isDirectory)
            snprintf(sizeText, sizeof(sizeText), "Thư mục");
        else
            formatDataSize(sizeText, sizeof(sizeText),
                           (int)(item->size / 1024));

        TTF_SizeUTF8(smallFont, sizeText, &sw, &sh);

        drawText(sizeText, 1226 - 20 - sw, y + 11, smallFont, uiMuted);

        SDL_Rect clip = {122, y, 1226 - 20 - sw - 24 - 122, FM_ROW_H};

        int nameW = 0;
        int nameH = 0;

        TTF_SizeUTF8(smallFont, item->name, &nameW, &nameH);

        /* Ten dai + dang chon: chu chay (gop ca nhan ten game neu co) */
        if (isSelected && nameW > clip.w)
        {
            char full[400];

            if (item->label[0])
                snprintf(full, sizeof(full), "%s  [%s]", item->name, item->label);
            else
                snprintf(full, sizeof(full), "%s", item->name);

            drawTextMarquee(full, 122, y + 11, clip.w, smallFont, uiInk, true);
            continue;
        }

        SDL_RenderSetClipRect(renderer, &clip);
        drawText(item->name, 122, y + 11, smallFont, uiInk);

        if (item->label[0])
        {
            char tag[110];
            int nw = 0;
            int nh = 0;

            TTF_SizeUTF8(smallFont, item->name, &nw, &nh);
            snprintf(tag, sizeof(tag), "[%s]", item->label);
            drawText(tag, 122 + nw + 14, y + 11, smallFont, uiGreenDark);
        }

        SDL_RenderSetClipRect(renderer, NULL);
    }

    if (browserCount > FM_ROWS)
    {
        int trackY = FM_LIST_Y;
        int trackH = FM_ROWS * FM_ROW_PITCH - 8;
        int thumbH = trackH * FM_ROWS / browserCount;

        if (thumbH < 36)
            thumbH = 36;

        int thumbY = trackY +
            (trackH - thumbH) * browserScroll / (browserCount - FM_ROWS);

        fillRound(SCREEN_W - 20, trackY, 6, trackH, 3, uiLine);
        fillRound(SCREEN_W - 20, thumbY, 6, thumbH, 3, uiGreen);
    }

    /* Dong trang thai: thong bao (trai) + clipboard (phai) */
    {
        int maxMsgW = SCREEN_W - 60;

        if (fmClipCount > 0)
        {
            char clipText[64];
            int cw = 0;
            int ch = 0;

            snprintf(clipText, sizeof(clipText), "Clipboard: %d mục (%s)",
                     fmClipCount, fmClipMode == 1 ? "copy" : "cắt");

            TTF_SizeUTF8(smallFont, clipText, &cw, &ch);

            drawText(clipText, SCREEN_W - 30 - cw, 644, smallFont, uiPurple);

            maxMsgW -= cw + 20;
        }

        if (fmMessage[0])
        {
            SDL_Rect clip = {30, 640, maxMsgW, 32};

            SDL_RenderSetClipRect(renderer, &clip);
            drawText(fmMessage, 36, 644, smallFont, uiGreenDark);
            SDL_RenderSetClipRect(renderer, NULL);
        }
    }

    /* Menu lenh */
    if (fmMode == 1)
    {
        drawFmDim();

        const int pw = 520;
        const int rowH = 42;
        int ph = 60 + fmMenuCount * rowH + 10;
        int px = (SCREEN_W - pw) / 2;
        int py = (UI_FOOTER_Y - ph) / 2;

        if (py < 100)
            py = 100;

        fillRound(px, py, pw, ph, 18, uiLine);
        fillRound(px + 1, py + 1, pw - 2, ph - 2, 17, uiCardBg);

        drawText("Lệnh", px + 22, py + 14, font, uiInk);
        fillRect(px + 20, py + 52, pw - 40, 1, uiLine);

        for (int i = 0; i < fmMenuCount; i++)
        {
            int ry = py + 60 + i * rowH;
            bool sel = (i == fmMenuSel);

            if (sel)
                fillRound(px + 14, ry, pw - 28, rowH - 4, 12, uiGreen);

            drawText(fmMenu[i].label, px + 30, ry + 8, smallFont,
                     sel ? whiteColor : uiInk);
        }
    }

    /* Chon game tren may -> doi ten thanh Title ID */
    if (fmMode == 3)
    {
        drawFmDim();

        fillRound(FM_APP_PX, FM_APP_PY, FM_APP_PW, FM_APP_PH, 18, uiLine);
        fillRound(FM_APP_PX + 1, FM_APP_PY + 1, FM_APP_PW - 2, FM_APP_PH - 2, 17,
                  uiCardBg);

        drawText("Chọn game trên máy", FM_APP_PX + 24, FM_APP_PY + 14, font, uiInk);

        {
            char sub[300];
            int idx[2];

            if (fmTargets(idx, 2) == 1)
                snprintf(sub, sizeof(sub), "Đổi tên \"%s\" thành Title ID của game bạn chọn",
                         browserItems[idx[0]].name);
            else
                snprintf(sub, sizeof(sub), "Đổi tên thành Title ID của game bạn chọn");

            drawTextFit(sub, FM_APP_PX + 24, FM_APP_PY + 54, FM_APP_PW - 48,
                        smallFont, uiMuted);
        }

        int ly = FM_APP_PY + 96;

        for (int r = 0; r < FM_APP_ROWS; r++)
        {
            int i = fmAppTop + r;

            if (i >= fmAppCount)
                break;

            int ry = ly + r * FM_APP_ROW_H;
            bool sel = (i == fmAppSel);
            char tid[20];
            int tw = 0;
            int th = 0;

            snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)fmApps[i].tid);
            TTF_SizeUTF8(smallFont, tid, &tw, &th);

            if (sel)
                fillRound(FM_APP_PX + 14, ry, FM_APP_PW - 28, FM_APP_ROW_H - 4, 12,
                          uiGreen);

            drawTextFit(fmApps[i].name, FM_APP_PX + 30, ry + 9,
                        FM_APP_PW - 90 - tw, smallFont, sel ? whiteColor : uiInk);
            drawText(tid, FM_APP_PX + FM_APP_PW - 30 - tw, ry + 9, smallFont,
                     sel ? (SDL_Color){255, 225, 225, 255} : uiMuted);
        }

        if (fmAppCount > FM_APP_ROWS)
        {
            char pg[32];

            snprintf(pg, sizeof(pg), "%d / %d", fmAppSel + 1, fmAppCount);
            drawText(pg, FM_APP_PX + FM_APP_PW - 120, FM_APP_PY + 18, smallFont,
                     uiMuted);
        }
    }

    /* Hop thoai xac nhan xoa */
    if (fmMode == 2)
    {
        drawFmDim();

        int indexes[FM_CLIP_MAX];
        int n = fmTargets(indexes, FM_CLIP_MAX);

        const int pw = 600;
        const int ph = 190;
        int px = (SCREEN_W - pw) / 2;
        int py = (UI_FOOTER_Y - ph) / 2;

        fillRound(px, py, pw, ph, 18, uiLine);
        fillRound(px + 1, py + 1, pw - 2, ph - 2, 17, uiCardBg);

        char title[64];

        snprintf(title, sizeof(title), "Xóa %d mục?", n);
        drawText(title, px + 24, py + 16, font, uiRed);

        if (n > 0)
        {
            SDL_Rect clip = {px + 24, py + 62, pw - 48, 28};

            SDL_RenderSetClipRect(renderer, &clip);
            drawText(browserItems[indexes[0]].name, px + 24, py + 64,
                     smallFont, uiInk);
            SDL_RenderSetClipRect(renderer, NULL);
        }

        drawText("Thao tác này không thể hoàn tác.", px + 24, py + 100,
                 smallFont, uiMuted);

        drawText("A: Xóa     B: Hủy", px + 24, py + 140, smallFont,
                 uiGreenDark);
    }

    /* Dang copy / xoa / di chuyen */
    if (fmBusy)
    {
        drawFmDim();

        const int pw = 680;
        const int ph = 210;
        int px = (SCREEN_W - pw) / 2;
        int py = (UI_FOOTER_Y - ph) / 2;

        fillRound(px, py, pw, ph, 18, uiLine);
        fillRound(px + 1, py + 1, pw - 2, ph - 2, 17, uiCardBg);

        drawText(fmBusyTitle, px + 24, py + 16, font, uiInk);

        {
            SDL_Rect clip = {px + 24, py + 62, pw - 48, 28};

            SDL_RenderSetClipRect(renderer, &clip);
            drawText(fmBusyName, px + 24, py + 64, smallFont, uiInk);
            SDL_RenderSetClipRect(renderer, NULL);
        }

        int percent = -1;

        if (fmBusyTotal > 0)
        {
            percent = (int)(fmBusyDone * 100 / fmBusyTotal);

            if (percent > 100)
                percent = 100;
        }

        drawLightProgress(px + 24, py + 104, pw - 48, 12, percent);

        char line[128];

        if (fmBusyTotal > 0)
        {
            char doneText[32];
            char totalText[32];

            formatDataSize(doneText, sizeof(doneText),
                           (int)(fmBusyDone / 1024));
            formatDataSize(totalText, sizeof(totalText),
                           (int)(fmBusyTotal / 1024));

            snprintf(line, sizeof(line), "%s / %s  -  mục %d/%d  (%d%%)",
                     doneText, totalText, fmBusyIndex, fmBusyCount, percent);
        }
        else
        {
            snprintf(line, sizeof(line), "Đã xử lý %lld file  -  mục %d/%d",
                     fmBusyDone, fmBusyIndex, fmBusyCount);
        }

        drawText(line, px + 24, py + 130, smallFont, uiMuted);
        drawText("B: Hủy", px + 24, py + 164, smallFont, uiGreenDark);
    }

    drawFooterBar(false);

    int x = 30;

    if (fmBusy)
    {
        x = drawKeyHint(x, "B", "Hủy", uiRed);
    }
    else if (fmMode == 1)
    {
        x = drawKeyHint(x, "A", "Chọn lệnh", uiGreen);
        x = drawKeyHint(x, "B", "Đóng", (SDL_Color){70, 110, 170, 255});
    }
    else if (fmMode == 3)
    {
        x = drawKeyHint(x, "A", "Đổi tên", uiGreen);
        x = drawKeyHint(x, "B", "Đóng", (SDL_Color){70, 110, 170, 255});
    }
    else if (fmMode == 2)
    {
        x = drawKeyHint(x, "A", "Xóa", uiRed);
        x = drawKeyHint(x, "B", "Hủy", (SDL_Color){70, 110, 170, 255});
    }
    else
    {
        x = drawKeyHint(x, "A", "Mở", uiGreen);
        x = drawKeyHint(x, "B", "Lên", (SDL_Color){70, 110, 170, 255});
        x = drawKeyHint(x, "X", "Chọn", (SDL_Color){196, 150, 48, 255});
        x = drawKeyHint(x, "Y", "Lệnh", (SDL_Color){120, 118, 108, 255});
        if (fmDlTabVisible)
            x = drawKeyHint(x, "ZL/ZR",
                            fmRootTab == 0 ? "Xem Đã cài" : "Xem Đã tải", uiGreen);
    }

    (void)x;
}


// ------------------------------------------------------------
// FILE BROWSER PAGE
// ------------------------------------------------------------

static void drawBrowserPage(void)
{
    drawBackground();
    drawSystemStatus();

    drawText(
        "DUYỆT FILE",
        35, 90, font, whiteColor
    );

    drawText(
        browserPath,
        35, 120, smallFont, grayColor
    );

    /* Hien menu chuc nang neu dang o trang thai chon */
    if (browserFileMode == 2)
    {
        drawText(
            "A = Xóa | B = Copy | X = Hủy",
            35, 687,
            smallFont,
            blueColor
        );
    }
    else if (browserFileMode == 3)
    {
        drawText(
            "A = Đổi tên | B = Xóa | X = Copy",
            35, 687,
            smallFont,
            blueColor
        );
    }
    else if (browserFileMode == 1)
    {
        drawText(
            "X: Bôi đen thêm | Y: Lệnh | B: Tắt bôi đen",
            35, 687,
            smallFont,
            blueColor
        );

        drawText(patchMessage, 35, 660, smallFont, greenColor);
    }
    else
    {
        drawText(
            "A: Mở thư mục | B: Quay lại | X: Bôi đen | Y: Lệnh (đổi tên/xóa/copy)",
            35, 660, smallFont, whiteColor
        );
    }

    const int visibleRows = 8;

    clampListSelection(
        browserCount,
        &browserSelected,
        &browserScroll,
        visibleRows
    );

    if (browserCount == 0)
    {
        drawCenteredText(
            "Thư mục trống",
            screenW / 2,
            300,
            font,
            grayColor
        );

        return;
    }

    for (int i = 0; i < visibleRows; i++)
    {
        int index = browserScroll + i;

        if (index >= browserCount)
            break;

        int y = 160 + i * 55;

        bool isDir = browserItems[index].isDirectory;
        bool marked = browserItems[index].isMarked;

        SDL_Color color;

        if (marked && index == browserSelected)
            color = (SDL_Color){70, 110, 170, 255};   /* boi den + dang tro */
        else if (marked)
            color = (SDL_Color){45, 85, 140, 255};    /* boi den */
        else if (index == browserSelected)
            color = (SDL_Color){48, 75, 115, 255};    /* dang tro */
        else
            color = (SDL_Color){35, 42, 57, 255};

        fillRect(40, y, 1190, 45, color);

        drawText(
            marked ? "[CHON]" : (isDir ? "[THU MUC]" : "[FILE]"),
            55, y + 10,
            smallFont,
            marked ? blueColor : (isDir ? greenColor : grayColor)
        );

        drawText(
            browserItems[index].name,
            190, y + 10,
            smallFont,
            whiteColor
        );
    }
}

/* =====================================================
   CHON THU MUC (thay cho viec go duong dan) - dung o Cai Dat
   ===================================================== */

/* Chia se viet hoa: du lieu nhap (dung chung voi hop chon file) */
#define SHARE_MAX_MB 1024

static char shName[128] = "";
static char shVersion[32] = "1.0";
static char shFile[MAX_PATH_LEN] = "";

/* The loai gui kem: 0 = tu dong (theo IGDB), con lai la ten the loai o trang chu */
#define SH_GENRE_COUNT 7
static const char *kShareGenres[SH_GENRE_COUNT] = {
    "Tự động (theo IGDB)",
    "Hành động",
    "Nhập vai",
    "Mô phỏng",
    "Phiêu lưu",
    "Sinh tồn",
    "Khác"
};
static int shGenre = 0;
static char shAuthor[80] = "";       /* khong bat buoc: ten tac gia viet hoa */
static char shTitleId[24] = "";     /* khong bat buoc: 16 ky tu 0-9 A-F */
static char shDesc[260] = "";        /* khong bat buoc: mo ta ngan */

/* Vung cua ban patch (gui kem "region=", dung dat ten file tren GitHub) */
#define SH_REGION_COUNT 7
static const char *kShareRegions[SH_REGION_COUNT] = {
    "Không ghi (chạy mọi vùng hoặc không rõ)",
    "Bản US (Mỹ)",
    "Bản EU (Châu Âu)",
    "Bản US + EU",
    "Bản Châu Á",
    "Bản JP (Nhật)",
    "Mọi vùng"
};
static const char *kShareRegionCodes[SH_REGION_COUNT] = {
    "", "us", "eu", "us__eu", "asia", "jp", "global"
};
static int shRegion = 0;
static bool shRegionPick = false;     /* bang chon vung dang mo */
static int shRegionSel = 0;
static char shNote[200] = "";         /* khong bat buoc: ghi chu cho nguoi tai */

#define SHRP_W 560
#define SHRP_ITEM_H 52
#define SHRP_H (84 + SH_REGION_COUNT * SHRP_ITEM_H + 20)
#define SHRP_X ((SCREEN_W - SHRP_W) / 2)
#define SHRP_Y ((SCREEN_H - SHRP_H) / 2)
static int shScroll = 0;              /* dong dau tien dang hien tren trang */
#define SH_ROWS 9                     /* so dong co the chon */
#define SH_VISIBLE 5
#define SH_SEND_W 200
#define SH_SEND_H 38
#define SH_SEND_X (SET_PANEL_X + SET_PANEL_W - SH_SEND_W - 24)
#define SH_SEND_Y (112 + 8)
static long long shFileSize = 0;
static bool shFileIsDir = false;                 /* true: nguoi dung chon thu muc, app tu nen thanh .zip */
static char shUploadPath[MAX_PATH_LEN] = "";    /* file se gui di (file chon, hoac file .zip tam) */
static long long shUploadSize = 0;
#define SH_TMP_ZIP STORE_DIR "/share_tmp.zip"

/* pkMode: 1 = thu muc tai patch, 2 = thu muc giai nen, 3 = chon file patch */
#define PK_ROWS 8
#define PK_MAX 1024
#define PK_BASE() (pkMode == 3 ? 0 : 1)

typedef struct {
    char name[256];
    bool isDir;
    long long size;
    char label[96];      /* ten game neu ten thu muc la Title ID */
} PkEntry;

static char pkPath[MAX_PATH_LEN] = "sdmc:/";
static PkEntry *pkEntries = NULL;
static int pkCount = 0;
static int pkSel = 0;
static int pkScroll = 0;
static char pkMessage[160] = "";

static int pkCompare(const void *a, const void *b)
{
    const PkEntry *x = (const PkEntry *)a;
    const PkEntry *y = (const PkEntry *)b;

    if (x->isDir != y->isDir)
        return x->isDir ? -1 : 1;

    return strcasecmp(x->name, y->name);
}

static bool pkIsPatchFile(const char *name)
{
    size_t len = strlen(name);

    if (len < 5)
        return false;

    return strcasecmp(name + len - 4, ".zip") == 0 ||
           strcasecmp(name + len - 3, ".7z") == 0 ||
           strcasecmp(name + len - 4, ".rar") == 0;
}

static void pkScan(const char *pathIn)
{
    char path[MAX_PATH_LEN];

    snprintf(path, sizeof(path), "%s", pathIn);

    if (!pkEntries)
        pkEntries = malloc(sizeof(PkEntry) * PK_MAX);

    pkCount = 0;
    pkSel = 0;
    pkScroll = 0;

    if (!pkEntries)
        return;

    DIR *dir = opendir(path);

    if (!dir)
    {
        snprintf(pkMessage, sizeof(pkMessage), "Không mở được thư mục này");
        return;
    }

    snprintf(pkPath, sizeof(pkPath), "%s", path);

    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL && pkCount < PK_MAX)
    {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;

        char full[MAX_PATH_LEN];

        if (!fmJoin(full, sizeof(full), path, entry->d_name))
            continue;

        struct stat st;

        if (stat(full, &st) != 0)
            continue;

        bool isDir = S_ISDIR(st.st_mode);

        if (!isDir && !(pkMode == 3 && pkIsPatchFile(entry->d_name)))
            continue;

        snprintf(pkEntries[pkCount].name, sizeof(pkEntries[pkCount].name),
                 "%s", entry->d_name);
        pkEntries[pkCount].isDir = isDir;
        pkEntries[pkCount].size = isDir ? 0 : (long long)st.st_size;
        pkEntries[pkCount].label[0] = '\0';

        u64 pkTid = 0;

        if (isDir && parseTitleIdName(entry->d_name, &pkTid))
            lookupTitleName(pkTid, pkEntries[pkCount].label,
                            sizeof(pkEntries[pkCount].label));

        pkCount++;
    }

    closedir(dir);

    if (pkCount > 1)
        qsort(pkEntries, pkCount, sizeof(PkEntry), pkCompare);
}

static void pkOpen(int mode)
{
    char start[MAX_PATH_LEN] = "";

    pkMessage[0] = '\0';
    pkMode = mode;

    if (mode == 1)
        snprintf(start, sizeof(start), "%s", userPatchDir);
    else if (mode == 2)
        snprintf(start, sizeof(start), "%s", userExtractDir);
    else if (shFile[0])
        fmParentOf(shFile, start, sizeof(start));

    if (start[0] && directoryExists(start))
        pkScan(start);
    else
        pkScan("sdmc:/");
}

/* Thong bao ngan o trang Cai Dat sau khi doi thu muc */
static char settingsNotice[160] = "";
static bool settingsNoticeBad = false;
static Uint32 settingsNoticeUntil = 0;

static void pkConfirm(void)
{
    char chosen[MAX_PATH_LEN];

    snprintf(chosen, sizeof(chosen), "%s", pkPath);

    size_t len = strlen(chosen);

    while (len > 6 && chosen[len - 1] == '/')
        chosen[--len] = '\0';

    if (pkMode == 1)
        snprintf(userPatchDir, sizeof(userPatchDir), "%s", chosen);
    else
        snprintf(userExtractDir, sizeof(userExtractDir), "%s", chosen);

    updatePathMacros();
    saveSettings();

    makeDirectory(userPatchDir);
    makeDirectory(userExtractDir);

    if (settingsSaveOk)
        snprintf(settingsNotice, sizeof(settingsNotice),
                 "Đã lưu: %s", chosen);
    else
        snprintf(settingsNotice, sizeof(settingsNotice),
                 "Không lưu được cài đặt vào thẻ SD (settings.json)");

    settingsNoticeBad = !settingsSaveOk;
    settingsNoticeUntil = SDL_GetTicks() + 4000;

    pkMode = 0;
}

static void pkGoUp(void)
{
    char current[MAX_PATH_LEN];

    snprintf(current, sizeof(current), "%s", pkPath);

    size_t len = strlen(current);

    while (len > 0 && current[len - 1] == '/')
        current[--len] = '\0';

    if (len == 0 || strcmp(current, "sdmc:") == 0)
    {
        pkMode = 0;   /* dang o goc: B = dong hop chon */
        return;
    }

    char childName[256];
    const char *slash = strrchr(current, '/');

    snprintf(childName, sizeof(childName), "%s", slash ? slash + 1 : "");

    char parent[MAX_PATH_LEN];

    fmParentOf(current, parent, sizeof(parent));
    pkScan(parent);

    for (int i = 0; i < pkCount; i++)
    {
        if (pkEntries[i].isDir && strcmp(pkEntries[i].name, childName) == 0)
        {
            pkSel = i + PK_BASE();
            clampListSelection(pkCount + PK_BASE(), &pkSel, &pkScroll,
                               PK_ROWS);
            break;
        }
    }
}

static void pkActivate(void)
{
    if (PK_BASE() && pkSel == 0)
    {
        pkConfirm();
        return;
    }

    int index = pkSel - PK_BASE();

    if (index < 0 || index >= pkCount)
        return;

    char next[MAX_PATH_LEN];

    if (!fmJoin(next, sizeof(next), pkPath, pkEntries[index].name))
        return;

    if (pkEntries[index].isDir)
    {
        pkMessage[0] = '\0';
        pkScan(next);
    }
    else
    {
        /* Mode 3: chon file patch */
        snprintf(shFile, sizeof(shFile), "%s", next);
        shFileSize = pkEntries[index].size;
        shFileIsDir = false;
        pkMode = 0;
    }
}

/* Mode 3: chon thu muc DANG TRO (neu khong tro vao thu muc nao thi lay thu muc dang xem)
   lam ban viet hoa; app se nen thanh .zip khi gui */
static void pkPickDir(void)
{
    char chosen[MAX_PATH_LEN];

    int index = pkSel - PK_BASE();

    if (index >= 0 && index < pkCount && pkEntries[index].isDir)
    {
        if (!fmJoin(chosen, sizeof(chosen), pkPath, pkEntries[index].name))
            return;
    }
    else
    {
        snprintf(chosen, sizeof(chosen), "%s", pkPath);
    }

    size_t len = strlen(chosen);

    while (len > 0 && chosen[len - 1] == '/')
        chosen[--len] = '\0';

    if (len == 0 || strcmp(chosen, "sdmc:") == 0)
    {
        snprintf(pkMessage, sizeof(pkMessage),
                 "Hãy mở vào thư mục chứa bản việt hóa, không chọn cả thẻ SD");
        return;
    }

    snprintf(shFile, sizeof(shFile), "%s", chosen);
    shFileSize = 0;
    shFileIsDir = true;
    pkMode = 0;
}

static void pkNewDir(void)
{
    if (pkMode == 3)
        return;

    char name[256] = "";

    if (!fmAskText("Nhap ten thu muc moi", name, sizeof(name)))
        return;

    char dest[MAX_PATH_LEN];

    if (strchr(name, '/') || !fmJoin(dest, sizeof(dest), pkPath, name))
    {
        snprintf(pkMessage, sizeof(pkMessage), "Tên thư mục không hợp lệ");
        return;
    }

    if (!directoryExists(dest) && mkdir(dest, 0777) != 0)
    {
        snprintf(pkMessage, sizeof(pkMessage), "Không tạo được thư mục");
        return;
    }

    char keep[MAX_PATH_LEN];

    snprintf(keep, sizeof(keep), "%s", pkPath);
    pkScan(keep);

    for (int i = 0; i < pkCount; i++)
    {
        if (strcmp(pkEntries[i].name, name) == 0)
        {
            pkSel = i + PK_BASE();
            clampListSelection(pkCount + PK_BASE(), &pkSel, &pkScroll,
                               PK_ROWS);
            break;
        }
    }
}

static void pkHandleInput(bool up, bool down, bool left, bool right,
                          u64 buttonsDown)
{
    if (up)
        pkSel--;

    if (down)
        pkSel++;

    if (left)
        pkSel -= PK_ROWS;

    if (right)
        pkSel += PK_ROWS;

    clampListSelection(pkCount + PK_BASE(), &pkSel, &pkScroll, PK_ROWS);

    /* Nut - : thoat han hop chon, khong can bam B nhieu lan */
    if (buttonsDown & HidNpadButton_Minus)
    {
        pkMode = 0;
        return;
    }

    if (buttonsDown & HidNpadButton_A)
        pkActivate();
    else if (buttonsDown & HidNpadButton_X)
    {
        if (pkMode == 3)
            pkPickDir();
        else
            pkConfirm();
    }
    else if (buttonsDown & HidNpadButton_Y)
        pkNewDir();
    else if (buttonsDown & HidNpadButton_B)
        pkGoUp();
}

#define PK_X 240
#define PK_Y 96
#define PK_W 800
#define PK_H 560
#define PK_LIST_Y (PK_Y + 112)
#define PK_PITCH 46
#define PK_ROW_H 40

static void pkScrollBy(int direction)
{
    pkSel += direction;
    clampListSelection(pkCount + PK_BASE(), &pkSel, &pkScroll, PK_ROWS);
}

static void pkTap(int tx, int ty)
{
    if (ty < PK_LIST_Y || ty >= PK_LIST_Y + PK_ROWS * PK_PITCH ||
        tx < PK_X || tx >= PK_X + PK_W)
        return;

    if ((ty - PK_LIST_Y) % PK_PITCH >= PK_ROW_H)
        return;

    int index = pkScroll + (ty - PK_LIST_Y) / PK_PITCH;

    if (index < 0 || index >= pkCount + PK_BASE())
        return;

    if (index == pkSel)
        pkActivate();
    else
        pkSel = index;
}

static void drawPicker(void)
{
    fillRound(0, 0, SCREEN_W, UI_FOOTER_Y, 0, (SDL_Color){30, 26, 34, 130});

    fillRound(PK_X, PK_Y, PK_W, PK_H, 18, uiLine);
    fillRound(PK_X + 1, PK_Y + 1, PK_W - 2, PK_H - 2, 17, uiCardBg);

    drawText(pkMode == 1 ? "Chọn thư mục tải patch" :
             pkMode == 2 ? "Chọn thư mục giải nén" :
                           "Chọn file patch hoặc thư mục",
             PK_X + 22, PK_Y + 14, font, uiInk);

    /* Duong dan hien tai */
    fillRound(PK_X + 20, PK_Y + 58, PK_W - 40, 36, 12, uiLine);
    fillRound(PK_X + 21, PK_Y + 59, PK_W - 42, 34, 11, uiPanel);

    {
        SDL_Rect clip = {PK_X + 28, PK_Y + 59, PK_W - 56, 34};

        SDL_RenderSetClipRect(renderer, &clip);
        drawText(pkPath, PK_X + 32, PK_Y + 66, smallFont, uiGreenDark);
        SDL_RenderSetClipRect(renderer, NULL);
    }

    clampListSelection(pkCount + PK_BASE(), &pkSel, &pkScroll, PK_ROWS);

    for (int i = 0; i < PK_ROWS; i++)
    {
        int index = pkScroll + i;

        if (index >= pkCount + PK_BASE())
            break;

        int y = PK_LIST_Y + i * PK_PITCH;
        bool isSelected = (index == pkSel);

        if (isSelected)
            fillRound(PK_X + 17, y - 3, PK_W - 34, PK_ROW_H + 6, 14,
                      uiGreenDark);

        if (PK_BASE() && index == 0)
        {
            fillRound(PK_X + 20, y, PK_W - 40, PK_ROW_H, 11, uiGreen);
            drawText("Chọn thư mục này", PK_X + 40, y + 9, smallFont,
                     whiteColor);
        }
        else
        {
            const PkEntry *e = &pkEntries[index - PK_BASE()];

            fillRound(PK_X + 20, y, PK_W - 40, PK_ROW_H, 11, uiLine);
            fillRound(PK_X + 21, y + 1, PK_W - 42, PK_ROW_H - 2, 10,
                      isSelected ? uiCardBg : uiPanel);

            drawFmIcon(PK_X + 34, y + 4, e->isDir);

            int sw = 0;
            int sh = 0;
            char sizeText[32] = "";

            if (!e->isDir)
            {
                formatDataSize(sizeText, sizeof(sizeText),
                               (int)(e->size / 1024));
                TTF_SizeUTF8(smallFont, sizeText, &sw, &sh);
                drawText(sizeText, PK_X + PK_W - 40 - sw, y + 9,
                         smallFont, uiMuted);
            }

            SDL_Rect clip = {PK_X + 76, y, PK_W - 76 - 60 - sw, PK_ROW_H};

            SDL_RenderSetClipRect(renderer, &clip);
            drawText(e->name, PK_X + 76, y + 9, smallFont, uiInk);

            if (e->label[0])
            {
                char tag[110];
                int nw = 0;
                int nh = 0;

                TTF_SizeUTF8(smallFont, e->name, &nw, &nh);
                snprintf(tag, sizeof(tag), "[%s]", e->label);
                drawText(tag, PK_X + 76 + nw + 14, y + 9, smallFont,
                         uiGreenDark);
            }

            SDL_RenderSetClipRect(renderer, NULL);
        }
    }

    if (pkCount == 0)
        drawText(pkMode == 3 ? "(Không có thư mục con hoặc file .zip/.7z/.rar)"
                             : "(Không có thư mục con)",
                 PK_X + 40, PK_LIST_Y + PK_BASE() * PK_PITCH + 9,
                 smallFont, uiMuted);

    if (pkMessage[0])
        drawText(pkMessage, PK_X + 24, PK_Y + PK_H - 34, smallFont, uiRed);

    drawFooterBar(false);

    int x = 30;

    if (pkMode == 3)
    {
        x = drawKeyHint(x, "A", "Mở / Chọn file", uiGreen);
        x = drawKeyHint(x, "X", "Chọn thư mục đang trỏ", uiGreen);
    }
    else
    {
        x = drawKeyHint(x, "A", "Mở", uiGreen);
        x = drawKeyHint(x, "X", "Chọn thư mục này", uiGreen);
        x = drawKeyHint(x, "Y", "Thư mục mới",
                        (SDL_Color){120, 118, 108, 255});
    }

    x = drawKeyHint(x, "B", "Lên", (SDL_Color){70, 110, 170, 255});
    x = drawKeyHint(x, "-", "Đóng", uiRed);

    (void)x;
}

/* =====================================================
   CAP NHAT UNG DUNG TU GITHUB
   Tai file .nro moi (SWITCH-VIET-HOA-STORE.nro) trong repo
   switch-viet-hoa-data. Dung ETag de biet da la ban moi nhat chua:
   khong doi -> GitHub tra 304, app bao "da la ban moi nhat".
   ===================================================== */

#define APP_UPDATE_URL \
"https://raw.githubusercontent.com/tranduyns2001/switch-viet-hoa-data/main/SWITCH-VIET-HOA-STORE.nro"

#define APP_ETAG_FILE STORE_DIR "/app.etag"

static SDL_Thread *updThread = NULL;
static SDL_atomic_t updPercent;
static SDL_atomic_t updDoneKb;
static SDL_atomic_t updTotalKb;
static SDL_atomic_t updCancel;
static char updMessage[200] = "";

typedef struct {
    CURL *curl;
    FILE *file;
    char tmpPath[MAX_PATH_LEN];
    char etag[256];
} UpdCtx;

static size_t updHeaderCb(char *buf, size_t size, size_t nitems, void *ud)
{
    UpdCtx *c = (UpdCtx *)ud;
    size_t n = size * nitems;

    if (n >= 5 && strncmp(buf, "HTTP/", 5) == 0)
        c->etag[0] = '\0';

    if (n > 5 && strncasecmp(buf, "etag:", 5) == 0)
    {
        const char *p = buf + 5;
        const char *end = buf + n;

        while (p < end && *p == ' ')
            p++;

        size_t l = 0;

        while (p + l < end && p[l] != '\r' && p[l] != '\n')
            l++;

        if (l >= sizeof(c->etag))
            l = sizeof(c->etag) - 1;

        memcpy(c->etag, p, l);
        c->etag[l] = '\0';
    }

    return n;
}

static size_t updWriteCb(void *data, size_t size, size_t nmemb, void *ud)
{
    UpdCtx *c = (UpdCtx *)ud;
    size_t bytes = size * nmemb;

    if (!c->file)
    {
        long code = 0;

        curl_easy_getinfo(c->curl, CURLINFO_RESPONSE_CODE, &code);

        if (code != 200)
            return 0;

        c->file = fopen(c->tmpPath, "wb");

        if (!c->file)
            return 0;
    }

    if (fwrite(data, 1, bytes, c->file) != bytes)
        return 0;

    return bytes;
}

static int updProgressCb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                         curl_off_t ultotal, curl_off_t ulnow)
{
    (void)clientp;
    (void)ultotal;
    (void)ulnow;

    if (dltotal > 0 && dlnow > 0)
    {
        SDL_AtomicSet(&updState, 2);
        SDL_AtomicSet(&updDoneKb, (int)(dlnow / 1024));
        SDL_AtomicSet(&updTotalKb, (int)(dltotal / 1024));
        SDL_AtomicSet(&updPercent, (int)(dlnow * 100 / dltotal));
    }

    return (!running || SDL_AtomicGet(&updCancel)) ? 1 : 0;
}

static void updFail(const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vsnprintf(updMessage, sizeof(updMessage), format, args);
    va_end(args);

    SDL_AtomicSet(&updState, -1);
}

/* ---- Phien ban nam trong ten file .nro tren GitHub ----
   Vi du: SWITCH-VIET-HOA-STORE-v2.2.nro  ->  phien ban 2.2
   App doc danh sach file trong repo, chon file co so phien ban cao nhat. */

#define APP_REPO_API \
"https://api.github.com/repos/tranduyns2001/switch-viet-hoa-data/contents/"

#define APP_NRO_PREFIX "SWITCH-VIET-HOA-STORE"
#define APP_VER_FILE STORE_DIR "/app.ver"

typedef struct {
    char name[160];
    char url[420];
    int v[3];
} LatestNro;

static bool verParse(const char *s, int v[3])
{
    v[0] = v[1] = v[2] = 0;

    while (*s && !isdigit((unsigned char)*s))
        s++;

    if (!*s)
        return false;

    for (int i = 0; i < 3; i++)
    {
        v[i] = atoi(s);

        while (isdigit((unsigned char)*s))
            s++;

        if (*s != '.' || !isdigit((unsigned char)s[1]))
            break;

        s++;
    }

    return true;
}

static int verCmp(const int a[3], const int b[3])
{
    for (int i = 0; i < 3; i++)
    {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }

    return 0;
}

static void verFormat(const int v[3], char *out, size_t size)
{
    if (v[2])
        snprintf(out, size, "v%d.%d.%d", v[0], v[1], v[2]);
    else
        snprintf(out, size, "v%d.%d", v[0], v[1]);
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} UpdBuf;

static size_t updBufWrite(void *p, size_t size, size_t nmemb, void *ud)
{
    UpdBuf *b = (UpdBuf *)ud;
    size_t bytes = size * nmemb;

    if (b->len + bytes + 1 > b->cap)
        return 0;

    memcpy(b->data + b->len, p, bytes);
    b->len += bytes;
    b->data[b->len] = '\0';

    return bytes;
}

/* true neu tim thay file .nro co SO PHIEN BAN trong ten */
static bool resolveLatestNro(LatestNro *out)
{
    memset(out, 0, sizeof(*out));

    UpdBuf b;

    b.cap = 200 * 1024;
    b.len = 0;
    b.data = malloc(b.cap);

    if (!b.data)
        return false;

    b.data[0] = '\0';

    CURL *curl = curl_easy_init();

    if (!curl)
    {
        free(b.data);
        return false;
    }

    struct curl_slist *headers =
        curl_slist_append(NULL, "Accept: application/vnd.github+json");

    curl_easy_setopt(curl, CURLOPT_URL, APP_REPO_API);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, updBufWrite);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);

    applyCommonCurlOptions(curl);

    CURLcode res = curl_easy_perform(curl);

    long code = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);

    bool found = false;

    if (res == CURLE_OK && code == 200)
    {
        const char *p = b.data;
        const char *endAll = b.data + b.len;

        while (p < endAll)
        {
            const char *seg = strstr(p, "\"name\"");

            if (!seg)
                break;

            const char *next = strstr(seg + 6, "\"name\"");
            const char *segEnd = next ? next : endAll;

            char name[160] = "";
            char url[420] = "";

            jsonGetString(seg, segEnd, "name", name, sizeof(name));
            jsonGetString(seg, segEnd, "download_url", url, sizeof(url));

            size_t pl = strlen(APP_NRO_PREFIX);
            size_t nl = strlen(name);

            if (url[0] && nl > pl + 4 &&
                strncasecmp(name, APP_NRO_PREFIX, pl) == 0 &&
                strcasecmp(name + nl - 4, ".nro") == 0)
            {
                int v[3];
                char mid[160];

                snprintf(mid, sizeof(mid), "%s", name + pl);

                if (verParse(mid, v) && (v[0] || v[1] || v[2]) &&
                    (!found || verCmp(v, out->v) > 0))
                {
                    found = true;
                    memcpy(out->v, v, sizeof(v));
                    snprintf(out->name, sizeof(out->name), "%s", name);
                    snprintf(out->url, sizeof(out->url), "%s", url);
                }
            }

            p = segEnd;
        }
    }

    free(b.data);

    return found;
}

/* Phien ban dang chay: neu da tu cap nhat qua app thi lay so da luu (file app.ver),
   con cai tay / build lai thi lay UI_VERSION_TEXT.
   app.ver gom 2 dong: so phien ban da cai, va UI_VERSION_TEXT cua ban build luc do. */
static void appLoadInstalledVersion(void)
{
    char text[96] = "";
    char verLine[32] = "";
    char builtLine[32] = "";

    snprintf(appVerText, sizeof(appVerText), "%s", UI_VERSION_TEXT);

    FILE *f = fopen(APP_VER_FILE, "rb");

    if (!f)
        return;

    size_t got = fread(text, 1, sizeof(text) - 1, f);

    text[got] = '\0';
    fclose(f);

    char *nl = strchr(text, '\n');

    if (nl)
    {
        *nl = '\0';
        snprintf(builtLine, sizeof(builtLine), "%s", nl + 1);
    }

    snprintf(verLine, sizeof(verLine), "%s", text);

    for (char *p = builtLine; *p; p++)
    {
        if (*p == '\r' || *p == '\n')
            *p = '\0';
    }

    /* Chi tin so da luu neu ban build hien tai van la ban luc cap nhat */
    if (verLine[0] && strcmp(builtLine, UI_VERSION_TEXT) == 0)
        snprintf(appVerText, sizeof(appVerText), "%s", verLine);
}

/* Sua "display_version" trong NACP cua file .nro (hbmenu doc so phien ban tu day).
   Cau truc: NRO0 (size o 0x18) -> ngay sau do la "ASET"; ASET+0x18 = offset NACP
   (tinh tu ASET), ASET+0x20 = size NACP; display_version nam o NACP+0x3060 (16 byte). */
static bool nroPatchVersion(const char *path, const char *version)
{
    FILE *f = fopen(path, "r+b");

    if (!f)
        return false;

    bool ok = false;
    unsigned char hdr[0x20];
    uint32_t nroSize = 0;

    if (fseek(f, 0, SEEK_SET) == 0 && fread(hdr, 1, 0x20, f) == 0x20 &&
        memcmp(hdr + 0x10, "NRO0", 4) == 0)
    {
        memcpy(&nroSize, hdr + 0x18, 4);

        unsigned char aset[0x38];

        if (fseek(f, (long)nroSize, SEEK_SET) == 0 &&
            fread(aset, 1, sizeof(aset), f) == sizeof(aset) &&
            memcmp(aset, "ASET", 4) == 0)
        {
            uint64_t nacpOff = 0;
            uint64_t nacpSize = 0;

            memcpy(&nacpOff, aset + 0x18, 8);
            memcpy(&nacpSize, aset + 0x20, 8);

            if (nacpSize >= 0x3070)
            {
                char ver[16] = {0};

                snprintf(ver, sizeof(ver), "%s", version);

                if (fseek(f, (long)(nroSize + nacpOff + 0x3060), SEEK_SET) == 0 &&
                    fwrite(ver, 1, sizeof(ver), f) == sizeof(ver))
                    ok = true;
            }
        }
    }

    fclose(f);

    return ok;
}

static int updThreadMain(void *unused)
{
    (void)unused;

    UpdCtx *c = calloc(1, sizeof(UpdCtx));

    if (!c)
    {
        updFail("Không đủ bộ nhớ");
        return 0;
    }

    int n = snprintf(c->tmpPath, sizeof(c->tmpPath), "%s.part", appPath);

    if (n < 0 || (size_t)n >= sizeof(c->tmpPath))
    {
        updFail("Đường dẫn app quá dài");
        free(c);
        return 0;
    }

    char oldEtag[256] = "";
    FILE *ef = fopen(APP_ETAG_FILE, "rb");

    if (ef)
    {
        size_t got = fread(oldEtag, 1, sizeof(oldEtag) - 1, ef);

        oldEtag[got] = '\0';
        fclose(ef);

        for (size_t i = 0; oldEtag[i]; i++)
        {
            if (oldEtag[i] == '\r' || oldEtag[i] == '\n')
            {
                oldEtag[i] = '\0';
                break;
            }
        }
    }

    /* File .nro co so phien ban trong ten: so voi phien ban dang chay */
    char dlUrl[440];
    LatestNro latest;
    bool versioned = resolveLatestNro(&latest);

    snprintf(dlUrl, sizeof(dlUrl), "%s", APP_UPDATE_URL);

    if (versioned)
    {
        int cur[3];

        verParse(appVerText, cur);

        if (verCmp(latest.v, cur) == 0)
        {
            SDL_AtomicSet(&updState, 3);
            free(c);
            return 0;
        }

        snprintf(dlUrl, sizeof(dlUrl), "%s", latest.url);
        oldEtag[0] = '\0';   /* tai that, khong dung ETag */
    }

    CURL *curl = curl_easy_init();

    if (!curl)
    {
        updFail("Không khởi tạo được kết nối");
        free(c);
        return 0;
    }

    c->curl = curl;

    struct curl_slist *headers = NULL;

    if (oldEtag[0])
    {
        char line[300];

        snprintf(line, sizeof(line), "If-None-Match: %s", oldEtag);
        headers = curl_slist_append(headers, line);
    }

    curl_easy_setopt(curl, CURLOPT_URL, dlUrl);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, updWriteCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, c);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, updHeaderCb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, c);

    if (headers)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 900L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, updProgressCb);

    CURLcode result = curl_easy_perform(curl);

    long httpCode = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (headers)
        curl_slist_free_all(headers);

    if (c->file)
    {
        fclose(c->file);
        c->file = NULL;
    }

    if (SDL_AtomicGet(&updCancel))
    {
        remove(c->tmpPath);
        updFail("Đã hủy cập nhật");
        free(c);
        return 0;
    }

    if (httpCode == 304)
    {
        remove(c->tmpPath);
        SDL_AtomicSet(&updState, 3);
        free(c);
        return 0;
    }

    if (result != CURLE_OK || httpCode != 200)
    {
        remove(c->tmpPath);

        if (httpCode == 404)
            updFail("Chưa có file SWITCH-VIET-HOA-STORE.nro trên GitHub");
        else if (result != CURLE_OK)
            updFail("Lỗi mạng: curl %d", (int)result);
        else
            updFail("Lỗi máy chủ: HTTP %ld", httpCode);

        free(c);
        return 0;
    }

    /* Kiem tra file tai ve that su la .nro (chuoi "NRO0" o offset 0x10) */
    {
        bool valid = false;
        FILE *chk = fopen(c->tmpPath, "rb");

        if (chk)
        {
            unsigned char head[0x14];

            if (fread(head, 1, sizeof(head), chk) == sizeof(head) &&
                memcmp(head + 0x10, "NRO0", 4) == 0)
                valid = true;

            fclose(chk);
        }

        if (!valid)
        {
            remove(c->tmpPath);
            updFail("File tải về không phải bản .nro hợp lệ");
            free(c);
            return 0;
        }
    }

    /* Cho hbmenu hien dung so phien ban: ghi so trong ten file vao thong tin .nro
       (khong sua duoc thi thoi, ban cap nhat van chay binh thuong) */
    if (versioned)
    {
        char vt[24];

        verFormat(latest.v, vt, sizeof(vt));
        nroPatchVersion(c->tmpPath, vt[0] == 'v' ? vt + 1 : vt);
    }

    /* Tai du + hop le roi moi doi ten thanh .new (tranh file dang tai do bi ap dung) */
    {
        char finalNew[MAX_PATH_LEN];

        snprintf(finalNew, sizeof(finalNew), "%s.new", appPath);
        remove(finalNew);

        if (rename(c->tmpPath, finalNew) != 0)
        {
            remove(c->tmpPath);
            updFail("Không lưu được file cập nhật (lỗi %d)", errno);
            free(c);
            return 0;
        }
    }

    /*
       KHONG thay file app o day: luc dang chay, file .nro dang bi he thong
       giu mo (romfs doc tu chinh no) nen doi ten se bi tu choi.
       File moi nam o "<app>.nro.new"; viec thay duoc lam khi app thoat
       (sau romfsExit) hoac ngay luc mo app lan sau (truoc romfsInit).
    */
    if (versioned)
    {
        char vt[24];
        FILE *vf;

        verFormat(latest.v, vt, sizeof(vt));
        vf = fopen(APP_VER_FILE, "wb");

        if (vf)
        {
            fprintf(vf, "%s\n%s", vt, UI_VERSION_TEXT);
            fclose(vf);
        }
    }

    if (c->etag[0])
    {
        FILE *wf = fopen(APP_ETAG_FILE, "wb");

        if (wf)
        {
            fputs(c->etag, wf);
            fclose(wf);
        }
    }

    SDL_AtomicSet(&updState, 4);

    free(c);

    return 0;
}

/* ---- Tu kiem tra am tham luc mo app: co ban moi thi hien thong bao tren dau ---- */

static SDL_Thread *updPeekThread = NULL;
static bool updPeeked = false;

static size_t updPeekWrite(void *data, size_t size, size_t nmemb, void *ud)
{
    (void)data;
    (void)size;
    (void)nmemb;
    (void)ud;

    return 0;   /* chi can header, bo than file */
}

static int updPeekMain(void *unused)
{
    (void)unused;

    /* Uu tien: file .nro co so phien ban trong ten (vd ...-v2.2.nro) */
    {
        LatestNro latest;

        if (resolveLatestNro(&latest))
        {
            int cur[3];

            verParse(appVerText, cur);

            if (verCmp(latest.v, cur) != 0)
            {
                verFormat(latest.v, updAvailVer, sizeof(updAvailVer));
                SDL_AtomicSet(&updAvail, 1);
            }

            return 0;
        }
    }

    UpdCtx *c = calloc(1, sizeof(UpdCtx));

    if (!c)
        return 0;

    char oldEtag[256] = "";
    FILE *ef = fopen(APP_ETAG_FILE, "rb");

    if (ef)
    {
        size_t got = fread(oldEtag, 1, sizeof(oldEtag) - 1, ef);

        oldEtag[got] = '\0';
        fclose(ef);

        for (size_t i = 0; oldEtag[i]; i++)
        {
            if (oldEtag[i] == '\r' || oldEtag[i] == '\n')
            {
                oldEtag[i] = '\0';
                break;
            }
        }
    }

    CURL *curl = curl_easy_init();

    if (!curl)
    {
        free(c);
        return 0;
    }

    c->curl = curl;

    struct curl_slist *headers = NULL;

    if (oldEtag[0])
    {
        char line[300];

        snprintf(line, sizeof(line), "If-None-Match: %s", oldEtag);
        headers = curl_slist_append(headers, line);
    }

    curl_easy_setopt(curl, CURLOPT_URL, APP_UPDATE_URL);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, updPeekWrite);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, updHeaderCb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, c);

    if (headers)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);

    curl_easy_perform(curl);   /* 200 se bi cat o phan than: that bai la binh thuong */

    long httpCode = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (headers)
        curl_slist_free_all(headers);

    if (httpCode == 200 && c->etag[0])
    {
        if (!oldEtag[0])
        {
            /* Lan dau: coi ban dang co tren GitHub la moc, chua bao gi */
            makeDirectory(STORE_DIR);

            FILE *wf = fopen(APP_ETAG_FILE, "wb");

            if (wf)
            {
                fputs(c->etag, wf);
                fclose(wf);
            }
        }
        else
        {
            SDL_AtomicSet(&updAvail, 1);
        }
    }

    free(c);

    return 0;
}

/* Thay file app bang "<app>.nro.new" neu co (an toan: loi thi khoi phuc ban cu).
   Phai goi luc romfs CHUA mo hoac da dong. Tra ve true neu khong co gi / thanh cong. */
static bool appSwapPending(void)
{
    char newPath[MAX_PATH_LEN];
    char bakPath[MAX_PATH_LEN];

    if (strncmp(appPath, "sdmc:/", 6) != 0)
        return true;

    if (snprintf(newPath, sizeof(newPath), "%s.new", appPath) >= (int)sizeof(newPath) ||
        snprintf(bakPath, sizeof(bakPath), "%s.bak", appPath) >= (int)sizeof(bakPath))
        return true;

    FILE *chk = fopen(newPath, "rb");

    if (!chk)
        return true;

    unsigned char head[0x14];
    bool valid = fread(head, 1, sizeof(head), chk) == sizeof(head) &&
                 memcmp(head + 0x10, "NRO0", 4) == 0;

    fclose(chk);

    if (!valid)
    {
        remove(newPath);
        return true;
    }

    remove(bakPath);

    if (rename(appPath, bakPath) != 0)
    {
        updFail("Không thay được file app (lỗi %d)", errno);
        return false;
    }

    if (rename(newPath, appPath) != 0)
    {
        int err = errno;

        rename(bakPath, appPath);
        updFail("Không ghi được file app mới (lỗi %d)", err);
        return false;
    }

    remove(bakPath);

    return true;
}

static void startAppUpdate(void)
{
    int state = SDL_AtomicGet(&updState);

    if (state == 1 || state == 2 || state == 4)
        return;

    if (updThread)
    {
        SDL_WaitThread(updThread, NULL);
        updThread = NULL;
    }

    size_t len = strlen(appPath);

    if (strncmp(appPath, "sdmc:/", 6) != 0 || len < 10 ||
        strcasecmp(appPath + len - 4, ".nro") != 0)
    {
        updFail("Không xác định được file app. Hãy mở app từ hbmenu.");
        return;
    }

    /* Cap nhat ghi de chinh file app: bat buoc co cacert.pem de kiem tra HTTPS */
    if (!fileIsReadable(CA_BUNDLE_ROMFS) && !fileIsReadable(CA_BUNDLE_SD))
    {
        updFail("Thiếu cacert.pem nên không thể cập nhật an toàn (xem hướng dẫn build)");
        return;
    }

    SDL_AtomicSet(&updPercent, 0);
    SDL_AtomicSet(&updDoneKb, 0);
    SDL_AtomicSet(&updTotalKb, 0);
    SDL_AtomicSet(&updCancel, 0);
    SDL_AtomicSet(&updState, 1);

    updThread = SDL_CreateThreadWithStackSize(
        updThreadMain, "AppUpdate", THREAD_STACK_SIZE, NULL);

    if (!updThread)
        updFail("Không tạo được luồng cập nhật");
}


// ------------------------------------------------------------
// SETTINGS PAGE
// ------------------------------------------------------------

/* =====================================================
   TRANG CAI DAT (tab 4) - bo cuc theo anh mau, mau theo Kho Viet Hoa
   ===================================================== */

#define SET_PANEL_X 280
#define SET_PANEL_W 720

/* Mot dong cai dat: nhan nho tren, o gia tri ben duoi, "A  Doi" ben phai */
static void drawSettingRow(int y, const char *label, const char *value,
                           SDL_Color valueColor, const char *action,
                           bool focused)
{
    const int rx = SET_PANEL_X + 20;
    const int rw = SET_PANEL_W - 40;
    const int by = y + 25;
    const int bh = 40;

    drawText(label, rx + 2, y, smallFont, uiMuted);

    if (focused)
        fillRound(rx - 4, by - 4, rw + 8, bh + 8, 15, uiGreenDark);

    fillRound(rx, by, rw, bh, 12, uiLine);
    fillRound(rx + 1, by + 1, rw - 2, bh - 2, 11, uiPanel);

    int actionW = 0;

    if (action && action[0])
    {
        int lw = 0;
        int lh = 0;

        TTF_SizeUTF8(smallFont, action, &lw, &lh);

        int labelX = rx + rw - 16 - lw;

        drawText(action, labelX, by + 9, smallFont, uiMuted);

        fillRound(labelX - 32, by + 8, 24, 24, 12, uiGreen);
        drawCenteredText("A", labelX - 20, by + 9, smallFont, whiteColor);

        actionW = lw + 32 + 8 + 16;
    }

    SDL_Rect clip = {rx + 8, by, rw - 16 - actionW, bh};

    SDL_RenderSetClipRect(renderer, &clip);
    drawText(value, rx + 14, by + 9, smallFont, valueColor);
    SDL_RenderSetClipRect(renderer, NULL);
}

/* ---- Cai Dat (v1.18): the thong tin ben trai + danh sach nhom ben phai ---- */
#define SETV_LEFT_X 40
#define SETV_LEFT_W 360
#define SETV_RIGHT_X 420
#define SETV_RIGHT_W 820
#define SETV_TOP 112
#define SETV_H 548
#define SETV_ROW_H 64
#define SETV_ROW_COUNT 6

/* Toa do dong i (0-4) trong cot phai (dung chung cho ve va cham) */
static int settingsRowY(int i)
{
    /* Nhom "Luu tru" (0-2) va nhom "Du lieu & ung dung" (3-5) */
    if (i < 3)
        return SETV_TOP + 44 + i * (SETV_ROW_H + 8);

    return SETV_TOP + 44 + 3 * (SETV_ROW_H + 8) + 40 + (i - 3) * (SETV_ROW_H + 8);
}

/* Bieu tuong nho ve bang hinh khoi (khong can file anh) */
static void drawSettingIcon(int kind, int x, int y, SDL_Color c)
{
    SDL_Color bg = {(Uint8)(255 - (255 - c.r) / 7), (Uint8)(255 - (255 - c.g) / 7),
                    (Uint8)(255 - (255 - c.b) / 7), 255};

    fillRound(x, y, 44, 44, 13, bg);

    if (kind == 0 || kind == 1)
    {
        /* Thu muc */
        fillRound(x + 10, y + 13, 12, 6, 2, c);
        fillRound(x + 10, y + 16, 24, 16, 3, c);

        if (kind == 1)
        {
            /* dau tich nho mau trang = thu muc da cai */
            fillRect(x + 17, y + 24, 3, 5, whiteColor);
            fillRect(x + 19, y + 26, 8, 3, whiteColor);
            fillRect(x + 25, y + 20, 3, 8, whiteColor);
        }
    }
    else if (kind == 2)
    {
        /* Hop luu tru (file nen) */
        fillRound(x + 9, y + 12, 26, 7, 2, c);
        fillRound(x + 11, y + 20, 22, 13, 2, c);
        fillRect(x + 18, y + 23, 8, 3, whiteColor);
    }
    else if (kind == 3)
    {
        /* Danh sach */
        for (int k = 0; k < 3; k++)
        {
            fillRound(x + 10, y + 13 + k * 7, 5, 5, 2, c);
            fillRound(x + 18, y + 14 + k * 7, 16, 3, 1, c);
        }
    }
    else
    {
        /* Mui ten len (cap nhat) */
        for (int k = 0; k < 7; k++)
            fillRect(x + 22 - k * 2, y + 11 + k * 2, 1 + k * 4, 2, c);

        fillRect(x + 19, y + 24, 7, 10, c);
    }
}

/* Cong tac bat / tat */
static void drawToggle(int x, int y, bool on)
{
    fillRound(x, y, 62, 34, 17, on ? uiOk : uiLine);
    fillRound(on ? x + 31 : x + 3, y + 3, 28, 28, 14, whiteColor);
}

/* 1 dong cai dat kieu the: bieu tuong | tieu de + mo ta | ben phai */
static void drawSettingCard(int i, int iconKind, SDL_Color iconColor,
                            const char *title, const char *sub,
                            SDL_Color subColor, const char *action,
                            const char *badge, SDL_Color badgeColor,
                            int toggle /* -1 = khong, 0/1 = tat/bat */)
{
    const int x = SETV_RIGHT_X + 18;
    const int w = SETV_RIGHT_W - 36;
    const int y = settingsRowY(i);
    const int h = SETV_ROW_H;
    bool sel = (selected == i);

    if (sel)
    {
        fillRound(x - 3, y - 3, w + 6, h + 6, 17, uiGreen);
        fillRound(x, y, w, h, 14, uiSelBg);
    }
    else
    {
        fillRound(x, y, w, h, 14, uiLine);
        fillRound(x + 1, y + 1, w - 2, h - 2, 13, uiPanel);
    }

    drawSettingIcon(iconKind, x + 14, y + 10, iconColor);

    /* Ben phai: cong tac, hoac "A  <lenh>" khi dang chon, hoac dau > */
    int rightW = 0;

    if (toggle >= 0)
    {
        drawToggle(x + w - 80, y + 15, toggle == 1);
        rightW = 96;
    }
    else if (action && action[0])
    {
        int lw = 0;
        int lh = 0;

        TTF_SizeUTF8(smallFont, action, &lw, &lh);

        if (sel)
        {
            int pw = lw + 52;
            int px = x + w - 16 - pw;

            fillRound(px, y + 15, pw, 34, 17, uiGreen);
            fillRound(px + 6, y + 20, 24, 24, 12, whiteColor);
            drawCenteredText("A", px + 18, y + 21, smallFont, uiGreen);
            drawText(action, px + 38, y + 21, smallFont, whiteColor);
            rightW = pw + 24;
        }
        else
        {
            drawText(action, x + w - 40 - lw, y + 21, smallFont, uiMuted);
            drawText("›", x + w - 26, y + 17, font, uiMuted);
            rightW = lw + 56;
        }
    }

    int tx = x + 72;
    int tw = w - 72 - rightW - 12;

    /* Nhan nho canh tieu de (vd "CÀI THẲNG") */
    int titleW = 0;
    int th = 0;

    TTF_SizeUTF8(midFont, title, &titleW, &th);
    drawTextFit(title, tx, y + 6, tw, midFont, uiInk);

    if (badge && badge[0] && titleW + 140 < tw)
    {
        int bw = 0;
        int bh = 0;

        TTF_SizeUTF8(smallFont, badge, &bw, &bh);
        fillRound(tx + titleW + 12, y + 7, bw + 20, 26, 13, badgeColor);
        drawText(badge, tx + titleW + 22, y + 9, smallFont, whiteColor);
    }

    drawTextMarquee(sub, tx, y + 37, tw, smallFont, subColor, sel);
}

/* The ben trai: logo, phien ban, the SD, so game */
static void drawSettingsInfoCard(int updNow)
{
    const int x = SETV_LEFT_X;
    const int y = SETV_TOP;
    const int w = SETV_LEFT_W;
    const int h = SETV_H;
    const int cx = x + w / 2;

    fillRound(x, y, w, h, 20, uiLine);
    fillRound(x + 1, y + 1, w - 2, h - 2, 19, uiCardBg);

    /* Dai mau tren cung */
    fillRound(x + 1, y + 1, w - 2, 92, 19, uiGreen);
    fillRect(x + 1, y + 60, w - 2, 33, uiGreen);
    fillRect(x + 1, y + 93, w - 2, 4, uiGold);

    /* Logo (lon hon trang chu) */
    {
        const int s = 88;
        const int lx = cx - s / 2;
        const int ly = y + 46;

        fillRound(lx - 5, ly - 5, s + 10, s + 10, 22, whiteColor);

        if (homeLogoState == 0)
            drawHomeLogo(-200, -200);   /* nap logo lan dau (ve ngoai man hinh) */

        if (homeLogoState == 1 && homeLogoTex)
        {
            SDL_Rect dst = {lx, ly, s, s};

            SDL_RenderCopy(renderer, homeLogoTex, NULL, &dst);
        }
        else
        {
            fillRound(lx, ly, s, s, 18, uiGreen);
            drawStarShape(cx, ly + s / 2 + 2, 30, (SDL_Color){255, 214, 64, 255});
        }
    }

    drawCenteredText("SWITCH VIỆT HÓA", cx, y + 150, font, uiInk);

    /* Vien phien ban + trang thai cap nhat */
    {
        char ver[48];
        int vw = 0;
        int vh = 0;

        snprintf(ver, sizeof(ver), "Phiên bản %s", appVerText);
        TTF_SizeUTF8(smallFont, ver, &vw, &vh);
        fillRound(cx - vw / 2 - 14, y + 190, vw + 28, 30, 15,
                  (SDL_Color){250, 238, 212, 255});
        drawCenteredText(ver, cx, y + 194, smallFont, (SDL_Color){150, 100, 20, 255});

        const char *st = "Đang dùng bản mới nhất";
        SDL_Color sc = uiOk;

        if (updNow == 1)
        {
            st = "Đang kiểm tra bản mới...";
            sc = uiMuted;
        }
        else if (updNow == 2)
        {
            st = "Đang tải bản mới...";
            sc = uiGreenDark;
        }
        else if (updNow < 0)
        {
            st = "Kiểm tra cập nhật bị lỗi";
            sc = uiRed;
        }
        else if (SDL_AtomicGet(&updAvail))
        {
            st = "Có bản cập nhật mới!";
            sc = (SDL_Color){214, 140, 40, 255};
        }
        else if (updNow != 3)
        {
            st = "Chưa kiểm tra cập nhật";
            sc = uiMuted;
        }

        drawCenteredText(st, cx, y + 230, smallFont, sc);
    }

    fillRect(x + 24, y + 270, w - 48, 1, uiLine);

    /* The SD */
    drawText("Thẻ SD", x + 24, y + 286, smallFont, uiMuted);

    if (homeStat.sdOk)
    {
        char used[32];
        char total[32];
        char pct[16];
        int pw = 0;
        int ph = 0;

        formatDataSize(used, sizeof(used), homeStat.sdUsedKb);
        formatDataSize(total, sizeof(total), homeStat.sdTotalKb);
        snprintf(pct, sizeof(pct), "%d%%", homeStat.sdPercent);
        TTF_SizeUTF8(smallFont, pct, &pw, &ph);
        drawText(pct, x + w - 24 - pw, y + 286, smallFont,
                 homeStat.sdPercent >= 90 ? uiRed : uiInk);

        const int bw = w - 48;
        int fw = bw * homeStat.sdPercent / 100;

        fillRound(x + 24, y + 316, bw, 14, 7, uiLine);

        if (fw > 14)
            fillRound(x + 24, y + 316, fw, 14, 7,
                      homeStat.sdPercent >= 90 ? uiRed : uiGreen);

        char line[80];

        snprintf(line, sizeof(line), "Đã dùng %s / %s", used, total);
        drawText(line, x + 24, y + 338, smallFont, uiMuted);
    }
    else
    {
        drawText("Không đọc được dung lượng", x + 24, y + 316, smallFont, uiMuted);
    }

    /* 2 o so lieu */
    {
        const int by = y + 388;
        const int bw = (w - 48 - 14) / 2;
        const int bh = 132;
        char num[16];

        for (int k = 0; k < 2; k++)
        {
            int bx = x + 24 + k * (bw + 14);

            fillRound(bx, by, bw, bh, 14, uiPanel);
            snprintf(num, sizeof(num), "%d", k == 0 ? gameCount : downloadedGameCount);
            drawCenteredText(num, bx + bw / 2, by + 24, titleFont,
                             k == 0 ? uiGreen : uiOk);
            drawCenteredText(k == 0 ? "Game trên kho" :
                             (installMode == 1 ? "Game đã tải" : "Game đã cài"),
                             bx + bw / 2, by + 84, smallFont, uiMuted);
        }
    }
}

static void drawSettingsPage(void)
{
    drawTabFrame(4);

    int updNow = SDL_AtomicGet(&updState);

    drawSettingsInfoCard(updNow);

    /* Cot phai */
    fillRound(SETV_RIGHT_X, SETV_TOP, SETV_RIGHT_W, SETV_H, 20, uiLine);
    fillRound(SETV_RIGHT_X + 1, SETV_TOP + 1, SETV_RIGHT_W - 2, SETV_H - 2,
              19, uiCardBg);

    drawText("LƯU TRỮ", SETV_RIGHT_X + 24, SETV_TOP + 16, smallFont, uiGreen);
    drawText("DỮ LIỆU & ỨNG DỤNG", SETV_RIGHT_X + 24, settingsRowY(3) - 30,
             smallFont, uiGreen);

    bool autoMode = (installMode == 0);
    char modSub[MAX_PATH_LEN + 48];
    char dlSub[MAX_PATH_LEN + 48];

    snprintf(modSub, sizeof(modSub), "%s  •  %s", userExtractDir,
             autoMode ? "patch tự cài vào đây" : "nơi bạn dán patch");
    snprintf(dlSub, sizeof(dlSub), "%s  •  %s", userPatchDir,
             autoMode ? "chỉ dùng tạm khi tải" : "bản giải nén để chép tay");

    drawSettingCard(0, 1, uiOk,
                    autoMode ? "Cách cài: Tự động" : "Cách cài: Thủ công",
                    autoMode ? "Tải xong tự cài vào thư mục mod của CFW, mở game là chơi"
                             : "Tải về giải nén ở Đã Tải > Đã tải, bạn tự chép tay",
                    uiMuted, "", autoMode ? "TỰ ĐỘNG" : "THỦ CÔNG",
                    autoMode ? uiOk : (SDL_Color){214, 140, 40, 255},
                    autoMode ? 1 : 0);

    drawSettingCard(1, 0, uiGreen, "Thư mục mod của CFW (Đã cài)", modSub,
                    uiMuted, "Đổi", "", uiOk, -1);

    drawSettingCard(2, 2, uiGold, "Thư mục tải patch (Đã tải)", dlSub,
                    uiMuted, "Đổi", "", uiOk, -1);

    /* Danh sach game tren GitHub */
    char githubText[120];
    SDL_Color githubColor = uiMuted;
    int githubState = SDL_AtomicGet(&githubStatus);

    if (githubState == 0)
    {
        snprintf(githubText, sizeof(githubText), "Đang tải danh sách...");
    }
    else if (githubState == 1)
    {
        snprintf(githubText, sizeof(githubText),
                 "Đã tải xong %d game từ GitHub", gameCount);
        githubColor = uiOk;
    }
    else
    {
        int curlCode = SDL_AtomicGet(&githubCurlCode);
        int httpCode = SDL_AtomicGet(&githubHttpCode);

        if (curlCode != 0)
            snprintf(githubText, sizeof(githubText),
                     "Lỗi tải: curl %d (đang dùng dữ liệu dự phòng)", curlCode);
        else if (httpCode != 200)
            snprintf(githubText, sizeof(githubText),
                     "Lỗi tải: HTTP %d (đang dùng dữ liệu dự phòng)", httpCode);
        else
            snprintf(githubText, sizeof(githubText),
                     "Lỗi: JSON sai định dạng (đang dùng dữ liệu dự phòng)");

        githubColor = uiRed;
    }

    /* Bat / tat viet hoa tung game */
    {
        static Uint32 vhTick = 0;
        static int vhOn = 0;
        static int vhOff = 0;
        char vhSub[120];

        if (vhSummaryDirty || vhTick == 0 || SDL_GetTicks() - vhTick > 30000)
        {
            vhSummaryDirty = false;
            vhBuild();
            vhCounts(&vhOn, &vhOff);
            vhTick = SDL_GetTicks();
        }

        if (vhOn + vhOff == 0)
            snprintf(vhSub, sizeof(vhSub), "Chưa có game nào cài việt hóa trên máy");
        else
            snprintf(vhSub, sizeof(vhSub), "%d game đang bật, %d game đang tắt", vhOn,
                     vhOff);

        drawSettingCard(3, 1, uiOk, "Bật / tắt / xóa việt hóa từng game", vhSub, uiMuted,
                        "Mở", "", uiOk, -1);
    }

    drawSettingCard(4, 3, (SDL_Color){70, 110, 170, 255}, "Danh sách game",
                    githubText, githubColor,
                    SDL_AtomicGet(&githubDone) ? "Tải lại" : "", "", uiOk, -1);

    /* Cap nhat ung dung */
    char updText[220];
    SDL_Color updColor = uiMuted;
    const char *updAction = "Kiểm tra";
    const char *updBadge = "";

    if (updNow == 1)
    {
        snprintf(updText, sizeof(updText), "Đang kiểm tra bản mới...  (B: hủy)");
        updAction = "";
    }
    else if (updNow == 2)
    {
        char doneText[32];
        char totalText[32];

        formatDataSize(doneText, sizeof(doneText), SDL_AtomicGet(&updDoneKb));
        formatDataSize(totalText, sizeof(totalText), SDL_AtomicGet(&updTotalKb));

        snprintf(updText, sizeof(updText), "Đang tải: %d%%  (%s / %s)  (B: hủy)",
                 SDL_AtomicGet(&updPercent), doneText, totalText);
        updColor = uiGreenDark;
        updAction = "";
    }
    else if (updNow == 3)
    {
        snprintf(updText, sizeof(updText), "Bạn đang dùng bản mới nhất");
        updColor = uiOk;
        updAction = "Kiểm tra lại";
    }
    else if (updNow == 4)
    {
        snprintf(updText, sizeof(updText), "Đã tải xong! Thoát app để áp dụng bản mới");
        updColor = uiOk;
        updAction = "";
    }
    else if (updNow < 0)
    {
        snprintf(updText, sizeof(updText), "%s", updMessage);
        updColor = uiRed;
        updAction = "Thử lại";
    }
    else if (SDL_AtomicGet(&updAvail))
    {
        snprintf(updText, sizeof(updText), "Có bản %s, bấm A để tải và cập nhật",
                 updAvailVer);
        updColor = (SDL_Color){214, 140, 40, 255};
        updAction = "Cập nhật";
        updBadge = "MỚI";
    }
    else
    {
        snprintf(updText, sizeof(updText), "Kiểm tra và tải bản mới từ GitHub");
    }

    drawSettingCard(5, 4, uiGold, "Cập nhật ứng dụng", updText, updColor,
                    updAction, updBadge, (SDL_Color){214, 140, 40, 255}, -1);

    /* Thong bao "Da luu" (vai giay) */
    if (settingsNotice[0] && SDL_GetTicks() < settingsNoticeUntil)
    {
        int nw = 0;
        int nh = 0;

        TTF_SizeUTF8(smallFont, settingsNotice, &nw, &nh);

        if (nw > SETV_RIGHT_W - 80)
            nw = SETV_RIGHT_W - 80;

        int bx = SETV_RIGHT_X + (SETV_RIGHT_W - nw) / 2 - 20;

        fillRound(bx, SETV_TOP + SETV_H - 52, nw + 40, 38, 19,
                  settingsNoticeBad ? uiRed : uiOk);
        drawTextFit(settingsNotice, bx + 20, SETV_TOP + SETV_H - 45, nw,
                    smallFont, whiteColor);
    }

    drawFooterBar(false);

    int x = 30;

    x = drawKeyHint(x, "A", "Chọn", uiGreen);
    x = drawKeyHint(x, "B", "Trang chủ", (SDL_Color){70, 110, 170, 255});

    (void)x;

    if (pkMode)
        drawPicker();

    drawVhList();

    if (updNow == 4)
    {
        fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){30, 26, 34, 170});

        const int pw = 620;
        const int ph = 230;
        const int px = (SCREEN_W - pw) / 2;
        const int py = (SCREEN_H - ph) / 2;

        fillRound(px, py, pw, ph, 18, uiLine);
        fillRound(px + 1, py + 1, pw - 2, ph - 2, 17, uiCardBg);

        drawCenteredText("Cập nhật thành công!", SCREEN_W / 2, py + 28,
                         font, uiGreenDark);
        drawCenteredText("Hãy mở lại ứng dụng để dùng bản mới.",
                         SCREEN_W / 2, py + 90, smallFont, uiInk);
        drawCenteredText("A: Thoát ứng dụng", SCREEN_W / 2, py + 160,
                         smallFont, uiMuted);
    }
}

/* Cham vao 1 dong trong Cai Dat: chon, cham lan nua = bam A */
static void settingsActivate(int row);

static void settingsTap(int tx, int ty)
{
    if (vhOpen)
    {
        vhTap(tx, ty);
        return;
    }

    for (int i = 0; i < SETV_ROW_COUNT; i++)
    {
        if (pointInRect(tx, ty, SETV_RIGHT_X + 18, settingsRowY(i),
                        SETV_RIGHT_W - 36, SETV_ROW_H))
        {
            if (selected == i)
                settingsActivate(i);
            else
                selected = i;

            return;
        }
    }
}

static void settingsActivate(int row)
{
    if (row == 0)
    {
        /* Doi cach cai: Tu dong <-> Thu cong */
        installMode = installMode == 0 ? 1 : 0;
        saveSettings();

        if (installMode == 0)
            fmRootTab = 1;   /* Tu dong: muc Da Tai chi con phan "Da cai" */

        scanExtractedGames();
        refreshGamePatchState();

        snprintf(settingsNotice, sizeof(settingsNotice), "%s",
                 !settingsSaveOk ?
                 "Không lưu được cài đặt vào thẻ SD (settings.json)" :
                 (installMode == 0 ? "Đã lưu: tải xong tự cài vào thư mục mod"
                                   : "Đã lưu: tải về để tự chép tay"));
        settingsNoticeBad = !settingsSaveOk;
        settingsNoticeUntil = SDL_GetTicks() + 3000;
    }
    else if (row == 1)
    {
        pkOpen(2);   /* thu muc mod cua CFW (Da cai) */
    }
    else if (row == 2)
    {
        pkOpen(1);   /* thu muc tai patch (Da tai) */
    }
    else if (row == 3)
    {
        vhOpenList();
    }
    else if (row == 4 && SDL_AtomicGet(&githubDone))
    {
        startCatalogDownload();
    }
    else if (row == 5)
    {
        int u = SDL_AtomicGet(&updState);

        if (u != 1 && u != 2 && u != 4)
            startAppUpdate();
    }
}

/* =====================================================
   TAB CHIA SE VIET HOA
   Nguoi dung chon file patch (.zip/.7z/.rar) tren the SD, dat ten game
   roi gui len. App goi Apps Script de xin duong dan upload len Google Drive
   (khong can token trong app), day file len thang Drive, roi bao Apps Script
   "xong". Game se hien o Kho Viet Hoa sau khi duoc dang (xem Code.gs).
   ===================================================== */

/* DAN URL WEB APP (dang .../exec) CUA APPS SCRIPT VAO DAY */
#define SHARE_API_URL \
"https://script.google.com/macros/s/AKfycbytF1oUCz-4w6R0JGiUehxKlZjX7vzbcCPTbzFw37SZ5uzazYYnPNO4DVS_SCniURGaEw/exec"

static SDL_Thread *shThread = NULL;
static SDL_atomic_t shState;     /* 0 rong, 1 xin phep, 2 dang gui, 3 hoan tat, 4 xong, -1 loi */
static SDL_atomic_t shPercent;
static SDL_atomic_t shDoneKb;
static SDL_atomic_t shTotalKb;
static SDL_atomic_t shCancel;
static char shMessage[220] = "";

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} ShBuf;

static size_t shBufWrite(void *p, size_t size, size_t nmemb, void *ud)
{
    ShBuf *b = (ShBuf *)ud;
    size_t bytes = size * nmemb;

    if (b->len + bytes + 1 > b->cap)
        return 0;

    memcpy(b->data + b->len, p, bytes);
    b->len += bytes;
    b->data[b->len] = '\0';

    return bytes;
}

static size_t shDiscard(void *p, size_t size, size_t nmemb, void *ud)
{
    (void)p;
    (void)ud;

    return size * nmemb;
}

static size_t shRead(void *ptr, size_t size, size_t nmemb, void *ud)
{
    return fread(ptr, size, nmemb, (FILE *)ud);
}

static int shProgress(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                      curl_off_t ultotal, curl_off_t ulnow)
{
    (void)clientp;
    (void)dltotal;
    (void)dlnow;

    if (ultotal > 0)
    {
        SDL_AtomicSet(&shDoneKb, (int)(ulnow / 1024));
        SDL_AtomicSet(&shTotalKb, (int)(ultotal / 1024));
        SDL_AtomicSet(&shPercent, (int)(ulnow * 100 / ultotal));
    }

    return (!running || SDL_AtomicGet(&shCancel)) ? 1 : 0;
}

static bool shareIsBusy(void)
{
    int st = SDL_AtomicGet(&shState);

    return (st >= 1 && st <= 3) || st == 5;
}

static void shFail(const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vsnprintf(shMessage, sizeof(shMessage), format, args);
    va_end(args);

    SDL_AtomicSet(&shState, -1);
}

/* Lay gia tri chuoi cua "key" trong JSON phang do Apps Script tra ve */
static bool shJsonString(const char *json, const char *key,
                         char *out, size_t size)
{
    char pattern[64];

    snprintf(pattern, sizeof(pattern), "\"%s\"", key);

    const char *p = strstr(json, pattern);

    if (!p)
        return false;

    p += strlen(pattern);

    while (*p == ' ' || *p == ':')
        p++;

    if (*p != '"')
        return false;

    p++;

    size_t n = 0;

    while (*p && *p != '"' && n + 1 < size)
    {
        if (*p == '\\' && p[1])
        {
            p++;

            if (*p == 'u' && p[1] && p[2] && p[3] && p[4])
            {
                char hex[5] = {p[1], p[2], p[3], p[4], 0};
                long cp = strtol(hex, NULL, 16);

                out[n++] = (cp > 0 && cp < 128) ? (char)cp : '?';
                p += 5;
                continue;
            }

            out[n++] = (*p == 'n') ? ' ' : *p;
            p++;
            continue;
        }

        out[n++] = *p++;
    }

    out[n] = '\0';

    return true;
}

static bool shJsonOk(const char *json)
{
    const char *p = strstr(json, "\"ok\"");

    if (!p)
        return false;

    p += 4;

    while (*p == ' ' || *p == ':')
        p++;

    return strncmp(p, "true", 4) == 0;
}

/* GET toi Apps Script, tra ve noi dung trong out. */
static bool shApiGet(const char *query, char *out, size_t outSize)
{
    CURL *curl = curl_easy_init();

    if (!curl)
        return false;

    static char url[4096];

    snprintf(url, sizeof(url), "%s?%s", SHARE_API_URL, query);

    ShBuf buf = {out, 0, outSize};

    out[0] = '\0';

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, shBufWrite);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 90L);

    CURLcode result = curl_easy_perform(curl);

    long httpCode = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    return result == CURLE_OK && httpCode == 200 && buf.len > 0;
}

static int shareRunInner(void *unused)
{
    (void)unused;

    char *resp = malloc(8192);

    if (!resp)
    {
        shFail("Không đủ bộ nhớ");
        return 0;
    }

    CURL *tmp = curl_easy_init();

    if (!tmp)
    {
        shFail("Không khởi tạo được kết nối");
        free(resp);
        return 0;
    }

    char *escName = curl_easy_escape(tmp, shName, 0);
    char *escVer = curl_easy_escape(tmp, shVersion, 0);
    char *escGenre = curl_easy_escape(tmp, shGenre > 0 ? kShareGenres[shGenre] : "", 0);
    char *escTid = curl_easy_escape(tmp, shTitleId, 0);
    char *escDesc = curl_easy_escape(tmp, shDesc, 0);
    char *escAuthor = curl_easy_escape(tmp, shAuthor, 0);
    char *escRegion = curl_easy_escape(tmp, kShareRegionCodes[shRegion], 0);
    char *escNote = curl_easy_escape(tmp, shNote, 0);

    const char *base = strrchr(shUploadPath, '/');
    const char *fileName = base ? base + 1 : shUploadPath;
    const char *dot = strrchr(fileName, '.');

    char ext[8] = "zip";

    if (dot && strlen(dot) < sizeof(ext))
        snprintf(ext, sizeof(ext), "%s", dot + 1);

    char query[2400];

    snprintf(query, sizeof(query),
             "action=upload_init&name=%s&ver=%s&ext=%s&size=%lld&genre=%s&tid=%s&desc=%s&author=%s&region=%s&note=%s",
             escName ? escName : "", escVer ? escVer : "", ext, shUploadSize,
             escGenre ? escGenre : "", escTid ? escTid : "",
             escDesc ? escDesc : "", escAuthor ? escAuthor : "",
             escRegion ? escRegion : "", escNote ? escNote : "");

    if (escRegion)
        curl_free(escRegion);

    if (escNote)
        curl_free(escNote);

    if (escAuthor)
        curl_free(escAuthor);

    if (escTid)
        curl_free(escTid);

    if (escDesc)
        curl_free(escDesc);

    if (escGenre)
        curl_free(escGenre);

    if (escName)
        curl_free(escName);

    if (escVer)
        curl_free(escVer);

    curl_easy_cleanup(tmp);

    /* 1) Xin duong dan upload */
    if (!shApiGet(query, resp, 8192))
    {
        shFail("Không kết nối được máy chủ chia sẻ");
        free(resp);
        return 0;
    }

    char uploadUrl[1500] = "";
    char driveName[200] = "";
    char error[200] = "";

    if (!shJsonOk(resp) ||
        !shJsonString(resp, "upload_url", uploadUrl, sizeof(uploadUrl)) ||
        !shJsonString(resp, "file_name", driveName, sizeof(driveName)))
    {
        if (shJsonString(resp, "error", error, sizeof(error)))
            shFail("%s", error);
        else
            shFail("Máy chủ trả về dữ liệu không đúng");

        free(resp);
        return 0;
    }

    /* 2) Day file len Drive */
    FILE *file = fopen(shUploadPath, "rb");

    if (!file)
    {
        shFail("Không mở được file patch");
        free(resp);
        return 0;
    }

    SDL_AtomicSet(&shPercent, 0);
    SDL_AtomicSet(&shDoneKb, 0);
    SDL_AtomicSet(&shTotalKb, (int)(shUploadSize / 1024));
    SDL_AtomicSet(&shState, 2);

    CURL *curl = curl_easy_init();

    if (!curl)
    {
        fclose(file);
        shFail("Không khởi tạo được kết nối");
        free(resp);
        return 0;
    }

    struct curl_slist *headers = NULL;

    headers = curl_slist_append(headers, "Expect:");
    headers = curl_slist_append(headers,
                                "Content-Type: application/octet-stream");

    curl_easy_setopt(curl, CURLOPT_URL, uploadUrl);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, shRead);
    curl_easy_setopt(curl, CURLOPT_READDATA, file);
    curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)shUploadSize);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, shDiscard);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    applyCommonCurlOptions(curl);

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 7200L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, shProgress);

    CURLcode result = curl_easy_perform(curl);

    long httpCode = 0;

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    fclose(file);

    if (SDL_AtomicGet(&shCancel))
    {
        shFail("Đã hủy gửi file");
        free(resp);
        return 0;
    }

    if (result != CURLE_OK || (httpCode != 200 && httpCode != 201))
    {
        if (result != CURLE_OK)
            shFail("Lỗi khi gửi file: curl %d", (int)result);
        else
            shFail("Lỗi khi gửi file: HTTP %ld", httpCode);

        free(resp);
        return 0;
    }

    /* 3) Bao Apps Script da xong */
    SDL_AtomicSet(&shState, 3);

    CURL *tmp2 = curl_easy_init();
    char *escFile = tmp2 ? curl_easy_escape(tmp2, driveName, 0) : NULL;

    snprintf(query, sizeof(query), "action=upload_done&file=%s",
             escFile ? escFile : "");

    if (escFile)
        curl_free(escFile);

    if (tmp2)
        curl_easy_cleanup(tmp2);

    if (!shApiGet(query, resp, 8192) || !shJsonOk(resp))
    {
        if (shJsonString(resp, "error", error, sizeof(error)))
            shFail("%s", error);
        else
            shFail("Đã gửi file nhưng chưa xác nhận được, thử gửi lại");

        free(resp);
        return 0;
    }

    if (!shJsonString(resp, "message", shMessage, sizeof(shMessage)))
        snprintf(shMessage, sizeof(shMessage), "Đã gửi xong, cảm ơn bạn!");

    SDL_AtomicSet(&shState, 4);

    free(resp);

    return 0;
}

/* ---- Nen thu muc thanh .zip de gui (neu nguoi dung chon thu muc) ---- */

static long long shZipDone = 0;
static long long shZipTotal = 0;

static void shZipProgress(void)
{
    if (shZipTotal > 0)
    {
        SDL_AtomicSet(&shDoneKb, (int)(shZipDone / 1024));
        SDL_AtomicSet(&shTotalKb, (int)(shZipTotal / 1024));
        SDL_AtomicSet(&shPercent, (int)(shZipDone * 100 / shZipTotal));
    }
}

static bool shZipAdd(struct archive *a, const char *fullPath,
                     const char *relPath, char *buffer, size_t bufSize)
{
    struct stat st;

    if (stat(fullPath, &st) != 0)
        return false;

    if (S_ISDIR(st.st_mode))
    {
        DIR *dir = opendir(fullPath);

        if (!dir)
            return false;

        bool ok = true;
        struct dirent *entry;

        while (ok && (entry = readdir(dir)) != NULL)
        {
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0)
                continue;

            char childFull[MAX_PATH_LEN];
            char childRel[MAX_PATH_LEN];

            if (!fmJoin(childFull, sizeof(childFull), fullPath, entry->d_name))
                continue;

            if (relPath[0])
                snprintf(childRel, sizeof(childRel), "%s/%s", relPath, entry->d_name);
            else
                snprintf(childRel, sizeof(childRel), "%s", entry->d_name);

            ok = shZipAdd(a, childFull, childRel, buffer, bufSize);

            if (SDL_AtomicGet(&shCancel))
                ok = false;
        }

        closedir(dir);

        return ok;
    }

    FILE *in = fopen(fullPath, "rb");

    if (!in)
        return false;

    struct archive_entry *entry = archive_entry_new();

    archive_entry_set_pathname(entry, relPath);
    archive_entry_set_size(entry, (la_int64_t)st.st_size);
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);

    bool ok = (archive_write_header(a, entry) == ARCHIVE_OK);

    archive_entry_free(entry);

    while (ok)
    {
        size_t got = fread(buffer, 1, bufSize, in);

        if (got == 0)
            break;

        if (archive_write_data(a, buffer, got) < 0)
        {
            ok = false;
            break;
        }

        shZipDone += (long long)got;
        shZipProgress();

        if (SDL_AtomicGet(&shCancel))
        {
            ok = false;
            break;
        }
    }

    fclose(in);

    return ok;
}

static bool shZipDirectory(const char *srcDir, const char *zipPath)
{
    struct archive *a = archive_write_new();

    if (!a)
        return false;

    archive_write_set_format_zip(a);
    archive_write_zip_set_compression_deflate(a);   /* khong ho tro thi bo qua */

    if (archive_write_open_filename(a, zipPath) != ARCHIVE_OK)
    {
        archive_write_free(a);
        return false;
    }

    size_t bufSize = 128 * 1024;
    char *buffer = malloc(bufSize);

    if (!buffer)
    {
        archive_write_close(a);
        archive_write_free(a);
        return false;
    }

    shZipDone = 0;

    bool ok = shZipAdd(a, srcDir, "", buffer, bufSize);

    free(buffer);

    if (archive_write_close(a) != ARCHIVE_OK)
        ok = false;

    archive_write_free(a);

    return ok;
}

static int shareThreadMain(void *unused)
{
    snprintf(shUploadPath, sizeof(shUploadPath), "%s", shFile);
    shUploadSize = shFileSize;

    if (shFileIsDir)
    {
        SDL_AtomicSet(&shState, 5);
        SDL_AtomicSet(&shPercent, 0);
        SDL_AtomicSet(&shDoneKb, 0);

        /* Tinh tong dung luong de hien tien trinh va chan thu muc qua lon */
        fmCancel = false;
        shZipTotal = fmTreeSize(shFile);

        if (shZipTotal <= 0)
        {
            shFail("Thư mục trống, không có gì để gửi");
            return 0;
        }

        if (shZipTotal > (long long)SHARE_MAX_MB * 1024 * 1024)
        {
            shFail("Thư mục lớn hơn %d MB, hãy chọn thư mục nhỏ hơn", SHARE_MAX_MB);
            return 0;
        }

        makeDirectory(STORE_DIR);
        remove(SH_TMP_ZIP);

        if (!shZipDirectory(shFile, SH_TMP_ZIP))
        {
            remove(SH_TMP_ZIP);

            if (SDL_AtomicGet(&shCancel))
                shFail("Đã hủy gửi");
            else
                shFail("Nén thư mục thất bại (thẻ SD đầy?)");

            return 0;
        }

        struct stat zst;

        if (stat(SH_TMP_ZIP, &zst) != 0 || zst.st_size <= 0 ||
            (long long)zst.st_size > (long long)SHARE_MAX_MB * 1024 * 1024)
        {
            remove(SH_TMP_ZIP);
            shFail("File .zip sau khi nén lớn hơn %d MB", SHARE_MAX_MB);
            return 0;
        }

        snprintf(shUploadPath, sizeof(shUploadPath), "%s", SH_TMP_ZIP);
        shUploadSize = (long long)zst.st_size;

        SDL_AtomicSet(&shState, 1);
    }

    int result = shareRunInner(unused);

    if (shFileIsDir)
        remove(SH_TMP_ZIP);

    return result;
}

static void shareStart(void)
{
    int state = SDL_AtomicGet(&shState);

    if (state == 1 || state == 2 || state == 3 || state == 5)
        return;

    if (strstr(SHARE_API_URL, "PASTE_"))
    {
        shFail("Chưa cài địa chỉ máy chủ chia sẻ (SHARE_API_URL trong code)");
        return;
    }

    struct stat st;

    if (shFile[0] == '\0' || stat(shFile, &st) != 0)
    {
        shFail("Hãy chọn file patch hoặc thư mục");
        return;
    }

    /* Chua dat ten game: lay ten file / thu muc da chon (bo duoi .zip/.7z/.rar) */
    if (shName[0] == '\0')
    {
        const char *base = strrchr(shFile, '/');
        base = base ? base + 1 : shFile;

        snprintf(shName, sizeof(shName), "%s", base);

        if (!shFileIsDir)
        {
            char *dot = strrchr(shName, '.');

            if (dot && dot != shName)
                *dot = '\0';
        }

        if (shName[0] == '\0')
        {
            shFail("Hãy nhập tên game trước");
            return;
        }
    }

    /*
       Ten game la Title ID (vd chon thu muc 0100BA4026E94000): tu dien
       Title ID va doi sang ten that cua game (doc tu game da cai tren may),
       de may chu tim duoc anh bia / mo ta.
    */
    {
        u64 tid = 0;

        if (parseTitleIdName(shName, &tid))
        {
            if (!shTitleId[0])
            {
                snprintf(shTitleId, sizeof(shTitleId), "%s", shName);

                for (char *c = shTitleId; *c; c++)
                    *c = (char)toupper((unsigned char)*c);
            }

            char real[96];

            lookupTitleName(tid, real, sizeof(real));

            u64 dummy = 0;

            if (real[0] && !parseTitleIdName(real, &dummy))
                snprintf(shName, sizeof(shName), "%s", real);
        }
    }

    if (shFileIsDir)
    {
        if (!S_ISDIR(st.st_mode))
        {
            shFail("Hãy chọn lại thư mục patch");
            return;
        }
    }
    else
    {
        if (!S_ISREG(st.st_mode))
        {
            shFail("Hãy chọn file patch (.zip / .7z / .rar)");
            return;
        }

        shFileSize = (long long)st.st_size;

        if (shFileSize <= 0 || shFileSize > (long long)SHARE_MAX_MB * 1024 * 1024)
        {
            shFail("File phải nhỏ hơn %d MB", SHARE_MAX_MB);
            return;
        }
    }

    if (shThread)
    {
        SDL_WaitThread(shThread, NULL);
        shThread = NULL;
    }

    SDL_AtomicSet(&shPercent, 0);
    SDL_AtomicSet(&shDoneKb, 0);
    SDL_AtomicSet(&shTotalKb, 0);
    SDL_AtomicSet(&shCancel, 0);
    SDL_AtomicSet(&shState, 1);

    shThread = SDL_CreateThreadWithStackSize(
        shareThreadMain, "ShareUpload", THREAD_STACK_SIZE, NULL);

    if (!shThread)
        shFail("Không tạo được luồng gửi file");
}

/* Bang chon vung (Chia se): danh sach bat len giua man hinh */
static void drawShareRegionPicker(void)
{
    static const char *const hints[SH_REGION_COUNT] = {
        "Không ghi vùng vào tên file",
        "Game mua ở Mỹ",
        "Game mua ở Châu Âu",
        "Chạy được cả bản Mỹ và Châu Âu",
        "Bản Hồng Kông, Hàn, Đông Nam Á",
        "Bản Nhật",
        "Chạy được mọi vùng"
    };

    fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){0, 0, 0, 120});
    fillRound(SHRP_X + 2, SHRP_Y + 4, SHRP_W, SHRP_H, 20, uiLine);
    fillRound(SHRP_X, SHRP_Y, SHRP_W, SHRP_H, 20, uiLine);
    fillRound(SHRP_X + 1, SHRP_Y + 1, SHRP_W - 2, SHRP_H - 2, 19, uiCardBg);

    drawText("Chọn vùng của bản game", SHRP_X + 28, SHRP_Y + 20, font, uiInk);
    drawText("Vùng sẽ hiện trên nút tải để người khác chọn đúng bản",
             SHRP_X + 28, SHRP_Y + 54, smallFont, uiMuted);

    int listY = SHRP_Y + 84;

    for (int i = 0; i < SH_REGION_COUNT; i++)
    {
        int iy = listY + i * SHRP_ITEM_H;
        bool sel = (i == shRegionSel);
        bool cur = (i == shRegion);

        if (sel)
            fillRound(SHRP_X + 16, iy + 2, SHRP_W - 32, SHRP_ITEM_H - 4, 12, uiGreen);

        /* O tron: dang dung = cham dac */
        int cx = SHRP_X + 44;
        int cy = iy + SHRP_ITEM_H / 2;

        fillRound(cx - 11, cy - 11, 22, 22, 11, sel ? whiteColor : uiLine);
        fillRound(cx - 9, cy - 9, 18, 18, 9, sel ? uiGreen : uiCardBg);

        if (cur)
            fillRound(cx - 5, cy - 5, 10, 10, 5, sel ? whiteColor : uiGreen);

        const char *name = i == 0 ? "Không ghi" : kShareRegions[i];

        drawText(name, SHRP_X + 68, iy + 13, smallFont, sel ? whiteColor : uiInk);

        int nw = 0;
        int nh = 0;
        int hw = 0;

        TTF_SizeUTF8(smallFont, name, &nw, &nh);
        TTF_SizeUTF8(smallFont, hints[i], &hw, &nh);

        int hx = SHRP_X + SHRP_W - 32 - hw;

        if (hx < SHRP_X + 68 + nw + 20)
            hx = SHRP_X + 68 + nw + 20;

        drawTextFit(hints[i], hx, iy + 13, SHRP_X + SHRP_W - 32 - hx, smallFont,
                    sel ? (SDL_Color){255, 225, 225, 255} : uiMuted);
    }

    footerHintCount = 0;

    int hx = SHRP_X + 28;

    hx = drawKeyHint(hx, "A", "Chọn", uiGreen);
    hx = drawKeyHint(hx, "B", "Đóng", uiMuted);
    (void)hx;
}

/* ---- Chia Se (v1.18): the xem truoc ben trai + luoi o nhap 2 cot ben phai ---- */
#define SHV_CELL_H 66
#define SHV_PITCH 76
#define SHV_COL_W 383
#define SHV_GAP 18
#define SHV_SEND_X (SETV_LEFT_X + 24)
#define SHV_SEND_Y (SETV_TOP + SETV_H - 24 - 58)
#define SHV_SEND_W (SETV_LEFT_W - 48)
#define SHV_SEND_H 58

/* Vi tri tung o: hang (0-4), cot (0-1, -1 = rong ca hang) theo chi so dong */
static const int kShCellRow[SH_ROWS] = {0, 0, 1, 1, 3, 2, 2, 3, 4};
static const int kShCellCol[SH_ROWS] = {0, 1, 0, 1, 0, 1, 0, 1, -1};

static void shareCellRect(int idx, int *x, int *y, int *w, int *h)
{
    int r = kShCellRow[idx];
    int c = kShCellCol[idx];
    int baseX = SETV_RIGHT_X + 18;

    /* 2 nhom: hang 0-1 "Thong tin chinh", hang 2-4 "Thong tin them" */
    int top = SETV_TOP + 44 + r * SHV_PITCH + (r >= 2 ? 40 : 0);

    *y = top;
    *h = SHV_CELL_H;
    *x = c == 1 ? baseX + SHV_COL_W + SHV_GAP : baseX;
    *w = c < 0 ? SHV_COL_W * 2 + SHV_GAP : SHV_COL_W;
}

/* Chi so o tai (hang, cot); -1 neu khong co */
static int shareCellAt(int r, int c)
{
    for (int i = 0; i < SH_ROWS; i++)
        if (kShCellRow[i] == r && (kShCellCol[i] == c || kShCellCol[i] < 0))
            return i;

    return -1;
}

static void drawShareField(int idx, const char *label, const char *value,
                           bool filled, const char *action, bool required)
{
    int x, y, w, h;

    shareCellRect(idx, &x, &y, &w, &h);

    bool sel = (selected == idx) && !shRegionPick && !pkMode;

    if (sel)
    {
        fillRound(x - 3, y - 3, w + 6, h + 6, 16, uiGreen);
        fillRound(x, y, w, h, 13, uiSelBg);
    }
    else
    {
        fillRound(x, y, w, h, 13, uiLine);
        fillRound(x + 1, y + 1, w - 2, h - 2, 12, uiPanel);
    }

    int lx = x + 16;
    int lw = 0;
    int lh = 0;

    drawText(label, lx, y + 8, smallFont, uiMuted);

    if (required)
    {
        TTF_SizeUTF8(smallFont, label, &lw, &lh);
        drawText("*", lx + lw + 4, y + 6, smallFont, uiGreen);
    }

    int rightW = 0;

    if (sel && action && action[0])
    {
        int aw = 0;
        int ah = 0;

        TTF_SizeUTF8(smallFont, action, &aw, &ah);

        int pw = aw + 46;
        int px = x + w - 12 - pw;

        fillRound(px, y + 17, pw, 32, 16, uiGreen);
        fillRound(px + 5, y + 21, 24, 24, 12, whiteColor);
        drawCenteredText("A", px + 17, y + 22, smallFont, uiGreen);
        drawText(action, px + 35, y + 22, smallFont, whiteColor);
        rightW = pw + 16;
    }

    drawTextMarquee(value, lx, y + 34, w - 32 - rightW, smallFont,
                    filled ? uiInk : (SDL_Color){170, 160, 152, 255}, sel);
}

static void drawSharePage(void)
{
    drawTabFrame(2);

    int state = SDL_AtomicGet(&shState);
    bool busy = (state >= 1 && state <= 3) || state == 5;

    if (selected < 0)
        selected = 0;

    if (selected > SH_ROWS - 1)
        selected = SH_ROWS - 1;

    /* ===== The trai: xem truoc + trang thai + nut Gui ===== */
    {
        const int x = SETV_LEFT_X;
        const int y = SETV_TOP;
        const int w = SETV_LEFT_W;
        const int h = SETV_H;

        fillRound(x, y, w, h, 20, uiLine);
        fillRound(x + 1, y + 1, w - 2, h - 2, 19, uiCardBg);
        fillRound(x + 1, y + 1, w - 2, 86, 19, uiGreen);
        fillRect(x + 1, y + 50, w - 2, 37, uiGreen);
        fillRect(x + 1, y + 87, w - 2, 4, uiGold);

        drawText("Chia Sẻ Việt Hóa", x + 24, y + 14, font, whiteColor);
        drawText("Gửi bản dịch của bạn lên kho", x + 24, y + 52, smallFont,
                 (SDL_Color){255, 225, 225, 255});

        /* Xem truoc: game se hien tren kho nhu the nao */
        drawText("XEM TRƯỚC TRÊN KHO", x + 24, y + 108, smallFont, uiGreen);

        const int py = y + 138;

        fillRound(x + 24, py, w - 48, 176, 14, uiPanel);

        char nameText[160];

        if (shName[0])
            snprintf(nameText, sizeof(nameText), "%s", shName);
        else if (shFile[0])
        {
            const char *base = strrchr(shFile, '/');

            snprintf(nameText, sizeof(nameText), "%s", base ? base + 1 : shFile);
        }
        else
            snprintf(nameText, sizeof(nameText), "Tên game");

        drawTextMarquee(nameText, x + 40, py + 14, w - 80, midFont,
                        shName[0] || shFile[0] ? uiInk : uiMuted, true);

        /* Nhan nut tai: dung dung quy tac doc ten file cua app */
        {
            char fake[200];
            char label[96];
            char dlc[48];
            char tid[56];

            snprintf(fake, sizeof(fake), "x__v%s%s%s%s%s.zip",
                     shVersion[0] ? shVersion : "1.0",
                     kShareRegionCodes[shRegion][0] ? "__" : "",
                     kShareRegionCodes[shRegion],
                     shTitleId[0] ? "__" : "", shTitleId);
            makePatchLabel(fake, label, sizeof(label), dlc, sizeof(dlc), tid,
                           sizeof(tid));

            drawText("Nút tải sẽ hiện:", x + 40, py + 52, smallFont, uiMuted);

            int bw = 0;
            int bh = 0;

            TTF_SizeUTF8(smallFont, label, &bw, &bh);

            if (bw > w - 104)
                bw = w - 104;

            fillRound(x + 40, py + 80, bw + 24, 32, 16, uiGreen);
            drawTextMarquee(label, x + 52, py + 85, bw, smallFont, whiteColor,
                            true);
        }

        {
            char line[160];

            if (shFile[0] && shFileIsDir)
                snprintf(line, sizeof(line), "Thư mục, app tự nén .zip");
            else if (shFile[0])
            {
                char sz[32];

                formatDataSize(sz, sizeof(sz), (int)(shFileSize / 1024));
                snprintf(line, sizeof(line), "File %s", sz);
            }
            else
                snprintf(line, sizeof(line), "Chưa chọn file patch");

            drawText(line, x + 40, py + 128, smallFont,
                     shFile[0] ? uiOk : uiMuted);
        }

        /* Trang thai */
        char status[260];
        SDL_Color statusColor = uiMuted;
        int percent = -1;

        if (state == 1)
            snprintf(status, sizeof(status), "Đang kết nối máy chủ...");
        else if (state == 2)
        {
            char doneText[32];
            char totalText[32];

            formatDataSize(doneText, sizeof(doneText), SDL_AtomicGet(&shDoneKb));
            formatDataSize(totalText, sizeof(totalText),
                           SDL_AtomicGet(&shTotalKb));
            percent = SDL_AtomicGet(&shPercent);
            snprintf(status, sizeof(status), "Đang gửi %d%%  (%s / %s)",
                     percent, doneText, totalText);
            statusColor = uiGreenDark;
        }
        else if (state == 5)
        {
            percent = SDL_AtomicGet(&shPercent);
            snprintf(status, sizeof(status), "Đang nén thư mục %d%%", percent);
            statusColor = uiGreenDark;
        }
        else if (state == 3)
            snprintf(status, sizeof(status), "Đang hoàn tất...");
        else if (state == 4)
        {
            snprintf(status, sizeof(status), "%s", shMessage);
            statusColor = uiOk;
        }
        else if (state < 0)
        {
            snprintf(status, sizeof(status), "%s", shMessage);
            statusColor = uiRed;
        }
        else
            snprintf(status, sizeof(status), "Điền các ô có dấu * rồi bấm Gửi");

        const int sy = py + 196;

        drawText("TRẠNG THÁI", x + 24, sy, smallFont, uiGreen);
        drawTextMarquee(status, x + 24, sy + 30, w - 48, smallFont, statusColor,
                        true);

        if (state == 0)
        {
            char lim[64];

            snprintf(lim, sizeof(lim), "File tối đa %d MB", SHARE_MAX_MB);
            drawText(lim, x + 24, sy + 58, smallFont, uiMuted);
        }

        if (percent >= 0)
        {
            int bw = w - 48;
            int fw = bw * percent / 100;

            fillRound(x + 24, sy + 62, bw, 12, 6, uiLine);

            if (fw > 12)
                fillRound(x + 24, sy + 62, fw, 12, 6, uiGreen);
        }

        /* Nut Gui lon */
        fillRound(SHV_SEND_X, SHV_SEND_Y, SHV_SEND_W, SHV_SEND_H, 22,
                  busy ? uiMuted : uiGreen);

        if (busy)
        {
            drawCenteredText("Đang gửi...  (B: hủy)", SHV_SEND_X + SHV_SEND_W / 2,
                             SHV_SEND_Y + 15, midFont, whiteColor);
        }
        else
        {
            int tw = 0;
            int th = 0;

            TTF_SizeUTF8(midFont, "Gửi lên kho", &tw, &th);

            int gx = SHV_SEND_X + (SHV_SEND_W - tw - 38) / 2;

            fillRound(gx, SHV_SEND_Y + 15, 28, 28, 14, whiteColor);
            drawCenteredText("X", gx + 14, SHV_SEND_Y + 17, smallFont, uiGreen);
            drawText("Gửi lên kho", gx + 38, SHV_SEND_Y + 15, midFont, whiteColor);
        }
    }

    /* ===== Cot phai: cac o nhap ===== */
    fillRound(SETV_RIGHT_X, SETV_TOP, SETV_RIGHT_W, SETV_H, 20, uiLine);
    fillRound(SETV_RIGHT_X + 1, SETV_TOP + 1, SETV_RIGHT_W - 2, SETV_H - 2,
              19, uiCardBg);

    drawText("THÔNG TIN CHÍNH", SETV_RIGHT_X + 24, SETV_TOP + 16, smallFont,
             uiGreen);

    {
        int hx, hy, hw, hh;

        shareCellRect(5, &hx, &hy, &hw, &hh);
        drawText("THÔNG TIN THÊM (không bắt buộc)", SETV_RIGHT_X + 24, hy - 30,
                 smallFont, uiGreen);
    }

    char fileText[MAX_PATH_LEN + 40];

    if (shFile[0])
    {
        const char *base = strrchr(shFile, '/');

        snprintf(fileText, sizeof(fileText), "%s%s", base ? base + 1 : shFile,
                 shFileIsDir ? "/" : "");
    }
    else
    {
        snprintf(fileText, sizeof(fileText), ".zip / .7z / .rar hoặc thư mục");
    }

    char verText[40];

    snprintf(verText, sizeof(verText), "%s", shVersion[0] ? shVersion : "1.0");

    drawShareField(0, "Tên game", shName[0] ? shName : "Trống = lấy tên file",
                   shName[0], "Nhập", true);
    drawShareField(1, "Phiên bản game", verText, true, "Nhập", true);
    drawShareField(2, "File hoặc thư mục patch", fileText, shFile[0], "Chọn", true);
    drawShareField(3, "Thể loại", kShareGenres[shGenre], true, "Đổi", false);
    drawShareField(6, "Vùng", shRegion ? kShareRegions[shRegion] : "Không ghi",
                   shRegion != 0, "Chọn", false);
    drawShareField(5, "Title ID", shTitleId[0] ? shTitleId : "16 ký tự, vd 0100...",
                   shTitleId[0], "Nhập", false);
    drawShareField(4, "Tác giả việt hóa", shAuthor[0] ? shAuthor : "Tên bạn",
                   shAuthor[0], "Nhập", false);
    drawShareField(7, "Ghi chú cho người tải", shNote[0] ? shNote : "Vd: Cần đủ DLC",
                   shNote[0], "Nhập", false);
    drawTextFit("Mẹo: chọn thẳng thư mục Title ID (0100...) của game, app tự điền tên game và Title ID.",
                SETV_RIGHT_X + 24, SETV_TOP + SETV_H - 44, SETV_RIGHT_W - 48,
                smallFont, uiMuted);

    drawShareField(8, "Mô tả ngắn", shDesc[0] ? shDesc : "Trống = lấy mô tả của game",
                   shDesc[0], "Nhập", false);

    drawFooterBar(false);

    int x = 30;

    x = drawKeyHint(x, "A", "Nhập / Chọn", uiGreen);
    x = drawKeyHint(x, "X", "Gửi lên", uiGreen);
    x = drawKeyHint(x, "B", busy ? "Hủy gửi" : "Trang chủ",
                    (SDL_Color){70, 110, 170, 255});

    (void)x;

    if (pkMode)
        drawPicker();

    if (shRegionPick)
        drawShareRegionPicker();
}

static void shareEditText(const char *guide, char *target, size_t size)
{
    char text[260];

    snprintf(text, sizeof(text), "%s", target);

    if (fmAskText(guide, text, sizeof(text)))
        snprintf(target, size, "%s", text);
}

static bool shLeft = false;    /* trai / phai cho luoi o nhap (dat truoc khi goi) */
static bool shRight = false;

static void shareHandleInput(bool up, bool down, u64 buttonsDown)
{
    /* Bang chon vung dang mo */
    if (shRegionPick)
    {
        if (up && shRegionSel > 0)
            shRegionSel--;

        if (down && shRegionSel < SH_REGION_COUNT - 1)
            shRegionSel++;

        if (buttonsDown & HidNpadButton_A)
        {
            shRegion = shRegionSel;
            shRegionPick = false;
        }
        else if (buttonsDown & (HidNpadButton_B | HidNpadButton_X))
        {
            shRegionPick = false;
        }

        return;
    }

    if (selected < 0 || selected >= SH_ROWS)
        selected = 0;

    {
        int r = kShCellRow[selected];
        int c = kShCellCol[selected] < 0 ? 0 : kShCellCol[selected];

        if (up && r > 0)
            r--;
        else if (down && r < 4)
            r++;
        else if (shLeft)
            c = 0;
        else if (shRight)
            c = 1;

        int k = shareCellAt(r, c);

        if (k < 0)
            k = shareCellAt(r, 0);

        if (k >= 0)
            selected = k;
    }

    shLeft = shRight = false;

    int state = SDL_AtomicGet(&shState);
    bool busy = (state >= 1 && state <= 3) || state == 5;

    if (buttonsDown & HidNpadButton_B)
    {
        if (busy)
            SDL_AtomicSet(&shCancel, 1);
        else
            goDashboard();

        return;
    }

    /* X: gui ngay tu bat ky dong nao */
    if ((buttonsDown & HidNpadButton_X) && !busy)
    {
        shareStart();
        return;
    }

    if (!(buttonsDown & HidNpadButton_A) || busy)
        return;

    if (selected == 0)
        shareEditText("Nhap ten game (khong dau)", shName, sizeof(shName));
    else if (selected == 1)
        shareEditText("Nhap phien ban patch, vi du 1.0", shVersion,
                      sizeof(shVersion));
    else if (selected == 2)
        pkOpen(3);
    else if (selected == 3)
        shGenre = (shGenre + 1) % SH_GENRE_COUNT;
    else if (selected == 4)
    {
        shareEditText("Nhap ten tac gia viet hoa (khong bat buoc)", shAuthor,
                      sizeof(shAuthor));

        for (char *p = shAuthor; *p; p++)
        {
            if (*p == '\n' || *p == '\r' || *p == '\t')
                *p = ' ';
        }

        size_t alen = strlen(shAuthor);

        if (alen > 70)
        {
            alen = 70;

            while (alen > 0 && ((unsigned char)shAuthor[alen] & 0xC0) == 0x80)
                alen--;

            shAuthor[alen] = '\0';
        }
    }
    else if (selected == 5)
    {
        shareEditText("Nhap Title ID 16 ky tu, vi du 01006BB00C6F0000", shTitleId,
                      sizeof(shTitleId));

        /* Chi giu ky tu 0-9 A-F, viet hoa */
        char clean[24];
        int n = 0;

        for (int i = 0; shTitleId[i] && n < 16; i++)
        {
            char c = (char)toupper((unsigned char)shTitleId[i]);

            if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))
                clean[n++] = c;
        }

        clean[n] = '\0';

        if (n != 16 && n != 0)
        {
            shTitleId[0] = '\0';
            shFail("Title ID phải đủ 16 ký tự (số 0-9 và chữ A-F)");
        }
        else
        {
            snprintf(shTitleId, sizeof(shTitleId), "%s", clean);
        }
    }
    else if (selected == 6)
    {
        shRegionPick = true;
        shRegionSel = shRegion;
    }
    else if (selected == 7)
    {
        shareEditText("Nhap ghi chu cho nguoi tai, vi du: can tai du DLC", shNote,
                      sizeof(shNote));

        for (char *p = shNote; *p; p++)
        {
            if (*p == '\n' || *p == '\r' || *p == '\t')
                *p = ' ';
        }

        size_t nlen = strlen(shNote);

        if (nlen > 180)
        {
            nlen = 180;

            while (nlen > 0 && ((unsigned char)shNote[nlen] & 0xC0) == 0x80)
                nlen--;

            shNote[nlen] = '\0';
        }
    }
    else if (selected == 8)
    {
        shareEditText("Nhap mo ta ngan ve ban viet hoa", shDesc, sizeof(shDesc));

        /* Bo xuong dong, cat toi da 240 byte tai ranh gioi ky tu UTF-8 */
        for (char *p = shDesc; *p; p++)
        {
            if (*p == '\n' || *p == '\r' || *p == '\t')
                *p = ' ';
        }

        size_t len = strlen(shDesc);

        if (len > 240)
        {
            len = 240;

            while (len > 0 && ((unsigned char)shDesc[len] & 0xC0) == 0x80)
                len--;

            shDesc[len] = '\0';
        }
    }
}

static void shareTap(int tx, int ty)
{

    if (shRegionPick)
    {
        int listY = SHRP_Y + 84;

        if (!pointInRect(tx, ty, SHRP_X, SHRP_Y, SHRP_W, SHRP_H))
        {
            shRegionPick = false;
            return;
        }

        if (ty >= listY && ty < listY + SH_REGION_COUNT * SHRP_ITEM_H)
        {
            int i = (ty - listY) / SHRP_ITEM_H;

            if (i == shRegionSel)
            {
                shRegion = i;
                shRegionPick = false;
            }
            else
            {
                shRegionSel = i;
            }
        }

        return;
    }

    if (pointInRect(tx, ty, SHV_SEND_X, SHV_SEND_Y, SHV_SEND_W, SHV_SEND_H))
    {
        shareHandleInput(false, false, HidNpadButton_X);
        return;
    }

    for (int k = 0; k < SH_ROWS; k++)
    {
        int x, y, w, h;

        shareCellRect(k, &x, &y, &w, &h);

        if (pointInRect(tx, ty, x, y, w, h))
        {
            if (selected == k)
                shareHandleInput(false, false, HidNpadButton_A);
            else
                selected = k;

            return;
        }
    }
}


// ------------------------------------------------------------
// INPUT HELPERS
// ------------------------------------------------------------

static void moveHomeSelection(int dx, int dy)
{
    int count = getVisibleGameCount();

    if (count <= 0)
        return;

    int row = selected / CARD_COLS;
    int col = selected % CARD_COLS;

    if (dx != 0)
    {
        col += dx;

        if (col < 0)
            col = 0;

        if (col >= CARD_COLS)
            col = CARD_COLS - 1;
    }

    if (dy != 0)
    {
        row += dy;

        if (row < 0)
            row = 0;
    }

    int newIndex = row * CARD_COLS + col;

    if (newIndex >= count)
        newIndex = count - 1;

    selected = newIndex;

    clampHomeSelection();
}

static void handleTouchScroll(int deltaY)
{
    if (exitConfirm || updPopup || ramNotice || gateOpen)
        return;

    if (deltaY == 0)
        return;

    int direction = deltaY > 0 ? 1 : -1;

    if (pkMode)
    {
        pkScrollBy(direction);
        return;
    }

    if (currentPage == PAGE_HOME)
    {
        homeFocus = 0;
        moveHomeSelection(0, direction);
    }
    else if (currentPage == PAGE_GUIDE)
    {
        guideScroll += direction * 80;
        guideClampScroll();
    }
    else if (currentPage == PAGE_EXTRACTED)
    {
        fmScroll(direction);
    }
    else if (currentPage == PAGE_BROWSER)
    {
        browserSelected += direction;

        clampListSelection(
            browserCount,
            &browserSelected,
            &browserScroll,
            8
        );
    }
}

// ------------------------------------------------------------
/* =====================================================
   FILE MENU HANDLER (COPY / XOA)
   ===================================================== */

/* Xoa thu muc va cac thu muc con (trieu hoai de xoa thu muc con). */
static int fileMenuHandleDirRecursively(const char *dirPath);

static void fileMenuHandleChoice(int choice)
{
    if (browserSelected < 0 || browserSelected >= browserCount)
        return;

    const BrowserItem *item = &browserItems[browserSelected];

    if (choice == 1)
    {
        /* Xoa file / thu muc */
        if (item->isDirectory)
        {
            /* Xoa thu muc va tat ca noi dung ben trong */
            DIR *dir = opendir(item->path);

            if (!dir)
            {
                snprintf(patchMessage, sizeof(patchMessage),
                         "Lỗi khi mở thư mục");
                browserFileMode = 0;
                return;
            }

            bool allDeleted = true;

            struct dirent *entry;
            while ((entry = readdir(dir)) != NULL)
            {
                if (strcmp(entry->d_name, ".") == 0 ||
                    strcmp(entry->d_name, "..") == 0)
                    continue;

                char fullPath[MAX_PATH_LEN];

                if (snprintf(fullPath, sizeof(fullPath), "%s/%s",
                             item->path, entry->d_name) >=
                    (int)sizeof(fullPath))
                    continue;

                struct stat st;
                if (stat(fullPath, &st) != 0)
                    continue;

                if (S_ISDIR(st.st_mode))
                {
                    if (fileMenuHandleDirRecursively(fullPath) != 0)
                        allDeleted = false;
                }
                else
                {
                    if (remove(fullPath) != 0)
                        allDeleted = false;
                }
            }

            closedir(dir);

            if (allDeleted)
            {
                if (remove(item->path) == 0)
                    setPatchMessage("Đã xóa thư mục và nội dung");
                else
                    setPatchMessage("Xóa thư mục thất bại");
            }
            else
            {
                setPatchMessage("Xóa thư mục thất bại - có lỗi");
            }
        }
        else
        {
            /* Xoa file */
            if (remove(item->path) == 0)
                setPatchMessage("Đã xóa file");
            else
                setPatchMessage("Lỗi khi xóa file - thẻ SD đầy hoặc lỗi quyền?");
        }
    }
    else if (choice == 2)
    {
        /* Copy file den thu muc moi */
        if (item->isDirectory)
        {
            /* Chi copy duoc file, khong copy thu muc */
            setPatchMessage("Chỉ copy được file, không copy thư mục");
            browserFileMode = 0;
            return;
        }

        /* Mo ban phim nhap duong dan thu muc moi */
        SwkbdConfig config;
        Result rc = swkbdCreate(&config, SwkbdType_Normal);

        if (R_FAILED(rc))
        {
            setPatchMessage("Lỗi khi mở bàn phím");
            browserFileMode = 0;
            return;
        }

        swkbdConfigMakePresetDefault(&config);
        swkbdConfigSetGuideText(&config,
                                "Nhap duong dan thu muc muon copy den");

        /* Hien duong dan hien tai lam goi bat dau */
        char defaultPath[MAX_PATH_LEN];
        snprintf(defaultPath, sizeof(defaultPath), "%s", browserPath);

        char input[MAX_PATH_LEN] = {0};
        snprintf(input, sizeof(input), "%s", defaultPath);

        rc = swkbdShow(&config, input, sizeof(input));
        swkbdClose(&config);

        if (R_SUCCEEDED(rc) && input[0] != '\0')
        {
            /* Xac nhan thu muc */
            struct stat st;
            if (stat(input, &st) == 0 && S_ISDIR(st.st_mode))
            {
                /* Copy file: doc tung block, gui qua file moi */
                FILE *src = fopen(item->path, "rb");
                if (!src)
                {
                    snprintf(patchMessage, sizeof(patchMessage),
                             "Không mở được file: %s", item->name);
                    browserFileMode = 0;
                    return;
                }

                char destPath[MAX_PATH_LEN];
                if (snprintf(destPath, sizeof(destPath), "%s/%s",
                             input, item->name) >= (int)sizeof(destPath))
                {
                    fclose(src);
                    setPatchMessage("Tên file bị quá dài");
                    browserFileMode = 0;
                    return;
                }

                FILE *dst = fopen(destPath, "wb");
                if (!dst)
                {
                    fclose(src);
                    snprintf(patchMessage, sizeof(patchMessage),
                             "Không ghi được file đến %s", input);
                    browserFileMode = 0;
                    return;
                }

                char buffer[65536];
                size_t bytes;
                long long totalCopied = 0;
                bool copyOK = true;

                while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0)
                {
                    if (!running)
                    {
                        copyOK = false;
                        break;
                    }

                    if (fwrite(buffer, 1, bytes, dst) != bytes)
                    {
                        copyOK = false;
                        break;
                    }

                    totalCopied += bytes;

                    /* Tim kiem van ban nguoi dung bam A de huy */
                    SDL_Delay(1);
                }

                fclose(src);
                fclose(dst);

                if (!copyOK)
                {
                    remove(destPath);
                    setPatchMessage("Đã hủy copy file");
                }
                else
                {
                    setPatchMessagef("Đã copy %lld bytes đến %s",
                                     totalCopied, input);
                }
            }
            else
            {
                setPatchMessage("Thư mục không tồn tại");
            }
        }

        browserFileMode = 0;
    }
}

/* =====================================================
   COPY / XOA NHIEU MUC (DANH DAU)
   ===================================================== */

/* Dem so muc da boi den */
static int countMarkedItems(void) {
    int n = 0;
    for (int i = 0; i < browserCount; i++) {
        if (browserItems[i].isMarked)
            n++;
    }
    return n;
}

/* Copy 1 file sang thu muc dich */
static bool copyOneFileTo(const char *srcPath, const char *destDir,
                          const char *fileName) {
    char destPath[MAX_PATH_LEN];

    if (snprintf(destPath, sizeof(destPath), "%s/%s",
                 destDir, fileName) >= (int)sizeof(destPath))
        return false;

    FILE *src = fopen(srcPath, "rb");
    if (!src)
        return false;

    FILE *dst = fopen(destPath, "wb");
    if (!dst) {
        fclose(src);
        return false;
    }

    char buffer[65536];
    size_t bytes;
    bool ok = true;

    while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0) {
        if (!running || patchCancel) {
            ok = false;
            break;
        }
        if (fwrite(buffer, 1, bytes, dst) != bytes) {
            ok = false;
            break;
        }
    }

    fclose(src);
    fclose(dst);

    if (!ok)
        remove(destPath);

    return ok;
}

/* Copy 1 thu muc (de quy) sang thu muc dich */
static bool copyOneDirTo(const char *srcPath, const char *destDir,
                         const char *dirName) {
    char destPath[MAX_PATH_LEN];

    if (snprintf(destPath, sizeof(destPath), "%s/%s",
                 destDir, dirName) >= (int)sizeof(destPath))
        return false;

    if (!makeDirectory(destPath))
        return false;

    DIR *dir = opendir(srcPath);
    if (!dir)
        return false;

    bool ok = true;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;

        if (!running || patchCancel) {
            ok = false;
            break;
        }

        char fullPath[MAX_PATH_LEN];
        char newDestPath[MAX_PATH_LEN];

        if (snprintf(fullPath, sizeof(fullPath), "%s/%s",
                     srcPath, entry->d_name) >= (int)sizeof(fullPath))
            continue;

        if (snprintf(newDestPath, sizeof(newDestPath), "%s/%s",
                     destPath, entry->d_name) >= (int)sizeof(newDestPath))
            continue;

        struct stat st;
        if (stat(fullPath, &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode)) {
            if (!copyOneDirTo(fullPath, destPath, entry->d_name))
                ok = false;
        }
        else {
            if (!copyOneFileTo(fullPath, destPath, entry->d_name))
                ok = false;
        }
    }

    closedir(dir);
    return ok;
}

/* Xoa tat ca cac muc da boi den */
static void deleteMarkedItems(void) {
    int deleted = 0;

    for (int i = browserCount - 1; i >= 0; i--) {
        if (!browserItems[i].isMarked)
            continue;

        const BrowserItem *item = &browserItems[i];

        if (item->isDirectory) {
            if (removeDirAndContents(item->path) == 0)
                deleted++;
        }
        else {
            if (remove(item->path) == 0)
                deleted++;
        }
    }

    setPatchMessagef("Đã xóa %d mục", deleted);

    /* Bo danh dau va quet lai danh sach */
    scanBrowserDirectory(browserPath);
}

/* Copy tat ca cac muc da boi den den thu muc nguoi dung nhap */
static void copyMarkedItems(void) {
    SwkbdConfig config;
    Result rc = swkbdCreate(&config, SwkbdType_Normal);

    if (R_FAILED(rc)) {
        setPatchMessage("Lỗi khi mở bàn phím");
        return;
    }

    swkbdConfigMakePresetDefault(&config);
    swkbdConfigSetGuideText(&config,
                            "Nhap duong dan thu muc muon copy den");

    char input[MAX_PATH_LEN] = {0};
    snprintf(input, sizeof(input), "%s", extractDirLocal);

    rc = swkbdShow(&config, input, sizeof(input));
    swkbdClose(&config);

    if (R_FAILED(rc) || input[0] == '\0')
        return;

    struct stat st;
    if (stat(input, &st) != 0 || !S_ISDIR(st.st_mode)) {
        setPatchMessage("Thư mục đích không tồn tại");
        return;
    }

    int copied = 0;

    for (int i = 0; i < browserCount; i++) {
        if (!browserItems[i].isMarked)
            continue;

        const BrowserItem *item = &browserItems[i];

        bool ok = item->isDirectory
            ? copyOneDirTo(item->path, input, item->name)
            : copyOneFileTo(item->path, input, item->name);

        if (ok)
            copied++;
    }

    setPatchMessagef("Đã copy %d mục đến %s", copied, input);

    /* Bo danh dau */
    for (int i = 0; i < browserCount; i++)
        browserItems[i].isMarked = false;
}

/* Doi ten 1 muc (file hoac thu muc) */
static void renameMarkedItem(int index) {
    if (index < 0 || index >= browserCount)
        return;

    const BrowserItem *item = &browserItems[index];

    SwkbdConfig config;
    Result rc = swkbdCreate(&config, SwkbdType_Normal);

    if (R_FAILED(rc))
        return;

    swkbdConfigMakePresetDefault(&config);
    swkbdConfigSetGuideText(&config, "Nhap ten moi");

    char newName[MAX_PATH_LEN] = {0};
    snprintf(newName, sizeof(newName), "%s", item->name);

    rc = swkbdShow(&config, newName, sizeof(newName));
    swkbdClose(&config);

    if (R_FAILED(rc) || newName[0] == '\0' ||
        strcmp(newName, item->name) == 0)
        return;

    /* Ten moi khong duoc chua '/' */
    if (strchr(newName, '/')) {
        setPatchMessage("Tên không được chứa dấu /");
        return;
    }

    /* Ghep duong dan cha + ten moi */
    char parentPath[MAX_PATH_LEN];
    const char *lastSlash = strrchr(item->path, '/');

    if (lastSlash) {
        size_t pLen = (size_t)(lastSlash - item->path);
        if (pLen >= sizeof(parentPath))
            return;
        snprintf(parentPath, sizeof(parentPath), "%.*s", (int)pLen, item->path);
    }
    else {
        snprintf(parentPath, sizeof(parentPath), "%s", browserPath);
    }

    char newPath[MAX_PATH_LEN];
    if (snprintf(newPath, sizeof(newPath), "%s/%s",
                 parentPath, newName) >= (int)sizeof(newPath)) {
        setPatchMessage("Đường dẫn quá dài");
        return;
    }

    if (rename(item->path, newPath) == 0) {
        setPatchMessagef("Đã đổi tên thành %s", newName);
        scanBrowserDirectory(browserPath);
    }
    else {
        setPatchMessage("Lỗi khi đổi tên");
    }
}

/*
   Xoa thu muc va tat ca noi dung ben trong (de xoa thu muc con).
   Trieu hoai removeDirAndContents.
*/
static int fileMenuHandleDirRecursively(const char *dirPath) {
    DIR *dir = opendir(dirPath);
    if (!dir)
        return -1;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;

        char fullPath[MAX_PATH_LEN];
        if (snprintf(fullPath, sizeof(fullPath), "%s/%s",
                     dirPath, entry->d_name) >= (int)sizeof(fullPath))
            continue;

        struct stat st;
        if (stat(fullPath, &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode)) {
            if (fileMenuHandleDirRecursively(fullPath) != 0) {
                closedir(dir);
                return -1;
            }
        }
        else {
            if (remove(fullPath) != 0) {
                closedir(dir);
                return -1;
            }
        }
    }

    closedir(dir);
    return 0;
}

// ------------------------------------------------------------
// TOUCH EVENTS
// ------------------------------------------------------------
// TOUCH EVENTS
// ------------------------------------------------------------

/* ---- Hop thoai thong bao co ban cap nhat moi ---- */

#define UP_BOX_X 330
#define UP_BOX_Y 210
#define UP_BOX_W 620
#define UP_BOX_H 300
#define UP_BTN_W 250
#define UP_BTN_H 54
#define UP_BTN_Y (UP_BOX_Y + UP_BOX_H - UP_BTN_H - 60)
#define UP_BTN0_X (UP_BOX_X + 40)
#define UP_BTN1_X (UP_BOX_X + UP_BOX_W - 40 - UP_BTN_W)

static void drawGateNotice(void)
{
    if (!gateOpen)
        return;

    const int bx = 220, by = 170, bw = 840, bh = 380;
    const int cx = bx + bw / 2;

    fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){0, 0, 0, 160});
    fillRound(bx, by, bw, bh, 22, (SDL_Color){255, 255, 255, 255});
    fillRound(bx, by, bw, 74, 22, uiRed);
    fillRound(bx, by + 44, bw, 30, 0, uiRed);
    drawCenteredText("Máy chưa cài game này", cx, by + 20, font, whiteColor);

    drawCenteredText("Bản việt hóa này chỉ tải được khi máy đã cài", cx,
                     by + 106, smallFont, uiInk);
    drawCenteredText("đúng game và đúng vùng (Title ID dưới đây).", cx,
                     by + 146, smallFont, uiInk);

    char line[140];

    snprintf(line, sizeof(line), "Title ID: %s", gateTids);
    drawCenteredText(line, cx, by + 196, smallFont, uiRed);
    drawCenteredText("Dùng thẻ game thì cắm thẻ vào máy rồi thử lại.", cx,
                     by + 240, smallFont, uiMuted);

    const int btw = 240, bth = 56;

    fillRound(cx - btw / 2, by + bh - bth - 30, btw, bth, 20, uiGreen);
    drawCenteredText("Đã hiểu (A)", cx, by + bh - bth - 30 + 13, smallFont,
                     whiteColor);
}

static void drawRamNotice(void)
{
    if (!ramNotice)
        return;

    const int bx = 220, by = 150, bw = 840, bh = 420;
    const int cx = bx + bw / 2;

    fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){0, 0, 0, 170});
    fillRound(bx, by, bw, bh, 22, (SDL_Color){255, 255, 255, 255});

    fillRound(bx, by, bw, 74, 22, uiRed);
    fillRound(bx, by + 44, bw, 30, 0, uiRed);
    drawCenteredText("Đang chạy chế độ Applet (RAM thấp)", cx, by + 20, font,
                     whiteColor);

    drawCenteredText("App cần chạy ở chế độ full RAM mới dùng được.", cx,
                     by + 110, smallFont, uiInk);
    drawCenteredText("Cách mở: thoát app, giữ nút R khi mở một game,", cx,
                     by + 170, smallFont, uiInk);
    drawCenteredText("rồi vào hbmenu và mở lại app.", cx, by + 214, smallFont,
                     uiInk);

    const int btw = 300, bth = 58;

    fillRound(cx - btw / 2, by + bh - bth - 36, btw, bth, 20, uiGreen);
    drawCenteredText("Thoát app (A)", cx, by + bh - bth - 36 + 14, smallFont,
                     whiteColor);
}

static void drawUpdPopup(void)
{
    if (!updPopup)
        return;

    fillRound(0, 0, SCREEN_W, SCREEN_H, 0, (SDL_Color){0, 0, 0, 150});
    fillRound(UP_BOX_X, UP_BOX_Y, UP_BOX_W, UP_BOX_H, 22,
              (SDL_Color){255, 255, 255, 255});

    fillRound(UP_BOX_X, UP_BOX_Y, UP_BOX_W, 70, 22, uiGreen);
    fillRound(UP_BOX_X, UP_BOX_Y + 40, UP_BOX_W, 30, 0, uiGreen);
    fillRect(UP_BOX_X, UP_BOX_Y + 70, UP_BOX_W, 4, uiGold);

    drawCenteredText("Có bản cập nhật mới!", UP_BOX_X + UP_BOX_W / 2,
                     UP_BOX_Y + 20, font, whiteColor);

    char line[120];

    snprintf(line, sizeof(line), "Phiên bản mới: %s", updAvailVer);
    drawCenteredText(line, UP_BOX_X + UP_BOX_W / 2, UP_BOX_Y + 102,
                     font, uiInk);

    snprintf(line, sizeof(line), "Bạn đang dùng: %s", appVerText);
    drawCenteredText(line, UP_BOX_X + UP_BOX_W / 2, UP_BOX_Y + 148,
                     smallFont, uiMuted);

    for (int i = 0; i < 2; i++)
    {
        int bx = i == 0 ? UP_BTN0_X : UP_BTN1_X;
        SDL_Color base = i == 0 ? uiGreen : uiMuted;

        if (updSel == i)
            fillRound(bx - 5, UP_BTN_Y - 5, UP_BTN_W + 10, UP_BTN_H + 10, 25,
                      uiGold);

        fillRound(bx, UP_BTN_Y, UP_BTN_W, UP_BTN_H, 20, base);
        drawCenteredText(i == 0 ? "Cập nhật ngay" : "Để sau",
                         bx + UP_BTN_W / 2, UP_BTN_Y + 13, smallFont,
                         whiteColor);
    }

    drawCenteredText("Trái / Phải: chọn     A: xác nhận     B: để sau",
                     UP_BOX_X + UP_BOX_W / 2, UP_BOX_Y + UP_BOX_H - 24,
                     smallFont, uiMuted);
}

static void updPopupAccept(void)
{
    updPopup = false;
    switchToTab(4);
    startAppUpdate();
}

static void updPopupTap(int tx, int ty)
{
    if (ty < UP_BTN_Y || ty >= UP_BTN_Y + UP_BTN_H)
        return;

    if (tx >= UP_BTN0_X && tx < UP_BTN0_X + UP_BTN_W)
        updPopupAccept();
    else if (tx >= UP_BTN1_X && tx < UP_BTN1_X + UP_BTN_W)
        updPopup = false;
}

static void handleSDLEvents(void)
{
    SDL_Event event;

    while (SDL_PollEvent(&event))
    {
        switch (event.type)
        {
            case SDL_FINGERDOWN:
                touchStartY = (int)(
                    event.tfinger.y * screenH
                );

                touchStartX = (int)(
                    event.tfinger.x * screenW
                );

                touchLastY = touchStartY;
                touchMoved = false;
                break;

            case SDL_FINGERMOTION:
            {
                int currentY = (int)(
                    event.tfinger.y * screenH
                );

                if (touchLastY >= 0)
                {
                    int delta = touchLastY - currentY;

                    if (abs(delta) >= 18)
                    {
                        handleTouchScroll(delta);
                        touchMoved = true;
                    }
                }

                touchLastY = currentY;
                break;
            }

            case SDL_FINGERUP:
            {
                /* Cham nhanh (khong vuot) vao nut tren trang chu */
                if (exitConfirm)
                {
                    if (!touchMoved && touchStartX >= 0)
                        exitConfirmTap((int)(event.tfinger.x * screenW),
                                       (int)(event.tfinger.y * screenH));
                }
                else if (ramNotice)
                {
                    if (!touchMoved && touchStartX >= 0)
                        running = false;
                }
                else if (gateOpen)
                {
                    if (!touchMoved && touchStartX >= 0)
                        gateOpen = false;
                }
                else if (updPopup)
                {
                    if (!touchMoved && touchStartX >= 0)
                        updPopupTap((int)(event.tfinger.x * screenW),
                                    (int)(event.tfinger.y * screenH));
                }
                else if (!touchMoved &&
                    touchStartX >= 0 &&
                    (currentTabIndex() >= 0 || currentPage == PAGE_DASH ||
                     currentPage == PAGE_DETAIL))
                {
                    int tx = (int)(event.tfinger.x * screenW);
                    int ty = (int)(event.tfinger.y * screenH);

                    tabPageTap(tx, ty);
                }

                touchStartX = -1;
                touchStartY = -1;
                touchLastY = -1;
                touchMoved = false;
                break;
            }

            case SDL_QUIT:
                running = false;
                break;

            default:
                break;
        }
    }
}

// ------------------------------------------------------------
// GAME INPUT
// ------------------------------------------------------------

static void handleInput(void)
{
    padUpdate(&pad);

    u64 buttonsDown = padGetButtonsDown(&pad);
    u64 buttonsHeld = padGetButtons(&pad);

    HidAnalogStickState leftStick =
        padGetStickPos(&pad, 0);

    const int analogThreshold = 18000;

    bool upHeld = (buttonsHeld & HidNpadButton_Up) ||
                  (leftStick.y > analogThreshold);

    bool downHeld = (buttonsHeld & HidNpadButton_Down) ||
                    (leftStick.y < -analogThreshold);

    bool leftHeld = (buttonsHeld & HidNpadButton_Left) ||
                    (leftStick.x < -analogThreshold);

    bool rightHeld = (buttonsHeld & HidNpadButton_Right) ||
                     (leftStick.x > analogThreshold);

    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;

    /*
       Nhan lan dau: di chuyen ngay.
       Giu phim / giu stick: lap lai moi ANALOG_DELAY ms
       (truoc day stick di chuyen 60 lan/giay nen cuon qua nhanh).
    */
    if (upHeld || downHeld || leftHeld || rightHeld)
    {
        const u64 dpadMask =
            HidNpadButton_Up | HidNpadButton_Down |
            HidNpadButton_Left | HidNpadButton_Right;

        Uint32 now = SDL_GetTicks();
        bool freshPress = (buttonsDown & dpadMask) != 0;

        if (freshPress || (now - lastMove) >= ANALOG_DELAY)
        {
            up = upHeld;
            down = downHeld;
            left = leftHeld;
            right = rightHeld;

            lastMove = now;
        }
    }

    if (exitConfirm)
    {
        if (left)
            exitSel = 0;
        else if (right)
            exitSel = 1;

        if (buttonsDown & HidNpadButton_A)
        {
            if (exitSel == 0)
                running = false;
            else
                exitConfirm = false;
        }
        else if (buttonsDown & (HidNpadButton_B | HidNpadButton_Plus))
            exitConfirm = false;

        return;
    }

    if (gateOpen)
    {
        if (buttonsDown & (HidNpadButton_A | HidNpadButton_B |
                           HidNpadButton_Plus))
            gateOpen = false;

        return;
    }

    if (ramNotice && !(buttonsDown & HidNpadButton_Plus))
    {
        if (buttonsDown & (HidNpadButton_A | HidNpadButton_B))
            running = false;

        return;
    }

    if (updPopup && !(buttonsDown & HidNpadButton_Plus))
    {
        if (left)
            updSel = 0;
        else if (right)
            updSel = 1;

        if (buttonsDown & HidNpadButton_A)
        {
            if (updSel == 0)
                updPopupAccept();
            else
                updPopup = false;
        }
        else if (buttonsDown & HidNpadButton_B)
            updPopup = false;

        return;
    }

    if (buttonsDown & HidNpadButton_Plus)
    {
        askExit();
        return;
    }

    /* L / R: doi tab (Kho Viet Hoa, Da Tai, Huong Dan, Cai Dat) */
    if ((currentTabIndex() >= 0 ||
         (currentPage == PAGE_DETAIL && !detailPickOpen && !noteOpen)) &&
        !(currentPage == PAGE_EXTRACTED && (fmMode != 0 || fmBusy)) &&
        !pkMode && !shRegionPick && !vhOpen && SDL_AtomicGet(&updState) != 4 &&
        (buttonsDown & (HidNpadButton_L | HidNpadButton_R)))
    {
        cycleTab((buttonsDown & HidNpadButton_L) ? -1 : 1);
        return;
    }

    if (currentPage == PAGE_DASH)
    {
        dashHandleInput(up, down, left, right, buttonsDown);
        return;
    }

    if (currentPage == PAGE_HOME && genrePickOpen)
    {
        genrePickerInput(up, down, left, right, buttonsDown);
        return;
    }

    if (currentPage == PAGE_HOME)
    {
        int visibleCount = getVisibleGameCount();

        if (homeFocus == 0)
        {
            if (up)
            {
                /* Hang tren cung: bam len = len thanh tim kiem / the loai */
                if (selected / CARD_COLS <= 0)
                {
                    homeFocus = 1;
                    homeBarIndex = 0;
                }
                else
                {
                    moveHomeSelection(0, -1);
                }
            }

            if (down)
                moveHomeSelection(0, 1);

            if (left)
                moveHomeSelection(-1, 0);

            if (right)
                moveHomeSelection(1, 0);
        }
        else
        {
            if (left && homeBarIndex > 0)
                homeBarIndex--;

            if (right && homeBarIndex < 1)
                homeBarIndex++;

            if (down && visibleCount > 0)
                homeFocus = 0;
        }

        if (buttonsDown & HidNpadButton_Y)
        {
            openSearchKeyboard();
        }

        /* X: mo bang chon the loai; ZL: xoa tim kiem */
        if (buttonsDown & HidNpadButton_X)
        {
            openGenrePicker();
            return;
        }

        if ((buttonsDown & HidNpadButton_ZL) && searchText[0])
        {
            clearSearch();
        }

        /* B: dang tai patch = huy tai (giu lai phan da tai),
           dang o thanh tim kiem = xuong luoi, con lai = ve trang chu */
        if (buttonsDown & HidNpadButton_B)
        {
            if (homeFocus == 1 && visibleCount > 0)
            {
                homeFocus = 0;
            }
            else
            {
                goDashboard();
                return;
            }
        }

        if (buttonsDown & HidNpadButton_Minus)
        {
            switchToTab(1);
            return;
        }

        if (buttonsDown & HidNpadButton_A)
        {
            if (homeFocus == 1)
            {
                if (homeBarIndex == 0)
                {
                    openSearchKeyboard();
                }
                else
                {
                    openGenrePicker();
                    return;
                }
            }
            else
            {
                int gameIndex =
                    getGameIndexFromVisibleIndex(selected);

                if (gameIndex >= 0)
                {
                    selected = gameIndex;
                    currentPage = PAGE_DETAIL;
                }
            }
        }

        /* Chi kep vi tri khi VAN o trang chu. Neu vua mo chi tiet thi
           `selected` da la chi so that cua game - kep lai se doi sang
           game khac (vd loc "Phieu luu" chon TotK lai mo Dragon Ball). */
        if (currentPage == PAGE_HOME)
            clampHomeSelection();
    }
    else if (currentPage == PAGE_DETAIL)
    {
        if (detailPickOpen && selected >= 0 && selected < gameCount)
        {
            Game *pg = &games[selected];

            if (up)
                detailPickIndex--;

            if (down)
                detailPickIndex++;

            detailPickClamp(pg->patchOptCount);

            if (buttonsDown & HidNpadButton_A)
                detailPickChoose(pg, detailPickIndex);
            else if (buttonsDown & HidNpadButton_B)
                detailPickOpen = false;

            return;
        }

        /* Hop ghi chu day du */
        if (noteOpen)
        {
            if (buttonsDown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Y))
                noteOpen = false;

            return;
        }

        if ((buttonsDown & HidNpadButton_Y) && noteIsLong &&
            selected >= 0 && selected < gameCount &&
            games[selected].requirement[0])
        {
            noteOpen = true;
            return;
        }

        Game *dg = (selected >= 0 && selected < gameCount) ? &games[selected] : NULL;

        /* ZR: bat / tat viet hoa cua game nay */
        if (dg && (buttonsDown & HidNpadButton_ZR) && detailToggleState >= 0 &&
            !isDownloadingGame(dg))
        {
            bool on = detailToggleState != 1;

            if (gameSetPatchEnabled(dg, on))
                setPatchMessage(on ? "Đã bật việt hóa - mở game là có tiếng Việt"
                                   : "Đã tắt việt hóa - mở game sẽ là bản gốc");
            else
                setPatchMessage("Không đổi được trạng thái việt hóa");

            detailToggleDirty = true;
            vhSummaryDirty = true;
            return;
        }

        /* Dang tai game nay: A = tam dung, X = huy tai (xoa phan tai do) */
        if (dg && isDownloadingGame(dg))
        {
            if (buttonsDown & HidNpadButton_A)
            {
                patchCancel = true;
                return;
            }

            if (buttonsDown & HidNpadButton_X)
            {
                patchDiscard = true;
                patchCancel = true;
                return;
            }
        }
        else if (dg && (buttonsDown & HidNpadButton_X))
        {
            char qid[100];

            gameStoreId(dg, qid, sizeof(qid));

            int qp = dlQueueFind(qid);

            if (qp >= 0)
            {
                dlQueueRemove(qp);
                setPatchMessage("Đã bỏ khỏi hàng chờ");
                return;
            }
        }

        if (dg && !isDownloadingGame(dg) && (buttonsDown & HidNpadButton_X) &&
            gameHasPartial(dg))
        {
            char id[100];

            gameStoreId(dg, id, sizeof(id));
            deletePartialFiles(id);
            setPatchMessage("Đã hủy tải và xóa phần tải dở");
            return;
        }

        if (buttonsDown & HidNpadButton_B)
        {
            /* B = quay lai; dang tai thi van tai tiep o nen */
            if (detailFromDash)
            {
                goDashboard();
            }
            else
            {
                /*
                   O trang chi tiet `selected` la chi so THAT cua game.
                   Doi lai thanh vi tri trong luoi dang loc (the loai / tim
                   kiem), neu khong se mo nham game khac khi bam A lan sau.
                */
                int v = getVisibleIndexOfGame(selected);

                currentPage = PAGE_HOME;
                selected = v >= 0 ? v : 0;
                clampHomeSelection();
            }
        }

        if (buttonsDown & HidNpadButton_A)
        {
            char qid[100] = "";

            if (dg)
                gameStoreId(dg, qid, sizeof(qid));

            /* Rảnh: tai ngay. Dang tai game khac: them vao hang cho */
            if (dg && !isDownloadingGame(dg) &&
                !(SDL_AtomicGet(&patchBusy) && dlQueueFind(qid) >= 0))
            {
                /* Nhieu phien ban: mo bang chon truoc khi tai */
                if (games[selected].patchOptCount > 1)
                    detailPickOpenFor(&games[selected]);
                else
                    startPatchDownload();
            }
        }
    }
    else if (currentPage == PAGE_EXTRACTED)
    {
        fmHandleInput(up, down, left, right, buttonsDown);
    }
    else if (currentPage == PAGE_SHARE)
    {
        if (pkMode)
        {
            pkHandleInput(up, down, left, right, buttonsDown);
            return;
        }

        shLeft = left;
        shRight = right;
        shareHandleInput(up, down, buttonsDown);
    }
    else if (currentPage == PAGE_GUIDE)
    {
        if (up)
            guideScroll -= 90;

        if (down)
            guideScroll += 90;

        guideClampScroll();

        if (buttonsDown & HidNpadButton_B)
            goDashboard();
    }
    else if (currentPage == PAGE_SETTINGS)
    {
        if (pkMode)
        {
            pkHandleInput(up, down, left, right, buttonsDown);
            return;
        }

        if (SDL_AtomicGet(&updState) == 4)
        {
            if (buttonsDown & HidNpadButton_A)
                running = false;

            return;
        }

        if (vhOpen)
        {
            vhHandleInput(up, down, left, right, buttonsDown);
            return;
        }

        if (up)
            selected--;

        if (down)
            selected++;

        int itemCount = SETV_ROW_COUNT;

        if (selected < 0)
            selected = 0;
        if (selected >= itemCount)
            selected = itemCount - 1;

        int updNow = SDL_AtomicGet(&updState);

        if (buttonsDown & HidNpadButton_B)
        {
            if (updNow == 1 || updNow == 2)
            {
                SDL_AtomicSet(&updCancel, 1);
            }
            else
            {
                goDashboard();
            }

            return;
        }

        if (buttonsDown & HidNpadButton_A)
            settingsActivate(selected);
    }
    else if (currentPage == PAGE_BROWSER)
    {
        /* Menu Y: chon lenh (1 = Xoa, 2 = Copy) */
        if (browserFileMode == 2)
        {
            if (buttonsDown & HidNpadButton_A)
            {
                deleteMarkedItems();
                browserFileMode = 0;
            }
            else if (buttonsDown & HidNpadButton_B)
            {
                copyMarkedItems();
                browserFileMode = 0;
            }
            else if (buttonsDown & HidNpadButton_X)
            {
                browserFileMode = 0;
                patchMessage[0] = '\0';
            }

            return;
        }

        if (up)
            browserSelected--;

        if (down)
            browserSelected++;

        clampListSelection(
            browserCount,
            &browserSelected,
            &browserScroll,
            8
        );

        if (buttonsDown & HidNpadButton_B)
        {
            /* Boi den dang mo: tat boi den va thoai che do */
            if (browserFileMode == 1)
            {
                for (int i = 0; i < browserCount; i++)
                    browserItems[i].isMarked = false;

                browserFileMode = 0;
                patchMessage[0] = '\0';
            }
            else
            {
                browserGoBack();
            }
        }

        if (buttonsDown & HidNpadButton_A && browserFileMode == 0)
        {
            if (browserSelected >= 0 &&
                browserSelected < browserCount)
            {
                if (browserItems[browserSelected].isDirectory)
                {
                    openBrowserFolder(browserSelected);
                }
                else
                {
                    snprintf(
                        patchMessage,
                        sizeof(patchMessage),
                        "File: %s",
                        browserItems[browserSelected].name
                    );
                }
            }
        }

        /*
           Nút X: BÔI ĐEN muc dang tro (chon duoc nhieu muc).
        */
        if (buttonsDown & HidNpadButton_X &&
            browserSelected >= 0 &&
            browserSelected < browserCount)
        {
            if (browserFileMode == 0)
                browserFileMode = 1;   /* bat che do boi den */

            browserItems[browserSelected].isMarked =
                !browserItems[browserSelected].isMarked;

            int n = countMarkedItems();

            if (n > 0)
                snprintf(patchMessage, sizeof(patchMessage),
                         "Đã chọn %d mục | Y: Lệnh | B: Tắt bôi đen", n);
            else
                snprintf(patchMessage, sizeof(patchMessage),
                         "X: Bôi đen thêm mục");
        }

        /*
           Nút Y: MO LENH cho cac muc da boi den.
           - 1 muc: A = Doi ten | B = Xoa | X = Copy
           - 2+ muc: A = Xoa tat ca | B = Copy tat ca | X = Huy
        */
        if (buttonsDown & HidNpadButton_Y &&
            browserFileMode == 1)
        {
            int markedCount = countMarkedItems();

            if (markedCount == 0) {
                setPatchMessage("Chưa bôi đen mục nào - bấm X để chọn");
            }
            else if (markedCount == 1) {
                /* Menu 1 muc: doi ten / xoa / copy */
                browserFileMode = 3;
                snprintf(patchMessage, sizeof(patchMessage),
                         "A = Đổi tên | B = Xóa | X = Copy");
            }
            else {
                /* Nhieu muc: hien menu A=Xoa, B=Copy */
                browserFileMode = 2;
                snprintf(patchMessage, sizeof(patchMessage),
                         "A = Xóa %d mục | B = Copy %d mục | X = Hủy",
                         markedCount, markedCount);
            }
        }

        /*
           Menu 1 muc (browserFileMode == 3):
           A = Doi ten, B = Xoa, X = Copy
        */
        if (browserFileMode == 3)
        {
            int markedIndex = -1;

            for (int i = 0; i < browserCount; i++) {
                if (browserItems[i].isMarked) {
                    markedIndex = i;
                    break;
                }
            }

            if (buttonsDown & HidNpadButton_A)
            {
                renameMarkedItem(markedIndex);
                browserFileMode = 0;
                patchMessage[0] = '\0';
            }
            else if (buttonsDown & HidNpadButton_B)
            {
                deleteMarkedItems();
                browserFileMode = 0;
            }
            else if (buttonsDown & HidNpadButton_X)
            {
                copyMarkedItems();
                browserFileMode = 0;
            }

            return;
        }
    }
}

// ------------------------------------------------------------
// GITHUB RESULT CHECK
// ------------------------------------------------------------

static void updateGitHubOnce(void)
{
    if (resultChecked)
        return;

    if (SDL_AtomicGet(&githubDone))
    {
        checkGitHubResult();
        resultChecked = true;

        if (SDL_AtomicGet(&githubStatus) == 1)
        {
            SDL_AtomicSet(&recentReady, 0);
            startCoverDownloads();
        }

        refreshGamePatchState();
    }
}

// ------------------------------------------------------------
// PATCH RESULT CHECK
// ------------------------------------------------------------

static void updatePatchOnce(void)
{
    if (patchResultHandled)
        return;

    if (!SDL_AtomicGet(&patchDone))
        return;

    patchResultHandled = true;

    /* Huy tai: xoa phan tai do */
    if (patchDiscard)
    {
        patchDiscard = false;
        patchDiscardDone = true;
        deletePartialFiles(patchGameId);
        setPatchMessage("Đã hủy tải và xóa phần tải dở");
    }
    else if (patchCancel && SDL_AtomicGet(&patchStatus) != 1)
    {
        setPatchMessage("Đã tạm dừng - bấm A để tải tiếp");
    }

    bool userPaused = patchCancel && !patchDiscardDone && SDL_AtomicGet(&patchStatus) != 1;

    patchDiscardDone = false;

    /* Tai xong: quet lai de so "Đã tải" va danh sach da giai nen dung */
    if (SDL_AtomicGet(&patchStatus) == 1)
    {
        scanExtractedGames();
        refreshGamePatchState();
        vhSummaryDirty = true;
        detailToggleDirty = true;
    }

    /* Hang cho: tai tiep game sau (tam dung thi dung ca hang cho) */
    if (running && !userPaused)
        dlQueueStartNext();
}

// ------------------------------------------------------------
// MAIN
// ------------------------------------------------------------

/*
   Ghi bao cao bo nho ra sdmc:/switch/SWITCH-VIET-HOA-STORE/memdebug.txt
   de biet heap THAT su duoc map bao nhieu (log crash cho thay malloc
   chet quanh moc ~120MB du he thong bao 3GB).
*/
static void writeMemDebug(const char *tag)
{
    extern char *fake_heap_start;
    extern char *fake_heap_end;

    FILE *f = fopen("sdmc:/switch/SWITCH-VIET-HOA-STORE/memdebug.txt",
                    strcmp(tag, "start") == 0 ? "w" : "a");

    if (!f)
        return;

    u64 total = 0, used = 0, hbase = 0, hsize = 0;

    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&hbase, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&hsize, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0);

    struct mallinfo m = mallinfo();

    fprintf(f, "== %s ==\n", tag);
    fprintf(f, "applet=%d heapOverride=%d\n",
            (int)appletGetAppletType(), envHasHeapOverride() ? 1 : 0);
    fprintf(f, "total=%lluMB used=%lluMB\n",
            (unsigned long long)(total >> 20), (unsigned long long)(used >> 20));
    fprintf(f, "heapRegion=%#llx size=%lluMB\n",
            (unsigned long long)hbase, (unsigned long long)(hsize >> 20));
    fprintf(f, "fake_heap=%p..%p (%lluMB) brk=%p\n",
            fake_heap_start, fake_heap_end,
            (unsigned long long)((fake_heap_end - fake_heap_start) >> 20),
            sbrk(0));
    fprintf(f, "malloc arena=%dMB inuse=%dMB free=%dMB\n",
            m.arena >> 20, m.uordblks >> 20, m.fordblks >> 20);

    /* Liet ke cac vung nho tu dau heap toi sau brk 64MB */
    u64 addr = (u64)fake_heap_start;
    u64 stopAt = (u64)sbrk(0) + 64ULL * 1024 * 1024;

    if (stopAt > (u64)fake_heap_end)
        stopAt = (u64)fake_heap_end;

    int count = 0;

    while (addr < stopAt && count < 400) {
        MemoryInfo mi;
        u32 pi = 0;

        if (R_FAILED(svcQueryMemory(&mi, &pi, addr)) || mi.size == 0)
            break;

        fprintf(f, "  %#llx +%lluKB type=%#x attr=%#x perm=%#x\n",
                (unsigned long long)mi.addr,
                (unsigned long long)(mi.size >> 10),
                mi.type, mi.attr, mi.perm);

        addr = mi.addr + mi.size;
        count++;
    }

    fclose(f);
}

int main(int argc, char **argv)
{
    (void)argc;
    if (argc > 0 && argv && argv[0])
        snprintf(appPath, sizeof(appPath), "%s", argv[0]);

    running = true;

    writeMemDebug("start");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0)
        return 1;

    if (TTF_Init() < 0)
    {
        SDL_Quit();
        return 1;
    }

    IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG);

    /* Ap dung ban cap nhat da tai o lan chay truoc (romfs chua mo nen doi ten duoc) */
    appSwapPending();

    romfsInit();

    /*
       Mang nhanh hon: bo dem nhan TCP lon hon mac dinh (mac dinh nho ->
       bo dem day lien tuc, toc do tai bi ghim thap tren Wi-Fi nhanh).
       Loi (khong du bo nho) thi quay ve cau hinh mac dinh.
    */
    {
        SocketInitConfig netCfg = *socketGetDefaultInitConfig();

        netCfg.tcp_tx_buf_size     = 0x10000;
        netCfg.tcp_rx_buf_size     = 0x40000;
        netCfg.tcp_tx_buf_max_size = 0x40000;
        netCfg.tcp_rx_buf_max_size = 0x100000;
        netCfg.sb_efficiency       = 8;

        if (R_FAILED(socketInitialize(&netCfg)))
            socketInitializeDefault();
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);

    nifmInitialize(NifmServiceType_User);

    /* Dich vu ns: doc ten game theo Title ID (khong co cung khong sao) */
    nsReady = R_SUCCEEDED(nsInitialize());

    appLoadInstalledVersion();

    /* Che do applet (mo qua Album): RAM thap -> nhac nguoi dung 1 lan luc mo app */
    {
        AppletType at = appletGetAppletType();

        ramNotice = (at != AppletType_Application &&
                     at != AppletType_SystemApplication);
    }
    psmInitialize();
    timeInitialize();

    padConfigureInput(
        1,
        HidNpadStyleSet_NpadStandard
    );

    padInitializeDefault(&pad);

    window = SDL_CreateWindow(
        "SWITCH VIET HOA STORE",
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        screenW,
        screenH,
        SDL_WINDOW_SHOWN
    );

    if (!window)
    {
        curl_global_cleanup();
        socketExit();
        romfsExit();
        IMG_Quit();
        TTF_Quit();
        SDL_Quit();
        return 1;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");

    renderer = SDL_CreateRenderer(
        window,
        -1,
        SDL_RENDERER_ACCELERATED |
        SDL_RENDERER_PRESENTVSYNC
    );

    if (!renderer)
        renderer = SDL_CreateRenderer(
            window, -1, SDL_RENDERER_SOFTWARE
        );

    if (!renderer)
    {
        SDL_DestroyWindow(window);

        curl_global_cleanup();
        socketExit();
        romfsExit();
        IMG_Quit();
        TTF_Quit();
        SDL_Quit();
        return 1;
    }

    /*
       Giao dien duoc ve theo toa do 1280x720.
       Khi cam dock, SDL xuat 1920x1080 nen can logical size
       de giao dien phong to vua man hinh thay vi bi ket o goc tren trai.
    */
    SDL_RenderSetLogicalSize(renderer, SCREEN_W, SCREEN_H);

    screenW = SCREEN_W;
    screenH = SCREEN_H;

    font = TTF_OpenFont(
        "romfs:/fonts/arial.ttf",
        25
    );

    smallFont = TTF_OpenFont(
        "romfs:/fonts/arial.ttf",
        18
    );

    if (!font || !smallFont)
    {
        font = TTF_OpenFont(
            "/switch/SWITCH-VIET-HOA-STORE/font.ttf",
            25
        );

        smallFont = TTF_OpenFont(
            "/switch/SWITCH-VIET-HOA-STORE/font.ttf",
            18
        );
    }

    if (!font || !smallFont)
    {
        SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_ERROR,
            "Lỗi font",
            "Không tìm thấy font.ttf",
            window
        );

        running = false;
    }

    ensureStoreDirectories();
    scanExtractedGames();

    if (!font)
        font = smallFont;

    if (!smallFont)
        smallFont = font;

    /* Co trung gian (21) cho ten game va tab trang chu */
    midFont = TTF_OpenFont("romfs:/fonts/arial.ttf", 21);

    if (!midFont)
        midFont = TTF_OpenFont(
            "/switch/SWITCH-VIET-HOA-STORE/font.ttf", 21);

    if (!midFont)
        midFont = smallFont;

    titleFont = TTF_OpenFont("romfs:/fonts/arial.ttf", 32);

    if (!titleFont)
        titleFont = TTF_OpenFont(
            "/switch/SWITCH-VIET-HOA-STORE/font.ttf", 32);

    if (!titleFont)
        titleFont = font;

    if (font && smallFont)
    {
        snprintf(
            patchMessage,
            sizeof(patchMessage),
            "Sẵn sàng"
        );
    }

    /* Doc cau hinh (patch dir, extract dir) */
    loadSettings();
    updatePathMacros();

    /* Khoi tao browserPath = extractDirLocal */
    snprintf(browserPath, sizeof(browserPath), "%s", extractDirLocal);

    /* Tao thu muc duoc chon neu chua ton tai */
    makeDirectory(userPatchDir);
    makeDirectory(userExtractDir);

    startCatalogDownload();

    while (running && appletMainLoop())
    {
        handleSDLEvents();
        handleInput();

        updateGitHubOnce();
        updatePatchOnce();

        /* Sau khi tai danh sach game xong: kiem tra am tham co ban app moi khong */
        if (!updPeeked && resultChecked && !shareIsBusy())
        {
            updPeeked = true;
            updPeekThread = SDL_CreateThreadWithStackSize(
                updPeekMain, "AppPeek", THREAD_STACK_SIZE, NULL);
        }

        {
            int us = SDL_AtomicGet(&updState);

            if (us == 3 || us == 4)
                SDL_AtomicSet(&updAvail, 0);

            /* Co ban moi: hien hop thoai 1 lan (tru luc dang gui file) */
            if (SDL_AtomicGet(&updAvail) && !updPopupShown && !shareIsBusy() &&
                !exitConfirm && !ramNotice)
            {
                updPopupShown = true;
                updPopup = true;
                updSel = 0;
            }
        }

        /* Tab Huong Dan mo luc dang gui file: tai sau khi gui xong */
        if (currentPage == PAGE_GUIDE && !guideStarted && !shareIsBusy())
            guideOpen();

        switch (currentPage)
        {
            case PAGE_DASH:
                drawDashPage();
                break;

            case PAGE_HOME:
                drawHomePage();
                break;

            case PAGE_DETAIL:
                drawDetailPage();
                break;

            case PAGE_EXTRACTED:
                drawExtractedPage();
                break;

            case PAGE_BROWSER:
                drawBrowserPage();
                break;

            case PAGE_SETTINGS:
                drawSettingsPage();
                break;

            case PAGE_GUIDE:
                drawGuidePage();
                break;

            case PAGE_SHARE:
                drawSharePage();
                break;

            default:
                currentPage = PAGE_DASH;
                break;
        }

        /* Thong bao goc tren phai (tai danh sach / tai patch) */
        /* Hien o moi trang (tai nen), tru trang chi tiet cua chinh game dang tai */
        if (!(currentPage == PAGE_DETAIL && selected >= 0 && selected < gameCount &&
              isDownloadingGame(&games[selected])) &&
            !pkMode && !shRegionPick && !exitConfirm && !noteOpen)
            drawTopToast();

        /* Goi y phim thanh duoi (xep hang trong luc ve trang) */
        flushFooterHints();

        if (currentTabIndex() < 0 && currentPage != PAGE_DETAIL &&
            currentPage != PAGE_DASH)
        {
            drawText(
                "Bấm + để thoát",
                1070, 687, smallFont, grayColor
            );
        }

        drawUpdPopup();
        drawGateNotice();
        drawRamNotice();
        drawExitConfirm();

        SDL_RenderPresent(renderer);

        SDL_Delay(16);
    }

    // --------------------------------------------------------
    // CLEANUP THREADS
    // --------------------------------------------------------

    writeMemDebug("exit");

    /*
       Thoat dung cach: CHO cac luong mang ket thuc roi moi dong socket.
       (Ban v1.4 bo qua buoc nay -> dich vu mang cua he thong "bsdsocket"
       va hbmenu bi crash sau khi app thoat.)
       Moi request curl deu co callback kiem tra `running` (~1 lan/giay)
       nen cac luong se tu dung nhanh, khong treo lau.
    */
    running = false;

    const bool netThreadsLeft = false;

    if (updPeekThread)
    {
        SDL_WaitThread(updPeekThread, NULL);
        updPeekThread = NULL;
    }

    if (guideThread)
    {
        SDL_WaitThread(guideThread, NULL);
        guideThread = NULL;
    }

    free(guideBuffer);
    guideBuffer = NULL;
    free(guideLines);
    guideLines = NULL;

    if (githubThread)
    {
        SDL_WaitThread(githubThread, NULL);
        githubThread = NULL;
    }

    if (coverThread)
    {
        SDL_WaitThread(coverThread, NULL);
        coverThread = NULL;
    }

    if (recentThread)
    {
        SDL_WaitThread(recentThread, NULL);
        recentThread = NULL;
    }

    free(recentJson);
    recentJson = NULL;

    if (patchThread)
    {
        SDL_WaitThread(patchThread, NULL);
        patchThread = NULL;
    }

    /* Luong cap nhat app va luong chia se cung dung mang: phai cho xong
       truoc khi dong socket, neu khong dich vu mang cua Switch se sap. */
    if (updThread)
    {
        SDL_WaitThread(updThread, NULL);
        updThread = NULL;
    }

    if (shThread)
    {
        SDL_WaitThread(shThread, NULL);
        shThread = NULL;
    }

    // --------------------------------------------------------
    // CLEANUP MEMORY
    // --------------------------------------------------------

    for (int i = 0; i < gameCount; i++)
    {
        if (games[i].coverTexture)
        {
            SDL_DestroyTexture(games[i].coverTexture);
            games[i].coverTexture = NULL;
        }
    }

    if (!netThreadsLeft)
    {
        free(games);
        games = NULL;

        free(catalogGames);
        catalogGames = NULL;

        free(catalogBuffer);
        catalogBuffer = NULL;
    }

    free(downloadedGames);
    downloadedGames = NULL;

    free(browserItems);
    browserItems = NULL;

    // --------------------------------------------------------
    // CLEANUP SDL / SYSTEM
    // --------------------------------------------------------

    if (midFont && midFont != smallFont && midFont != font)
        TTF_CloseFont(midFont);

    if (titleFont && titleFont != font)
        TTF_CloseFont(titleFont);

    titleFont = NULL;

    if (font && font != smallFont)
        TTF_CloseFont(font);

    if (smallFont)
        TTF_CloseFont(smallFont);

    if (renderer)
    {
        textCacheClear();
        SDL_DestroyRenderer(renderer);
    }

    if (window)
        SDL_DestroyWindow(window);

    /* Con luong mang dang chay: KHONG tat curl/socket (luong do se truy cap
       socket da dong -> crash luc thoat). He thong tu don khi app ket thuc. */
    if (!netThreadsLeft)
        curl_global_cleanup();

    if (nsReady)
        nsExit();

    free(nsBuf);
    nsBuf = NULL;

    if (!netThreadsLeft)
        nifmExit();

    timeExit();
    psmExit();

    if (!netThreadsLeft)
        socketExit();

    romfsExit();

    /* Thoat sau khi tai xong ban moi: romfs da dong, thay file app bay gio */
    if (SDL_AtomicGet(&updState) == 4)
        appSwapPending();

    IMG_Quit();
    TTF_Quit();
    SDL_Quit();

    return 0;
}
