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
extern Viewport *igGetMainViewport(void);
extern void *igGetForegroundDrawList_Nil(void);
extern void ImDrawList_AddLine(void *, Vec2, Vec2, uint32_t, float);
extern void ImDrawList_AddCircle(void *, Vec2, float, uint32_t, int, float);
extern void ImDrawList_AddCircleFilled(void *, Vec2, float, uint32_t, int);

// GU 1.4.0 main addresses. The same build is checked by the control hooks.
enum {
    PREPARE_HIT_SHAPES = 0x36abac, END_ENEMY_HURT_SHAPES = 0x36af1c,
    UPDATE_QUEST_CAMERA = 0x221a90,
    BOW_GUIDE_QUERY = 0x13b7750, BOW_GUIDE_BRANCH = 0x657690, BOW_CHARGING = 0x13b93dc,
    GUIDE_SUPPRESSED = 0x752f00, BOW_AIM_ANGLES = 0x4a740c,
    ENEMY_HIT_PARTS = 0x2710b0, ENEMY_INVULNERABLE = 0x27e11c,
    VIEW_MATRIX = 0x21c33c, PROJECTION_MATRIX = 0x21c358,
    TERRAIN_CAST = 0x3838fc, TERRAIN_MANAGER = 0x23270e0,
    ENEMY_MANAGER = 0x1a51fe0, SHELL_MANAGER = 0x1a92550,
    ARROW_IDS = 0x1a3d680, ARROW_CHARGE_ADJUST = 0x1a3d684,
    ARROW_VECTOR = 0x6a2f14, ARROW_COMMON_FLOAT = 0x6a2ed0, ARROW_ENTRY_FLOAT = 0x6a3164,
    CAMERA_HUNTER = 0x85c, OBJECT_ZONE = 0x1054,
    ENEMY_STATUS = 0x1428, ENEMY_HP = 0x370, FIRST_HURT_SHAPE = 0x500,
    HIT_SHAPES = 0x1c, HIT_SHAPE_STRIDE = 0x20,
    SHELL_PARAM = 0x1384, WEAPON_EQUIPMENT = 0x13c4, EQUIPMENT_ARROW_IDS = 0x4c4,
    MAX_HURT_SHAPES = 256, ENEMY_SLOTS = 10,
};

typedef unsigned (*Query)(uintptr_t);
typedef void (*Update)(uintptr_t);
typedef void (*Matrix)(float *, uintptr_t);
typedef float (__attribute__((pcs("aapcs-vfp"))) *ArrowFloat)(uintptr_t, unsigned, unsigned);
typedef const Vec3 *(*ArrowVector)(uintptr_t, unsigned);

static uintptr_t text, hunt_camera, collision_manager;
static Update original_prepare_hit_shapes, original_update_quest_camera;
static bool ready;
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

static unsigned classify(const Arrow *arrow, Vec3 anchor, unsigned area)
{
    static HurtShape shapes[MAX_HURT_SHAPES];
    const unsigned count = collect_shapes(area, shapes);
    if (!count) return 0;

    // First pick the monster actually under the on-screen reticle. Then check
    // whether the center arrow reaches that monster in its critical window.
    const Vec3 camera = vec(hunt_camera + 0x40);
    const Vec3 sight = sub(anchor, camera);
    const float length = root(dot(sight, sight));
    if (!(length > 0.01f)) return 0;
    const Vec3 ray = scale(sight, 12000.0f / length);
    const Hit target = first_hit(camera, ray, shapes, count);
    if (!target.enemy || blocked(camera, add(camera, scale(ray, target.fraction)), area)) return 0;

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

void type5_bow_reticle_draw(uintptr_t hunter)
{
    type5_bow_guide_hunter = 0;
    if (!ready || !hunter || !hunt_camera || u32(hunt_camera + CAMERA_HUNTER) != hunter ||
        forge_graphics_isMenuOpen() || ((unsigned (*)(void))game(GUIDE_SUPPRESSED))() ||
        !((Query)game(BOW_GUIDE_QUERY))(hunter)) return;
    Arrow arrow;
    Vec2 ndc;
    if (!read_arrow(hunter, &arrow)) return;
    const Vec3 anchor = flight_at(&arrow, 16);
    if (!project(anchor, &ndc)) return;
    const Viewport *vp = igGetMainViewport();
    void *draw = igGetForegroundDrawList_Nil();
    if (!draw || !vp || !(vp->size.x > 0 && vp->size.y > 0)) return;
    const float s = vp->size.y / 720.0f;
    const float aspect = f32(hunt_camera + 0x38);
    const float fitted_width = vp->size.y * aspect;
    const float width = fitted_width > 0 && fitted_width < vp->size.x ? fitted_width : vp->size.x;
    const float height = aspect > 0 && width / aspect < vp->size.y ? width / aspect : vp->size.y;
    const Vec2 c = {vp->pos.x + (vp->size.x + width*ndc.x)*0.5f,
                    vp->pos.y + (vp->size.y - height*ndc.y)*0.5f};
    const unsigned mode = classify(&arrow, anchor, u8(hunter + OBJECT_ZONE));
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
    type5_bow_guide_hunter = hunter;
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
    if (u32(prepare) != 0xe92d4ff0u || u32(prepare+4) != 0xe28db01cu ||
        u32(end) != 0xe59f0234u || u32(end+4) != 0xe59d700cu ||
        u32(camera) != 0xe92d4070u || u32(camera+4) != 0xed2d8b10u ||
        u32(guide) != 0xe3500001u || u32(guide+4) != 0xe3a04000u || u32(guide+8) != 0xe3a07000u)
        return false;
    forge_hook_create((void *)prepare, prepare_hit_shapes, (void **)&original_prepare_hit_shapes);
    forge_hook_create((void *)camera, update_quest_camera, (void **)&original_update_quest_camera);
    if (!original_prepare_hit_shapes || !original_update_quest_camera) return false;
    type5_bow_hurt_shapes_resume = end+8;
    type5_bow_guide_resume = guide+8;
    void *original = 0;
    forge_hook_create((void *)end, type5_bow_hurt_shapes_hook, &original);
    forge_hook_create((void *)guide, type5_bow_guide_hook, &original);
    ready = u32(end) == 0xe51ff004u && u32(guide) == 0xe51ff004u;
    return ready;
}
