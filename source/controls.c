#include "controls.h"

static enum Type5Context prowler_context(bool drawn, unsigned group, unsigned action)
{
    if (group == 0x10 && (action == 80 || action == 81)) return CTX_PROWLER_CANNON;
    if (drawn) {
        // Both boomerang charge actions use the native boomerang aim camera.
        if (group == 0x10 && (action == 3 || action == 53)) return CTX_PROWLER_CHARGE;
        return CTX_PROWLER_DRAWN;
    }
    // Fixed ballista actions (vtable+0x6c4 at 0x11e2300): mount/aim 145-146, fire 147, re-aim 268.
    if (group == 1 && (action == 145 || action == 146 || action == 147 || action == 268))
        return CTX_BALLISTA;
    // Braking after a sprint does not accept the native draw chord until walking resumes.
    if (group == 2 && action == 38) return CTX_PROWLER_BRAKE;
    // Action 227 is the idle animation. Let the native command table handle the chord.
    const bool on_foot = group == 2 && (action <= 3 || action == 33 || action == 39);
    if ((group == 1 && (action == 0 || action == 227)) || on_foot)
        return CTX_PROWLER_SHEATHED;
    // This includes ledge jumps, where the native Prowler chord has no draw action.
    return CTX_PROWLER_RECOVERY;
}

enum Type5Context type5_weapon_context(unsigned weapon, bool drawn, bool bow_ready,
                                       unsigned group, unsigned action)
{
    enum Type5Context context;
    switch (weapon) {
    case 0:  // Great Sword
    case 1:  // Sword and Shield
    case 2:  // Hammer
    case 3:  // Lance
    case 7:  // Long Sword
    case 8:  // Switch Axe
    case 9:  // Gunlance
    case 11: // Dual Blades
    case 12: // Hunting Horn
    case 13: // Insect Glaive
    case 14: // Charge Blade
        context = drawn ? CTX_MELEE_DRAWN : CTX_MELEE_SHEATHED;
        break;
    case 4:  // Heavy Bowgun
    case 6:  // Light Bowgun
        context = drawn ? CTX_BOWGUN_DRAWN : CTX_BOWGUN_SHEATHED;
        break;
    case 10: // Bow
        if (!bow_ready) return CTX_NATIVE;
        context = drawn ? CTX_BOW_DRAWN : CTX_BOW_SHEATHED;
        break;
    case TYPE5_PROWLER:
        return prowler_context(drawn, group, action);
    default:
        return CTX_NATIVE;
    }

    // Fixed ballista actions (vtable+0x6c4 at 0x2a9ec0): mount/aim 145-146, fire 147.
    if (!drawn && group == 1 && action >= 145 && action <= 147) return CTX_BALLISTA;
    if (!drawn && group == 1 && action >= 85 && action <= 87)
        return context == CTX_BOWGUN_SHEATHED ? CTX_BOWGUN_DRINK : CTX_DRINK;
    // The native group contains actual ledge jumps (action 0) and falls (action 1).
    // The game's weapon command tables choose whether the original chord has a move.
    if (!drawn && group == 4) return CTX_AIR_SHEATHED;
    if (group == 1 || group == 2 || group == 0x10 || group == 0x20 || group == 0x8010)
        return context;
    return CTX_FIELD_RECOVERY;
}

static bool scene_controls(enum Type5Context context)
{
    return context == CTX_MOUNT || context == CTX_BALLISTA;
}

uint32_t type5_map(Type5State *state, enum Type5Context context, uint32_t native,
                   bool accepts_sheathe)
{
    const uint32_t previous = state->previous_native;
    const enum Type5Context previous_context = state->previous_context;
    state->previous_native = native;
    state->previous_context = context;

    if (context == CTX_NATIVE) {
        state->blocked = 0;
        state->sheathe_requested = false;
        state->draw_after_drink = false;
        state->bowgun_draw_after_drink = false;
        state->prowler_draw_after_brake = false;
        return native;
    }

    if (previous_context == CTX_NATIVE || (scene_controls(previous_context) && context != previous_context))
        state->blocked = previous & (BTN_R | BTN_ZL | BTN_ZR);
    state->blocked &= native;

    const uint32_t held = native & ~state->blocked;
    const uint32_t pressed = held & ~previous;
    uint32_t mapped = held & ~(BTN_ZL | BTN_ZR);

    const uint32_t prowler_draw_conflicts = BTN_L | BTN_Y | BTN_B;
    const bool prowler_brake_draw = state->prowler_draw_after_brake;
    state->prowler_draw_after_brake = context == CTX_PROWLER_BRAKE && !(held & prowler_draw_conflicts) &&
                                     (prowler_brake_draw || (pressed & BTN_ZR));

    if (context == CTX_DRINK || context == CTX_BOWGUN_DRINK) {
        state->sheathe_requested = false;
        if (held & BTN_L) state->draw_after_drink = false;
        else if (pressed & BTN_ZR) state->draw_after_drink = true;
        if (context == CTX_BOWGUN_DRINK) {
            // Rise Drink interprets X as a cancel directly into weapon-out quick aim.
            // Replay the normal draw only after the drink finishes.
            state->blocked |= native & BTN_X;
            if (held & (BTN_L | BTN_Y)) state->bowgun_draw_after_drink = false;
            else if (pressed & BTN_X) state->bowgun_draw_after_drink = true;
        }
        return native & ~(BTN_ZR | (state->blocked & BTN_X));
    }
    const bool buffered_draw = state->draw_after_drink &&
        (previous_context == CTX_DRINK || previous_context == CTX_BOWGUN_DRINK);
    const bool buffered_bowgun_draw = state->bowgun_draw_after_drink &&
        context == CTX_BOWGUN_SHEATHED && accepts_sheathe && !(held & (BTN_L | BTN_Y));
    state->draw_after_drink = false;
    state->bowgun_draw_after_drink = false;
    if (context == CTX_FIELD_RECOVERY) {
        state->sheathe_requested = false;
        // Stay in the field input stream so a held R can carry through recovery.
        state->blocked |= held & (BTN_ZL | BTN_ZR);
        return native & ~(state->blocked & BTN_X);
    }

    const bool prowler_drawn = context == CTX_PROWLER_DRAWN || context == CTX_PROWLER_CHARGE;
    const bool drawn = context == CTX_MELEE_DRAWN || context == CTX_BOWGUN_DRAWN ||
                       context == CTX_BOW_DRAWN || prowler_drawn;
    const uint32_t sheathe_conflicts = BTN_L | BTN_Y | BTN_ZR;
    if (!drawn || !(held & BTN_R) || (held & sheathe_conflicts)) {
        state->sheathe_requested = false;
    } else if ((pressed & BTN_R) && (!(held & BTN_B) || !accepts_sheathe)) {
        state->sheathe_requested = true;
    }

    if (context == CTX_MOUNT) {
        mapped &= ~BTN_R;
        if (held & BTN_ZR) mapped |= BTN_R;
        return mapped;
    }
    if (context == CTX_BALLISTA) {
        mapped &= ~BTN_R;
        if (held & BTN_ZL) mapped |= BTN_R;
        if (!(held & BTN_L)) {
            mapped &= ~BTN_A;
            if (held & BTN_ZR) mapped |= BTN_A;
        }
        return mapped;
    }
    if (context == CTX_PROWLER_CANNON) {
        mapped &= ~BTN_R;
        if ((held & BTN_ZL) && !(held & BTN_L)) mapped |= BTN_R;
        return mapped;
    }
    if (context == CTX_PROWLER_CART) {
        const uint32_t combo = BTN_X | BTN_A;
        if (!(held & (BTN_L | BTN_Y))) {
            if (held & BTN_ZR) mapped |= combo;
            else if ((held & combo) == combo) {
                // Keep the first held attack. A simultaneous chord stays silent until release.
                state->blocked |= pressed & combo;
                mapped &= ~state->blocked;
            }
        }
        mapped &= ~BTN_R;
        if (held & BTN_ZL) mapped |= BTN_R;
        return mapped;
    }

    if (!drawn) {
        if (context == CTX_PROWLER_RECOVERY || context == CTX_PROWLER_BRAKE) return mapped;
        const bool prowler = context == CTX_PROWLER_SHEATHED;
        const uint32_t draw_conflicts = prowler ? prowler_draw_conflicts : (BTN_L | BTN_Y);
        if (((pressed & BTN_ZR) || (buffered_draw && accepts_sheathe) ||
             (prowler && prowler_brake_draw)) && !(held & draw_conflicts)) {
            mapped |= BTN_R | BTN_X | BTN_A;
            // A buffered, aerial, or bow draw consumes the press that requested it.
            if (buffered_draw || context == CTX_BOW_SHEATHED || context == CTX_AIR_SHEATHED)
                state->blocked |= BTN_ZR;
        } else if (buffered_bowgun_draw) {
            mapped |= BTN_X;
        }
        return mapped;
    }

    mapped &= ~BTN_R;
    if (state->sheathe_requested && accepts_sheathe && !(held & BTN_B)) {
        state->sheathe_requested = false;
        mapped |= BTN_Y;
        // A held aim modifier must not interrupt the automatic Valor sheathe.
        if (context == CTX_BOW_DRAWN) state->blocked |= held & BTN_ZL;
        return mapped;
    }

    if (prowler_drawn) {
        if (!(held & BTN_L)) {
            // ZL must never turn an ordinary Y press into the support combo.
            if (context == CTX_PROWLER_CHARGE) {
                if ((held & BTN_ZL) && !(held & BTN_Y)) mapped |= BTN_R;
            } else if (held & BTN_ZR) {
                mapped |= BTN_R;
            }
        }
    } else if (context == CTX_MELEE_DRAWN) {
        if (held & BTN_ZR) mapped |= BTN_R;
    } else if (context == CTX_BOWGUN_DRAWN) {
        if (held & BTN_ZL) mapped |= BTN_R;
        // Keep L+A for the ammo bar and physical X+A for crouch/siege stance.
        if (!(held & BTN_L) && (held & (BTN_X | BTN_A)) != (BTN_X | BTN_A)) {
            mapped &= ~BTN_A;
            if (held & BTN_ZR) {
                if (!(held & BTN_X)) {
                    mapped |= BTN_A;
                } else if (!(pressed & BTN_X)) {
                    // A lingering X after X+A or reload must not swallow ZR,
                    // and X+ZR must never synthesize X+A.
                    mapped = (mapped & ~BTN_X) | BTN_A;
                }
            }
        }
    } else {
        if (held & BTN_ZL) mapped |= BTN_R;
        // Keep X+A to apply a coating and L+X/B to select one.
        if (!(held & BTN_L) && (held & (BTN_X | BTN_A)) != (BTN_X | BTN_A)) {
            mapped &= ~BTN_X;
            if (held & BTN_ZR) mapped |= BTN_X;
        }
    }
    return mapped;
}
