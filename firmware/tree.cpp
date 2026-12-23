// ===========================================================================
// tree.cpp — the Christmas tree mode (see tree.h).
//
// Everything is a point. The tree is a cone of points in cylindrical
// coordinates (height h 0..1 from the floor, angle a, radius r), turned about
// its own axis each frame and projected with a slight look-down, so the near
// side sits a little lower than the far side and the floor ring reads as an
// ellipse. Depth only dims: there is no occlusion, and with additive light the
// dense middle of the tree glows on its own.
//
//   foliage   ~3000 green points, more of them low down (a cone has more
//             surface there), most near the surface so the silhouette is sharp
//   lights    two strings spiralling up, 110 bulbs each, twinkling
//   baubles   40 points of solid colour on the surface
//   star      on top, a bright core with four long rays and four short ones
//   snow      falling the whole height of the panel
//   glow      a faint pool of light on the floor under the tree
//   gifts     five wrapped boxes on the floor, solid, in front of the trunk
//   fireworks once the tree is up, rockets rise and burst in the sky either
//             side of it, in the theme's light colours
//
// Growing up: for the first GROW_T seconds the tree is squashed flat - a ring
// of light on the floor - and rises to full height as the points appear from
// the bottom up, the strings of lights winding up with them. The star comes on
// last.
// ===========================================================================
#include "tree.h"
#include "gfx.h"
#include "fastmath.h"

namespace {

// --- geometry (panel pixels) ---------------------------------------------
const float CX = 120.0f;       // the tree's axis
const float BASE_Y = 212.0f;   // the floor under it
const float TREE_H = 166.0f;   // floor to the tip
const float R0 = 72.0f;        // radius at the floor
const float TILT = 0.20f;      // look-down: screen y per unit of depth
const float SPIN_T = 12.0f;    // seconds a turn
const float GROW_T = 5.0f;     // seconds to grow up

// the S3 has the RAM for a denser tree; the C3's .bss cannot take it - with
// the fireworks and the snow it overflows DRAM, so the C3 gets fewer foliage
// points (3600 still reads as a dense tree)
#if defined(CONFIG_IDF_TARGET_ESP32S3)
const int N_FOL = 5600;
#else
const int N_FOL = 3600;
#endif
const int N_STR = 2, PER_STR = 110, N_LIT = N_STR * PER_STR;
const float TURNS = 4.5f;     // turns each string makes, floor to tip
const int N_BAU = 40;
const int N_SNOW = 70;
const int N_FW = 2, N_SPARK = 600;   // fireworks at once (one per side), most sparks in one

// 6 bytes a point, so ~3300 of them cost ~20KB of RAM: height and angle in
// 1/65536ths, radius as a fraction of the cone's radius at that height
struct Pt { uint16_t h, a; uint8_t rr, ci; };     // ci: colour index
Pt fol[N_FOL], lit[N_LIT], bau[N_BAU];
float litTw[N_LIT];                               // each bulb's twinkle phase
inline uint16_t q16(float v) { v = v < 0 ? 0 : (v > 1 ? 1 : v); return (uint16_t)(v * 65535.0f + 0.5f); }
inline uint16_t qAng(float rad) { return (uint16_t)((int32_t)(rad * (65536.0f / 6.2832f)) & 0xFFFF); }
inline float hOf(const Pt& p) { return p.h * (1.0f / 65535.0f); }
struct Flake { float x, y, vy, ph, b; };
Flake snow[N_SNOW];

// A firework: a rocket climbing to (bx, by), then a burst of sparks.
struct Spark { float x, y, vx, vy; };
struct Firework {
  uint8_t state;       // 0 idle, 1 climbing, 2 burst
  uint8_t ci, ci2;     // colours, from the theme's lights (ci2 == ci: one colour)
  float x, y, by, t;   // rocket position, burst height, seconds in this state
  float rad;           // how far the sparks fly out, px: 20-43, a new one each time
  uint16_t n;          // sparks in this one: more in a big one
  Spark sp[N_SPARK];
};
Firework fw[N_FW];
float fwNext = 0.5f;   // seconds until the next launch
uint32_t fwLaunches = 0;   // counted, for the tests
float fwLastX = 0.0f, fwLastY = 0.0f, fwLastR = 0.0f;   // the last one's aim and size, for the tests
float fwPrevX[2] = {-99, -99}, fwPrevY[2] = {-99, -99};   // last aim on each side
// slow: a 1 s climb, a burst that opens over ~1.5 s and hangs for 3.4 s
const float FW_CLIMB = 1.0f, FW_LIFE = 3.4f, FW_DRAG = 0.85f, FW_GRAV = 6.0f;
uint8_t fwSide = 0;    // the side the last one went up on

// Gifts: a box drawn face-on with a lid band, a darker side and a ribbon cross
// with a bow, bottom-aligned on the floor.
// pat: the wrapping paper - 0 plain, 1 dots, 2 diagonal stripes
struct Gift { int16_t x, y, w, h; uint8_t ci, pat; };
const Gift GIFTS[] = {                                // back to front
  { 15, 233, 26, 22, 0, 1 }, { 43, 235, 19, 14, 1, 2 },     // left
  { 182, 233, 25, 21, 2, 2 }, { 209, 235, 16, 12, 3, 1 },   // right
  { 124, 236, 17, 11, 4, 0 },                               // in front of the trunk
};
const int N_GIFT = sizeof(GIFTS) / sizeof(GIFTS[0]);

float tAll = 0.0f;     // seconds since treeStart(), drives the spin and twinkle
float tGrow = 0.0f;    // seconds of growing done
uint8_t theme = TT_MULTI;
bool autoOn = true;    // the theme moves on by itself
float autoT = 0.0f;    // seconds on the current theme
// Back to green, the tree is grown again: at the end of GOLD it sinks into the
// ground (no crossfade), the colours turn to MULTI there, and it grows out.
const float SHRINK_T = 1.5f;
bool shrinking = false;
bool giftsIn = false;  // the gifts came in with the first growth; they stay after
const float AUTO_HOLD = 15.0f, AUTO_FADE = 2.0f;   // the last 2 s fade to the next

struct RGB { float r, g, b; };
struct Theme {
  const char* name;
  RGB fol[3];          // foliage tints
  RGB lit[4];          // bulb colours, cycled along a string
  RGB bau;             // baubles
  RGB glow;            // floor pool
  RGB star;
  RGB box[5];          // gift wrapping
  RGB ribbon[5];
};
const Theme THEMES[TT_COUNT] = {
  { "MULTI",
    { {20, 120, 40}, {35, 150, 30}, {15, 95, 55} },
    { {255, 50, 40}, {70, 255, 90}, {70, 130, 255}, {255, 205, 60} },
    {235, 30, 45}, {50, 30, 70}, {255, 235, 170},
    { {200, 30, 40}, {40, 90, 200}, {30, 150, 60}, {130, 50, 170}, {220, 170, 40} },
    { {250, 210, 80}, {240, 240, 240}, {230, 40, 50}, {250, 210, 80}, {200, 30, 40} } },
  { "ICE",
    { {40, 150, 170}, {70, 185, 200}, {30, 120, 160} },
    { {235, 245, 255}, {130, 200, 255}, {200, 230, 255}, {150, 220, 255} },
    {190, 225, 255}, {30, 70, 130}, {240, 250, 255},
    { {220, 230, 245}, {70, 130, 210}, {150, 200, 235}, {40, 80, 160}, {190, 215, 240} },
    { {120, 180, 255}, {240, 248, 255}, {240, 248, 255}, {200, 230, 255}, {60, 110, 200} } },
  { "GOLD",
    { {120, 140, 25}, {150, 150, 30}, {95, 120, 20} },
    { {255, 200, 60}, {255, 130, 25}, {255, 230, 120}, {255, 90, 20} },
    {230, 60, 30}, {150, 75, 10}, {255, 225, 140},
    { {190, 30, 30}, {210, 150, 30}, {130, 60, 20}, {170, 40, 30}, {230, 190, 70} },
    { {250, 215, 90}, {150, 30, 25}, {250, 215, 90}, {250, 215, 90}, {150, 30, 25} } },
};

inline float frand() { return (float)esp_random() / 4294967296.0f; }
inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
inline float smooth(float v) { v = clamp01(v); return v * v * (3 - 2 * v); }

// additive, in 8-bit-per-channel units
inline void addPx(int x, int y, float r, float g, float b) {
  if ((unsigned)x >= (unsigned)FB_W || (unsigned)y >= (unsigned)FB_H) return;
  const int r5 = (int)(r * (31.0f / 255.0f) + 0.5f);
  const int g6 = (int)(g * (63.0f / 255.0f) + 0.5f);
  const int b5 = (int)(b * (31.0f / 255.0f) + 0.5f);
  if (r5 | g6 | b5) px_add(x, y, r5, g6, b5);
}

// a bulb: a soft disc about 7 px across, flat in the middle and falling off
// over its outer 2 px. Dim (far-side) bulbs only get the middle 5x5: nobody
// sees their rim, and it halves the cost of the strings.
const int BULB_R = 4;
float bulbW[2 * BULB_R + 1][2 * BULB_R + 1];
void bulbInit() {
  for (int j = -BULB_R; j <= BULB_R; j++)
    for (int i = -BULB_R; i <= BULB_R; i++) {
      const float d = sqrtf((float)(i * i + j * j));
      float w = d <= 2.0f ? 1.0f - 0.1f * d : 0.8f * (3.8f - d) / 1.8f;
      bulbW[j + BULB_R][i + BULB_R] = w > 0.0f ? w : 0.0f;
    }
}
inline void addBulb(int x, int y, const RGB& c, float k) {
  const int R = k < 0.3f ? 2 : BULB_R;
  for (int j = -R; j <= R; j++)
    for (int i = -R; i <= R; i++) {
      const float w = bulbW[j + BULB_R][i + BULB_R] * k;
      if (w > 0.01f) addPx(x + i, y + j, c.r * w, c.g * w, c.b * w);
    }
}

// the theme drawn this frame: a mix of two while the colours change over
inline RGB mixRGB(const RGB& a, const RGB& b, float f) {
  return { a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f };
}
void mixTheme(Theme& o, const Theme& a, const Theme& b, float f) {
  o.name = a.name;
  for (int i = 0; i < 3; i++) o.fol[i] = mixRGB(a.fol[i], b.fol[i], f);
  for (int i = 0; i < 4; i++) o.lit[i] = mixRGB(a.lit[i], b.lit[i], f);
  o.bau = mixRGB(a.bau, b.bau, f);
  o.glow = mixRGB(a.glow, b.glow, f);
  o.star = mixRGB(a.star, b.star, f);
  for (int i = 0; i < 5; i++) { o.box[i] = mixRGB(a.box[i], b.box[i], f); o.ribbon[i] = mixRGB(a.ribbon[i], b.ribbon[i], f); }
}

inline uint16_t col565(const RGB& c, float k) {
  const float r = c.r * k, g = c.g * k, b = c.b * k;
  return rgb565(r > 255 ? 255 : (int)r, g > 255 ? 255 : (int)g, b > 255 ? 255 : (int)b);
}

// One gift, solid; a: 0..32 fade-in. Seen from a little above and from the
// middle of the screen, so a box left of the trunk shows its top and its
// right-hand side, one on the right its top and its left-hand side. The light
// is the tree: the face towards it is the lit one.
inline void gpx(int x, int y, const RGB& c, float k, int a) { px_blend(x, y, col565(c, k), a); }

void drawGift(const Gift& G, const RGB& box, const RGB& rib, int a) {
  if (a <= 0) return;
  const bool leftOfTree = G.x + G.w / 2 < CX;
  const int sx = leftOfTree ? 1 : -1;               // the way the top and side lean
  const int d = G.w / 6 < 3 ? 3 : G.w / 6;          // depth of the top and the side
  const int top = G.y - G.h;                        // G.y is the floor
  const int lid = G.h / 5 < 3 ? 3 : G.h / 5;
  const int rw = G.w / 7 < 2 ? 2 : G.w / 7;         // ribbon width
  const int rx = G.x + (G.w - rw) / 2;              // ribbon, down the front
  const int ry = top + lid + (G.h - lid) / 2 - rw / 2;   // and across it
  const RGB pale = mixRGB(box, {255, 255, 255}, 0.45f);  // the paper's print

  // the shadow it casts on the floor, away from the tree
  for (int j = 0; j < 3; j++)
    for (int i = -1; i < G.w + d + 2; i++)
      px_blend(leftOfTree ? G.x - 2 - j + i : G.x - d - 1 + j + i, G.y + j, 0, a * (3 - j) / 6);

  // the side face: in shadow, leaning back by d
  const int sideX = leftOfTree ? G.x + G.w : G.x - 1;
  for (int i = 0; i < d; i++) {
    const int x = sideX + sx * i;
    for (int y = top - i; y < G.y - i; y++) {
      const bool onRib = (y + i >= ry && y + i < ry + rw);
      const bool lidRow = (y + i < top + lid);
      gpx(x, y, onRib ? rib : box, onRib ? 0.55f : (lidRow ? 0.62f : 0.48f - 0.012f * (y + i - top)), a);
    }
  }
  // the top face (the lid's top): lit, leaning back by d
  for (int j = 0; j < d; j++) {
    const int y = top - 1 - j, x0 = G.x + sx * (j + 1);
    for (int i = 0; i < G.w; i++) {
      // the ribbon crosses the top both ways
      const bool onRib = (i >= rx - G.x && i < rx - G.x + rw) || (j == d / 2);
      gpx(x0 + i, y, onRib ? rib : box, onRib ? 1.05f : 1.12f, a);
    }
  }
  // the front: lit from above, darkening to the floor; the paper's print on it
  for (int y = top; y < G.y; y++) {
    const float shade = (y < top + lid) ? 1.0f : 0.92f - 0.30f * (float)(y - top - lid) / (G.h - lid);
    for (int x = G.x; x < G.x + G.w; x++) {
      const int u = x - G.x, v = y - top;
      bool print = false;
      if (G.pat == 1) print = ((u + (v / 4) * 2) % 4 == 1) && (v % 4 == 1);
      else if (G.pat == 2) print = ((u + v) % 6) < 2;
      // lit side towards the tree, a touch darker away from it
      const float lr = 1.0f + 0.10f * (leftOfTree ? (float)u / G.w - 0.5f : 0.5f - (float)u / G.w);
      gpx(x, y, print ? pale : box, shade * lr * (print ? 0.9f : 1.0f), a);
    }
  }
  // the lid: one px wider each side, with a dark line under its lip
  for (int x = G.x - 1; x <= G.x + G.w; x++) {
    gpx(x, top, box, 1.18f, a);                     // the lit front edge
    gpx(x, top + lid, box, 0.45f, a);               // the lip's shadow
  }
  for (int y = top; y < top + lid; y++) { gpx(G.x - 1, y, box, 0.95f, a); gpx(G.x + G.w, y, box, 0.85f, a); }
  // the ribbon on the front, with a highlight down one edge
  for (int y = top; y < G.y; y++)
    for (int i = 0; i < rw; i++) gpx(rx + i, y, rib, i == 0 ? 1.25f : 0.95f, a);
  for (int x = G.x; x < G.x + G.w; x++)
    for (int i = 0; i < rw; i++) if (x < rx || x >= rx + rw) gpx(x, ry + i, rib, i == 0 ? 1.15f : 0.85f, a);
  // the bow, on top: two loops either side of the knot, and two tails
  const int bx = rx + rw / 2 + sx * (d / 2), by = top - 1 - d / 2;
  const int L = G.w / 5 < 3 ? 3 : G.w / 5;          // loop size
  for (int side = -1; side <= 1; side += 2)
    for (int j = -L / 2 - 1; j <= L / 2; j++)
      for (int i = 1; i <= L; i++) {
        // a loop: an ellipse leaning up and out, hollow in the middle
        const float fx = (i - L * 0.5f) / (L * 0.5f), fy = (j + 0.5f) / (L * 0.5f + 0.5f);
        const float r2 = fx * fx + fy * fy;
        if (r2 > 1.0f) continue;
        const float k = r2 > 0.35f ? (j < 0 ? 1.25f : 0.95f) : 0.6f;
        gpx(bx + side * i, by + j - i / 2, rib, k, a);
      }
  for (int t = 1; t <= L; t++) {                    // the tails, falling down the front
    gpx(bx - t / 2 - 1, by + t, rib, 0.9f, a);
    gpx(bx + t / 2 + 1, by + t, rib, 0.9f, a);
  }
  gpx(bx, by, rib, 1.3f, a); gpx(bx + 1, by, rib, 1.1f, a);   // the knot
  gpx(bx, by + 1, rib, 1.0f, a); gpx(bx + 1, by + 1, rib, 0.9f, a);
}

void launch(Firework& F, bool left) {
  F.state = 1; F.t = 0.0f;
  fwLaunches++;
  // anywhere in a wide patch of sky on that side, low or high, but never
  // within 30 px of where the last one on that side went off
  const int s = left ? 0 : 1;
  // big and small: the radius is anything from 20 to 43 px, and the sparks go
  // with it (~190 in the smallest, 600 in the biggest), so a small one is no
  // sparser than a big one
  F.rad = 20.0f + frand() * 23.0f;
  F.n = (uint16_t)(N_SPARK * powf(F.rad / 43.0f, 1.5f));
  if (F.n > N_SPARK) F.n = N_SPARK;
  float bestD = -1.0f, bx = left ? 40.0f : 200.0f, by = 80.0f;   // a safe spot if none fits
  for (int tries = 0; tries < 32 && bestD < 30.0f * 30.0f; tries++) {
    const float x = left ? 32.0f + frand() * 64.0f : 144.0f + frand() * 64.0f;
    const float y = 34.0f + frand() * 58.0f;
    // and never over the star (~17 px across its rays)
    const float sx = x - CX, sy = y - (BASE_Y - TREE_H - 5), keep = F.rad + 18.0f;
    if (sx * sx + sy * sy < keep * keep) continue;
    const float dx = x - fwPrevX[s], dy = y - fwPrevY[s], d = dx * dx + dy * dy;
    if (d > bestD) { bestD = d; bx = x; by = y; }     // keep the farthest
  }
  F.x = bx; F.by = by;
  fwPrevX[s] = F.x; fwPrevY[s] = F.by;
  F.y = 135.0f;
  fwLastX = F.x; fwLastY = F.by; fwLastR = F.rad;
  F.ci = (uint8_t)(esp_random() % 4);
  F.ci2 = (esp_random() % 3 == 0) ? (uint8_t)((F.ci + 1 + esp_random() % 3) % 4) : F.ci;
}

void burst(Firework& F) {
  F.state = 2; F.t = 0.0f;
  for (int i = 0; i < F.n; i++) {
    // random direction, and a speed that spreads the sparks evenly over the
    // disc they end up on (sqrt: as many per unit of area at the rim as at
    // the middle), so the burst is a full ball F.rad across its radius
    const float ang = frand() * 6.2832f;
    const float v = F.rad * FW_DRAG * sqrtf(frand());   // v / drag = how far out
    F.sp[i] = { F.x, F.by, v * fcos(ang), v * fsin(ang) };
  }
}

void resetSnow(Flake& f, bool anywhere) {
  f.x = frand() * FB_W;
  f.y = anywhere ? frand() * FB_H : -2.0f;
  f.vy = 6.0f + frand() * 9.0f;
  f.ph = frand() * 6.2832f;
  f.b = 50.0f + frand() * 90.0f;
}

// Where a point of the tree lands this frame. Returns false while it has not
// grown in yet. k: brightness from depth, 0.35 far .. 1 near.
struct Proj { int x, y; float k; };
bool project(const Pt& p, float yaw, float g, float squash, Proj& o) {
  const float h = hOf(p);
  if (h > g) return false;
  const float r = (1.0f - h) * R0 * (p.rr * (1.0f / 200.0f));
  const float ang = p.a * (6.2832f / 65536.0f) + yaw;
  const float x = r * fcos(ang), z = r * fsin(ang);        // z > 0: towards us
  o.x = (int)(CX + x + 0.5f);
  o.y = (int)(BASE_Y - h * TREE_H * squash + z * TILT + 0.5f);
  o.k = 0.35f + 0.65f * (z / R0 * 0.5f + 0.5f);
  return true;
}

}  // namespace

void treeInit() {
  for (int i = 0; i < N_FOL; i++) {
    Pt& p = fol[i];
    p.h = q16(1.0f - sqrtf(frand()));                   // density ~ (1 - h)
    p.a = (uint16_t)(esp_random() & 0xFFFF);
    // mostly near the surface, so the outline is crisp; some fill inside
    p.rr = (uint8_t)(200.0f * (0.62f + 0.38f * sqrtf(sqrtf(frand()))));
    p.ci = (uint8_t)(esp_random() % 3);
  }
  for (int s = 0; s < N_STR; s++)
    for (int j = 0; j < PER_STR; j++) {
      Pt& p = lit[s * PER_STR + j];
      const float h = 0.03f + 0.90f * (j + 0.5f) / PER_STR;
      p.h = q16(h);
      p.a = qAng(h * TURNS * 6.2832f + s * (6.2832f / N_STR));
      p.rr = 210;                                       // just outside the foliage
      litTw[s * PER_STR + j] = frand() * 6.2832f;
      p.ci = (uint8_t)((j + s) % 4);
    }
  for (int i = 0; i < N_BAU; i++) {
    Pt& p = bau[i];
    p.h = q16(0.06f + 0.80f * frand());
    p.a = (uint16_t)(esp_random() & 0xFFFF);
    p.rr = 196;
    p.ci = 0;
  }
  for (int i = 0; i < N_SNOW; i++) resetSnow(snow[i], true);
  bulbInit();
  treeStart();
}

void treeStart() {
  tAll = 0.0f; tGrow = 0.0f;
  shrinking = false; giftsIn = false;
  for (int i = 0; i < N_FW; i++) fw[i].state = 0;
  fwNext = 0.5f;
}

float treeGrowth() { return clamp01(tGrow / GROW_T); }

void treeStep(float dt) {
  tAll += dt;
  if (shrinking) {                       // sinking, on the way back to green
    tGrow -= dt * (GROW_T / SHRINK_T);
    if (tGrow <= 0.0f) { tGrow = 0.0f; shrinking = false; theme = TT_MULTI; autoT = 0.0f; }
  } else {
    if (autoOn && treeGrowth() >= 1.0f) {
      autoT += dt;
      if (autoT >= AUTO_HOLD) {
        autoT = 0.0f;
        const uint8_t next = (uint8_t)((theme + 1) % TT_COUNT);
        if (next == TT_MULTI) shrinking = true;   // grow it again in green
        else theme = next;
      }
    }
    tGrow += dt;
    if (tGrow >= GROW_T) { tGrow = GROW_T; giftsIn = true; }
  }
  // fireworks, once the tree is up
  if (treeGrowth() >= 1.0f) {
    fwNext -= dt;
    if (fwNext <= 0.0f) {
      // the other side from last time, or this side again if that one still
      // has a burst hanging there; none if both are busy (try again shortly)
      int side = -1;
      if (treeFwActive(fwSide ^ 1) == 0) side = fwSide ^ 1;
      else if (treeFwActive(fwSide) == 0) side = fwSide;
      Firework* F = nullptr;
      for (int i = 0; i < N_FW && side >= 0; i++)
        if (fw[i].state == 0) { F = &fw[i]; break; }
      if (F) {
        launch(*F, side == 0);
        fwSide = (uint8_t)side;
        fwNext = 2.0f + frand() * 1.6f;
      } else {
        fwNext = 0.3f;
      }
    }
  }
  const float drag = expf(-FW_DRAG * dt);
  for (int i = 0; i < N_FW; i++) {
    Firework& F = fw[i];
    if (F.state == 1) {
      F.t += dt;
      const float q = clamp01(F.t / FW_CLIMB);
      F.y = 135.0f + (F.by - 135.0f) * (1.0f - (1.0f - q) * (1.0f - q));   // slows as it tops out
      if (q >= 1.0f) burst(F);
    } else if (F.state == 2) {
      F.t += dt;
      for (int k = 0; k < F.n; k++) {
        Spark& p = F.sp[k];
        p.x += p.vx * dt; p.y += p.vy * dt;
        p.vx *= drag; p.vy = p.vy * drag + FW_GRAV * dt;
      }
      if (F.t >= FW_LIFE) F.state = 0;
    }
  }
  for (int i = 0; i < N_SNOW; i++) {
    Flake& f = snow[i];
    f.y += f.vy * dt;
    f.ph += dt * 1.3f;
    if (f.y > FB_H + 2) resetSnow(f, false);
  }
}

void treeSetTheme(uint8_t t) { theme = (t < TT_COUNT) ? t : TT_MULTI; autoT = 0.0f; shrinking = false; }
void treeSetAuto(bool on) {
  autoOn = on; autoT = 0.0f;
  if (!on && shrinking) { shrinking = false; }   // stop sinking; it grows back up
}
bool treeAuto() { return autoOn; }
int treeFwActive(int side) {
  int n = 0;
  for (int i = 0; i < N_FW; i++)
    if (fw[i].state && ((fw[i].x >= CX) == (side == 1))) n++;
  return n;
}
uint32_t treeFwLaunches() { return fwLaunches; }
void treeFwLastBurst(float& x, float& y, float& r) { x = fwLastX; y = fwLastY; r = fwLastR; }
uint8_t treeTheme() { return theme; }
const char* treeThemeName(uint8_t t) { return THEMES[t < TT_COUNT ? t : TT_MULTI].name; }

int treeThemeParse(const char* s) {
  if (!s) return -1;
  for (int t = 0; t < TT_COUNT; t++)
    if (!strcasecmp(s, THEMES[t].name)) return t;
  return -1;
}

void treeDraw() {
  memset(FB, 0, (size_t)FB_W * FB_H * sizeof(uint16_t));
  Theme T;
  {
    // the crossfade, except into MULTI: that one is the regrow instead
    const bool fade = autoOn && (theme + 1) % TT_COUNT != TT_MULTI;
    const float f = fade ? smooth((autoT - (AUTO_HOLD - AUTO_FADE)) / AUTO_FADE) : 0.0f;
    mixTheme(T, THEMES[theme], THEMES[(theme + 1) % TT_COUNT], f);
  }
  const float g = treeGrowth();
  // the tree rises out of a flat ring: squashed to 6% of its height at the
  // start, full height at the end; the points come in from the bottom up a
  // little ahead of it, so the ring is already lit when it starts to rise
  const float squash = 0.06f + 0.94f * smooth(g);
  const float reveal = fminf(1.0f, 0.08f + g * 1.05f);
  const float yaw = tAll * (6.2832f / SPIN_T);

  // snow, behind everything
  for (int i = 0; i < N_SNOW; i++) {
    const Flake& f = snow[i];
    const int x = (int)(f.x + 3.0f * fsin(f.ph) + 0.5f);
    addPx(x, (int)f.y, f.b, f.b, f.b * 1.05f);
  }

  // fireworks, in the sky behind the tree
  for (int i = 0; i < N_FW; i++) {
    const Firework& F = fw[i];
    const RGB& c = T.lit[F.ci];
    if (F.state == 1) {                              // the rocket and its trail
      for (int k = 0; k < 6; k++) {
        const float kk = 0.9f * (1.0f - k / 6.0f);
        addPx((int)F.x, (int)F.y + k * 2, 255 * kk, 230 * kk, 180 * kk);
      }
    } else if (F.state == 2) {
      const float life = 1.0f - F.t / FW_LIFE;
      // full for the first two thirds of its life, then fading out
      const float k0 = 1.7f * (life < 0.35f ? life / 0.35f : 1.0f) * (0.75f + 0.25f * life);
      if (F.t < 0.18f) {                             // the flash as it bursts
        const float fk = 1.0f - F.t / 0.18f;
        const int bx = (int)F.x, by = (int)F.by;
        for (int dy = -2; dy <= 2; dy++)
          for (int dx = -2; dx <= 2; dx++) {
            const float w = fk * (dx * dx + dy * dy <= 1 ? 1.0f : dx * dx + dy * dy <= 4 ? 0.45f : 0.15f);
            addPx(bx + dx, by + dy, 255 * w, 245 * w, 220 * w);
          }
      }
      const RGB& c2 = T.lit[F.ci2];
      for (int k = 0; k < F.n; k++) {
        const Spark& p = F.sp[k];
        const RGB& cc = (k & 1) ? c2 : c;
        const float fl = (k * 7 + (int)(F.t * 30)) % 5 == 0 ? 1.5f : 1.0f;   // a crackle
        const float kk = k0 * fl;
        const int x = (int)p.x, y = (int)p.y;
        if (y < 13 && (x < 13 || x >= FB_W - 13)) continue;   // keep the corners dark
        const float hr = cc.r * kk + 50 * kk, hg = cc.g * kk + 50 * kk, hb = cc.b * kk + 50 * kk;
        addPx(x, y, hr, hg, hb);                     // a fine spark: one bright px, no halo
        for (int j = 1; j <= 2; j++) {               // a short, faint tail back along its path
          const float tk = kk * (0.28f - 0.10f * j), back = 0.03f * j;
          addPx((int)(p.x - p.vx * back), (int)(p.y - p.vy * back), cc.r * tk, cc.g * tk, cc.b * tk);
        }
      }
    }
  }

  // the pool of light on the floor: a soft ellipse, faint, growing with the tree
  {
    const float gr = 0.4f + 0.6f * g;
    const float rx = R0 * 1.25f, ry = R0 * 1.25f * TILT * 1.6f;
    for (int y = (int)(BASE_Y - ry); y <= (int)(BASE_Y + ry); y++)
      for (int x = (int)(CX - rx); x <= (int)(CX + rx); x++) {
        const float dx = (x - CX) / rx, dy = (y - BASE_Y) / ry;
        const float q = 1.0f - (dx * dx + dy * dy);
        if (q <= 0) continue;
        const float k = q * q * 0.8f * gr;
        addPx(x, y, T.glow.r * k, T.glow.g * k, T.glow.b * k);
      }
  }

  Proj o;
  // foliage
  for (int i = 0; i < N_FOL; i++) {
    if (!project(fol[i], yaw, reveal, squash, o)) continue;
    const RGB& c = T.fol[fol[i].ci];
    const float k = o.k * 0.95f;
    addPx(o.x, o.y, c.r * k, c.g * k, c.b * k);
  }
  // baubles
  for (int i = 0; i < N_BAU; i++) {
    if (!project(bau[i], yaw, reveal, squash, o)) continue;
    const float k = o.k * 0.9f;
    addPx(o.x, o.y, T.bau.r * k, T.bau.g * k, T.bau.b * k);
    addPx(o.x + 1, o.y, T.bau.r * k * 0.7f, T.bau.g * k * 0.7f, T.bau.b * k * 0.7f);
    addPx(o.x, o.y + 1, T.bau.r * k * 0.7f, T.bau.g * k * 0.7f, T.bau.b * k * 0.7f);
    addPx(o.x + 1, o.y + 1, T.bau.r * k * 0.5f, T.bau.g * k * 0.5f, T.bau.b * k * 0.5f);
  }
  // strings of lights. Between neighbouring bulbs on the near side runs a
  // faint glowing wire, which is what makes them read as strings wound round
  // the tree rather than lights dotted over it.
  Proj prev; bool havePrev = false;
  for (int i = 0; i < N_LIT; i++) {
    if (i % PER_STR == 0) havePrev = false;             // a new string
    if (!project(lit[i], yaw, reveal, squash, o)) { havePrev = false; continue; }
    if (havePrev) {
      const float kw = fminf(o.k, prev.k);
      const float kd = (kw - 0.35f) / 0.65f;
      if (kd > 0.35f) {
        const RGB& wc = T.lit[lit[i].ci];
        const float kk = 0.22f * kd * kd;
        for (int q = 1; q < 4; q++) {
          const int wx = prev.x + (o.x - prev.x) * q / 4, wy = prev.y + (o.y - prev.y) * q / 4;
          addPx(wx, wy, wc.r * kk, wc.g * kk, wc.b * kk);
        }
      }
    }
    prev = o; havePrev = true;
    const float tw = 0.60f + 0.40f * fsin(tAll * 3.1f + litTw[i]);
    // the far side of a string is dimmed hard, so the near bands read as
    // strings wound round the front rather than a scatter of dots
    const float kd = (o.k - 0.35f) / 0.65f;
    const float kb = (0.10f + 1.9f * kd * kd) * tw;
    addBulb(o.x, o.y, T.lit[lit[i].ci], kb);
    if (kd > 0.6f) addPx(o.x, o.y, 90.0f * kb, 90.0f * kb, 90.0f * kb);   // hot centre on the near side
  }

  // the star, last, once the tree has grown in
  const float sk = smooth((g - 0.90f) / 0.10f);
  if (sk > 0.0f) {
    const int sx = (int)CX, sy = (int)(BASE_Y - TREE_H * squash) - 5;
    const float pulse = sk * (0.85f + 0.15f * fsin(tAll * 2.2f));
    const RGB& c = T.star;
    // a bold star: a round 7 px core, four long rays 3 px thick tapering to
    // a point, and four shorter diagonal rays 2 px thick
    for (int dy = -3; dy <= 3; dy++)
      for (int dx = -3; dx <= 3; dx++) {
        const int d2 = dx * dx + dy * dy;
        if (d2 > 10) continue;
        const float k = pulse * (d2 <= 5 ? 1.3f : d2 <= 10 ? 1.0f : 0.6f);
        addPx(sx + dx, sy + dy, c.r * k, c.g * k, c.b * k);
      }
    for (int dy = -1; dy <= 1; dy++)                    // white-hot middle
      for (int dx = -1; dx <= 1; dx++) {
        const float w = pulse * ((dx | dy) ? 0.45f : 1.0f);
        addPx(sx + dx, sy + dy, 255.0f * w, 255.0f * w, 255.0f * w);
      }
    for (int d = 3; d <= 16; d++) {                     // long rays
      const float t = (d - 3) / 13.0f;
      const float k = pulse * 1.4f * (1.0f - t * t);
      const float ks = (t < 0.7f) ? k * 0.8f * (1.0f - t / 0.7f) : 0.0f;    // the sides taper first
      addPx(sx + d, sy, c.r * k, c.g * k, c.b * k); addPx(sx - d, sy, c.r * k, c.g * k, c.b * k);
      addPx(sx, sy + d, c.r * k, c.g * k, c.b * k); addPx(sx, sy - d, c.r * k, c.g * k, c.b * k);
      if (ks > 0.0f) {
        addPx(sx + d, sy - 1, c.r * ks, c.g * ks, c.b * ks); addPx(sx + d, sy + 1, c.r * ks, c.g * ks, c.b * ks);
        addPx(sx - d, sy - 1, c.r * ks, c.g * ks, c.b * ks); addPx(sx - d, sy + 1, c.r * ks, c.g * ks, c.b * ks);
        addPx(sx - 1, sy + d, c.r * ks, c.g * ks, c.b * ks); addPx(sx + 1, sy + d, c.r * ks, c.g * ks, c.b * ks);
        addPx(sx - 1, sy - d, c.r * ks, c.g * ks, c.b * ks); addPx(sx + 1, sy - d, c.r * ks, c.g * ks, c.b * ks);
      }
    }
    for (int d = 2; d <= 8; d++) {                      // diagonal rays
      const float k = pulse * 1.0f * (1.0f - (d - 2) / 7.0f);
      for (int e = 0; e <= 1; e++) {
        addPx(sx + d, sy + d - e, c.r * k, c.g * k, c.b * k); addPx(sx - d, sy - d + e, c.r * k, c.g * k, c.b * k);
        addPx(sx + d, sy - d + e, c.r * k, c.g * k, c.b * k); addPx(sx - d, sy + d - e, c.r * k, c.g * k, c.b * k);
      }
    }
  }

  // gifts last: they stand in front of the tree's foot; in during the second
  // half of the growing
  const int ga = giftsIn ? 32 : (int)(32.0f * smooth((g - 0.5f) / 0.5f));
  for (int i = 0; i < N_GIFT; i++)
    drawGift(GIFTS[i], T.box[GIFTS[i].ci], T.ribbon[GIFTS[i].ci], ga);

  fbDirtyAll();
}
