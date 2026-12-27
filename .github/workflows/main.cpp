#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>

MYMODCFG(vn.user.wardrobeaml, WardrobeAML, 1.0, User)
NEEDGAME(com.rockstargames.gtasa)

// Verified unstripped symbols from GTA: San Andreas Classic 2.11.311 arm64 (libGame.so)
static uintptr_t g_libGame = 0;

using FnStartNewStreamedScript   = void* (*)(void* streamedScripts, int index);
using FnGetStreamedScriptName    = const char* (*)(void* streamedScripts, uint16_t index);
using FnRequestModel             = void (*)(int modelId, int flags);
using FnLoadAllRequestedModels   = void (*)(bool onlyPriorityRequests);
using FnFindPlayerPed            = void* (*)(int playerId);
using FnRender2dStuff            = void (*)();
using FnSetHelpMessage           = void (*)(const char* text, uint16_t* quickMessage, bool bQuickMessage, bool bPermanent, bool bBrief, uint32_t nMaxMessageLength);

using FnOnTouchStart = void (*)(void* env, void* clazz, int id, float x, float y);
using FnOnTouchEnd   = void (*)(void* env, void* clazz, int id, float x, float y);

static void*                    g_streamedScripts          = nullptr;
static FnStartNewStreamedScript g_StartNewStreamedScript   = nullptr;
static FnGetStreamedScriptName  g_GetStreamedScriptName    = nullptr;
static FnRequestModel           g_RequestModel             = nullptr;
static FnLoadAllRequestedModels g_LoadAllRequestedModels   = nullptr;
static FnFindPlayerPed          g_FindPlayerPed            = nullptr;
static FnSetHelpMessage         g_SetHelpMessage           = nullptr;

static FnRender2dStuff          orig_Render2dStuff         = nullptr;
static FnOnTouchStart           orig_OnTouchStart          = nullptr;
static FnOnTouchEnd             orig_OnTouchEnd            = nullptr;

// Configurable via configs/WardrobeAML.ini
static int g_scriptId    = 63;     // 63=WARDROBE, 64=CLOTHES, 62=BARBER, 61=TATTOO
static int g_scmBaseId   = 26230;  // Streaming base index for streamed scripts (adjust if needed in INI)
static int g_touchCount  = 0;
static volatile bool g_pendingOpen = false;
static uint64_t g_lastTriggerMs = 0;
static uint64_t g_touch3StartMs = 0;

static uint64_t NowMs() {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000ULL);
}

static void TriggerExternalScript(int scriptId) {
    if (!g_streamedScripts || !g_StartNewStreamedScript) return;
    if (!g_FindPlayerPed || !g_FindPlayerPed(-1)) return;

    const char* name = g_GetStreamedScriptName ? g_GetStreamedScriptName(g_streamedScripts, (uint16_t)scriptId) : "?";
    logger->Info("WardrobeAML: Opening external script ID=%d (%s)", scriptId, name ? name : "null");

    // Request streamed script model if RequestModel & base ID are configured
    if (g_RequestModel && g_LoadAllRequestedModels && g_scmBaseId > 0) {
        g_RequestModel(g_scmBaseId + scriptId, 0);
        g_LoadAllRequestedModels(false);
    }

    g_StartNewStreamedScript(g_streamedScripts, scriptId);
}

// Execute safely on the game render thread
static void Hook_Render2dStuff() {
    if (g_pendingOpen) {
        g_pendingOpen = false;
        TriggerExternalScript(g_scriptId);
    }
    if (orig_Render2dStuff) {
        orig_Render2dStuff();
    }
}

// Default trigger: 3-finger quick tap (does not conflict with Menu AV or game controls)
static void Hook_OnTouchStart(void* env, void* clazz, int id, float x, float y) {
    g_touchCount++;
    if (g_touchCount == 3) {
        g_touch3StartMs = NowMs();
    }
    if (orig_OnTouchStart) {
        orig_OnTouchStart(env, clazz, id, x, y);
    }
}

static void Hook_OnTouchEnd(void* env, void* clazz, int id, float x, float y) {
    uint64_t now = NowMs();
    if (g_touchCount >= 3 && (now - g_touch3StartMs) < 600 && (now - g_lastTriggerMs) > 1500) {
        g_lastTriggerMs = now;
        g_pendingOpen = true;
    }
    if (g_touchCount > 0) g_touchCount--;
    if (orig_OnTouchEnd) {
        orig_OnTouchEnd(env, clazz, id, x, y);
    }
}

extern "C" void OnModLoad() {
    logger->SetTag("WardrobeAML");

    g_scriptId  = cfg->Bind("ScriptId", 63, "Settings")->GetInt();
    g_scmBaseId = cfg->Bind("ScmBaseId", 26230, "Settings")->GetInt();
    cfg->Save();

    g_libGame = aml->GetLib("libGame.so");
    if (!g_libGame) {
        logger->Error("libGame.so not found!");
        return;
    }

    void* hGame = aml->GetLibHandle("libGame.so");
    if (!hGame) {
        logger->Error("libGame.so handle is null!");
        return;
    }

    g_streamedScripts        = (void*)aml->GetSym(hGame, "_ZN11CTheScripts15StreamedScriptsE");
    g_StartNewStreamedScript = (FnStartNewStreamedScript)aml->GetSym(hGame, "_ZN16CStreamedScripts22StartNewStreamedScriptEi");
    g_GetStreamedScriptName  = (FnGetStreamedScriptName)aml->GetSym(hGame, "_ZN16CStreamedScripts25GetStreamedScriptFilenameEt");
    g_RequestModel           = (FnRequestModel)aml->GetSym(hGame, "_ZN10CStreaming12RequestModelEii");
    g_LoadAllRequestedModels = (FnLoadAllRequestedModels)aml->GetSym(hGame, "_ZN10CStreaming22LoadAllRequestedModelsEb");
    g_FindPlayerPed          = (FnFindPlayerPed)aml->GetSym(hGame, "_Z13FindPlayerPedi");
    g_SetHelpMessage         = (FnSetHelpMessage)aml->GetSym(hGame, "_ZN4CHud14SetHelpMessageEPKcPsbbbj");

    if (!g_streamedScripts || !g_StartNewStreamedScript) {
        logger->Error("Missing core script symbols in libGame.so!");
        return;
    }

    void* symRender = (void*)aml->GetSym(hGame, "_Z13Render2dStuffv");
    void* symTStart = (void*)aml->GetSym(hGame, "Java_com_rockstargames_oswrapper_GameNative_implOnTouchStart");
    void* symTEnd   = (void*)aml->GetSym(hGame, "Java_com_rockstargames_oswrapper_GameNative_implOnTouchEnd");

    if (symRender) HOOK(symRender, Hook_Render2dStuff, orig_Render2dStuff);
    if (symTStart) HOOK(symTStart, Hook_OnTouchStart, orig_OnTouchStart);
    if (symTEnd)   HOOK(symTEnd,   Hook_OnTouchEnd,   orig_OnTouchEnd);

    const char* targetName = g_GetStreamedScriptName ? g_GetStreamedScriptName(g_streamedScripts, (uint16_t)g_scriptId) : "?";
    logger->Info("Loaded! Target ID=%d (%s), ScmBaseId=%d. 3-finger tap to open.",
                 g_scriptId, targetName ? targetName : "null", g_scmBaseId);
}
