#include "pch.h"
#include "globals.h"
#include "hitstun.h"

#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <iterator>

// Written by the naked hook stubs in hooks.cpp.
extern "C" {
volatile uintptr_t hitstunRetInner = 0;
volatile uintptr_t hitstunRetOuter = 0;
volatile uintptr_t hitstunAttackerSlot = 0;
volatile uintptr_t hitstunVictimSlot = 0;
volatile LONG hitstunEventSequence = 0;
volatile LONG hitstunAnimSequenceAtHit = 0;

volatile LONG hitstunPlayerAnimSequence = 0;
volatile uint16_t hitstunPlayerAnimRing[64] = {};

// Diagnostic probe for the native EFF_EX_SYURI_HIT effect constructor.
// hitstunEffectOwner is the object the effect was requested for; it is not
// dereferenced by the hook. PollProjectileHitstun compares it with the live
// player object so this can be used to identify the shuriken sticking event.
volatile uintptr_t hitstunEffectOwner = 0;
volatile uintptr_t hitstunEffectRequest = 0;
volatile uintptr_t hitstunEffectExtra = 0;
volatile LONG hitstunEffectSequence = 0;

// Read by the Input hook on the game thread. While non-zero these raw input
// bits are removed before the game sees them. The polling thread updates this
// mask from the 930 ms action-lock state below.
volatile uint32_t hitstunBlockedInputMask = 0;
}

namespace {

constexpr uintptr_t kPlayerSlotRva       = 0x33754F0;
constexpr uintptr_t kPlayerContextRva    = 0x2F535D0;
// Per-weapon charge state. FUN_180F94A10 resets these same two fields when
// its own "can charge" test fails: a uint16 stage counter and, 0x14 bytes
// later, the float charge timer. The record stride is 0x340 per weapon id.
constexpr uintptr_t kChargeStageRva      = 0x3625710;
constexpr uintptr_t kChargeTimerRva      = 0x3625724;
constexpr uintptr_t kChargeThreshold1Rva = 0x3625728;
constexpr uintptr_t kChargeThreshold2Rva = 0x362572C;
constexpr uintptr_t kChargeRecordStride  = 0x340;

// Calls made by 0x15C4980 (the player-damage scaling function we are already
// observing through InjectEnemyDmgReduction). The first return address tells
// which public damage handler called it.
constexpr uintptr_t kRetC3D50            = 0x15C3F72; // FUN_1815C3D50
constexpr uintptr_t kRetC3830            = 0x15C3948; // FUN_1815C3830
constexpr uintptr_t kRetC3300            = 0x15C35F7; // FUN_1815C3300
constexpr uintptr_t kRetC4380            = 0x15C4450; // FUN_1815C4380
constexpr uintptr_t kRetFromActionHit    = 0x0FC2843; // after call in FUN_180FC1960
constexpr uintptr_t kRetFromActionHit2   = 0x0FC2A81; // after call in FUN_180FC1960
constexpr uintptr_t kRetFromCBB10        = 0x15CBB22; // after call in FUN_1815CBB10
// The one status/burning tick caller of FUN_1815CB950 inside the player's
// per-character update (FUN_180FA9FB0). Its route-3 part-damage event is the
// path that all live explosive-shuriken hits (charging or not) have used.
constexpr uintptr_t kRetFromTickStatusDamage = 0xFAB0CA;

FILE* g_logFile = nullptr;

struct Observation {
    bool active = false;
    int route = 0;
    uint32_t startSeq = 0;
    uint16_t baselineAnim = 0;
    uint64_t startedMs = 0;
};

// Diagnostic snapshot of what happens to a reaction request after it is
// written.  This is only populated while hitstunDebugLog is enabled.  It is
// meant to distinguish "the game ignored the pending animation" from "the
// animation played and the charge action immediately replaced it again".
struct ReactionTrace {
    bool active = false;
    uint64_t startedMs = 0;
    uint64_t lastSampleMs = 0;
    uint16_t beforeAnim = 0;
    uint16_t chosenAnim = 0;
    uint16_t lastAnim = 0;
    uint16_t lastPending = 0;
    uint32_t lastAnimSeq = 0;
    uint8_t lastCtx230 = 0;
    uint8_t lastCtx231 = 0;
    uint8_t lastCtx720 = 0;
    uint8_t lastCtx770 = 0;
    uint8_t lastCtx850 = 0;
    uint8_t lastCtx851 = 0;
    uint16_t lastCtx5d2 = 0;
    uint32_t lastCtx1f8 = 0;
    float lastCtx78c = 0.0f;
    float lastObj9a88 = 0.0f;
};

Observation g_observation;
ReactionTrace g_trace;
uint16_t g_learnedAnim = 0;
bool g_haveLearnedAnim = false;
uint16_t g_previousAnim = 0;
bool g_havePreviousAnim = false;
LONG g_seenEventSequence = 0;
LONG g_seenEffectSequence = 0;
uint64_t g_lastRoute1ForceMs = 0;
bool g_animLogInitialized = false;
uint32_t g_animLogNextSeq = 0;
uint32_t g_loggedUserInput = 0;
bool g_inputLogInitialized = false;
uint16_t g_lastLoggedLiveAnim = 0;
bool g_liveAnimLogInitialized = false;
bool g_chargeCancelUntilRelease = false;
uint64_t g_chargeCancelStartedMs = 0;
uint64_t g_lastChargeLogMs = 0;
uint32_t g_chargeMaintenanceResets = 0;
// Set whenever a poll still observes charge progress. An incoming hit can
// zero the charge timer in the same frame, before this thread consumes the
// event snapshot, so "was charging a moment ago" is the reliable evidence
// that the hit happened during a charge.
uint64_t g_lastChargeActiveMs = 0;

// The stick event is the native EFF_EX_SYURI_HIT constructor. A genuine
// enemy explosive-shuriken impact on the player also produces the immediate
// route-1 hit record (the same hit-check used for the small impale damage).
// Requiring both events in a short window distinguishes that impact from an
// unrelated hit effect while keeping the interrupt at the stick, not at the
// later route-3 explosion.
uint64_t g_lastShurikenEffectMs = 0;
uint64_t g_lastPlayerRoute1HitMs = 0;
uintptr_t g_shurikenImpactOwner = 0;
uintptr_t g_playerRoute1Attacker = 0;
constexpr uint64_t kShurikenImpactPairWindowMs = 200;

// Post-stick action ban. XInput-style action bits observed in the live log:
//   0x20 = shuriken / ninpo modifier, 0x40 = quick attack,
//   0x80 = strong attack / UT charge, 0x4000 = projectile weapon (RT),
//   0x1000 = guard (LB, and guard+direction starts a dodge),
//   0x000F0000 = left-stick / WASD movement direction.
// Ninpo is Y+B (0x80|0x20); the Input hook leaves both through only when the
// physical raw input contains that pair. Q/E etc. only alter which physical
// device bit produces these same logical action bits.
// v18: guard is part of the ban as well. Guard+direction remains the game's
// dodge command; the post-poll hook lets only that combination's guard bit
// through, while a guard press without movement stays masked.
constexpr uint32_t kAttackBlockInputBits =
    0x20u | 0x40u | 0x80u | 0x4000u | 0x1000u;
constexpr uint32_t kGuardInputBit = 0x1000u;
constexpr uint32_t kMoveInputBits = 0x000F0000u;
constexpr uint64_t kAttackLockDurationMs = 930;
bool g_attackLockActive = false;
uint64_t g_attackLockStartedMs = 0;
uint64_t g_attackLockUntilMs = 0;
// Diagnostic only: whether raw guard was observed during this lock. Guard no
// longer creates an early-unlock path in v18.
bool g_guardSeenDuringAttackLock = false;

constexpr uint16_t kKnownReactionAnims[] = {
    // Values learned from the first live log (all were observed as new
    // animation requests immediately after a native melee hit).
    0x0A80, 0x0B1C, 0x0AAA, 0x0AB8, 0x0ABA, 0x0AEF, 0x0AB9, 0x0ABB,
    0x0B2B, 0x0AE8, 0x0E6F, 0x0A95, 0x0041,
};
uint16_t g_knownReactionAnims[64] = {};
int g_knownReactionCount = 0;

uint32_t ReadAnimSequence() {
    return static_cast<uint32_t>(
        InterlockedCompareExchange(
            reinterpret_cast<volatile LONG*>(&hitstunPlayerAnimSequence), 0, 0));
}

LONG ReadEventSequence() {
    return InterlockedCompareExchange(
        reinterpret_cast<volatile LONG*>(&hitstunEventSequence), 0, 0);
}

bool IsKnownReactionAnim(uint16_t anim) {
    for (int i = 0; i < g_knownReactionCount; ++i) {
        if (g_knownReactionAnims[i] == anim) return true;
    }
    for (uint16_t known : kKnownReactionAnims) {
        if (known == anim) return true;
    }
    return false;
}

void RememberReactionAnim(uint16_t anim) {
    if (anim == 0xFFFF || anim == 0xFFFE) return;
    if (IsKnownReactionAnim(anim)) return;
    if (g_knownReactionCount < static_cast<int>(std::size(g_knownReactionAnims))) {
        g_knownReactionAnims[g_knownReactionCount++] = anim;
    }
}

void EnsureLogOpen() {
    if (g_logFile != nullptr) return;

    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return;

    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash == nullptr) return;
    *slash = L'\0';

    // The same folder as mods\bin\NG2BWHITE\config.ini
    wchar_t logPath[MAX_PATH];
    const int written = _snwprintf_s(
        logPath, _TRUNCATE, L"%s\\mods\\bin\\NG2BWHITE\\hitstun_debug.log", path);
    if (written <= 0) return;

    g_logFile = _wfsopen(logPath, L"a", _SH_DENYNO);
}

void HitstunLog(const char* format, ...) {
    if (!projectileHitstunDebugLog) return;
    EnsureLogOpen();
    if (g_logFile == nullptr) return;

    char buffer[1024];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(buffer, _TRUNCATE, format, args);
    va_end(args);

    std::fprintf(g_logFile, "%s\n", buffer);
    std::fflush(g_logFile);
}

struct PlayerStatePointers {
    uint8_t* object = nullptr;
    uint8_t* context = nullptr;
};

PlayerStatePointers GetPlayerPointers(uintptr_t base) {
    PlayerStatePointers result;
    if (base == 0 || playerIdentAddress1 != base + kPlayerSlotRva) return result;
    uint8_t* const playerSlot = reinterpret_cast<uint8_t*>(playerIdentAddress1);
    result.object = *reinterpret_cast<uint8_t**>(playerSlot);
    if (result.object == nullptr) return result;
    const uint8_t poolIndex = playerSlot[0x1F];
    if (poolIndex >= 0x20) {
        result.object = nullptr;
        return result;
    }
    result.context = reinterpret_cast<uint8_t*>(
        base + kPlayerContextRva + static_cast<uintptr_t>(poolIndex) * 0x1300);
    return result;
}

struct ChargeState {
    bool valid = false;
    uintptr_t offset = 0;
    uint16_t stage = 0;
    float timer = 0.0f;
    float threshold1 = 0.0f;
    float threshold2 = 0.0f;
};

ChargeState ReadChargeState(uintptr_t base) {
    ChargeState result;
    const PlayerStatePointers player = GetPlayerPointers(base);
    if (player.object == nullptr || base == 0) return result;

    uint8_t weaponId = player.object[0x9B79];
    if (weaponId == 0xFF) weaponId = player.object[0x9CB0];
    if (weaponId == 0xFF || weaponId >= 0x40) return result;

    result.valid = true;
    result.offset = static_cast<uintptr_t>(weaponId) * kChargeRecordStride;
    uint8_t* const record = reinterpret_cast<uint8_t*>(base + result.offset);
    result.stage = *reinterpret_cast<volatile uint16_t*>(record + kChargeStageRva);
    result.timer = *reinterpret_cast<volatile float*>(record + kChargeTimerRva);
    result.threshold1 = *reinterpret_cast<volatile float*>(record + kChargeThreshold1Rva);
    result.threshold2 = *reinterpret_cast<volatile float*>(record + kChargeThreshold2Rva);
    return result;
}

bool ResetChargeProgress(uintptr_t base, const char* reason, bool writeLog) {
    const ChargeState charge = ReadChargeState(base);
    if (!charge.valid) return false;
    if (!(charge.timer > 0.0001f && charge.timer < 100000.0f) && charge.stage == 0 &&
        !writeLog) {
        return false;
    }

    uint8_t* const record = reinterpret_cast<uint8_t*>(base + charge.offset);
    *reinterpret_cast<volatile float*>(record + kChargeTimerRva) = 0.0f;
    *reinterpret_cast<volatile uint16_t*>(record + kChargeStageRva) = 0;
    ++g_chargeMaintenanceResets;
    if (writeLog) {
        const uint32_t input = *reinterpret_cast<volatile uint32_t*>(&userInput);
        HitstunLog(
            "[%llu] hitstun: CANCEL CHARGE reason=%s weapon=%u offset=0x%llX "
            "timer=%.3f threshold1=%.3f threshold2=%.3f stage=%u input=0x%08X "
            "-> timer=0 stage=0",
            GetTickCount64(), reason,
            static_cast<unsigned>(charge.offset / kChargeRecordStride),
            static_cast<unsigned long long>(charge.offset),
            charge.timer, charge.threshold1, charge.threshold2,
            static_cast<unsigned>(charge.stage), input);
    }
    return true;
}

int ClassifyRoute(uintptr_t base, uintptr_t innerRet, uintptr_t outerRet) {
    const uintptr_t inner = innerRet - base;
    const uintptr_t outer = outerRet - base;

    if (inner == kRetC3D50) {
        if (outer == kRetFromActionHit || outer == kRetFromActionHit2) return 1; // native hit-check path
        if (outer == kRetFromCBB10) return 2;                                   // alternate full-damage wrapper
        return 9;                                                               // unknown caller of C3D50
    }
    if (inner == kRetC3830) return 3;
    if (inner == kRetC3300) return 4;
    if (inner == kRetC4380) return 5;
    return 0;
}

const char* RouteName(int route) {
    switch (route) {
    case 1: return "action-hit-check";
    case 2: return "full-damage-wrapper";
    case 3: return "part-damage";
    case 4: return "signed-part-damage";
    case 5: return "simple-damage";
    case 9: return "C3D50-unknown-caller";
    case 30: return "shuriken-impact";
    default: return "unknown";
    }
}

void LogDamageEvent(int route, uintptr_t innerRet, uintptr_t outerRet,
                    uintptr_t base, uint32_t animSeqAtHit, uint16_t currentAnim) {
    const uintptr_t victimSlot = hitstunVictimSlot;
    const uintptr_t attackerSlot = hitstunAttackerSlot;
    const PlayerStatePointers player = GetPlayerPointers(base);
    uint16_t preHitAnim = 0;
    if (animSeqAtHit > 0) {
        preHitAnim = hitstunPlayerAnimRing[(animSeqAtHit - 1) & 63];
    }
    unsigned pending = 0xFFFF;
    unsigned ctx230 = 0, ctx231 = 0, ctx720 = 0, ctx770 = 0;
    unsigned ctx850 = 0, ctx851 = 0, ctx5d2 = 0, ctx1f8 = 0;
    unsigned obj9b64 = 0, obj9b66 = 0, obj9b67 = 0, obj9b6d = 0, obj9b6e = 0;
    unsigned obj9b79 = 0, obj9a88 = 0, ctx78c = 0, ctx794 = 0;
    unsigned hp = 0;
    if (player.object != nullptr) {
        pending = *reinterpret_cast<volatile uint16_t*>(player.object + 0x9B42);
        hp = *reinterpret_cast<volatile uint16_t*>(player.object + 0x9AC6);
        obj9b64 = player.object[0x9B64];
        obj9b66 = player.object[0x9B66];
        obj9b67 = player.object[0x9B67];
        obj9b6d = player.object[0x9B6D];
        obj9b6e = player.object[0x9B6E];
        obj9b79 = static_cast<uint8_t>(player.object[0x9B79]);
        obj9a88 = *reinterpret_cast<volatile uint32_t*>(player.object + 0x9A88);
    }
    if (player.context != nullptr) {
        ctx230 = player.context[0x230];
        ctx231 = player.context[0x231];
        ctx720 = player.context[0x720];
        ctx770 = player.context[0x770];
        ctx850 = player.context[0x850];
        ctx851 = player.context[0x851];
        ctx5d2 = *reinterpret_cast<volatile uint16_t*>(player.context + 0x5D2);
        ctx1f8 = *reinterpret_cast<volatile uint32_t*>(player.context + 0x1F8);
        ctx794 = *reinterpret_cast<volatile uint16_t*>(player.context + 0x794);
        ctx78c = *reinterpret_cast<volatile uint32_t*>(player.context + 0x78C);
    }
    HitstunLog(
        "[%llu] hitstun: damage seen route=%d(%s) inner=+0x%llX outer=+0x%llX "
        "victim=0x%llX victimIsPlayer=%d attacker=0x%llX "
        "animSeqAtHit=%u preHitAnim=0x%04X currentAnim=0x%04X learned=0x%04X "
        "pending=0x%04X hp=%u obj64=%u obj66=%u obj67=%u obj6d=%u obj6e=%u "
        "obj79=%u obj9a88=0x%08X ctx230=%u ctx231=%u ctx5d2=0x%04X "
        "ctx1f8=0x%08X ctx720=%u ctx770=%u ctx78c=0x%08X ctx794=0x%04X "
        "ctx850=%u ctx851=%u",
        GetTickCount64(), route, RouteName(route),
        static_cast<unsigned long long>(innerRet - base),
        static_cast<unsigned long long>(outerRet - base),
        static_cast<unsigned long long>(victimSlot),
        victimSlot == playerIdentAddress1 ? 1 : 0,
        static_cast<unsigned long long>(attackerSlot),
        animSeqAtHit, preHitAnim, currentAnim, g_learnedAnim,
        pending, hp, obj9b64, obj9b66, obj9b67, obj9b6d, obj9b6e,
        obj9b79, obj9a88, ctx230, ctx231, ctx5d2, ctx1f8, ctx720,
        ctx770, ctx78c, ctx794, ctx850, ctx851);
}

bool ApplyPendingReaction(uintptr_t base, const char* reason, int route) {
    int chosen = projectileHitstunReactionAnim;
    uint16_t anim = 0;
    if (chosen >= 0) {
        if (chosen > 0xFFFC) {
            HitstunLog("[%llu] hitstun: APPLY skipped: configured anim 0x%X is invalid",
                       GetTickCount64(), chosen);
            return false;
        }
        anim = static_cast<uint16_t>(chosen);
    } else if (g_haveLearnedAnim) {
        anim = g_learnedAnim;
    } else {
        HitstunLog(
            "[%llu] hitstun: %s route=%d had no native reaction animation; "
            "no learned animation yet (get hit once by a normal melee attack first)",
            GetTickCount64(), reason, route);
        return false;
    }

    if (anim == 0xFFFF || anim == 0xFFFE) return false;

    const PlayerStatePointers player = GetPlayerPointers(base);
    if (player.object == nullptr) return false;
    const uintptr_t slotAddress = playerIdentAddress1;
    if (slotAddress != base + kPlayerSlotRva) {
        HitstunLog("[%llu] hitstun: APPLY skipped: unexpected player slot address 0x%llX",
                   GetTickCount64(), static_cast<unsigned long long>(slotAddress));
        return false;
    }

    uint8_t* const playerSlot = reinterpret_cast<uint8_t*>(slotAddress);
    uint8_t* const playerObject = *reinterpret_cast<uint8_t**>(playerSlot);
    uint8_t* const context = player.context;

    // Only touch a living player. (A lethal hit does not need a recovery pose.)
    if (playerObject[0x9B64] == 0) return false;
    if (*reinterpret_cast<volatile uint16_t*>(playerObject + 0x9AC6) == 0) return false;

    const uint8_t poolIndex = playerSlot[0x1F];
    (void)poolIndex;
    if (context == nullptr) return false;

    const uint16_t beforeAnim = *reinterpret_cast<volatile uint16_t*>(playerObject + 0x9B40);
    const uint16_t oldPending = *reinterpret_cast<volatile uint16_t*>(playerObject + 0x9B42);
    const uint64_t nowMs = GetTickCount64();

    // Queue the animation with the game's own pending-animation field. The
    // per-character updater consumes this field on the player's next tick and
    // performs the real animation/action transition (0x180FA7D20).
    *reinterpret_cast<volatile uint16_t*>(playerObject + 0x9B42) = anim;

    // A pending hit-confirm request would otherwise be resolved next frame and
    // could replace the reaction pose. The native damage-reaction path clears
    // the same transient fields after it commits the reaction.
    context[0x770] = 0;
    *reinterpret_cast<volatile uint32_t*>(context + 0x1F8) = 0;

    HitstunLog(
        "[%llu] hitstun: APPLY anim=0x%04X reason=%s route=%d(%s) "
        "fromAnim=0x%04X oldPending=0x%04X pending@%p ctx@%p ctx770=0",
        nowMs, anim, reason, route, RouteName(route), beforeAnim, oldPending,
        static_cast<void*>(playerObject + 0x9B42), static_cast<void*>(context));

    if (projectileHitstunDebugLog) {
        g_trace = ReactionTrace();
        g_trace.active = true;
        g_trace.startedMs = nowMs;
        g_trace.lastSampleMs = nowMs;
        g_trace.beforeAnim = beforeAnim;
        g_trace.chosenAnim = anim;
        g_trace.lastAnim = beforeAnim;
        g_trace.lastPending = oldPending;
        g_trace.lastAnimSeq = ReadAnimSequence();
        g_trace.lastCtx230 = context[0x230];
        g_trace.lastCtx231 = context[0x231];
        g_trace.lastCtx720 = context[0x720];
        g_trace.lastCtx770 = 0;
        g_trace.lastCtx850 = context[0x850];
        g_trace.lastCtx851 = context[0x851];
        g_trace.lastCtx5d2 = *reinterpret_cast<volatile uint16_t*>(context + 0x5D2);
        g_trace.lastCtx1f8 = 0;
        g_trace.lastCtx78c = *reinterpret_cast<volatile float*>(context + 0x78C);
        g_trace.lastObj9a88 = *reinterpret_cast<volatile float*>(playerObject + 0x9A88);
    }
    return true;
}

void TraceReactionResult(uintptr_t base, uint64_t nowMs) {
    if (!projectileHitstunDebugLog || !g_trace.active) return;

    const PlayerStatePointers player = GetPlayerPointers(base);
    if (player.object == nullptr || player.context == nullptr) {
        g_trace.active = false;
        return;
    }

    uint8_t* const obj = player.object;
    uint8_t* const ctx = player.context;
    const uint16_t anim = *reinterpret_cast<volatile uint16_t*>(obj + 0x9B40);
    const uint16_t pending = *reinterpret_cast<volatile uint16_t*>(obj + 0x9B42);
    const uint32_t animSeq = ReadAnimSequence();
    const uint8_t ctx230 = ctx[0x230];
    const uint8_t ctx231 = ctx[0x231];
    const uint8_t ctx720 = ctx[0x720];
    const uint8_t ctx770 = ctx[0x770];
    const uint8_t ctx850 = ctx[0x850];
    const uint8_t ctx851 = ctx[0x851];
    const uint16_t ctx5d2 = *reinterpret_cast<volatile uint16_t*>(ctx + 0x5D2);
    const uint32_t ctx1f8 = *reinterpret_cast<volatile uint32_t*>(ctx + 0x1F8);
    const float ctx78c = *reinterpret_cast<volatile float*>(ctx + 0x78C);
    const float obj9a88 = *reinterpret_cast<volatile float*>(obj + 0x9A88);

    const bool changed = anim != g_trace.lastAnim || pending != g_trace.lastPending ||
                         animSeq != g_trace.lastAnimSeq || ctx230 != g_trace.lastCtx230 ||
                         ctx231 != g_trace.lastCtx231 || ctx720 != g_trace.lastCtx720 ||
                         ctx770 != g_trace.lastCtx770 || ctx850 != g_trace.lastCtx850 ||
                         ctx851 != g_trace.lastCtx851 || ctx5d2 != g_trace.lastCtx5d2 ||
                         ctx1f8 != g_trace.lastCtx1f8 || ctx78c != g_trace.lastCtx78c ||
                         obj9a88 != g_trace.lastObj9a88;
    const uint64_t elapsed = nowMs - g_trace.startedMs;
    const bool heartbeat = nowMs - g_trace.lastSampleMs >= 100;
    if (changed || heartbeat) {
        HitstunLog(
            "[%llu] hitstun: trace +%llu ms anim=0x%04X pending=0x%04X animSeq=%u "
            "(before=0x%04X chosen=0x%04X) obj9a88=%.3f ctx230=%u ctx231=%u "
            "ctx5d2=0x%04X ctx1f8=0x%08X ctx720=%u ctx770=%u ctx78c=%.3f "
            "ctx850=%u ctx851=%u",
            nowMs, static_cast<unsigned long long>(elapsed), anim, pending, animSeq,
            g_trace.beforeAnim, g_trace.chosenAnim, obj9a88, ctx230, ctx231,
            ctx5d2, ctx1f8, ctx720, ctx770, ctx78c, ctx850, ctx851);
        g_trace.lastSampleMs = nowMs;
        g_trace.lastAnim = anim;
        g_trace.lastPending = pending;
        g_trace.lastAnimSeq = animSeq;
        g_trace.lastCtx230 = ctx230;
        g_trace.lastCtx231 = ctx231;
        g_trace.lastCtx720 = ctx720;
        g_trace.lastCtx770 = ctx770;
        g_trace.lastCtx850 = ctx850;
        g_trace.lastCtx851 = ctx851;
        g_trace.lastCtx5d2 = ctx5d2;
        g_trace.lastCtx1f8 = ctx1f8;
        g_trace.lastCtx78c = ctx78c;
        g_trace.lastObj9a88 = obj9a88;
    }
    if (elapsed >= 750) {
        HitstunLog("[%llu] hitstun: trace end after %llu ms", nowMs,
                   static_cast<unsigned long long>(elapsed));
        g_trace.active = false;
    }
}

void ResolveObservation(uintptr_t base, uint64_t nowMs) {
    if (!g_observation.active) return;

    // Catch reactions committed through paths other than the two recorded
    // helpers (for example a direct FUN_1810013C0 / FUN_180FF30C0 call) by
    // observing the player's actual animation field as well.
    if (g_observation.route == 1 && pAnimAddress != 0) {
        const uint16_t liveAnim = *reinterpret_cast<volatile uint16_t*>(pAnimAddress);
        if (liveAnim != g_observation.baselineAnim &&
            liveAnim != 0xFFFF && liveAnim != 0xFFFE) {
            g_learnedAnim = liveAnim;
            g_haveLearnedAnim = true;
            RememberReactionAnim(liveAnim);
            HitstunLog(
                "[%llu] hitstun: LEARN native melee reaction anim=0x%04X "
                "(baseline=0x%04X observed on live pAnim field, waited %llu ms)",
                GetTickCount64(), liveAnim, g_observation.baselineAnim,
                static_cast<unsigned long long>(nowMs - g_observation.startedMs));
            g_observation.active = false;
            return;
        }
    }

    const uint32_t currentSeq = ReadAnimSequence();
    uint32_t available = currentSeq - g_observation.startSeq;
    if (available > 64) available = 64;

    // Only the native action-hit-check path is used as a teaching sample.
    // Other damage paths (projectiles, hazards, DoT) must not overwrite the
    // learned reaction with an unrelated animation.
    if (g_observation.route == 1) {
        for (uint32_t i = 0; i < available; ++i) {
            const uint32_t index = (g_observation.startSeq + i) & 63;
            const uint16_t anim = hitstunPlayerAnimRing[index];
            if (anim == g_observation.baselineAnim) continue;
            if (anim == 0xFFFF || anim == 0xFFFE) continue;
            g_learnedAnim = anim;
            g_haveLearnedAnim = true;
            RememberReactionAnim(anim);
            HitstunLog(
                "[%llu] hitstun: LEARN native melee reaction anim=0x%04X "
                "(baseline=0x%04X after %u animation request(s), waited %llu ms)",
                GetTickCount64(), anim, g_observation.baselineAnim, i + 1,
                static_cast<unsigned long long>(nowMs - g_observation.startedMs));
            g_observation.active = false;
            return;
        }
    }

    int grace = projectileHitstunGraceMs;
    if (grace < 0) grace = 0;
    if (grace > 1000) grace = 1000;

    if (nowMs - g_observation.startedMs >= static_cast<uint64_t>(grace)) {
        // The action-hit-check route is normally handled by the game itself.
        // The first live test showed that blindly re-applying a reaction here
        // restarts reactions that are already playing. This second live log
        // shows that explosive-shuriken hits can also arrive through this
        // route and that no native reaction is started while the player is
        // charging. In that case (animation unchanged and not a known
        // reaction) force the reaction once, with a cooldown so several hits
        // in the same charge cannot spam it.
        uint16_t liveAnim = g_observation.baselineAnim;
        if (pAnimAddress != 0) {
            liveAnim = *reinterpret_cast<volatile uint16_t*>(pAnimAddress);
        }
        const bool safeToForce = projectileHitstunForceMissedReaction &&
            projectileHitstunReactionAnim >= 0 &&
            liveAnim == g_observation.baselineAnim &&
            !IsKnownReactionAnim(liveAnim) &&
            (g_lastRoute1ForceMs == 0 || nowMs - g_lastRoute1ForceMs >= 250);
        if (safeToForce) {
            g_lastRoute1ForceMs = nowMs;
            HitstunLog(
                "[%llu] hitstun: route=1 had no native reaction within %d ms; "
                "forcing interrupt (anim unchanged at 0x%04X)",
                GetTickCount64(), grace, liveAnim);
            ApplyPendingReaction(
                base, "native action-hit-check produced no reaction", 1);
        } else {
            HitstunLog(
                "[%llu] hitstun: native action-hit-check route had no fresh animation "
                "within %d ms; not forcing (live=0x%04X baseline=0x%04X known=%d)",
                GetTickCount64(), grace, liveAnim, g_observation.baselineAnim,
                IsKnownReactionAnim(liveAnim) ? 1 : 0);
        }
        g_observation.active = false;
    }
}

void MaintainChargeCancellation(uintptr_t base, uint64_t nowMs) {
    if (!g_chargeCancelUntilRelease) {
        if (hitstunSuppressChargeInput != 0) {
            InterlockedExchange(&hitstunSuppressChargeInput, 0);
        }
        return;
    }

    const uint32_t rawInput = *reinterpret_cast<volatile uint32_t*>(&userInput);
    const bool stillHeld = (rawInput & 0x80u) != 0;
    const PlayerStatePointers player = GetPlayerPointers(base);
    if (!projectileHitstunEnabled || !projectileHitstunCancelCharge || !stillHeld ||
        player.object == nullptr || *reinterpret_cast<volatile uint16_t*>(player.object + 0x9AC6) == 0) {
        g_chargeCancelUntilRelease = false;
        InterlockedExchange(&hitstunSuppressChargeInput, 0);
        HitstunLog(
            "[%llu] hitstun: charge cancel lock released input=0x%08X "
            "after %llu ms (%u total resets)",
            nowMs, rawInput,
            static_cast<unsigned long long>(nowMs - g_chargeCancelStartedMs),
            g_chargeMaintenanceResets);
        return;
    }

    // Keep the game's own charge record at the reset value for as long as
    // the physical Y press remains down. The input hook already hides that
    // held Y from the game during this interval, so it must be pressed again
    // after recovering to start a new charge.
    ResetChargeProgress(base, "held after interrupt", false);
}

// Called after either half of the impact pair is observed. The native
// EFF_EX_SYURI_HIT effect fires on the stick; if a route-1 player hit also
// landed within the pairing window and the player is holding Y while the
// charge is active, interrupt that charge here and keep Y masked until the
// physical button is released. This never waits for the delayed route-3
// explosion damage.
void SetBlockedInputMask(uint32_t mask) {
    InterlockedExchange(
        reinterpret_cast<volatile LONG*>(&hitstunBlockedInputMask),
        static_cast<LONG>(mask));
}

void EndAttackLock(uint64_t nowMs, const char* reason) {
    if (!g_attackLockActive) return;
    const unsigned long long elapsed =
        static_cast<unsigned long long>(nowMs - g_attackLockStartedMs);
    g_attackLockActive = false;
    g_attackLockUntilMs = 0;
    g_guardSeenDuringAttackLock = false;
    SetBlockedInputMask(0);
    HitstunLog(
        "[%llu] hitstun: ATTACK LOCK ended reason=%s elapsed=%llu ms",
        nowMs, reason, elapsed);
}

void StartAttackLock(uint64_t nowMs) {
    const uint32_t rawInput = *reinterpret_cast<volatile uint32_t*>(&userInput);
    g_attackLockActive = true;
    g_attackLockStartedMs = nowMs;
    g_attackLockUntilMs = nowMs + kAttackLockDurationMs;
    g_guardSeenDuringAttackLock = (rawInput & kGuardInputBit) != 0;
    SetBlockedInputMask(kAttackBlockInputBits);
    HitstunLog(
        "[%llu] hitstun: ATTACK LOCK started duration=%llu ms "
        "blockedMask=0x%08X rawInput=0x%08X guardSeen=%d resetReason=none",
        nowMs, static_cast<unsigned long long>(kAttackLockDurationMs),
        kAttackBlockInputBits, rawInput,
        g_guardSeenDuringAttackLock ? 1 : 0);
}

// Keep the action lock current. v18: guard alone is now blocked and neither
// holding nor releasing guard ends the lock early. Guard (0x1000) plus
// movement (0x000F0000) is still the game's dodge command: that combination
// remains the sole early-unlock path, and the post-poll input hook releases
// its guard bit so the dodge can start. Ninpo (Y+B) is allowed by the Input
// hook as before.
void RefreshAttackLock(uint64_t nowMs) {
    if (!g_attackLockActive) {
        if (hitstunBlockedInputMask != 0) SetBlockedInputMask(0);
        return;
    }

    const uint32_t rawInput = *reinterpret_cast<volatile uint32_t*>(&userInput);
    const bool guardDown = (rawInput & kGuardInputBit) != 0;
    const bool moving = (rawInput & kMoveInputBits) != 0;

    if (guardDown && moving) {
        EndAttackLock(nowMs, "dodge input (guard + movement)");
        return;
    }
    if (guardDown) {
        g_guardSeenDuringAttackLock = true;
    }
    if (nowMs - g_attackLockStartedMs >= kAttackLockDurationMs) {
        EndAttackLock(nowMs, "930 ms elapsed");
        return;
    }
    SetBlockedInputMask(kAttackBlockInputBits);
}

// A confirmed EFF_EX_SYURI_HIT + immediate route-1 player hit from the same
// attacker slot. Every stick starts (or refreshes) the 930 ms action ban.
// If the player was charging, also clear the charge record at this same stick
// moment and queue the light stagger reaction 0x0ABA. The attack ban itself
// hides Y/X/shuriken/projectile bits in the Input hook, so holding Y cannot
// immediately restart the charge.
void HandlePairedShurikenStick(uintptr_t base, uint64_t nowMs) {
    if (!projectileHitstunEnabled) return;
    if (g_lastShurikenEffectMs == 0 || g_lastPlayerRoute1HitMs == 0) return;
    if (nowMs - g_lastShurikenEffectMs > kShurikenImpactPairWindowMs ||
        nowMs - g_lastPlayerRoute1HitMs > kShurikenImpactPairWindowMs) {
        return;
    }
    // All observed explosive-shuriken sticks on the player carry the
    // attacker's actor slot in the effect request and in the same impact's
    // route-1 record. Matching them prevents an unrelated hit effect from
    // consuming an ordinary melee record (or vice versa).
    if (g_shurikenImpactOwner == 0 ||
        g_shurikenImpactOwner != g_playerRoute1Attacker) {
        return;
    }

    const bool lockWasActive = g_attackLockActive;
    // Consume both halves so one stick cannot be handled twice by the other
    // poll ordering, and so another effect later must establish a new pair.
    g_lastShurikenEffectMs = 0;
    g_lastPlayerRoute1HitMs = 0;
    g_shurikenImpactOwner = 0;
    g_playerRoute1Attacker = 0;

    StartAttackLock(nowMs);

    if (!projectileHitstunCancelCharge) return;
    const uint32_t rawInput = *reinterpret_cast<volatile uint32_t*>(&userInput);
    if ((rawInput & 0x80u) == 0) return;

    const ChargeState charge = ReadChargeState(base);
    const bool chargeRecordActive =
        charge.valid && (charge.timer > 0.0001f || charge.stage != 0);
    const bool recentlyCharging =
        g_lastChargeActiveMs != 0 &&
        nowMs - g_lastChargeActiveMs <= 250;
    // At the first stick the game may already have zeroed the timer in this
    // frame; accept the recent-charge evidence in that case. Repeated sticks
    // while the lock is active must not re-apply the stagger animation.
    if (!chargeRecordActive && (lockWasActive || !recentlyCharging)) return;

    ResetChargeProgress(
        base, "explosive shuriken stuck (EX_SYURI_HIT impact + player hit-check)", true);
    // Keep the held strong-attack/Y bit hidden until the physical release as
    // well, otherwise a still-held Y would restart charging as soon as the
    // 930 ms action lock expires. This is the original charge-cancel lock,
    // now actually enforced by the post-device-poll input hook.
    g_chargeCancelUntilRelease = true;
    g_chargeCancelStartedMs = nowMs;
    g_chargeMaintenanceResets = 0;
    InterlockedExchange(&hitstunSuppressChargeInput, 1);
    HitstunLog(
        "[%llu] hitstun: SHURIKEN STICK interrupted charge; action inputs "
        "blocked for %llu ms (dodge/ninpo allowed, guard blocked, explosion not required)",
        nowMs, static_cast<unsigned long long>(kAttackLockDurationMs));

    // v17: the v16 live log proved that merely clearing charge progress is
    // NOT enough to enter hitstun. The game's response to a charging player
    // is to play the release sequence (for example 0x0453 -> 0x0455 -> 0x0456)
    // even when Y is already hidden and its previous-frame snapshot was
    // cleared. That is a charge-state reaction, not a hitstun reaction.
    //
    // Queue the same light stagger that the game itself uses for a shot that
    // lands outside a charge (observed as 0x0ABA on the first stick in the
    // v16 log). Writing the game's pending-animation field is how v12
    // interrupted the charge successfully. This is deliberately scoped to
    // an active charge only: non-charging sticks, melee hits, throws and the
    // delayed explosion never get this write. The animation is configurable
    // through hitstunReactionAnim (default 0x0ABA for this charge-break path).
    ApplyPendingReaction(base, "charge-break light stagger on shuriken stick", 30);
}

void LogInputAndAnimationChanges() {
    if (!projectileHitstunDebugLog) return;

    const uint32_t currentSeq = ReadAnimSequence();
    if (!g_animLogInitialized) {
        g_animLogInitialized = true;
        g_animLogNextSeq = currentSeq;
    } else if (currentSeq != g_animLogNextSeq) {
        uint32_t available = currentSeq - g_animLogNextSeq;
        if (available > 64) {
            g_animLogNextSeq = currentSeq - 64;
            available = 64;
        }
        for (uint32_t i = 0; i < available; ++i) {
            const uint32_t number = g_animLogNextSeq + i;
            HitstunLog("[%llu] hitstun: anim #%u = 0x%04X",
                       GetTickCount64(), number,
                       hitstunPlayerAnimRing[number & 63]);
        }
        g_animLogNextSeq = currentSeq;
    }

    const uint32_t input = *reinterpret_cast<volatile uint32_t*>(&userInput);
    if (!g_inputLogInitialized) {
        g_inputLogInitialized = true;
        g_loggedUserInput = input;
    } else if (input != g_loggedUserInput) {
        HitstunLog("[%llu] hitstun: input=0x%08X (was 0x%08X)",
                   GetTickCount64(), input, g_loggedUserInput);
        g_loggedUserInput = input;
    }

    if (pAnimAddress != 0) {
        const uint16_t liveAnim = *reinterpret_cast<volatile uint16_t*>(pAnimAddress);
        if (!g_liveAnimLogInitialized) {
            g_liveAnimLogInitialized = true;
            g_lastLoggedLiveAnim = liveAnim;
            HitstunLog("[%llu] hitstun: live initial anim=0x%04X input=0x%08X",
                       GetTickCount64(), liveAnim, input);
        } else if (liveAnim != g_lastLoggedLiveAnim) {
            HitstunLog("[%llu] hitstun: live anim 0x%04X -> 0x%04X input=0x%08X",
                       GetTickCount64(), g_lastLoggedLiveAnim, liveAnim, input);
            g_lastLoggedLiveAnim = liveAnim;
        }
    }

    const ChargeState charge = ReadChargeState(reinterpret_cast<uintptr_t>(
        reinterpret_cast<uint8_t*>(pAnimAddress) - 0x3380E30));
    if (charge.valid && (charge.timer > 0.0f || charge.stage != 0 ||
                         g_chargeCancelUntilRelease || g_attackLockActive)) {
        const uint64_t nowMs = GetTickCount64();
        if (nowMs - g_lastChargeLogMs >= 100) {
            const unsigned long long remaining =
                g_attackLockActive && g_attackLockUntilMs > nowMs
                    ? static_cast<unsigned long long>(g_attackLockUntilMs - nowMs)
                    : 0ULL;
            HitstunLog(
                "[%llu] hitstun: charge timer=%.3f threshold1=%.3f threshold2=%.3f "
                "stage=%u rawInput=0x%08X gameInput=0x%08X locked=%d masked=%ld "
                "resets=%u attackLock=%d remainMs=%llu blockMask=0x%08X guardSeen=%d",
                nowMs, charge.timer, charge.threshold1, charge.threshold2,
                static_cast<unsigned>(charge.stage), input,
                hitstunGameInputAfterMask,
                g_chargeCancelUntilRelease ? 1 : 0,
                hitstunSuppressChargeInput, g_chargeMaintenanceResets,
                g_attackLockActive ? 1 : 0, remaining,
                hitstunBlockedInputMask, g_guardSeenDuringAttackLock ? 1 : 0);
            g_lastChargeLogMs = nowMs;
        }
    }
}

} // namespace

void PollProjectileHitstun(uintptr_t moduleBase) {
    if (moduleBase == 0 || pAnimAddress == 0) return;

    const uint64_t nowMs = GetTickCount64();
    const uint16_t currentAnim = *reinterpret_cast<volatile uint16_t*>(pAnimAddress);
    LogInputAndAnimationChanges();
    MaintainChargeCancellation(moduleBase, nowMs);
    RefreshAttackLock(nowMs);

    {
        // Remember that the player was charging, independently of the debug
        // log switcher. The hit can zero the timer/stage immediately and the
        // event snapshot is read up to one 10 ms poll later.
        const ChargeState charge = ReadChargeState(moduleBase);
        if (charge.valid && (charge.timer > 0.0f || charge.stage != 0 ||
                             g_chargeCancelUntilRelease)) {
            g_lastChargeActiveMs = nowMs;
        }
    }

    const LONG effectSeq = InterlockedCompareExchange(
        reinterpret_cast<volatile LONG*>(&hitstunEffectSequence), 0, 0);
    if (effectSeq != g_seenEffectSequence) {
        g_seenEffectSequence = effectSeq;
        const uintptr_t owner = hitstunEffectOwner;
        const uintptr_t request = hitstunEffectRequest;
        const uintptr_t extra = hitstunEffectExtra;
        const PlayerStatePointers player = GetPlayerPointers(moduleBase);
        const ChargeState charge = ReadChargeState(moduleBase);
        const uint32_t input = *reinterpret_cast<volatile uint32_t*>(&userInput);
        const bool ownerIsPlayerSlot = owner == playerIdentAddress1;
        const bool ownerIsPlayerObject =
            player.object != nullptr &&
            owner == reinterpret_cast<uintptr_t>(player.object);
        if (projectileHitstunDebugLog) {
            HitstunLog(
                "[%llu] hitstun: SHURIKEN IMPACT EX_SYURI_HIT seq=%ld owner=0x%llX "
                "request=0x%llX extra=0x%llX ownerIsPlayerSlot=%d "
                "ownerIsPlayerObject=%d anim=0x%04X input=0x%08X "
                "chargeTimer=%.3f chargeStage=%u",
                nowMs, effectSeq, static_cast<unsigned long long>(owner),
                static_cast<unsigned long long>(request),
                static_cast<unsigned long long>(extra),
                ownerIsPlayerSlot ? 1 : 0, ownerIsPlayerObject ? 1 : 0,
                currentAnim, input,
                charge.valid ? charge.timer : 0.0f,
                charge.valid ? static_cast<unsigned>(charge.stage) : 0u);
        }
        if (projectileHitstunEnabled && !ownerIsPlayerSlot && !ownerIsPlayerObject) {
            g_lastShurikenEffectMs = nowMs;
            g_shurikenImpactOwner = owner;
            HandlePairedShurikenStick(moduleBase, nowMs);
        }
    }

    if (projectileHitstunEnabled) {
        // Complete an older observation first, so closely spaced hits do not
        // indefinitely postpone the queued reaction.
        ResolveObservation(moduleBase, nowMs);

        const LONG eventSeq = ReadEventSequence();
        if (eventSeq != g_seenEventSequence) {
            g_seenEventSequence = eventSeq;

            const uintptr_t innerRet = hitstunRetInner;
            const uintptr_t outerRet = hitstunRetOuter;
            const uint32_t animSeqAtHit =
                static_cast<uint32_t>(InterlockedCompareExchange(
                    reinterpret_cast<volatile LONG*>(&hitstunAnimSequenceAtHit), 0, 0));
            const int route = ClassifyRoute(moduleBase, innerRet, outerRet);
            const uint16_t animAtHit =
                animSeqAtHit > 0
                    ? hitstunPlayerAnimRing[(animSeqAtHit - 1) & 63]
                    : currentAnim;
            const uint32_t rawInput =
                *reinterpret_cast<volatile uint32_t*>(&userInput);

            LogDamageEvent(route, innerRet, outerRet, moduleBase, animSeqAtHit, currentAnim);

            // Route 3 is a generic part-damage route (it is also used by
            // throws/other scripted damage). The real explosive-shuriken hit
            // has a distinctive animation signature: the game switches the
            // player to animation 0x1025 immediately before this damage.
            // The animation is read from the ring at the exact hit sequence,
            // not only from the live field: this thread polls every ~10 ms and
            // the game may already have moved on to the next animation by the
            // time the snapshot is consumed.
            //
            // The player-status tick (ret 0xFAB0CA) is the route-3 explosion
            // damage path. This late explosion is NOT the stick event: the
            // live log showed it landing many seconds later and, in v8, the
            // explosion gate missed entirely because the player was no longer
            // at 0x1025. Charge interruption is now driven by the actual
            // EFF_EX_SYURI_HIT impact above, never by this delayed damage.
            const bool victimIsPlayer = hitstunVictimSlot == playerIdentAddress1;
            const bool impactPose = currentAnim == 0x1025 || animAtHit == 0x1025;
            const bool chargingNow =
                (rawInput & 0x80u) != 0 && !g_chargeCancelUntilRelease &&
                g_lastChargeActiveMs != 0 &&
                nowMs - g_lastChargeActiveMs <= 250;
            const bool fromStatusTick =
                outerRet - moduleBase == kRetFromTickStatusDamage;
            const bool projectileImpact =
                victimIsPlayer && route == 3 &&
                (impactPose || (fromStatusTick && chargingNow));

            if (!victimIsPlayer) {
                // Damage scaling / drain involving other actors must never
                // write the player's animation or charge state.
                HitstunLog(
                    "[%llu] hitstun: damage victim is not the player; ignored by hitstun patch",
                    GetTickCount64());
            } else if (route == 1) {
                // Ordinary melee hit: let the game play its own response and
                // record which animation it chose. With the fixed-animation
                // mode we still watch this route so we can tell whether a hit
                // actually interrupted the player. Route1 is only forced
                // after a bounded wait when the native reaction did not start
                // at all; see ResolveObservation.
                Observation next;
                next.active = true;
                next.route = route;
                next.startSeq = animSeqAtHit;
                if (animSeqAtHit > 0) {
                    next.baselineAnim = hitstunPlayerAnimRing[(animSeqAtHit - 1) & 63];
                } else {
                    next.baselineAnim = currentAnim;
                }
                next.startedMs = nowMs;
                g_observation = next;
                // Pair this genuine player hit with the EX_SYURI_HIT effect
                // observed by the effect probe. A stick can be handled here
                // when the damage snapshot is consumed before the effect
                // snapshot; the reverse ordering is handled at the effect.
                g_lastPlayerRoute1HitMs = nowMs;
                g_playerRoute1Attacker = hitstunAttackerSlot;
                HandlePairedShurikenStick(moduleBase, nowMs);
            } else {
                // Full-damage wrappers and the part-damage paths are the
                // non-hit-check (projectile/trap/DoT) family. Route 3 is only
                // treated as explosive-shuriken damage when it carries the
                // 0x1025 impact signature (at hit time), or when it is the
                // player's status tick landing during an active Y charge.
                // Other route-3 damage (notably throws) must keep its native
                // animation and damage flow.
                const bool routeEnabled =
                    route > 0 && route < 31 &&
                    (projectileHitstunRouteMask & (1 << route)) != 0;
                if (routeEnabled && route == 3 && !projectileImpact) {
                    HitstunLog(
                        "[%llu] hitstun: route=3 ignored: not explosive-shuriken "
                        "impact (currentAnim=0x%04X animAtHit=0x%04X expected 0x1025; "
                        "Yheld=%d recentlyCharging=%d fromStatusTick=%d)",
                        GetTickCount64(), currentAnim, animAtHit,
                        (rawInput & 0x80u) != 0 ? 1 : 0,
                        g_lastChargeActiveMs != 0 &&
                            nowMs - g_lastChargeActiveMs <= 250 ? 1 : 0,
                        fromStatusTick ? 1 : 0);
                } else if (routeEnabled) {
                    ApplyPendingReaction(
                        moduleBase, "damage outside native action hit-check", route);
                } else {
                    HitstunLog(
                        "[%llu] hitstun: route=%d disabled by hitstunDamageRoutes=0x%X; ignored",
                        GetTickCount64(), route, projectileHitstunRouteMask);
                }
            }
        }
    } else {
        // Keep sequence tracking fresh while disabled so re-enabling via the
        // config hotkey does not consume a stale event.
        g_seenEventSequence = ReadEventSequence();
        g_lastShurikenEffectMs = 0;
        g_lastPlayerRoute1HitMs = 0;
        g_shurikenImpactOwner = 0;
        g_playerRoute1Attacker = 0;
        EndAttackLock(nowMs, "patch disabled");
        g_observation.active = false;
    }

    RefreshAttackLock(nowMs);
    g_previousAnim = currentAnim;
    g_havePreviousAnim = true;
    TraceReactionResult(moduleBase, nowMs);
}
