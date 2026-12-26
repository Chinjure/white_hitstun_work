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

    // ---- v11: interrupt at the stick, not at the delayed route-3 explosion ----
    // v12 keeps this interrupt but uses the light stagger reaction seen after
    // normal non-charging explosive-shuriken sticks instead of the launch
    // reaction 0x0AEF.
    projectileHitstunReactionAnim = 0x0ABA;
    // The live log showed the stick as two native events in the same impact:
    // the EFF_EX_SYURI_HIT effect and the immediate route-1 player hit-check
    // (whose attacker slot is the same as the effect owner). The later
    // route-3 explosion must no longer be the event that resets the charge.
    Sleep(150);
    PollProjectileHitstun((uintptr_t)base);
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    *(uint16_t*)(obj + 0x9B40) = 0x1025;
    Damage((uintptr_t)base, 0x15C3948, 0xFAB0CA);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f,
          "the delayed route-3 explosion alone no longer resets charge progress");
    Check(hitstunSuppressChargeInput == 0,
          "the delayed route-3 explosion alone no longer masks Y");
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunSuppressChargeInput == 0,
          "route-3-only observation never arms a charge-cancel lock");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;

    // An effect on its own is not enough: a genuine stick also carries the
    // immediate player route-1 hit-check from the same attacker slot.
    ShurikenHitEffect(0xABC0);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          hitstunSuppressChargeInput == 0 && Pending(obj) == 0xFFFF,
          "EX_SYURI_HIT effect without a matching player hit does not cancel charge");

    // A normal enemy hit right after that effect from a different attacker is
    // not the same impact and must leave the charge alone too.
    userInput = 0x80;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xDEF0;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          hitstunSuppressChargeInput == 0,
          "effect and hit-check from different attackers do not combine");
    Sleep(150); // let the half-pair window expire
    PollProjectileHitstun((uintptr_t)base);
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // Ordering 1: effect first, then its player hit-check arrives next poll.
    // A matching pair cancels at the stick and queues the native reaction.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    *(uint16_t*)(obj + 0x9B40) = 0x0453;
    ShurikenHitEffect(0xABC0);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f,
          "effect alone does not cancel before the matching hit-check is seen");
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xABC0;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f,
          "matching stick pair resets charge timer and stage immediately");
    Check(hitstunSuppressChargeInput == 1,
          "matching stick pair masks Y while the charge is being interrupted");
    Check(Pending(obj) == 0x0ABA,
          "matching stick pair queues the native hit-reaction pose");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunSuppressChargeInput == 0, "releasing Y removes the input mask");

    // Lock stays armed while the physical Y press remains held, and the game
    // must not start charging again underneath the reaction.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0xABC0);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0xABC0;
    PollProjectileHitstun((uintptr_t)base);
    *(uint16_t*)(chargeRecord) = 1;
    *(float*)(chargeRecord + 0x14) = 0.05f;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f,
          "charge progress stays invalidated while Y remains held after a stick");
    Check(userInput == 0x80,
          "the physical input snapshot remains available for release detection");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunSuppressChargeInput == 0, "releasing Y clears the stick-cancel mask");

    // Ordering 2: the hit-check is consumed first, then the matching effect.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x1230;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && hitstunSuppressChargeInput == 0,
          "ordinary hit-check alone does not cancel before the stick effect");
    ShurikenHitEffect(0x1230);
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 0 && *(float*)(chargeRecord + 0x14) == 0.0f &&
          hitstunSuppressChargeInput == 1 && Pending(obj) == 0x0ABA,
          "matching effect after its hit-check cancels and queues the reaction");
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
    Check(hitstunSuppressChargeInput == 1 && Pending(obj) == 0x0ABA,
          "stick with an already-cleared charge timer still cancels using recent charge evidence");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunSuppressChargeInput == 0,
          "zero-timer stick lock is released with Y");

    // Once the stick-cancel is active, repeated hit/effect pairs while Y stays
    // held must not re-apply the reaction.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0x7770);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x7770;
    PollProjectileHitstun((uintptr_t)base);
    Check(hitstunSuppressChargeInput == 1 && Pending(obj) == 0x0ABA,
          "stick pair arms charge cancellation while Y is active");
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0x7770);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x7770;
    PollProjectileHitstun((uintptr_t)base);
    Check(Pending(obj) == 0xFFFF && hitstunSuppressChargeInput == 1,
          "repeated stick pair while lock is held does not re-apply the reaction");
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

    // With Y not held there is no charge to interrupt, even for a matching pair.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    ShurikenHitEffect(0x8880);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x8880;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f &&
          hitstunSuppressChargeInput == 0,
          "stick impact without Y held leaves charge state untouched");
    Sleep(150);
    PollProjectileHitstun((uintptr_t)base);

    // The stick-cancel behaviour has its own off switch.
    *(uint16_t*)(chargeRecord) = 2;
    *(float*)(chargeRecord + 0x14) = 0.75f;
    userInput = 0x80;
    *(uint16_t*)(obj + 0x9B42) = 0xFFFF;
    projectileHitstunCancelCharge = false;
    ShurikenHitEffect(0x7770);
    Damage((uintptr_t)base, 0x15C3F72, 0xFC2A81);
    hitstunAttackerSlot = 0x7770;
    PollProjectileHitstun((uintptr_t)base);
    Check(*(uint16_t*)(chargeRecord) == 2 && *(float*)(chargeRecord + 0x14) == 0.75f,
          "stick-based charge cancellation can be disabled in the configuration");
    Check(hitstunSuppressChargeInput == 0,
          "disabled stick-based charge cancellation does not mask input");
    projectileHitstunCancelCharge = true;
    userInput = 0;
    PollProjectileHitstun((uintptr_t)base);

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
