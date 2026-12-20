#include <stdbool.h>
#include <stdint.h>

typedef struct { float x, y; } Vec2;
typedef struct { float x, y, z, w; } Vec3;
typedef struct { uint32_t id, flags; Vec2 pos, size; } Viewport;
typedef struct ForgeHook {
    void *target, *detour, *original, *context, **context_cell;
    bool has_context;
} ForgeHook;

extern ForgeHook forge_hook_create(void *, void *, void **);
extern bool forge_graphics_isMenuOpen(void);
extern bool type5_selected(void);
extern bool type5_in_cart(void);
extern Viewport *igGetMainViewport(void);
extern void *igGetForegroundDrawList_Nil(void);
extern void ImDrawList_AddLine(void *, Vec2, Vec2, uint32_t, float);
extern void ImDrawList_AddCircle(void *, Vec2, float, uint32_t, int, float);
extern void ImDrawList_AddCircleFilled(void *, Vec2, float, uint32_t, int);

// GU 1.4.0 main addresses. The same build is checked by the control hooks.
enum {
    PREPARE_HIT_SHAPES = 0x36abac, END_ENEMY_HURT_SHAPES = 0x36af1c,
    UPDATE_QUEST_CAMERA = 0x221a90,
    AIM_RETICLE_UPDATE = 0x81e20c, GUI_SET_VISIBLE = 0x74533c,
    BOW_GUIDE_QUERY = 0x13b7750, BOW_GUIDE_BRANCH = 0x657690, BOW_CHARGING = 0x13b93dc,
    IS_BALLISTA = 0x4a05b8, HAS_SKILL = 0x4864c4,
    GUIDE_SUPPRESSED = 0x752f00, BOW_AIM_ANGLES = 0x4a740c,
    ENEMY_HIT_PARTS = 0x2710b0, ENEMY_INVULNERABLE = 0x27e11c,
    VIEW_MATRIX = 0x21c33c, PROJECTION_MATRIX = 0x21c358,
    TERRAIN_CAST = 0x3838fc, TERRAIN_MANAGER = 0x23270e0,
    ENEMY_MANAGER = 0x1a51fe0, SHELL_MANAGER = 0x1a92550,
    ARROW_IDS = 0x1a3d680, ARROW_CHARGE_ADJUST = 0x1a3d684,
    BOWGUN_AMMO_SHELL_TABLE = 0x18ad280,
    ARROW_VECTOR = 0x6a2f14, ARROW_COMMON_FLOAT = 0x6a2ed0,
    SHELL_ENTRY_INT = 0x6a30dc, ARROW_ENTRY_FLOAT = 0x6a3164,
    CAMERA_HUNTER = 0x85c, OBJECT_ZONE = 0x1054,
    ENEMY_STATUS = 0x1428, ENEMY_HP = 0x370, FIRST_HURT_SHAPE = 0x500,
    HIT_SHAPES = 0x1c, HIT_SHAPE_STRIDE = 0x20,
    SHELL_PARAM = 0x1384, WEAPON_EQUIPMENT = 0x13c4, EQUIPMENT_ARROW_IDS = 0x4c4,
    WEAPON_TYPE_OFFSET = 0x14c, HUNTER_DRAWN = 0x114c,
    PROWLER_WEAPON_FLAGS = 0x2749, PROWLER_WEAPON_ID = 15,
    MEGA_SHELL_SLOT = 0x4c, MEGA_AIM_ACTION = 50,
    BOWGUN_AMMO_OFFSET = 0x2b78, BOWGUN_SHELL_SLOT = 0x2a,
    MAX_HURT_SHAPES = 256, ENEMY_SLOTS = 10,
};

typedef unsigned (*Query)(uintptr_t);
typedef void (*Update)(uintptr_t);
typedef void (*Matrix)(float *, uintptr_t);
typedef float (__attribute__((pcs("aapcs-vfp"))) *ArrowFloat)(uintptr_t, unsigned, unsigned);
typedef int32_t (*EntryInt)(uintptr_t, unsigned, int32_t);
typedef const Vec3 *(*ArrowVector)(uintptr_t, unsigned);

static uintptr_t text, hunt_camera, collision_manager;
static Update original_prepare_hit_shapes, original_update_quest_camera, original_aim_reticle_update;
static bool ready;
static volatile bool aim_reticle_enabled;
static volatile unsigned prowler_matrix;
static volatile bool prowler_hud;
uintptr_t type5_bow_guide_resume, type5_bow_hurt_shapes_resume;
volatile uintptr_t type5_bow_guide_hunter;
volatile unsigned type5_bow_hurt_shapes_end;
extern void type5_bow_guide_hook(void);
extern void type5_bow_hurt_shapes_hook(void);

static uintptr_t game(unsigned address) { return text + address - 0x200000; }
static unsigned u8(uintptr_t address) { return *(const volatile uint8_t *)address; }
static uint32_t u32(uintptr_t address) { return *(const volatile uint32_t *)address; }
static float f32(uintptr_t address) { return *(const volatile float *)address; }
static Vec3 vec(uintptr_t address) { return (Vec3){f32(address), f32(address+4), f32(address+8), 0}; }

static Vec3 add(Vec3 a, Vec3 b) { return (Vec3){a.x+b.x, a.y+b.y, a.z+b.z, 0}; }
static Vec3 sub(Vec3 a, Vec3 b) { return (Vec3){a.x-b.x, a.y-b.y, a.z-b.z, 0}; }
static Vec3 scale(Vec3 v, float s) { return (Vec3){v.x*s, v.y*s, v.z*s, 0}; }
static float dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static float root(float x) { float r; __asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(x)); return r; }

static Vec3 rotate(Vec3 v, float pitch, float yaw)
{
    typedef float (__attribute__((pcs("aapcs-vfp"))) *Trig)(float);
    const Trig sin = (Trig)game(0x15efde8), cos = (Trig)game(0x15efdf4);
    const float sp = sin(pitch), cp = cos(pitch), sy = sin(yaw), cy = cos(yaw);
    const float z = v.y*sp + v.z*cp;
    return (Vec3){v.x*cy + z*sy, v.y*cp - v.z*sp, z*cy - v.x*sy, 0};
}

typedef struct {
    Vec3 origin, velocity;
    float fall, earliest, latest;
} Arrow;

static bool read_arrow(uintptr_t hunter, Arrow *arrow)
{
    static uint32_t query_shell[SHELL_PARAM / 4 + 1];
    const uintptr_t shell_manager = u32(game(SHELL_MANAGER));
    const uintptr_t arrow_ids = u32(game(ARROW_IDS));
    const uintptr_t charge_adjust = u32(game(ARROW_CHARGE_ADJUST));
    const uintptr_t equipment = u32(hunter + WEAPON_EQUIPMENT);
    if (!shell_manager || !arrow_ids || !charge_adjust || !equipment) return false;
    query_shell[SHELL_PARAM / 4] = u32(shell_manager + 0x1c + 0x34 * 4);
    if (!query_shell[SHELL_PARAM / 4]) return false;

    // Bow's shot command uses the same charge accessor and equipped arrow table.
    const uintptr_t vtable = u32(hunter);
    const unsigned charge = ((Query)game(BOW_CHARGING))(hunter)
        ? ((Query)u32(vtable + 0x7e8))(hunter) : 0;
    if (charge > 3) return false;
    const unsigned shot = u32(equipment + EQUIPMENT_ARROW_IDS + 4 * charge);
    if (shot > 0x28) return false;
    const unsigned index = u8(arrow_ids + 5 * shot);
    if (index >= 0x29) return false;

    const uintptr_t shell = (uintptr_t)query_shell;
    const ArrowFloat projectile = (ArrowFloat)game(ARROW_ENTRY_FLOAT);
    const ArrowFloat common = (ArrowFloat)game(ARROW_COMMON_FLOAT);
    const float speed = projectile(shell, 0, index) + f32(charge_adjust + 24 * charge);
    arrow->fall = projectile(shell, 2, index);
    arrow->earliest = common(shell, 12, 0);
    arrow->latest = common(shell, 13, 0);
    if (!(speed > 0 && speed < 300 && arrow->fall >= 0 && arrow->fall < 30 &&
          arrow->earliest >= 0 && arrow->latest > arrow->earliest && arrow->latest < 120)) return false;

    unsigned angles[3];
    Vec3 muzzle = {0};
    ((void (*)(uintptr_t, unsigned *, unsigned))game(BOW_AIM_ANGLES))(hunter, angles, 0);
    ((void (*)(uintptr_t, Vec3 *, unsigned))u32(vtable + 0x550))(hunter, &muzzle, 0);
    const float angle_unit = 0.00009587379924f;
    const float yaw = (uint16_t)angles[1] * angle_unit;
    const float pitch = (uint16_t)angles[0] * angle_unit;
    const Vec3 *offset = ((ArrowVector)game(ARROW_VECTOR))(shell, 0);
    if (offset) muzzle = add(muzzle, rotate(*offset, pitch, yaw));
    const float stick_pitch = f32(hunter + 0x14b8) / 100.0f;
    const float pitch_correction = -0.08726646f * (1.0f - (stick_pitch < 0 ? -stick_pitch : stick_pitch));
    arrow->origin = muzzle;
    arrow->velocity = rotate((Vec3){0, 0, speed, 0}, pitch + pitch_correction, yaw);
    return true;
}

typedef struct { Vec3 a, b; float radius; unsigned kind, enemy; } HurtShape;

static unsigned collect_shapes(unsigned area, HurtShape *shapes)
{
    const uintptr_t enemies = u32(game(ENEMY_MANAGER));
    if (!enemies || !collision_manager) return 0;
    unsigned end = type5_bow_hurt_shapes_end;
    if (end > MAX_HURT_SHAPES) return 0;
    unsigned found = 0;
    for (unsigned i = ENEMY_SLOTS; i-- > 0;) {
        const uintptr_t enemy = u32(enemies + 0x1c + i * 4);
        // Match the collector's eligibility before assigning its compacted range.
        if (!enemy || !u8(enemy + 0xb5f9) || u8(enemy + 0x7652) != 1 ||
            ((Query)game(ENEMY_INVULNERABLE))(enemy)) continue;
        const uintptr_t status = u32(enemy + ENEMY_STATUS);
        if (!status || !((Query)game(ENEMY_HIT_PARTS))(enemy)) continue;
        const unsigned first = u32(status + FIRST_HURT_SHAPE);
        if (first >= end) continue;
        const unsigned last = end;
        end = first;
        if (u8(enemy + OBJECT_ZONE) != area || (int32_t)u32(status + ENEMY_HP) <= 0 ||
            !u8(status + 0x1a0)) continue;
        for (unsigned j = first; j < last; ++j) {
            const uintptr_t entry = collision_manager + HIT_SHAPES + HIT_SHAPE_STRIDE*j;
            const unsigned kind = u8(entry);
            const float radius = f32(entry + 4);
            if (kind < 1 || kind > 3 || !(radius > 0 && radius < 2000)) continue;
            shapes[found++] = (HurtShape){vec(entry+8), vec(entry+20), radius, kind, i+1};
        }
    }
    return found;
}

static float sphere_entry(Vec3 origin, Vec3 unit, Vec3 center, float radius)
{
    const Vec3 p = sub(origin, center);
    const float b = dot(p, unit), c = dot(p, p) - radius*radius;
    if (c <= 0) return 0;
    const float discriminant = b*b - c;
    if (b >= 0 || discriminant < 0) return 1e20f;
    return -b - root(discriminant);
}

static float shape_entry(Vec3 origin, Vec3 unit, const HurtShape *shape)
{
    if (shape->kind == 1) return sphere_entry(origin, unit, shape->a, shape->radius);
    const Vec3 axis = sub(shape->b, shape->a), p = sub(origin, shape->a);
    const float axis_length2 = dot(axis, axis);
    if (!(axis_length2 > 0.001f)) return sphere_entry(origin, unit, shape->a, shape->radius);
    const float height = dot(p, axis) / axis_length2;
    const float slope = dot(unit, axis) / axis_length2;
    const Vec3 radial_origin = sub(p, scale(axis, height));
    const Vec3 radial_unit = sub(unit, scale(axis, slope));
    const float aa = dot(radial_unit, radial_unit), bb = dot(radial_origin, radial_unit);
    const float cc = dot(radial_origin, radial_origin) - shape->radius*shape->radius;
    if (height >= 0 && height <= 1 && cc <= 0) return 0;

    float nearest = 1e20f;
    const float discriminant = bb*bb - aa*cc;
    if (aa > 0.000001f && discriminant >= 0) {
        const float t = (-bb - root(discriminant)) / aa;
        const float y = height + t*slope;
        if (t >= 0 && y >= 0 && y <= 1) nearest = t;
    }
    if (shape->kind == 2) {
        const float a = sphere_entry(origin, unit, shape->a, shape->radius);
        const float b = sphere_entry(origin, unit, shape->b, shape->radius);
        if (a < nearest) nearest = a;
        if (b < nearest) nearest = b;
    } else if (slope < -0.000001f || slope > 0.000001f) {
        const float t = ((slope < 0 ? 1.0f : 0.0f) - height) / slope;
        const Vec3 radial = add(radial_origin, scale(radial_unit, t));
        if (t >= 0 && t < nearest && dot(radial, radial) <= shape->radius*shape->radius) nearest = t;
    }
    return nearest;
}

typedef struct { float fraction; unsigned enemy; } Hit;

static Hit first_hit(Vec3 origin, Vec3 offset, const HurtShape *shapes, unsigned count)
{
    const float length = root(dot(offset, offset));
    if (!(length > 0.01f)) return (Hit){2, 0};
    const Vec3 unit = scale(offset, 1.0f/length);
    float nearest = length;
    unsigned enemy = 0;
    for (unsigned i = 0; i < count; ++i) {
        const float distance = shape_entry(origin, unit, &shapes[i]);
        if (distance < nearest) {
            nearest = distance;
            enemy = shapes[i].enemy;
        }
    }
    return (Hit){nearest / length, enemy};
}

static bool blocked(Vec3 from, Vec3 to, unsigned area)
{
    typedef unsigned (*TerrainCast)(uintptr_t, const Vec3 *, const Vec3 *, unsigned,
                                    Vec3 *, void *, unsigned, unsigned);
    const uintptr_t terrain = u32(game(TERRAIN_MANAGER));
    return terrain && ((TerrainCast)game(TERRAIN_CAST))(terrain, &to, &from, area, 0, 0, 0x30, 0x40);
}

static Vec3 flight_at(const Arrow *arrow, float time)
{
    Vec3 point = add(arrow->origin, scale(arrow->velocity, time));
    point.y -= 0.5f * arrow->fall * time * time;
    return point;
}

static Hit sight_target(Vec3 anchor, const HurtShape *shapes, unsigned count, unsigned area)
{
    const Vec3 camera = vec(hunt_camera + 0x40);
    const Vec3 sight = sub(anchor, camera);
    const float length = root(dot(sight, sight));
    if (!(length > 0.01f)) return (Hit){0, 0};
    const Vec3 ray = scale(sight, 12000.0f / length);
    const Hit target = first_hit(camera, ray, shapes, count);
    if (!target.enemy || blocked(camera, add(camera, scale(ray, target.fraction)), area))
        return (Hit){0, 0};
    return target;
}

static unsigned classify(const Arrow *arrow, Vec3 anchor, unsigned area)
{
    static HurtShape shapes[MAX_HURT_SHAPES];
    const unsigned count = collect_shapes(area, shapes);
    if (!count) return 0;

    // First pick the monster actually under the on-screen reticle. Then check
    // whether the center arrow reaches that monster in its critical window.
    const Hit target = sight_target(anchor, shapes, count, area);
    if (!target.enemy) return 0;

    Vec3 from = arrow->origin;
    for (unsigned time = 2; time <= arrow->latest; time += 2) {
        const Vec3 to = flight_at(arrow, (float)time);
        const Vec3 step = sub(to, from);
        const Hit hit = first_hit(from, step, shapes, count);
        if (hit.enemy) {
            if (hit.enemy != target.enemy || time < arrow->earliest) return 1;
            const Vec3 impact = add(from, scale(step, hit.fraction));
            const Vec3 middle = flight_at(arrow, ((float)time - 2 + 2*hit.fraction) * 0.5f);
            return blocked(arrow->origin, middle, area) || blocked(middle, impact, area) ? 1 : 2;
        }
        from = to;
    }
    return 1;
}

static bool aim_matrix(uintptr_t hunter, unsigned kind, Vec3 *muzzle, Vec3 *forward)
{
    _Alignas(16) float mat[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    const uintptr_t vtable = u32(hunter);
    ((void (*)(uintptr_t, float *, unsigned))u32(vtable + 0x410))(hunter, mat, kind);
    *forward = (Vec3){mat[8], mat[9], mat[10], 0};
    *muzzle = (Vec3){mat[12], mat[13], mat[14], 0};
    return dot(*forward, *forward) > 0.01f;
}

static bool read_bowgun(uintptr_t hunter, Vec3 muzzle, Vec3 forward, Arrow *shot)
{
    static uint32_t query_shell[SHELL_PARAM / 4 + 1];
    const uintptr_t shell_manager = u32(game(SHELL_MANAGER));
    const unsigned ammo_id = u32(hunter + BOWGUN_AMMO_OFFSET);
    if (!shell_manager || ammo_id < 1 || ammo_id > 0x49) return false;
    query_shell[SHELL_PARAM / 4] = u32(shell_manager + 0x1c + BOWGUN_SHELL_SLOT * 4);
    if (!query_shell[SHELL_PARAM / 4]) return false;

    const unsigned entry = u32(game(BOWGUN_AMMO_SHELL_TABLE) + (ammo_id - 1) * 4);
    const uintptr_t shell = (uintptr_t)query_shell;
    const ArrowFloat projectile = (ArrowFloat)game(ARROW_ENTRY_FLOAT);
    const EntryInt entry_int = (EntryInt)game(SHELL_ENTRY_INT);
    const float speed = projectile(shell, 0, entry);
    if (!(speed > 0 && speed < 500)) return false;

    int32_t d[5];
    for (unsigned i = 0; i < 5; ++i) d[i] = entry_int(shell, 6 + i, (int32_t)entry);
    if (d[0] >= 0) {
        typedef unsigned (*HasSkill)(uintptr_t, unsigned);
        const HasSkill has_skill = (HasSkill)game(HAS_SKILL);
        // Dead Eye (弹道强化): 0x88 / 0x115 / 0x127.
        if (has_skill(hunter, 0x88) || has_skill(hunter, 0x115) || has_skill(hunter, 0x127)) {
            if (entry == 0x2f || entry == 0x30) d[0] = d[0] > 4 ? d[0] - 4 : 0;
            const int32_t bonus = entry_int(shell, 11, (int32_t)entry);
            if (bonus >= 1 && d[1] >= 1) d[1] += bonus;
        }
    }

    int32_t max_time = 0;
    if (d[0] >= 0) {
        for (unsigned i = 0; i < 5; ++i) {
            if (d[i] < (i == 0 ? 0 : 1)) break;
            max_time += d[i];
        }
        if (max_time > 120) max_time = 120;
    }

    if (d[0] >= 0 && d[1] >= 1) {
        shot->earliest = (float)d[0];
        shot->latest = (float)(d[0] + d[1]);
        if (shot->latest > 120.0f) shot->latest = 120.0f;
    } else if (max_time > 0) {
        shot->earliest = 0.0f;
        shot->latest = (float)max_time;
    } else {
        return false;
    }

    shot->origin = muzzle;
    shot->velocity = scale(forward, speed);
    shot->fall = 0.0f;
    return true;
}

static unsigned classify_bowgun(const Arrow *shot, bool valid_shot, Vec3 anchor, unsigned area)
{
    static HurtShape shapes[MAX_HURT_SHAPES];
    const unsigned count = collect_shapes(area, shapes);
    if (!count) return 0;

    const Hit target = sight_target(anchor, shapes, count, area);
    if (!target.enemy) return 0;
    if (!valid_shot || !(shot->latest > 0)) return 1;

    const unsigned max_step = (unsigned)(shot->latest + 0.999f);
    Vec3 from = shot->origin;
    for (unsigned step_idx = 1; step_idx <= max_step && step_idx <= 120; ++step_idx) {
        const Vec3 to = flight_at(shot, (float)step_idx);
        const Vec3 step = sub(to, from);
        const Hit hit = first_hit(from, step, shapes, count);
        if (hit.enemy) {
            const float hit_time = (float)(step_idx - 1) + hit.fraction;
            if (hit.enemy != target.enemy || hit_time < shot->earliest || hit_time > shot->latest)
                return 1;
            const Vec3 impact = add(from, scale(step, hit.fraction));
            const Vec3 middle = scale(add(shot->origin, impact), 0.5f);
            return blocked(shot->origin, middle, area) || blocked(middle, impact, area) ? 1 : 2;
        }
        from = to;
    }
    return 1;
}

// The maximum reach of uShell 0x4c is measured from the launch offset.
// GU 0x643d6c uses the actor yaw and asymmetric stick pitch, not the
// HUD's slightly elevated sight ray. At turnaround the attack capsule
// spans about two units with a 150-unit radius.
static bool mega_overlap(uintptr_t hunter, unsigned area, unsigned enemy,
                         const HurtShape *shapes, unsigned count)
{
    static uint32_t query[SHELL_PARAM / 4 + 1];
    const uintptr_t manager = u32(game(SHELL_MANAGER));
    if (!manager) return false;
    query[SHELL_PARAM / 4] = u32(manager + 0x1c + MEGA_SHELL_SLOT * 4);
    if (!query[SHELL_PARAM / 4]) return false;
    const uintptr_t shell = (uintptr_t)query;
    const Vec3 *offset = ((ArrowVector)game(ARROW_VECTOR))(shell, 0);
    const float reach = ((ArrowFloat)game(ARROW_COMMON_FLOAT))(shell, 2, 0);
    if (!offset || !(reach > 0 && reach < 12000)) return false;
    const float yaw = (uint16_t)u32(hunter + 0xfec) * 0.00009587379924f;
    const float stick = f32(hunter + 0x14b8);
    const float pitch = -stick * (stick < 0 ? 0.00261799388f : 0.00523598776f);
    const Vec3 origin = add(vec(hunter + 0x40), rotate(*offset, 0, yaw));
    const Vec3 end = add(origin, rotate((Vec3){0,0,reach,0}, pitch, yaw));
    for (unsigned i = 0; i < count; i++) {
        const HurtShape *shape = &shapes[i];
        if (shape->enemy != enemy) continue;
        Vec3 closest = shape->a;
        if (shape->kind != 1) {
            const Vec3 axis = sub(shape->b, shape->a);
            const float length2 = dot(axis, axis);
            if (length2 > 0.001f) {
                float t = dot(sub(end, shape->a), axis) / length2;
                closest = add(closest, scale(axis, t < 0 ? 0 : t > 1 ? 1 : t));
            }
        }
        const Vec3 gap = sub(end, closest);
        const float radius = 150.0f + shape->radius;
        if (dot(gap, gap) <= radius * radius)
            return !blocked(origin, end, area);
    }
    return false;
}

static unsigned classify_support(Vec3 anchor, unsigned area, uintptr_t mega_hunter)
{
    static HurtShape shapes[MAX_HURT_SHAPES];
    const unsigned count = collect_shapes(area, shapes);
    if (!count) return 0;
    const Hit hit = sight_target(anchor, shapes, count, area);
    if (!hit.enemy) return 0;
    if (mega_hunter && !mega_overlap(mega_hunter, area, hit.enemy, shapes, count)) return 1;
    return 2;
}

static bool project(Vec3 point, Vec2 *ndc)
{
    _Alignas(16) float v[16], p[16];
    ((Matrix)game(VIEW_MATRIX))(v, hunt_camera);
    ((Matrix)game(PROJECTION_MATRIX))(p, hunt_camera);
    const float x = point.x*v[0] + point.y*v[4] + point.z*v[8] + v[12];
    const float y = point.x*v[1] + point.y*v[5] + point.z*v[9] + v[13];
    const float z = point.x*v[2] + point.y*v[6] + point.z*v[10] + v[14];
    const float w = z*p[11] + p[15];
    if (!(w > 0.1f)) return false;
    *ndc = (Vec2){(x*p[0] + z*p[8] + p[12]) / w, (y*p[5] + z*p[9] + p[13]) / w};
    return ndc->x >= -1 && ndc->x <= 1 && ndc->y >= -1 && ndc->y <= 1;
}

static const uint32_t outline = 0xf418100cu;

static void line(void *draw, Vec2 center, float s, Vec2 a, Vec2 b, uint32_t color)
{
    a = (Vec2){center.x + a.x*s, center.y + a.y*s};
    b = (Vec2){center.x + b.x*s, center.y + b.y*s};
    ImDrawList_AddLine(draw, a, b, outline, 4.4f*s);
    ImDrawList_AddLine(draw, a, b, color, 1.9f*s);
}

static void ring(void *draw, Vec2 center, float s, float radius, uint32_t color)
{
    ImDrawList_AddCircle(draw, center, radius*s, outline, 40, 4.4f*s);
    ImDrawList_AddCircle(draw, center, radius*s, color, 40, 1.9f*s);
}

static bool project_to_screen(Vec3 anchor, Vec2 *out_center, float *out_scale)
{
    Vec2 ndc;
    if (!project(anchor, &ndc)) return false;
    const Viewport *vp = igGetMainViewport();
    if (!vp || !(vp->size.x > 0 && vp->size.y > 0)) return false;
    const float aspect = f32(hunt_camera + 0x38);
    const float fitted_width = vp->size.y * aspect;
    const float width = fitted_width > 0 && fitted_width < vp->size.x ? fitted_width : vp->size.x;
    const float height = aspect > 0 && width / aspect < vp->size.y ? width / aspect : vp->size.y;
    *out_scale = vp->size.y / 720.0f;
    *out_center = (Vec2){vp->pos.x + (vp->size.x + width*ndc.x)*0.5f,
                         vp->pos.y + (vp->size.y - height*ndc.y)*0.5f};
    return true;
}

static void draw_reticle(void *draw, Vec2 c, float s, unsigned mode)
{
    if (!mode) {
        const uint32_t ivory = 0xfff5fafau;
        line(draw, c, s, (Vec2){-11,-8}, (Vec2){-5,-4}, ivory);
        line(draw, c, s, (Vec2){11,-8}, (Vec2){5,-4}, ivory);
        line(draw, c, s, (Vec2){0,13}, (Vec2){0,6}, ivory);
    } else {
        const uint32_t color = mode == 2 ? 0xff54caffu : 0xffe2f1f6u;
        ring(draw, c, s, 12.5f, color);
        if (mode == 2) ring(draw, c, s, 7.0f, 0xffaaedffu);
        line(draw, c, s, (Vec2){0,-16.5f}, (Vec2){0,-13.0f}, color);
        line(draw, c, s, (Vec2){0,16.5f}, (Vec2){0,13.0f}, color);
        ImDrawList_AddCircleFilled(draw, c, 2.8f*s, outline, 12);
        ImDrawList_AddCircleFilled(draw, c, 1.45f*s, color, 12);
    }
}

void type5_bow_reticle_draw(uintptr_t hunter, bool bow_enabled)
{
    type5_bow_guide_hunter = 0;
    prowler_hud = false;
    aim_reticle_enabled = ready && hunter != 0;
    if (!ready || !hunter || !hunt_camera || u32(hunt_camera + CAMERA_HUNTER) != hunter ||
        forge_graphics_isMenuOpen() || ((unsigned (*)(void))game(GUIDE_SUPPRESSED))()) return;

    void *draw = igGetForegroundDrawList_Nil();
    if (!draw) return;

    const uintptr_t equipment = u32(hunter + WEAPON_EQUIPMENT);
    const unsigned weapon = equipment ? u32(equipment + WEAPON_TYPE_OFFSET) : 0xff;
    prowler_hud = weapon == PROWLER_WEAPON_ID;
    const bool drawn = weapon == PROWLER_WEAPON_ID
        ? (u8(hunter + PROWLER_WEAPON_FLAGS) & 1u) != 0
        : u8(hunter + HUNTER_DRAWN) != 0;
    const uintptr_t vtable = u32(hunter);
    const unsigned area = u8(hunter + OBJECT_ZONE);

    Vec2 c;
    float s;
    if (bow_enabled && weapon == 10 && drawn) {
        if (!((Query)game(BOW_GUIDE_QUERY))(hunter)) return;
        Arrow arrow;
        if (!read_arrow(hunter, &arrow)) return;
        const Vec3 anchor = flight_at(&arrow, 16);
        if (!project_to_screen(anchor, &c, &s)) return;
        draw_reticle(draw, c, s, classify(&arrow, anchor, area));
        type5_bow_guide_hunter = hunter;
        return;
    }

    if ((weapon == 4 || weapon == 6) && drawn) {
        if (((Query)u32(vtable + 0x1c4))(hunter) != 1 ||
            ((Query)u32(vtable + 0x1c8))(hunter) == 1) return;
        const unsigned raw_kind = ((unsigned (*)(uintptr_t, unsigned))u32(vtable + 0x400))(hunter, 0);
        Vec3 muzzle, forward;
        if (!aim_matrix(hunter, raw_kind ? 1 : 0, &muzzle, &forward)) return;
        const Vec3 anchor = add(muzzle, scale(forward, 1000.0f));
        if (!project_to_screen(anchor, &c, &s)) return;
        Arrow shot;
        const bool valid_shot = read_bowgun(hunter, muzzle, forward, &shot);
        draw_reticle(draw, c, s, classify_bowgun(&shot, valid_shot, anchor, area));
        return;
    }

    // GU widget mode 3 uses the cart sight query and matrix kind 0xb.
    const bool cart = weapon == PROWLER_WEAPON_ID && type5_in_cart();
    unsigned kind;
    if (cart) {
        if (!((Query)u32(vtable + 0x6e0))(hunter)) return;
        kind = 0xb;
    } else if (weapon == PROWLER_WEAPON_ID && prowler_matrix) {
        kind = prowler_matrix;
    } else if (!drawn) {
        typedef unsigned (*IsBallista)(uintptr_t, unsigned, unsigned);
        if (((IsBallista)game(IS_BALLISTA))(hunter, 1, 0) != 1 ||
            ((Query)u32(vtable + 0x1c8))(hunter) == 1) return;
        kind = 0xc;
    } else return;
    Vec3 muzzle, forward;
    if (!aim_matrix(hunter, kind, &muzzle, &forward)) return;
    const Vec3 anchor = add(muzzle, scale(forward, 1000.0f));
    if (!project_to_screen(anchor, &c, &s)) return;
    const bool mega = kind == 0xd && (u32(hunter + 0x2508) >> 16) == MEGA_AIM_ACTION;
    draw_reticle(draw, c, s, classify_support(anchor, area, mega ? hunter : 0));
}

static void update_aim_reticle(uintptr_t widget)
{
    original_aim_reticle_update(widget);
    prowler_matrix = 0;
    if (!ready || !type5_selected()) return;
    const uintptr_t gui = u32(widget + 0x24);
    if (!gui) return;
    typedef void (*GuiSetVisible)(uintptr_t, unsigned, unsigned);
    const GuiSetVisible set_visible = (GuiSetVisible)game(GUI_SET_VISIBLE);
    const unsigned mode = u32(widget + 0x54);
    const unsigned branch = u32(widget + 0x4c);
    // Follow the native widget so startup, release, and non-aimed throws
    // retain their original timing even when the weapon is sheathed.
    if (prowler_hud && branch == 0 && (mode == 5 || mode == 6))
        prowler_matrix = mode == 5 ? 0xd : 0xe;
    if (aim_reticle_enabled && branch == 0 &&
        (mode <= 2 || (mode == 3 && type5_in_cart()) || prowler_matrix)) {
        set_visible(gui, 3, 0);
        set_visible(gui, 2, 0);
    }
    // Target Camera draws its world marker after the weapon and scope layers.
    // Keep the target selection in the upper-right HUD and the camera snap.
    set_visible(gui, 4, 0);
    set_visible(gui, 7, 0);
}

static void prepare_hit_shapes(uintptr_t manager)
{
    type5_bow_hurt_shapes_end = 0;
    original_prepare_hit_shapes(manager);
    collision_manager = manager;
}

static void update_quest_camera(uintptr_t camera)
{
    original_update_quest_camera(camera);
    hunt_camera = camera;
}

bool type5_bow_reticle_init(uintptr_t base)
{
    text = base;
    const uintptr_t prepare = game(PREPARE_HIT_SHAPES);
    const uintptr_t end = game(END_ENEMY_HURT_SHAPES);
    const uintptr_t camera = game(UPDATE_QUEST_CAMERA);
    const uintptr_t guide = game(BOW_GUIDE_BRANCH);
    const uintptr_t aim = game(AIM_RETICLE_UPDATE);
    const uintptr_t gui_vis = game(GUI_SET_VISIBLE);
    const uintptr_t ballista = game(IS_BALLISTA);
    const uintptr_t skill = game(HAS_SKILL);
    const uintptr_t entry_int = game(SHELL_ENTRY_INT);
    if (u32(prepare) != 0xe92d4ff0u || u32(prepare+4) != 0xe28db01cu ||
        u32(end) != 0xe59f0234u || u32(end+4) != 0xe59d700cu ||
        u32(camera) != 0xe92d4070u || u32(camera+4) != 0xed2d8b10u ||
        u32(guide) != 0xe3500001u || u32(guide+4) != 0xe3a04000u || u32(guide+8) != 0xe3a07000u ||
        u32(aim) != 0xe92d48f0u || u32(aim+4) != 0xe1a04000u ||
        u32(aim+8) != 0xebfcd339u || u32(aim+12) != 0xe5c40077u ||
        u32(gui_vis) != 0xe5903298u || u32(gui_vis+4) != 0xe1530001u ||
        u32(ballista) != 0xe92d4800u || u32(ballista+4) != 0xe24dd008u ||
        u32(skill) != 0xe30123c4u || u32(skill+4) != 0xe7900002u ||
        u32(entry_int) != 0xe92d4830u || u32(entry_int+4) != 0xe1a04001u)
        return false;
    forge_hook_create((void *)prepare, prepare_hit_shapes, (void **)&original_prepare_hit_shapes);
    forge_hook_create((void *)camera, update_quest_camera, (void **)&original_update_quest_camera);
    forge_hook_create((void *)aim, update_aim_reticle, (void **)&original_aim_reticle_update);
    if (!original_prepare_hit_shapes || !original_update_quest_camera ||
        !original_aim_reticle_update) return false;
    type5_bow_hurt_shapes_resume = end+8;
    type5_bow_guide_resume = guide+8;
    void *original = 0;
    forge_hook_create((void *)end, type5_bow_hurt_shapes_hook, &original);
    forge_hook_create((void *)guide, type5_bow_guide_hook, &original);
    ready = u32(end) == 0xe51ff004u && u32(guide) == 0xe51ff004u;
    return ready;
}
