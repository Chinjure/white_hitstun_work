#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include "NG2BWHITE-0.35-projectile-hitstun/LOP-RANDO-DLL-HELPER/hitstun.h"
#include "NG2BWHITE-0.35-projectile-hitstun/LOP-RANDO-DLL-HELPER/globals.h"

uintptr_t pAnimAddress = 0;
uintptr_t playerIdentAddress1 = 0;
bool projectileHitstunEnabled = true;
int projectileHitstunGraceMs = 50;
int projectileHitstunReactionAnim = -1;
int projectileHitstunRouteMask = 8;
bool projectileHitstunForceMissedReaction = false;
bool projectileHitstunCancelCharge = true;
bool projectileHitstunDebugLog = false;
uint32_t userInput = 0;
volatile LONG hitstunSuppressChargeInput = 0;
volatile uint32_t hitstunGameInputAfterMask = 0;

static int failures = 0;
static void Check(bool condition, const char* name) {
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) failures++;
}
static uint16_t Pending(uint8_t* obj) { return *(volatile uint16_t*)(obj + 0x9B42); }
static void Damage(uintptr_t base, uintptr_t inner, uintptr_t outer) {
    hitstunRetInner = base + inner;
    hitstunRetOuter = base + outer;
    hitstunVictimSlot = playerIdentAddress1;
    hitstunAttackerSlot = 0;
    hitstunAnimSequenceAtHit = hitstunPlayerAnimSequence;
    InterlockedIncrement((volatile LONG*)&hitstunEventSequence);
}
static void NativeAnim(uint16_t anim) {
    uint32_t seq = hitstunPlayerAnimSequence;
    hitstunPlayerAnimRing[seq & 63] = anim;
    InterlockedIncrement((volatile LONG*)&hitstunPlayerAnimSequence);
}
static void ShurikenHitEffect(uintptr_t owner) {
    hitstunEffectOwner = owner;
    hitstunEffectRequest = 0;
    hitstunEffectExtra = 0;
    InterlockedIncrement((volatile LONG*)&hitstunEffectSequence);
}

int main() {
    uint8_t* base = (uint8_t*)VirtualAlloc(nullptr, 0x3700000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!base) return 2;
    pAnimAddress = (uintptr_t)base + 0x3380E30;
    playerIdentAddress1 = (uintptr_t)base + 0x33754F0;
    uint8_t* obj = base + 0x33772F0;
    uint8_t* ctx = base + 0x2F535D0;
    uint8_t* slot = base + 0x33754F0;
    *(uint64_t*)slot = (uint64_t)obj;
    slot[0x1F] = 0;
    obj[0x9B64] = 1;
    *(uint16_t*)(obj + 0x9AC6) = 100;
    *(uint16_t*)(obj + 0x9B40) = 0x100;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ctx[0x770] = 1;

    // First hit: ordinary melee (action-hit-check path). The game then asks
    // for a new player animation; this is the reaction sample to learn.
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF, "melee hit does not overwrite pending animation");
    NativeAnim(0x222);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF, "native melee animation is not overridden");

    // The observed explosive-shuriken route (route 3) should queue the learned
    // reaction immediately.
    *(uint16_t*)(obj + 0x9B40) = 0x1025;
    ctx[0x770] = 1;
    Damage((uintptr_t)base, 0x15C3948, 0xFAB0CA);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0x222, "explosive-shuriken route queues learned reaction");
    Check(ctx[0x770] == 0, "hit-confirm byte is cleared");

    // Routes not listed in hitstunDamageRoutes must be ignored.
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    Damage((uintptr_t)base, 0x15C3F72, 0x15CBB22);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF, "unselected damage route is ignored");

    // Explicit override.
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    projectileHitstunReactionAnim = 0x123;
    Damage((uintptr_t)base, 0x15C3948, 0);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0x123, "configured animation overrides learned value");

    // Another native sample is learned if it differs from baseline.
    projectileHitstunReactionAnim = -1;
    *(uint16_t*)(obj + 0x9B40) = 0x300;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    PollProjectileHitstun((uintptr_t)base); // sync the "before hit" sample
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    PollProjectileHitstun((uintptr_t)base);
    *(uint16_t*)(obj + 0x9B40) = 0x333;
    NativeAnim(0x333);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF, "second native melee sample is learned without forcing");
    *(uint16_t*)(obj + 0x9B40) = 0x1025;
    Damage((uintptr_t)base, 0x15C3948, 0xFAB0CA);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0x333, "newly learned animation is used by later damage");

    // With a fixed reaction configured, learn whether the native hit-check
    // already started a reaction. A reaction that is already playing must
    // never be forced again: that was the cause of the first live slowdown.
    projectileHitstunReactionAnim = 0xAEF;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    NativeAnim(0x0AB8);
    *(uint16_t*)(obj + 0x9B40) = 0x0AB8;
    PollProjectileHitstun((uintptr_t)base);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    Sleep(80);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF,
          "a native hit reaction already playing is never re-applied");

    // A fresh native reaction inside the grace window still belongs to the
    // game. The patch observes it and leaves the pending field alone.
    NativeAnim(0x004D);
    *(uint16_t*)(obj + 0x9B40) = 0x004D;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    NativeAnim(0x0ABA);
    *(uint16_t*)(obj + 0x9B40) = 0x0ABA;
    PollProjectileHitstun((uintptr_t)base);
    Sleep(80);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF,
          "a fresh native hit reaction is learned rather than overridden");

    // Route 3 is also used by throws and other scripted damage. Without the
    // 0x1025 projectile-impact pose it must be left completely alone so the
    // throw animation and its damage resolve normally.
    projectileHitstunForceMissedReaction = true;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    *(uint16_t*)(obj + 0x9B40) = 0x0AF5;
    userInput = 0;
    Damage((uintptr_t)base, 0x15C3948, 0xFAB0CA);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF,
          "route-3 non-projectile damage (throw pose 0x0AF5) is not overwritten");

    // Charging-state case from the second live log: the explosion arrives on
    // route 1, the current animation is an unknown pose (0x0A7D) and the
    // game starts no reaction at all. Force one after the grace window.
    NativeAnim(0x0A7D);
    *(uint16_t*)(obj + 0x9B40) = 0x0A7D;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF, "no reaction is forced before the grace window");
    Sleep(80);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xAEF,
          "a hit with no native reaction is forced to interrupt the charge");

    // Several hit-check calls can occur while the charge is being cancelled.
    // Do not stack another reaction inside the short cooldown.
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    Sleep(80);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF,
          "forced reaction has a cooldown and is not re-applied every hit");
    Sleep(260);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    Sleep(80);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xAEF,
          "another missed reaction is handled after the cooldown");

    // The new fallback can be disabled independently of the projectile routes.
    Sleep(260);
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    projectileHitstunForceMissedReaction = false;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    Sleep(80);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF,
          "missed-reaction fallback can be disabled in the configuration");
    projectileHitstunForceMissedReaction = false;

    // Ultimate Technique charging is not cancelled by ordinary route-1 melee
    // damage. Those hits have their own native flinch/launch physics and must
    // remain untouched; trampling on them produced a knocked-away hitstun.
    uint8_t* const chargeRecord = base + 0x3625710;
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    *(float*)(chargeRecord + 0x18) = 0.40f;
    *(float*)(chargeRecord + 0x1C) = 1.80f;
    // Throw/scripted route-3 damage during a charge must remain native: no
    // forced hard-stun, no timer reset, no input masking. A throw/scripted
    // caller is any route-3 outer return other than the player-status tick
    // 0xFAB0CA (here 0xFBF0E3, a real FUN_1815CB950 caller).
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    *(uint16_t*)(obj + 0x9B40) = 0x0AF5;
    Damage((uintptr_t)base, 0x15C3948, 0xFBF0E3);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF && hitstunSuppressChargeInput == 0 &&
          *(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f,
          "throw-like route-3 damage during charge stays completely native");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    *(uint16_t*)(obj + 0x9B40) = 0x0451;
    projectileHitstunForceMissedReaction = false;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2843);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f,
          "ordinary melee hit during charge does not reset the charge record");
    Check(hitstunSuppressChargeInput == 0,
          "ordinary melee hit during charge does not mask Y");
    Check(Pending(obj) == 0xFFFF,
          "ordinary melee hit during charge is not replaced by the projectile hard-stun");
    Sleep(80);
    PollProjectileHitstun((uintptr_t)base);
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // ---- v11-v18: stick timing, charge-break stagger, and 930 ms action lock ----
    // v17: a confirmed stick that breaks an active charge queues the light
    // stagger (0x0ABA by default). The v16 live log showed the game's own
    // charge-state response is a release attack, not hitstun. Sticks outside
    // a charge, ordinary melee hits and throws are still left native.
    // v18: every confirmed stick hides attacks AND guard for 930 ms. Guard
    // alone is blocked and neither holding nor releasing it ends the lock.
    // Guard+movement is still the dodge command and remains the only
    // early-unlock path (apart from ninpo, which the input hook lets through).
    constexpr uint32_t kAttackMaskExpected =
        0x20u | 0x40u | 0x80u | 0x4000u | 0x1000u;
    projectileHitstunReactionAnim = 0x0ABA;
    userInput = 0;
    Sleep(700);
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0, "no attack lock before any stick");

    // The delayed route-3 explosion must not start the attack lock, reset the
    // charge, or change the pending animation.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    *(uint16_t*)(obj + 0x9B40) = 0x1025;
    Damage((uintptr_t)base, 0x15C3948, 0xFAB0CA);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f,
          "the delayed route-3 explosion alone no longer resets charge progress");
    Check(hitstunBlockedInputMask == 0,
          "the delayed route-3 explosion alone never starts the attack lock");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;

    // An effect on its own is not enough: a genuine stick also carries the
    // immediate player route-1 hit-check from the same attacker slot.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    ShurikenHitEffect(0xABC0);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          hitstunBlockedInputMask == 0 && Pending(obj) == 0xFFFF,
          "EX_SYURI_HIT effect without a matching player hit does not start the lock");

    // A normal enemy hit right after that effect from a different attacker is
    // not the same impact and must leave the charge/lock alone too.
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xDEF0;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          hitstunBlockedInputMask == 0,
          "effect and hit-check from different attackers do not combine");
    Sleep(250); // let the half-pair window expire
    PollProjectileHitstun((uintptr_t)base);
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // Ordering 1: effect first, then its player hit-check arrives next poll.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    *(uint16_t*)(obj + 0x9B40) = 0x0453;
    ShurikenHitEffect(0xABC0);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          hitstunBlockedInputMask == 0,
          "effect alone does not start the lock before the matching hit-check is seen");
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xABC0;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f,
          "matching stick pair resets charge timer and stage immediately");
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "matching stick pair starts the 930 ms action lock mask");
    Check((hitstunBlockedInputMask & 0x10u) == 0 &&
          (hitstunBlockedInputMask & 0x1000u) != 0,
          "action lock leaves jump available but now blocks guard");
    Check(Pending(obj) == 0x0ABA,
          "matching stick pair queues the 0x0ABA light stagger");
    Check(ctx[0x770] == 0,
          "charge-break stagger clears the hit-confirm byte");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected && hitstunSuppressChargeInput == 0,
          "releasing Y alone keeps the timed attack lock, not the old release-mask");

    // v18: guard alone is blocked for the whole lock. Pressing or releasing
    // it no longer ends the lock; only the guard+movement dodge still does.
    userInput = 0x1000;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "pressing guard alone is blocked and does not cancel the action lock");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "releasing the blocked guard no longer cancels the action lock");
    userInput = 0x00081000;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0,
          "guard plus movement dodge still cancels the action lock immediately");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // Ordering 2: the hit-check is consumed first, then the matching effect.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x1230;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          hitstunBlockedInputMask == 0,
          "ordinary hit-check alone does not cancel before the stick effect");
    ShurikenHitEffect(0x1230);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f &&
          hitstunBlockedInputMask == kAttackMaskExpected && Pending(obj) == 0x0ABA,
          "matching effect after its hit-check also queues the charge-break stagger");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    // v18: the lock must outlive the old 656 ms duration and expire at 930 ms.
    Sleep(700);
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "action lock remains active past the old 656 ms duration");
    Sleep(300);
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0, "action lock expires after 930 ms");

    // v15: after a charge-cancelling stick, holding Y must not auto-restart
    // the charge when the 930 ms action lock ends. The Y bit stays hidden
    // until the physical button is released.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0xCE01);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xCE01;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f &&
          hitstunSuppressChargeInput == 1 && hitstunBlockedInputMask == kAttackMaskExpected,
          "charging stick suppresses held Y in addition to the timed attack lock");
    *(uint16_t*)(chargeRecord) = 1;
    *(float*)(chargeRecord + 0x14) = 0.05f;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f &&
          hitstunSuppressChargeInput == 1,
          "held Y cannot advance charge progress while suppressed");
    Sleep(1000);
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0 && hitstunSuppressChargeInput == 1,
          "Y stays suppressed after the attack lock expires until physical release");
    *(uint16_t*)(chargeRecord) = 1;
    *(float*)(chargeRecord + 0x14) = 0.05f;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f,
          "held Y still cannot restart charge after the attack lock expires");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunSuppressChargeInput == 0, "releasing Y clears the held-Y suppression");

    // A non-charging stick still starts the attack lock, but does not touch
    // the (inactive) charge record or force a hit-reaction animation.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0xBC01);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xBC01;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          Pending(obj) == 0xFFFF && hitstunBlockedInputMask == kAttackMaskExpected,
          "non-charging stick starts the attack lock without resetting charge/reaction");

    // Movement alone is not a dodge. Guard+movement is the dodge command and
    // ends the attack lock immediately.
    userInput = 0x00080000;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "movement without guard does not cancel the attack lock");
    userInput = 0x00081000;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0,
          "dodge input (guard + movement) cancels the attack lock immediately");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // The game can clear the timer itself in the stick frame before our poll
    // thread reads the event. A recently-observed active charge still counts.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    PollProjectileHitstun((uintptr_t)base); // sample "currently charging"
    *(uint16_t*)(chargeRecord) = 0;
    *(float*)(chargeRecord + 0x14) = 0.0f;
    ShurikenHitEffect(0x4560);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x4560;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected && Pending(obj) == 0x0ABA,
          "stick with an already-cleared charge timer still queues the charge-break stagger");
    userInput = 0x00081000;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0, "dodge clears a zero-timer stick lock");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // A second stick while the lock is active refreshes its duration but must
    // not re-apply the stagger reaction (the first hit already reset charge).
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0x7770);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x7770;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected && Pending(obj) == 0x0ABA,
          "first stick in a pair arms the attack lock and queues the charge-break stagger");
    // Let 500 ms pass, then land the second stick. After another 500 ms the
    // lock is older than 930 ms from the first hit but only 500 ms from the
    // second, so it can still be active only if the second hit refreshed it.
    Sleep(500);
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "the first stick still holds the action lock 500 ms after the hit");
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0x7770);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x7770;
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF && hitstunBlockedInputMask == kAttackMaskExpected,
          "repeated stick while lock is held does not re-apply the reaction");
    Sleep(500);
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "a second stick refreshes the 930 ms action lock duration");
    userInput = 0x00081000;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0, "dodge clears the refreshed lock");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // Disabling only the charge-interrupt feature still leaves the new attack
    // lock active; the lock is part of the same stick event.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    projectileHitstunCancelCharge = false;
    ShurikenHitEffect(0xAAAA);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xAAAA;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          Pending(obj) == 0xFFFF && hitstunBlockedInputMask == kAttackMaskExpected,
          "attack lock still applies when charge-cancel option is disabled");
    projectileHitstunCancelCharge = true;
    userInput = 0x00081000;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0, "dodge clears lock from disabled-charge case");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // Disabling the whole patch must clear an active lock immediately.
    userInput = 0;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0xDD01);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xDD01;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == kAttackMaskExpected,
          "precondition: stick starts lock before disabling");
    projectileHitstunEnabled = false;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunBlockedInputMask == 0, "disabling the patch clears the attack lock");
    projectileHitstunEnabled = true;

    // Disabled: never touch the pending field.
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    projectileHitstunEnabled = false;
    Damage((uintptr_t)base, 0x15C3948, 0xFAB0CA);
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF, "disabled switch has no effect");

    VirtualFree(base, 0, MEM_RELEASE);
    std::printf("failures=%d\n", failures);
    return failures ? 1 : 0;
}
