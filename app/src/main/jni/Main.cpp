#include <list>
#include <vector>
#include <cstring>
#include <cstdio>
#include <cctype>
#include <ctime>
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
//  Fitur: Iklan, Koin, Skill Point, Game Speed
// =====================================================================

//Target main lib here
#define targetLibName OBFUSCATE("libil2cpp.so")

// ---------------------------------------------------------------------
// Status fitur
// ---------------------------------------------------------------------
// Iklan
std::atomic<bool> noInter{false};
std::atomic<bool> alwaysReward{false};

// Koin (PlayMaker)
std::atomic<bool> freezeCoin{false};
std::atomic<bool> pendSetCoin{false}, pendAddCoin{false};
std::atomic<int>  coinSetVal{0}, coinAddVal{0};

// Skill point (PlayMaker)
std::atomic<bool> pendAddSkill{false};
std::atomic<bool> pendScan{false};
std::atomic<bool> keepSkill{false};
std::atomic<int>  skillAddVal{0};
std::string g_skillKey;               // kata kunci manual (opsional)
std::mutex  g_mtx;

// Umum
std::atomic<int>  speedVal{0};        // 0 = normal, 1..100 -> timeScale = v/20 (20 = 1x)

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

// Waktu mod mulai dimuat. Fitur skill point dan game speed baru aktif
// 20 detik setelahnya, supaya tidak mengganggu proses loading game.
static time_t g_startTime = 0;
static bool Ready() {
    return g_startTime != 0 && (time(nullptr) - g_startTime) >= 20;
}

static std::string Il2cppStr(void *s) {
    if (!s || (uintptr_t) s < 0x10000) return "";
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
// FsmVariables.FindFsmInt / FindFsmString (string)
static void *(*p_FindInt)(void *, void *, void *) = nullptr;
static void *(*p_FindString)(void *, void *, void *) = nullptr;
// FsmInt value get/set, FsmString value set
static int  (*p_IntGet)(void *, void *) = nullptr;
static void (*p_IntSet)(void *, int, void *) = nullptr;
static void (*p_StringSet)(void *, void *, void *) = nullptr;
// UnityEngine.Time.set_timeScale (static)
static void (*p_SetTimeScale)(float) = nullptr;

static void ResolveFunctions() {
    void *h = dlopen(targetLibName, RTLD_NOW | RTLD_NOLOAD);
    if (h) il2cpp_string_new = (void *(*)(const char *)) dlsym(h, "il2cpp_string_new");

    p_PM_get_Instance     = (void *(*)(void *)) ABS(0x1B2A04C);
    p_get_GlobalVariables = (void *(*)(void *)) ABS(0x3179D88);
    p_FindInt    = (void *(*)(void *, void *, void *)) ABS(0x317E878);
    p_FindString = (void *(*)(void *, void *, void *)) ABS(0x317EC4C);
    p_IntGet     = (int (*)(void *, void *)) ABS(0x314641C);
    p_IntSet     = (void (*)(void *, int, void *)) ABS(0x314645C);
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
    void *f = p_FindInt(vars, nameStr, nullptr);
    if (!f) { LOGE("Variabel int tidak ditemukan"); return false; }
    p_IntSet(f, v, nullptr);
    return true;
}

static bool GetGlobalInt(void *nameStr, int &out) {
    void *vars = GlobalVars();
    if (!vars || !nameStr) return false;
    void *f = p_FindInt(vars, nameStr, nullptr);
    if (!f) return false;
    out = p_IntGet(f, nullptr);
    return true;
}

static bool SetGlobalString(void *nameStr, const std::string &v) {
    void *vars = GlobalVars();
    if (!vars || !nameStr) return false;
    void *f = p_FindString(vars, nameStr, nullptr);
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
// Skill point: cari variabel global PlayMaker otomatis dari namanya
// FsmVariables: intVariables 0x30 (FsmInt[]), stringVariables 0x40 (FsmString[])
// NamedVariable.name = 0x18. Array il2cpp: panjang di 0x18, elemen mulai 0x20.
// ---------------------------------------------------------------------
#define OFF_INTS 0x30
#define OFF_STRS 0x40

static std::string Lower(const std::string &s) {
    std::string r = s;
    for (auto &c : r) c = (char) tolower((unsigned char) c);
    return r;
}

static bool Has(const std::string &s, const char *k) {
    return s.find(k) != std::string::npos;
}

static std::vector<void *> VarList(void *vars, uintptr_t fieldOff) {
    std::vector<void *> out;
    if (!vars) return out;
    void *arr = *(void **) ((uintptr_t) vars + fieldOff);
    if (!arr) return out;
    long long len = *(long long *) ((uintptr_t) arr + 0x18);
    if (len <= 0 || len > 20000) return out;
    void **items = (void **) ((uintptr_t) arr + 0x20);
    for (long long i = 0; i < len; i++) {
        if ((uintptr_t) items[i] > 0x10000) out.push_back(items[i]);
    }
    return out;
}

static std::string VarName(void *v) {
    return Il2cppStr(*(void **) ((uintptr_t) v + 0x18));
}

// Nama variabel int yang dianggap skill point
static bool IsSkillName(const std::string &name) {
    std::string n = Lower(name);
    std::string key;
    { std::lock_guard<std::mutex> l(g_mtx); key = Lower(g_skillKey); }
    if (!key.empty()) return Has(n, key.c_str());
    if (!Has(n, "skill") || !Has(n, "point")) return false;
    static const char *bad[] = {"cost", "price", "need", "requir", "max", "limit", "added", "bool"};
    for (const char *b : bad) if (Has(n, b)) return false;
    return true;
}

// Nama variabel string (teks tampilan) yang berpasangan dengan skill point
static bool IsSkillStringName(const std::string &name) {
    if (!IsSkillName(name)) return false;
    std::string n = Lower(name);
    return Has(n, "string") || Has(n, "text");
}

static void AddSkillPoints(int add) {
    void *vars = GlobalVars();
    if (!vars) { LOGE("GlobalVariables null"); return; }
    int changed = 0, lastValue = 0;
    for (void *f : VarList(vars, OFF_INTS)) {
        std::string n = VarName(f);
        if (n.empty() || !IsSkillName(n)) continue;
        long long nv = (long long) p_IntGet(f, nullptr) + add;
        if (nv > INT_MAX) nv = INT_MAX;
        if (nv < 0) nv = 0;
        p_IntSet(f, (int) nv, nullptr);
        LOGI("Skill point '%s' -> %d", n.c_str(), (int) nv);
        changed++;
        lastValue = (int) nv;
    }
    if (!changed) {
        LOGE("Variabel skill point tidak ditemukan. Isi kata kunci manual atau pakai Scan (filter PMSCAN)");
        return;
    }
    for (void *f : VarList(vars, OFF_STRS)) {
        std::string n = VarName(f);
        if (n.empty() || !IsSkillStringName(n)) continue;
        void *s = NewStr(std::to_string(lastValue));
        if (s) p_StringSet(f, s, nullptr);
    }
}

// Jaga skill point minimal 99 supaya tidak habis
static void KeepSkillPoints() {
    void *vars = GlobalVars();
    if (!vars) return;
    for (void *f : VarList(vars, OFF_INTS)) {
        std::string n = VarName(f);
        if (n.empty() || !IsSkillName(n)) continue;
        if (p_IntGet(f, nullptr) < 99) p_IntSet(f, 99, nullptr);
    }
}

// Catat semua variabel global int ke logcat (filter "PMSCAN")
static void ScanLog() {
    void *vars = GlobalVars();
    if (!vars) { LOGE("GlobalVariables null"); return; }
    int n = 0;
    for (void *f : VarList(vars, OFF_INTS)) {
        std::string name = VarName(f);
        if (name.empty()) continue;
        LOGI("PMSCAN int %s = %d", name.c_str(), p_IntGet(f, nullptr));
        n++;
    }
    for (void *f : VarList(vars, OFF_STRS)) {
        std::string name = VarName(f);
        std::string l = Lower(name);
        if (Has(l, "skill") || Has(l, "point")) LOGI("PMSCAN str %s", name.c_str());
    }
    LOGI("PMSCAN selesai: %d variabel int", n);
}

// ---------------------------------------------------------------------
// Tick: dijalankan di thread utama (dari hook Update milik game)
// ---------------------------------------------------------------------
static bool g_speedApplied = false;
static bool g_freezeInit = false;
static int  g_freezeValue = 0;
static int  g_skillTick = 0;

static void Tick() {
    // Game speed
    int sv = speedVal.load();
    if (p_SetTimeScale && Ready()) {
        if (sv > 0) { p_SetTimeScale(sv / 20.0f); g_speedApplied = true; }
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
        void *ni = nullptr;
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

    // Fitur skill point: belum aktif sebelum Ready() (permintaan lama dibuang)
    if (!Ready()) {
        pendAddSkill = false;
        pendScan = false;
    } else {
        // Tambah skill point
        if (pendAddSkill.exchange(false)) AddSkillPoints(skillAddVal.load());

        // Scan variabel ke logcat
        if (pendScan.exchange(false)) ScanLog();

        // Skill point selalu minimal 99 (dicek tiap 30 tick)
        if (keepSkill.load()) {
            if (++g_skillTick >= 30) { g_skillTick = 0; KeepSkillPoints(); }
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
// Daftar fitur (Category tidak dihitung sebagai featNum)
// ---------------------------------------------------------------------
enum Feat {
    F_NO_INTER = 0, F_REWARD,
    F_SET_COIN, F_ADD_COIN, F_FREEZE_COIN,
    F_SKILL_ADD, F_SKILL_KEEP, F_SKILL_KEY, F_SKILL_SCAN,
    F_SPEED
};

jobjectArray GetFeatureList(JNIEnv *env, jobject context) {
    jobjectArray ret;

    const char *features[] = {
            OBFUSCATE("Category_Iklan"),
            OBFUSCATE("Toggle_Skip Iklan Layar Penuh"),                    // 0
            OBFUSCATE("Toggle_Reward Iklan Selalu Berhasil"),              // 1

            OBFUSCATE("Category_Koin"),
            OBFUSCATE("InputValue_Set Koin"),                              // 2
            OBFUSCATE("InputValue_Tambah Koin"),                           // 3
            OBFUSCATE("Toggle_Kunci Koin"),                                // 4

            OBFUSCATE("Category_Skill Point"),
            OBFUSCATE("InputValue_Tambah Skill Point"),                    // 5
            OBFUSCATE("Toggle_Skill Point Selalu 99 (Tidak Habis)"),       // 6
            OBFUSCATE("InputText_Kata Kunci Variabel (Kosongkan = Auto)"), // 7
            OBFUSCATE("Button_Scan Variabel ke Logcat (PMSCAN)"),          // 8

            OBFUSCATE("Category_Umum"),
            OBFUSCATE("SeekBar_Game Speed (20=1x, 0=normal)_0_100"),       // 9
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
        case F_NO_INTER:      noInter = boolean; break;
        case F_REWARD:        alwaysReward = boolean; break;

        case F_SET_COIN:      coinSetVal = value; pendSetCoin = true; break;
        case F_ADD_COIN:      coinAddVal = value; pendAddCoin = true; break;
        case F_FREEZE_COIN:   freezeCoin = boolean; break;

        case F_SKILL_ADD:     skillAddVal = value; pendAddSkill = true; break;
        case F_SKILL_KEEP:    keepSkill = boolean; break;
        case F_SKILL_KEY: {
            if (text) {
                const char *s = env->GetStringUTFChars(text, nullptr);
                if (s) {
                    std::lock_guard<std::mutex> l(g_mtx);
                    g_skillKey = s;
                    env->ReleaseStringUTFChars(text, s);
                }
            }
            break;
        }
        case F_SKILL_SCAN:    pendScan = true; break;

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
    g_startTime = time(nullptr);

    // Iklan
    HOOK(targetLibName, "0x1BDBAE8", new_CanShowInter, old_CanShowInter);
    HOOK(targetLibName, "0x1B1F1FC", new_ShowInter, old_ShowInter);
    HOOK(targetLibName, "0x1B20F5C", new_RewardedCanShow, old_RewardedCanShow);
    HOOK(targetLibName, "0x1B1F794", new_RewardedResult, old_RewardedResult);

    // Detak thread utama (FPS.Update dan CloudSaveSync.Update)
    HOOK(targetLibName, "0x1B21DE0", new_FPS_Update, old_FPS_Update);
    HOOK(targetLibName, "0x1BE10DC", new_CloudSync_Update, old_CloudSync_Update);

    LOGI(OBFUSCATE("Done"));
}

__attribute__((constructor))
void lib_main() {
    std::thread(hack_thread).detach();
}
