#include <list>
#include <vector>
#include <cstring>
#include <cstdio>
#include <pthread.h>
#include <thread>
#include <string>
#include <jni.h>
#include <unistd.h>
#include <fstream>
#include <iostream>
#include <dlfcn.h>
#include <map>
#include <set>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <climits>
#include "Includes/Logger.h"
#include "Includes/obfuscate.h"
#include "Includes/Utils.hpp"
#include "Menu/Menu.hpp"
#include "Menu/Jni.hpp"
#include "Includes/Macros.h"
#include "dobby.h"

// =====================================================================
//  Glory Ages - Samurais (com.lalapp.gloryagessamurais) v1.89.5 (43)
//  Unity 6000.3.5f1, IL2CPP, arm64-v8a
//  Semua offset = RVA dari dump.cs (Il2CppDumper GUI 3.1.0+)
// =====================================================================

//Target main lib here
#define targetLibName OBFUSCATE("libil2cpp.so")

// ---------------------------------------------------------------------
// Status fitur
// ---------------------------------------------------------------------
// Musuh (0 = normal)
std::atomic<int>  enemyHpPct{0};      // 1..100 -> health musuh = asli * pct/100
std::atomic<int>  enemyAtkPct{0};     // 1..100 -> attack musuh = asli * pct/100
std::atomic<bool> enemyNoBlock{false};
std::atomic<bool> enemyNoFeint{false};
std::atomic<bool> enemyPassive{false};

// Level & hadiah
std::atomic<int>  coinMul{0};         // 0 = normal, 1..1000 = pengali koin level
std::atomic<bool> alwaysSkill{false};
std::atomic<bool> unlockAll{false};   // eksperimen
std::atomic<bool> oneEnemy{false};    // eksperimen

// Iklan
std::atomic<bool> noInter{false};
std::atomic<bool> alwaysReward{false};

// PlayMaker / koin
std::atomic<bool> freezeCoin{false};
std::atomic<bool> logVars{false};
std::atomic<bool> pendSetCoin{false}, pendAddCoin{false};
std::atomic<bool> pendInt{false}, pendFloat{false}, pendBool{false};
std::atomic<int>  coinSetVal{0}, coinAddVal{0}, varVal{0};
std::string g_varName;
std::mutex  g_mtx;

// Umum
std::atomic<int>  speedVal{0};        // 0 = normal, 1..50 -> timeScale = v/10

// ---------------------------------------------------------------------
// Helper il2cpp
// ---------------------------------------------------------------------
// getAbsoluteAddress di Utils.hpp meminta offset berupa string,
// jadi angka dikonversi dulu ke string hex.
static void *AbsAddr(uintptr_t off) {
    char buf[32];
    snprintf(buf, sizeof(buf), "0x%lX", (unsigned long) off);
    return getAbsoluteAddress(targetLibName, buf);
}
#define ABS(off) AbsAddr(off)

static void *(*il2cpp_string_new)(const char *) = nullptr;
static bool g_internal = false;   // true = panggilan dari kode kita, jangan di-log

static std::string Il2cppStr(void *s) {
    if (!s) return "";
    int len = *(int *) ((uintptr_t) s + 0x10);
    if (len <= 0 || len > 256) return "";
    char16_t *c = (char16_t *) ((uintptr_t) s + 0x14);
    std::string r;
    for (int i = 0; i < len; i++) r.push_back(c[i] < 128 ? (char) c[i] : '?');
    return r;
}

static void *NewStr(const std::string &s) {
    return il2cpp_string_new ? il2cpp_string_new(s.c_str()) : nullptr;
}

// ---------------------------------------------------------------------
// Pointer fungsi game (RVA dari dump.cs)
// ---------------------------------------------------------------------
// PurchaseManager.get_Instance (static) -> simpan nama variabel koin di +0x128 / +0x130
static void *(*p_PM_get_Instance)(void *) = nullptr;
// FsmVariables.get_GlobalVariables (static)
static void *(*p_get_GlobalVariables)(void *) = nullptr;
// FsmVariables.FindFsmX(string)
static void *(*p_FindInt)(void *, void *, void *) = nullptr;
static void *(*p_FindFloat)(void *, void *, void *) = nullptr;
static void *(*p_FindBool)(void *, void *, void *) = nullptr;
static void *(*p_FindString)(void *, void *, void *) = nullptr;
// FsmInt / FsmFloat / FsmBool / FsmString value
static int  (*p_IntGet)(void *, void *) = nullptr;
static void (*p_IntSet)(void *, int, void *) = nullptr;
static void (*p_FloatSet)(void *, float, void *) = nullptr;
static void (*p_BoolSet)(void *, bool, void *) = nullptr;
static void (*p_StringSet)(void *, void *, void *) = nullptr;
// UnityEngine.Time.set_timeScale (static)
static void (*p_SetTimeScale)(float) = nullptr;

static void ResolveFunctions() {
    void *h = dlopen(targetLibName, RTLD_NOW | RTLD_NOLOAD);
    if (h) il2cpp_string_new = (void *(*)(const char *)) dlsym(h, "il2cpp_string_new");

    p_PM_get_Instance     = (void *(*)(void *)) ABS(0x1B2A04C);
    p_get_GlobalVariables = (void *(*)(void *)) ABS(0x3179D88);
    p_FindInt    = (void *(*)(void *, void *, void *)) ABS(0x317E878);
    p_FindFloat  = (void *(*)(void *, void *, void *)) ABS(0x317E7EC);
    p_FindBool   = (void *(*)(void *, void *, void *)) ABS(0x317E904);
    p_FindString = (void *(*)(void *, void *, void *)) ABS(0x317EC4C);
    p_IntGet     = (int (*)(void *, void *)) ABS(0x314641C);
    p_IntSet     = (void (*)(void *, int, void *)) ABS(0x314645C);
    p_FloatSet   = (void (*)(void *, float, void *)) ABS(0x31459DC);
    p_BoolSet    = (void (*)(void *, bool, void *)) ABS(0x3145080);
    p_StringSet  = (void (*)(void *, void *, void *)) ABS(0x31476D8);
    p_SetTimeScale = (void (*)(float)) ABS(0x38ABE2C);
}

// ---------------------------------------------------------------------
// Akses variabel global PlayMaker (dipanggil dari thread utama saja)
// ---------------------------------------------------------------------
static void *GlobalVars() {
    return p_get_GlobalVariables ? p_get_GlobalVariables(nullptr) : nullptr;
}

static bool SetGlobalInt(void *nameStr, int v) {
    void *vars = GlobalVars();
    if (!vars || !nameStr) return false;
    g_internal = true;
    void *f = p_FindInt(vars, nameStr, nullptr);
    g_internal = false;
    if (!f) { LOGE("Variabel int tidak ditemukan"); return false; }
    p_IntSet(f, v, nullptr);
    return true;
}

static bool GetGlobalInt(void *nameStr, int &out) {
    void *vars = GlobalVars();
    if (!vars || !nameStr) return false;
    g_internal = true;
    void *f = p_FindInt(vars, nameStr, nullptr);
    g_internal = false;
    if (!f) return false;
    out = p_IntGet(f, nullptr);
    return true;
}

static bool SetGlobalString(void *nameStr, const std::string &v) {
    void *vars = GlobalVars();
    if (!vars || !nameStr) return false;
    g_internal = true;
    void *f = p_FindString(vars, nameStr, nullptr);
    g_internal = false;
    void *s = NewStr(v);
    if (!f || !s) return false;
    p_StringSet(f, s, nullptr);
    return true;
}

// Ambil nama variabel koin dari PurchaseManager (field Inspector)
static bool CoinNames(void *&nameInt, void *&nameStr) {
    if (!p_PM_get_Instance) return false;
    void *inst = p_PM_get_Instance(nullptr);
    if (!inst) { LOGE("PurchaseManager.Instance null"); return false; }
    nameInt = *(void **) ((uintptr_t) inst + 0x128);   // coinsIntGlobal
    nameStr = *(void **) ((uintptr_t) inst + 0x130);   // coinsStringGlobal
    if (Il2cppStr(nameInt).empty()) { LOGE("coinsIntGlobal kosong"); return false; }
    LOGI("Variabel koin: %s", Il2cppStr(nameInt).c_str());
    return true;
}

static void ApplyCoin(int value) {
    void *ni = nullptr, *ns = nullptr;
    if (!CoinNames(ni, ns)) return;
    SetGlobalInt(ni, value);
    if (ns && !Il2cppStr(ns).empty()) SetGlobalString(ns, std::to_string(value));
}

// ---------------------------------------------------------------------
// Tick: dijalankan di thread utama (dari hook Update milik game)
// ---------------------------------------------------------------------
static bool g_speedApplied = false;
static bool g_freezeInit = false;
static int  g_freezeValue = 0;

static void Tick() {
    // Game speed
    int sv = speedVal.load();
    if (p_SetTimeScale) {
        if (sv > 0) { p_SetTimeScale(sv / 10.0f); g_speedApplied = true; }
        else if (g_speedApplied) { p_SetTimeScale(1.0f); g_speedApplied = false; }
    }

    // Set koin
    if (pendSetCoin.exchange(false)) {
        int v = coinSetVal.load();
        ApplyCoin(v);
        g_freezeValue = v; g_freezeInit = true;
    }

    // Tambah koin
    if (pendAddCoin.exchange(false)) {
        void *ni = nullptr, *ns = nullptr;
        int cur = 0;
        if (CoinNames(ni, ns) && GetGlobalInt(ni, cur)) {
            long long nv = (long long) cur + coinAddVal.load();
            if (nv > INT_MAX) nv = INT_MAX;
            ApplyCoin((int) nv);
            g_freezeValue = (int) nv; g_freezeInit = true;
        }
    }

    // Kunci koin
    if (freezeCoin.load()) {
        void *ni = nullptr, *ns = nullptr;
        if (p_PM_get_Instance) {
            void *inst = p_PM_get_Instance(nullptr);
            if (inst) {
                ni = *(void **) ((uintptr_t) inst + 0x128);
                int cur = 0;
                if (ni && GetGlobalInt(ni, cur)) {
                    if (!g_freezeInit) { g_freezeValue = cur; g_freezeInit = true; }
                    if (cur != g_freezeValue) SetGlobalInt(ni, g_freezeValue);
                }
            }
        }
    } else {
        g_freezeInit = false;
    }

    // Set variabel global bebas (nama dari InputText)
    bool pi = pendInt.exchange(false);
    bool pf = pendFloat.exchange(false);
    bool pb = pendBool.exchange(false);
    if (pi || pf || pb) {
        std::string name;
        { std::lock_guard<std::mutex> l(g_mtx); name = g_varName; }
        void *vars = GlobalVars();
        void *ns = NewStr(name);
        if (vars && ns && !name.empty()) {
            g_internal = true;
            if (pi) {
                void *f = p_FindInt(vars, ns, nullptr);
                if (f) p_IntSet(f, varVal.load(), nullptr); else LOGE("Int '%s' tidak ada", name.c_str());
            }
            if (pf) {
                void *f = p_FindFloat(vars, ns, nullptr);
                if (f) p_FloatSet(f, (float) varVal.load(), nullptr); else LOGE("Float '%s' tidak ada", name.c_str());
            }
            if (pb) {
                void *f = p_FindBool(vars, ns, nullptr);
                if (f) p_BoolSet(f, varVal.load() != 0, nullptr); else LOGE("Bool '%s' tidak ada", name.c_str());
            }
            g_internal = false;
        }
    }
}

// Hook Update milik game sebagai "detak" thread utama
void (*old_FPS_Update)(void *, void *);
void new_FPS_Update(void *self, void *m) {
    old_FPS_Update(self, m);
    Tick();
}

void (*old_CloudSync_Update)(void *, void *);
void new_CloudSync_Update(void *self, void *m) {
    old_CloudSync_Update(self, m);
    Tick();
}

// ---------------------------------------------------------------------
// Musuh: LevelBalanceData.Row(List<EnemyStats>, int) -> EnemyStats
// field: health 0x10, attack 0x14, stamina 0x18, waitToAttack 0x1C,
//        feint 0x20, superFeint 0x24, block 0x28
// Nilai asli disimpan per-objek supaya pengali tidak menumpuk.
// ---------------------------------------------------------------------
struct StatsOrig { float health, attack, stamina, wait, feint, superFeint, block; };
static std::map<void *, StatsOrig> g_stats;

void *(*old_Row)(void *, int, void *);
void *new_Row(void *table, int ai, void *m) {
    void *r = old_Row(table, ai, m);
    if (!r) return r;
    uintptr_t p = (uintptr_t) r;
    auto it = g_stats.find(r);
    if (it == g_stats.end()) {
        if (g_stats.size() > 4096) return r;
        StatsOrig o;
        o.health = *(float *) (p + 0x10);  o.attack = *(float *) (p + 0x14);
        o.stamina = *(float *) (p + 0x18); o.wait = *(float *) (p + 0x1C);
        o.feint = *(float *) (p + 0x20);   o.superFeint = *(float *) (p + 0x24);
        o.block = *(float *) (p + 0x28);
        it = g_stats.insert({r, o}).first;
    }
    const StatsOrig &o = it->second;
    int hp = enemyHpPct.load(), at = enemyAtkPct.load();
    *(float *) (p + 0x10) = hp > 0 ? o.health * (hp / 100.0f) : o.health;
    *(float *) (p + 0x14) = at > 0 ? o.attack * (at / 100.0f) : o.attack;
    *(float *) (p + 0x18) = o.stamina;
    *(float *) (p + 0x1C) = enemyPassive.load() ? 9999.0f : o.wait;
    *(float *) (p + 0x20) = enemyNoFeint.load() ? 0.0f : o.feint;
    *(float *) (p + 0x24) = enemyNoFeint.load() ? 0.0f : o.superFeint;
    *(float *) (p + 0x28) = enemyNoBlock.load() ? 0.0f : o.block;
    return r;
}

// ---------------------------------------------------------------------
// Level: LevelBalanceData.GetLevel(int chapter, int level) -> Level
// field: enemiesTotal 0x18, coins 0x1C, skillPoint 0x20
// ---------------------------------------------------------------------
struct LevelOrig { int enemiesTotal; int coins; bool skill; };
static std::map<void *, LevelOrig> g_levels;

void *(*old_GetLevel)(void *, int, int, void *);
void *new_GetLevel(void *self, int chapter, int level, void *m) {
    void *r = old_GetLevel(self, chapter, level, m);
    if (!r) return r;
    uintptr_t p = (uintptr_t) r;
    auto it = g_levels.find(r);
    if (it == g_levels.end()) {
        if (g_levels.size() > 4096) return r;
        LevelOrig o;
        o.enemiesTotal = *(int *) (p + 0x18);
        o.coins = *(int *) (p + 0x1C);
        o.skill = *(bool *) (p + 0x20);
        it = g_levels.insert({r, o}).first;
    }
    const LevelOrig &o = it->second;
    int cm = coinMul.load();
    long long c = cm > 0 ? (long long) o.coins * cm : o.coins;
    if (c > INT_MAX) c = INT_MAX;
    *(int *) (p + 0x1C) = (int) c;
    *(bool *) (p + 0x20) = alwaysSkill.load() ? true : o.skill;
    *(int *) (p + 0x18) = oneEnemy.load() ? 1 : o.enemiesTotal;
    return r;
}

// GameProgress.CompletedLevels(int stopAt) -- eksperimen buka semua level
int (*old_Completed)(int, void *);
int new_Completed(int stopAt, void *m) {
    int r = old_Completed(stopAt, m);
    if (unlockAll.load()) return stopAt < 100 ? stopAt : 100;
    return r;
}

// ---------------------------------------------------------------------
// Iklan
// ---------------------------------------------------------------------
// InterstitialPacing.CanShowInterstitial(out string why)
bool (*old_CanShowInter)(void **, void *);
bool new_CanShowInter(void **why, void *m) {
    if (noInter.load()) { if (why) *why = nullptr; return false; }
    return old_CanShowInter(why, m);
}

// MediationAdsManager.ShowInterstitialAd()
void (*old_ShowInter)(void *, void *);
void new_ShowInter(void *self, void *m) {
    if (noInter.load()) return;
    old_ShowInter(self, m);
}

// MediationAdsManager.RewardedCanShowNow()
bool (*old_RewardedCanShow)(void *, void *);
bool new_RewardedCanShow(void *self, void *m) {
    if (alwaysReward.load()) return true;
    return old_RewardedCanShow(self, m);
}

// MediationAdsManager.RewardedResult(bool rewarded)
void (*old_RewardedResult)(void *, bool, void *);
void new_RewardedResult(void *self, bool rewarded, void *m) {
    old_RewardedResult(self, alwaysReward.load() ? true : rewarded, m);
}

// ---------------------------------------------------------------------
// Logger nama variabel PlayMaker (lihat di logcat, filter "PMVAR")
// ---------------------------------------------------------------------
static std::set<std::string> g_seen;
static std::mutex g_logMtx;

static void LogVar(const char *kind, void *nameStr) {
    if (g_internal || !logVars.load()) return;
    std::string n = Il2cppStr(nameStr);
    if (n.empty()) return;
    std::lock_guard<std::mutex> l(g_logMtx);
    if (g_seen.size() > 3000) return;
    std::string k = std::string(kind) + ":" + n;
    if (g_seen.insert(k).second) LOGI("PMVAR %s", k.c_str());
}

#define LOGHOOK(NAME, KIND) \
void *(*old_##NAME)(void *, void *, void *); \
void *new_##NAME(void *vars, void *name, void *m) { \
    LogVar(KIND, name); \
    return old_##NAME(vars, name, m); \
}
LOGHOOK(GetFsmInt, "int")
LOGHOOK(GetFsmFloat, "float")
LOGHOOK(GetFsmBool, "bool")
LOGHOOK(FindFsmInt, "int")
LOGHOOK(FindFsmFloat, "float")
LOGHOOK(FindFsmBool, "bool")

// ---------------------------------------------------------------------
// Daftar fitur (Category tidak dihitung sebagai featNum)
// ---------------------------------------------------------------------
enum Feat {
    F_ENEMY_HP = 0, F_ENEMY_ATK, F_ENEMY_NOBLOCK, F_ENEMY_NOFEINT, F_ENEMY_PASSIVE,
    F_COIN_MUL, F_SKILL, F_UNLOCK, F_ONE_ENEMY,
    F_NO_INTER, F_REWARD,
    F_SET_COIN, F_ADD_COIN, F_FREEZE_COIN,
    F_VAR_NAME, F_VAR_VALUE, F_SET_INT, F_SET_FLOAT, F_SET_BOOL, F_LOG_VARS,
    F_SPEED
};

jobjectArray GetFeatureList(JNIEnv *env, jobject context) {
    jobjectArray ret;

    const char *features[] = {
            OBFUSCATE("Category_Musuh"),
            OBFUSCATE("SeekBar_Health Musuh % (0=normal)_0_100"),          // 0
            OBFUSCATE("SeekBar_Attack Musuh % (0=normal)_0_100"),          // 1
            OBFUSCATE("Toggle_Musuh Tidak Block"),                         // 2
            OBFUSCATE("Toggle_Musuh Tidak Finta"),                         // 3
            OBFUSCATE("Toggle_Musuh Pasif (Tunggu Serang Lama)"),          // 4

            OBFUSCATE("Category_Level & Hadiah"),
            OBFUSCATE("SeekBar_Pengali Koin Level x (0=normal)_0_1000"),   // 5
            OBFUSCATE("Toggle_Selalu Dapat Skill Point"),                  // 6
            OBFUSCATE("Toggle_Buka Semua Level (Eksperimen)"),             // 7
            OBFUSCATE("Toggle_Musuh Cuma 1 (Eksperimen)"),                 // 8

            OBFUSCATE("Category_Iklan"),
            OBFUSCATE("Toggle_Skip Iklan Layar Penuh"),                    // 9
            OBFUSCATE("Toggle_Reward Iklan Selalu Berhasil"),              // 10

            OBFUSCATE("Category_Koin (PlayMaker)"),
            OBFUSCATE("InputValue_Set Koin"),                              // 11
            OBFUSCATE("InputValue_Tambah Koin"),                           // 12
            OBFUSCATE("Toggle_Kunci Koin"),                                // 13

            OBFUSCATE("Category_Variabel Global Bebas"),
            OBFUSCATE("InputText_Nama Variabel"),                          // 14
            OBFUSCATE("InputValue_Nilai Variabel"),                        // 15
            OBFUSCATE("Button_Set Variabel Int"),                          // 16
            OBFUSCATE("Button_Set Variabel Float"),                        // 17
            OBFUSCATE("Button_Set Variabel Bool (0/1)"),                   // 18
            OBFUSCATE("Toggle_Log Nama Variabel ke Logcat (PMVAR)"),       // 19

            OBFUSCATE("Category_Umum"),
            OBFUSCATE("SeekBar_Game Speed (10=1x, 0=normal)_0_50"),        // 20
    };

    int Total_Feature = (sizeof features / sizeof features[0]);
    ret = (jobjectArray)
            env->NewObjectArray(Total_Feature, env->FindClass(OBFUSCATE("java/lang/String")),
                                env->NewStringUTF(""));

    for (int i = 0; i < Total_Feature; i++)
        env->SetObjectArrayElement(ret, i, env->NewStringUTF(features[i]));

    return (ret);
}

void Changes(JNIEnv *env, jclass clazz, jobject obj, jint featNum, jstring featName, jint value, jlong Lvalue, jboolean boolean, jstring text) {

    switch (featNum) {
        case F_ENEMY_HP:      enemyHpPct = value; break;
        case F_ENEMY_ATK:     enemyAtkPct = value; break;
        case F_ENEMY_NOBLOCK: enemyNoBlock = boolean; break;
        case F_ENEMY_NOFEINT: enemyNoFeint = boolean; break;
        case F_ENEMY_PASSIVE: enemyPassive = boolean; break;

        case F_COIN_MUL:      coinMul = value; break;
        case F_SKILL:         alwaysSkill = boolean; break;
        case F_UNLOCK:        unlockAll = boolean; break;
        case F_ONE_ENEMY:     oneEnemy = boolean; break;

        case F_NO_INTER:      noInter = boolean; break;
        case F_REWARD:        alwaysReward = boolean; break;

        case F_SET_COIN:      coinSetVal = value; pendSetCoin = true; break;
        case F_ADD_COIN:      coinAddVal = value; pendAddCoin = true; break;
        case F_FREEZE_COIN:   freezeCoin = boolean; break;

        case F_VAR_NAME: {
            if (text) {
                const char *s = env->GetStringUTFChars(text, nullptr);
                if (s) {
                    std::lock_guard<std::mutex> l(g_mtx);
                    g_varName = s;
                    env->ReleaseStringUTFChars(text, s);
                }
            }
            break;
        }
        case F_VAR_VALUE:     varVal = value; break;
        case F_SET_INT:       pendInt = true; break;
        case F_SET_FLOAT:     pendFloat = true; break;
        case F_SET_BOOL:      pendBool = true; break;
        case F_LOG_VARS:      logVars = boolean; break;

        case F_SPEED:         speedVal = value; break;
        default:
            break;
    }
}

void hack_thread() {
    while (!isLibraryLoaded(targetLibName)) {
        sleep(1);
    }

    ResolveFunctions();

    // Musuh & level
    HOOK(targetLibName, "0x1BEBB3C", new_Row, old_Row);
    HOOK(targetLibName, "0x1BEBA60", new_GetLevel, old_GetLevel);
    HOOK(targetLibName, "0x1BDC19C", new_Completed, old_Completed);

    // Iklan
    HOOK(targetLibName, "0x1BDBAE8", new_CanShowInter, old_CanShowInter);
    HOOK(targetLibName, "0x1B1F1FC", new_ShowInter, old_ShowInter);
    HOOK(targetLibName, "0x1B20F5C", new_RewardedCanShow, old_RewardedCanShow);
    HOOK(targetLibName, "0x1B1F794", new_RewardedResult, old_RewardedResult);

    // Detak thread utama (FPS.Update dan CloudSaveSync.Update)
    HOOK(targetLibName, "0x1B21DE0", new_FPS_Update, old_FPS_Update);
    HOOK(targetLibName, "0x1BE10DC", new_CloudSync_Update, old_CloudSync_Update);

    // Logger variabel PlayMaker
    HOOK(targetLibName, "0x317F714", new_GetFsmInt, old_GetFsmInt);
    HOOK(targetLibName, "0x317F3F4", new_GetFsmFloat, old_GetFsmFloat);
    HOOK(targetLibName, "0x317F7DC", new_GetFsmBool, old_GetFsmBool);
    HOOK(targetLibName, "0x317E878", new_FindFsmInt, old_FindFsmInt);
    HOOK(targetLibName, "0x317E7EC", new_FindFsmFloat, old_FindFsmFloat);
    HOOK(targetLibName, "0x317E904", new_FindFsmBool, old_FindFsmBool);

    LOGI(OBFUSCATE("Done"));
}

__attribute__((constructor))
void lib_main() {
    std::thread(hack_thread).detach();
}
