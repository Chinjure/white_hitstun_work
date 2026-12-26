#pragma once

#include <cstdint>

// Called from the mod's existing 10 ms housekeeping thread. The actual game
// work is still done by the game's own animation/action system on its main
// thread; this only queues a pending animation on the player object.
void PollProjectileHitstun(uintptr_t moduleBase);

// Shared with hooks.cpp (written from the naked hook stubs).
extern "C" {
extern volatile uintptr_t hitstunRetInner;
extern volatile uintptr_t hitstunRetOuter;
extern volatile uintptr_t hitstunAttackerSlot;
extern volatile uintptr_t hitstunVictimSlot;
extern volatile LONG hitstunEventSequence;
extern volatile LONG hitstunAnimSequenceAtHit;

extern volatile LONG hitstunPlayerAnimSequence;
extern volatile uint16_t hitstunPlayerAnimRing[64];

extern volatile uintptr_t hitstunEffectOwner;
extern volatile uintptr_t hitstunEffectRequest;
extern volatile uintptr_t hitstunEffectExtra;
extern volatile LONG hitstunEffectSequence;
extern volatile uint32_t hitstunBlockedInputMask;
}
