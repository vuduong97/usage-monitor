// ClawdUi.cpp — the original firmware's compact (240 px) usage screen + the splash, drawn
// with ClawdDraw. Layout numbers are the original firmware's compute_layout() small
// breakpoint, resolved to absolute pixels (see ui.cpp in the original firmware repo).
#include "ClawdUi.h"
#include "ClawdAnim.h"
#include "ClawdDraw.h"
#include "ClawdRate.h"
#include "ClawdPack.h"
#include "DeskPack.h"
#include "StylePack.h"
#include "clawd_fonts.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

// ---- layout (240x240) --------------------------------------------------------
#define MARGIN      8
#define CONTENT_W   (CLAWD_W - 2 * MARGIN)          // 224
#define PAD_X       10
#define PAD_Y       6
#define PANEL1_Y    44
#define PANEL_H     74
#define PANEL_GAP   6
#define PANEL2_Y    (PANEL1_Y + PANEL_H + PANEL_GAP) // 124
#define BAR_DY      30
#define BAR_H       12
#define RESET_DY    46
#define TITLE_Y     4
#define TITLE_NUDGE 8
#define TITLE_X0    64          // right of the mascot window
#define STATUS_Y    (CLAWD_H - 10 - 19)              // mono_18, bottom-aligned at -10
#define MASCOT_X    6
#define MASCOT_Y    2
#define IDLE_CY     (PANEL1_Y + (CLAWD_H - PANEL1_Y) / 2 - 20)
#define IDLE_PX     96
#define IDLE_ADDR_Y (STATUS_Y - 24)                  // styrene_14 IP line above the status
#define FRAME_W     2           // alert border

#define ALERT_TIMEOUT_MS 120000UL
#define ANIM_MSG_MS      4000UL

#define DESK_TEXT_SHIFT  32        // a text line lifts the scene this far (feet kept, bubble tops lost)
#define DESK_TEXT_TOP    (CLAWD_H - DESK_TEXT_SHIFT)
#define DESK_SWITCH_WAIT_MS 2000UL // a new sequence waits at most this long for the pass end
#define DESK_STATS       128
#define STATE_TTL_MAX    3600

enum View : int8_t { VIEW_NONE = -1, VIEW_SPLASH, VIEW_IDLE, VIEW_USAGE, VIEW_DESK, VIEW_STYLE };

static ClawdSplash g_splash;
static ClawdMascot g_mascot;
static ClawdMini   g_mini;

static ClawdData g_data;
static bool      g_received = false;     // any ok payload since boot
static bool      g_lastOk = false;
static bool      g_usageOff = false;     // the app says: show no usage (src "off")
static bool      g_loginExpired = false; // the app says: no usage, the Claude login expired (why "login")
static uint32_t  g_lastDataMs = 0;
static uint32_t  g_firstDataMs = 0;
static int       g_rateGroup = 0;

static long      g_clockEpoch = 0;
static uint32_t  g_clockBaseMs = 0;
static int       g_clockFmt = 24;
static int       g_clockMin = -1;

static bool      g_alert = false;
static char      g_alertMsg[128];
static uint32_t  g_alertSince = 0;
static bool      g_frameOn = false;

// desk view (POST /api/state)
static bool      g_deskOn = false;
static uint32_t  g_deskUntil = 0, g_deskSince = 0;
static char      g_deskText[96] = "";
static bool      g_cdOn = false;
static uint32_t  g_cdEndMs = 0;
static int16_t   g_dim = -1;
static uint32_t  g_dimUntil = 0;
static bool      g_deskDirty = true;      // the text line came or went: full desk repaint

struct DeskSeq {
  char    names[CLAWD_SEQ_MAX][16];
  uint8_t n = 0;
  bool    repeat = false;
  char    vars[CLAWD_VAR_MAX][16];    // variants of names[0] (deskHasVars)
  uint8_t nv = 0;
};
static DeskSeq   g_deskWant;              // what the daemon asked for
static bool      g_deskSwitch = false;    // g_deskWant waits for the current pass to end
static bool      g_deskSwitchNow = false; // ... unless urgent
static uint32_t  g_deskSwitchSince = 0;

// Plays g_desk.seq. The panel holds the previous frame, so each step only
// draws the delta to the next one (DeskPack.h).
struct DeskPlayer {
  DeskSeq  seq;
  uint8_t  item = 0;
  int16_t  index = -1;          // -1: nothing (pack missing), -2: restart on the next service
  DeskAnim a;
  uint16_t frame = 0;           // frame on screen
  uint32_t due = 0;             // when the next frame is due
  bool     held = false;        // a one-shot reached its end and holds it
  int      shift = 0, limit = CLAWD_H;   // scene lift and the first row it may not touch
  uint8_t  passes = 0;          // passes of names[0] since it (re)started
  int8_t   var = -1;            // the variant on screen, -1: names[0]
  int8_t   lastVar = -1;        // the variant played last (not picked twice in a row)
};
static DeskPlayer g_desk;

static uint16_t  g_drawSamples[DESK_STATS];   // 1/10 ms
static uint16_t  g_lateSamples[DESK_STATS];
static uint16_t  g_statN = 0, g_statPos = 0;
static uint32_t  g_statTotal = 0;

static View      g_view = VIEW_NONE;
static bool      g_dirtyAll = true;

// The clock's IP, captioned while it waits for data: under the splash (auto
// screen) or above the idle screen's status line until the first payload since
// boot. The one way to reach a clock the desktop app cannot find.
static char      g_addr[24] = "";
static char      g_addrDrawn[24] = "";
static bool      g_dirtyPanels = true;
static bool      g_dirtyTitle = true;

// status line animation (the original firmware's whimsical spinner)
static uint32_t g_spinLast = 0, g_msgStart = 0;
static uint8_t  g_spinIdx = 0, g_spinPhase = 0, g_msgIdx = 0;
static char     g_statusDrawn[96] = "";

static const char* const SPINNER[] = {
    "\xC2\xB7", "\xE2\x9C\xBB", "\xE2\x9C\xBD", "\xE2\x9C\xB6", "\xE2\x9C\xB3", "\xE2\x9C\xA2",
};
#define SPINNER_COUNT 6
#define SPINNER_PHASES (2 * (SPINNER_COUNT - 1))
static const uint16_t SPINNER_MS[SPINNER_COUNT] = {260, 130, 130, 130, 130, 260};

// One NUL-separated blob in flash: ~1.3 KB that would otherwise be DRAM
// (string literals + a pointer table) on the ESP8266.
static const char MESSAGES[] PROGMEM =
    "Accomplishing\0Elucidating\0Perusing\0Actioning\0Enchanting\0Philosophising\0"
    "Actualizing\0Envisioning\0Pondering\0Baking\0Finagling\0Pontificating\0Booping\0"
    "Flibbertigibbeting\0Processing\0Brewing\0Forging\0Puttering\0Calculating\0Forming\0"
    "Puzzling\0Cerebrating\0Frolicking\0Reticulating\0Channelling\0Generating\0Ruminating\0"
    "Churning\0Germinating\0Scheming\0Clauding\0Hatching\0Schlepping\0Coalescing\0Herding\0"
    "Shimmying\0Cogitating\0Honking\0Shucking\0Combobulating\0Hustling\0Simmering\0"
    "Computing\0Ideating\0Smooshing\0Concocting\0Imagining\0Spelunking\0Conjuring\0"
    "Incubating\0Spinning\0Considering\0Inferring\0Stewing\0Contemplating\0Jiving\0Sussing\0"
    "Cooking\0Manifesting\0Synthesizing\0Crafting\0Marinating\0Thinking\0Creating\0"
    "Meandering\0Tinkering\0Crunching\0Moseying\0Transmuting\0Deciphering\0Mulling\0"
    "Unfurling\0Deliberating\0Mustering\0Unravelling\0Determining\0Musing\0Vibing\0"
    "Discombobulating\0Noodling\0Wandering\0Divining\0Percolating\0Whirring\0Doing\0"
    "Wibbling\0Effecting\0Wizarding\0Working\0Wrangling\0";
#define MESSAGE_COUNT 90

static uint16_t pctColor(float pct) {
  if (pct >= 80.0f) return CLAWD_RED;
  if (pct >= 50.0f) return CLAWD_AMBER;
  return CLAWD_GREEN;
}

static void formatReset(int mins, char* buf, size_t n) {
  if (mins < 0)         snprintf(buf, n, "---");
  else if (mins < 60)   snprintf(buf, n, "Resets in %dm", mins);
  else if (mins < 1440) snprintf(buf, n, "Resets in %dh %dm", mins / 60, mins % 60);
  else                  snprintf(buf, n, "Resets in %dd %dh", mins / 1440, (mins % 1440) / 60);
}

static void fillRect(int x, int y, int w, int h, uint16_t c) {
  ClawdSurface* s = clawdSurface();
  if (s && w > 0 && h > 0) s->fill(x, y, w, h, s->tint(c));
}

static bool dataFresh(uint32_t now) {
  return g_received && g_lastOk && (now - g_lastDataMs) < CLAWD_DATA_FRESH_MS;
}

// ---- usage panels --------------------------------------------------------------
// One panel: card, "%" line, pill, bar, reset line — composed and pushed as one.
static void drawPanel(int y, const char* pill, float barPct, uint16_t barColor,
                      const ClawdText* extra, int extraCount) {
  const int cx = MARGIN + PAD_X, cy = y + PAD_Y, cw = CONTENT_W - 2 * PAD_X;
  const ClawdFont& pf = CF_STYRENE_14;
  const int pillW = clawdTextWidth(pf, pill) + 16;
  const int pillH = pf.lineHeight + 4;
  const int pillX = cx + cw - pillW;
  const int pillY = cy + 1;
  if (barPct < 0) barPct = 0;
  if (barPct > 100) barPct = 100;
  const int fillW = (int)(cw * barPct / 100.0f + 0.5f);

  ClawdShape shapes[4];
  int n = 0;
  shapes[n++] = {MARGIN, (int16_t)y, CONTENT_W, PANEL_H, 8, CLAWD_PANEL};
  shapes[n++] = {(int16_t)pillX, (int16_t)pillY, (int16_t)pillW, (int16_t)pillH, 99, CLAWD_BAR_BG};
  shapes[n++] = {cx, (int16_t)(cy + BAR_DY), (int16_t)cw, BAR_H, 6, CLAWD_BAR_BG};
  if (fillW > 0) shapes[n++] = {cx, (int16_t)(cy + BAR_DY), (int16_t)fillW, BAR_H, 6, barColor};

  ClawdText texts[6];
  int t = 0;
  texts[t++] = {&pf, pill, (int16_t)(pillX + 8), (int16_t)(pillY + 2), CLAWD_TEXT};
  for (int i = 0; i < extraCount && t < 6; i++) texts[t++] = extra[i];
  clawdRender(MARGIN, y, CONTENT_W, PANEL_H, CLAWD_BG, shapes, n, texts, t);
}

// ---- style packs -------------------------------------------------------------------
// An installed style pack (StylePack.h) draws the whole usage screen, live or stale.
static uint32_t g_styleGen = 0;          // styleGeneration() the screen was set up for
static uint32_t g_styleSig = 0;          // what the last style paint showed
static uint32_t g_styleCheck = 0;        // last styleUpdate (they are throttled)

// Local wall-clock seconds now, 0 when the daemon sent no clock.
static long localEpoch(uint32_t now) {
  return g_clockEpoch > 0 ? g_clockEpoch + (long)((now - g_clockBaseMs) / 1000) : 0;
}

// Paint the style in full when what it says changed (or `force`), else step its animations.
static void styleService(uint32_t now, bool force) {
  if (force || g_dirtyPanels || now - g_styleCheck >= 500) {
    g_styleCheck = now;
    g_dirtyPanels = false;
    const uint32_t sig = styleUpdate(g_data, dataFresh(now), localEpoch(now), g_clockFmt);
    if (force || sig != g_styleSig) {
      g_styleSig = sig;
      stylePaint(now);
      return;
    }
  }
  styleAnimate(now);
}

// "Resets Fri 6:00 PM" ("Resets 6:00 PM" today): when a weekly window resets, from the
// wall-clock time the payload came with. Without one, "Resets in 2d 4h".
static void formatResetAt(const ClawdData& d, int mins, char* buf, size_t n) {
  if (mins < 0 || d.clockEpoch <= 0) { formatReset(mins, buf, n); return; }
  const long at = (d.clockEpoch + (long)mins * 60L + 30L) / 60L * 60L;   // to the nearest minute
  time_t t0 = (time_t)d.clockEpoch, t1 = (time_t)at;
  struct tm a, b;
  gmtime_r(&t0, &a);                 // the epoch is already local wall-clock time
  gmtime_r(&t1, &b);
  static const char DAYS[] = "SunMonTueWedThuFriSat";
  char hm[12];
  if (d.clockFmt == 12) snprintf(hm, sizeof(hm), "%d:%02d %s", b.tm_hour % 12 ? b.tm_hour % 12 : 12, b.tm_min, b.tm_hour < 12 ? "AM" : "PM");
  else snprintf(hm, sizeof(hm), "%02d:%02d", b.tm_hour, b.tm_min);
  if (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year) snprintf(buf, n, "Resets %s", hm);
  else snprintf(buf, n, "Resets %.3s %s", DAYS + 3 * (b.tm_wday % 7), hm);
}

// The weekly layout (lay "wk", no 5-hour window): "This week", then the model-scoped
// weekly limit ("Fable", up to its share of the week) or, without one, the week elapsed.
static void drawWeeklyPanels(const ClawdData& d) {
  const int cx = MARGIN + PAD_X, cw = CONTENT_W - 2 * PAD_X;
  char pct[16], reset[48], pct2[16], line[64];
  snprintf(pct, sizeof(pct), "%d%%", (int)(d.sessionPct + 0.5f));
  formatResetAt(d, d.sessionResetMin, reset, sizeof(reset));
  ClawdText ex[2] = {
      {&CF_STYRENE_24, pct, (int16_t)cx, (int16_t)(PANEL1_Y + PAD_Y), CLAWD_TEXT},
      {&CF_STYRENE_14, reset, (int16_t)cx, (int16_t)(PANEL1_Y + PAD_Y + RESET_DY), CLAWD_DIM},
  };
  drawPanel(PANEL1_Y, "This week", d.sessionPct, pctColor(d.sessionPct), ex, 2);

  const int y = PANEL2_Y + PAD_Y + RESET_DY;
  if (d.scoped) {
    snprintf(pct2, sizeof(pct2), "%d%%", (int)(d.scopedPct + 0.5f));
    formatResetAt(d, d.scopedResetMin, reset, sizeof(reset));
    if (d.scopedCap > 0) {
      // the longest that fits: share and reset, share and day/time, share alone
      snprintf(line, sizeof(line), "Up to %d%% - %s", d.scopedCap, reset);
      if (clawdTextWidth(CF_STYRENE_14, line) > cw)
        snprintf(line, sizeof(line), "Up to %d%% - %s", d.scopedCap, reset + 7);
      if (clawdTextWidth(CF_STYRENE_14, line) > cw)
        snprintf(line, sizeof(line), "Up to %d%% of the week", d.scopedCap);
    } else {
      snprintf(line, sizeof(line), "%s", reset);
    }
    ClawdText ex2[2] = {
        {&CF_STYRENE_24, pct2, (int16_t)cx, (int16_t)(PANEL2_Y + PAD_Y), CLAWD_TEXT},
        {&CF_STYRENE_14, line, (int16_t)cx, (int16_t)y, CLAWD_DIM},
    };
    drawPanel(PANEL2_Y, d.scopedLabel[0] ? d.scopedLabel : "Model", d.scopedPct, pctColor(d.scopedPct), ex2, 2);
    return;
  }
  // No model limit: how much of the week has gone, and the pace against it.
  const int sr = d.sessionResetMin;
  const float tp = sr < 0 ? 0.0f : (sr >= CLAWD_WEEK_MIN ? 0.0f : 100.0f * (CLAWD_WEEK_MIN - sr) / CLAWD_WEEK_MIN);
  const char* pace = "Under pace";
  uint16_t paceColor = CLAWD_GREEN;
  if (d.sessionPct > tp + 15.0f)      { pace = "Over pace"; paceColor = CLAWD_RED; }
  else if (d.sessionPct > tp - 15.0f) { pace = "On pace";   paceColor = CLAWD_AMBER; }
  const uint16_t barPace = (d.sessionPct <= tp) ? CLAWD_GREEN
                           : (d.sessionPct <= tp + 15.0f) ? CLAWD_AMBER : CLAWD_RED;
  snprintf(pct2, sizeof(pct2), "%d%%", (int)(tp + 0.5f));
  ClawdText ex2[2] = {
      {&CF_STYRENE_24, pct2, (int16_t)cx, (int16_t)(PANEL2_Y + PAD_Y), CLAWD_TEXT},
      {&CF_STYRENE_14, pace, (int16_t)cx, (int16_t)y, paceColor},
  };
  drawPanel(PANEL2_Y, "Week elapsed", tp, barPace, ex2, 2);
}

static void drawPanels() {
  const ClawdData& d = g_data;
  const int cx = MARGIN + PAD_X;
  char pct[16], reset[48], pct2[16], tail[24];
  const int s = (int)(d.sessionPct + 0.5f);
  if (d.weekly && !d.enterprise) { drawWeeklyPanels(d); return; }

  if (d.enterprise) {
    // Spending: big Tiempos number + small "%", budget caption.
    snprintf(pct, sizeof(pct), "%d", s);
    const int numW = clawdTextWidth(CF_TIEMPOS_34, pct);
    ClawdText ex[3] = {
        {&CF_TIEMPOS_34, pct, (int16_t)cx, (int16_t)(PANEL1_Y + PAD_Y), CLAWD_TEXT},
        {&CF_STYRENE_14, "%", (int16_t)(cx + numW + 4), (int16_t)(PANEL1_Y + PAD_Y + 12), CLAWD_TEXT},
        {&CF_STYRENE_14, "of your monthly budget", (int16_t)cx, (int16_t)(PANEL1_Y + PAD_Y + RESET_DY), CLAWD_DIM},
    };
    drawPanel(PANEL1_Y, "Spending", d.sessionPct, pctColor(d.sessionPct), ex, 3);

    // Period: time elapsed, pace-coloured bar, "<pace> - Resets <date>".
    const char* pace = "Under pace";
    uint16_t paceColor = CLAWD_GREEN;
    if (d.sessionPct > d.timePct + 15.0f)      { pace = "Over pace"; paceColor = CLAWD_RED; }
    else if (d.sessionPct > d.timePct - 15.0f) { pace = "On pace";   paceColor = CLAWD_AMBER; }
    const uint16_t barPace = (d.sessionPct <= d.timePct) ? CLAWD_GREEN
                             : (d.sessionPct <= d.timePct + 15.0f) ? CLAWD_AMBER : CLAWD_RED;
    snprintf(pct2, sizeof(pct2), "%d%%", d.timePct);
    snprintf(tail, sizeof(tail), "Resets %.11s", d.resetDate);
    const int y = PANEL2_Y + PAD_Y + RESET_DY;
    const int w1 = clawdTextWidth(CF_STYRENE_14, pace);
    const int w2 = clawdTextWidth(CF_STYRENE_14, " - ");
    ClawdText ex2[4] = {
        {&CF_STYRENE_24, pct2, (int16_t)cx, (int16_t)(PANEL2_Y + PAD_Y), CLAWD_TEXT},
        {&CF_STYRENE_14, pace, (int16_t)cx, (int16_t)y, paceColor},
        {&CF_STYRENE_14, " - ", (int16_t)(cx + w1), (int16_t)y, CLAWD_DIM},
        {&CF_STYRENE_14, tail, (int16_t)(cx + w1 + w2), (int16_t)y, CLAWD_TEXT},
    };
    drawPanel(PANEL2_Y, "Period", (float)d.timePct, barPace, ex2, 4);
    return;
  }

  snprintf(pct, sizeof(pct), "%d%%", s);
  formatReset(d.sessionResetMin, reset, sizeof(reset));
  ClawdText ex[2] = {
      {&CF_STYRENE_24, pct, (int16_t)cx, (int16_t)(PANEL1_Y + PAD_Y), CLAWD_TEXT},
      {&CF_STYRENE_14, reset, (int16_t)cx, (int16_t)(PANEL1_Y + PAD_Y + RESET_DY), CLAWD_DIM},
  };
  const bool codex = strcmp(d.source, "codex") == 0;     // Claude's cards keep their names
  drawPanel(PANEL1_Y, codex ? "Codex 5h" : "Current", d.sessionPct, pctColor(d.sessionPct), ex, 2);

  const int w = (int)(d.weeklyPct + 0.5f);
  snprintf(pct2, sizeof(pct2), "%d%%", w);
  formatReset(d.weeklyResetMin, reset, sizeof(reset));
  ClawdText ex2[2] = {
      {&CF_STYRENE_24, pct2, (int16_t)cx, (int16_t)(PANEL2_Y + PAD_Y), CLAWD_TEXT},
      {&CF_STYRENE_14, reset, (int16_t)cx, (int16_t)(PANEL2_Y + PAD_Y + RESET_DY), CLAWD_DIM},
  };
  drawPanel(PANEL2_Y, codex ? "Codex week" : "Weekly", d.weeklyPct, pctColor(d.weeklyPct), ex2, 2);
}

// ---- title / clock -----------------------------------------------------------------
static void titleText(uint32_t now, char* out, size_t n, int* minute) {
  *minute = -1;
  if (g_clockEpoch <= 0) { snprintf(out, n, "Usage"); return; }
  time_t cur = (time_t)(g_clockEpoch + (long)((now - g_clockBaseMs) / 1000));
  struct tm tmv;
  gmtime_r(&cur, &tmv);       // the epoch is already local wall-clock time
  *minute = tmv.tm_hour * 60 + tmv.tm_min;
  if (g_clockFmt == 12) {
    int h = tmv.tm_hour % 12;
    if (h == 0) h = 12;
    snprintf(out, n, "%d:%02d %s", h, tmv.tm_min, tmv.tm_hour < 12 ? "AM" : "PM");
  } else {
    snprintf(out, n, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  }
}

static void drawTitle(uint32_t now) {
  char buf[16];
  titleText(now, buf, sizeof(buf), &g_clockMin);
  const ClawdFont& f = CF_TIEMPOS_34;
  int x = CLAWD_W / 2 + TITLE_NUDGE - clawdTextWidth(f, buf) / 2;
  if (x < TITLE_X0) x = TITLE_X0;
  ClawdText t = {&f, buf, (int16_t)x, TITLE_Y, CLAWD_TEXT};
  clawdRender(TITLE_X0, FRAME_W, CLAWD_W - TITLE_X0 - FRAME_W, PANEL1_Y - FRAME_W,
              CLAWD_BG, nullptr, 0, &t, 1);
}

// ---- status line -------------------------------------------------------------------
static void drawStatus(const char* text, bool marquee, uint32_t now, uint32_t since) {
  const ClawdFont& f = CF_MONO_18;
  const int tw = clawdTextWidth(f, text);
  ClawdText runs[2];
  int n = 0;
  if (!marquee || tw <= CONTENT_W) {
    runs[n++] = {&f, text, (int16_t)(CLAWD_W / 2 - tw / 2), STATUS_Y, CLAWD_ACCENT};
  } else {
    const int gap = 48, period = tw + gap;
    const int off = (int)((now - since) * 40 / 1000 % (uint32_t)period);   // 40 px/s
    runs[n++] = {&f, text, (int16_t)(MARGIN - off), STATUS_Y, CLAWD_ACCENT};
    runs[n++] = {&f, text, (int16_t)(MARGIN - off + period), STATUS_Y, CLAWD_ACCENT};
  }
  clawdRender(MARGIN, STATUS_Y, CONTENT_W, f.lineHeight, CLAWD_BG, nullptr, 0, runs, n);
}

static void tickStatus(uint32_t now, bool force) {
  if (g_alert) {
    static uint32_t last = 0;
    if (!force && now - last < 50) return;
    last = now;
    drawStatus(g_alertMsg, true, now, g_alertSince);
    g_statusDrawn[0] = 0;
    return;
  }
  if (now - g_msgStart >= ANIM_MSG_MS) {
    g_msgIdx = (g_msgIdx + 1) % MESSAGE_COUNT;
    g_msgStart = now;
  }
  if (!force && now - g_spinLast < SPINNER_MS[g_spinIdx]) return;
  if (!force) {
    g_spinLast = now;
    g_spinPhase = (g_spinPhase + 1) % SPINNER_PHASES;
    g_spinIdx = (g_spinPhase < SPINNER_COUNT) ? g_spinPhase : (SPINNER_PHASES - g_spinPhase);
  }
  const char* word;
  const char* tail = "\xE2\x80\xA6";       // "...": still working on it
  if (g_loginExpired)                  { word = "Login expired"; tail = ""; }
  else if (!g_received)                word = "Waiting";
  else if (!dataFresh(now) && !g_usageOff) word = (g_msgIdx & 1) ? "No data" : "Listening";
  else if (now - g_firstDataMs < 5000) word = "Connected";
  else {
    const char* p = MESSAGES;
    for (int i = 0; i < g_msgIdx; i++) while (pgm_read_byte(p++)) {}
    static char msg[24];
    size_t n = 0;
    for (char c; n < sizeof(msg) - 1 && (c = (char)pgm_read_byte(p + n)); n++) msg[n] = c;
    msg[n] = 0;
    word = msg;
  }
  char buf[96];
  snprintf(buf, sizeof(buf), "%s %s%s", SPINNER[g_spinIdx], word, tail);
  if (!force && strcmp(buf, g_statusDrawn) == 0) return;
  strcpy(g_statusDrawn, buf);
  drawStatus(buf, false, now, now);
}

// ---- desk view (full-screen clawd-on-desk animation) --------------------------------
static bool deskLive(uint32_t now) { return g_deskOn && (int32_t)(g_deskUntil - now) > 0; }

static void deskSpan(void*, int x, int y, int len, const uint8_t* idx) {
  const DeskAnim& a = g_desk.a;
  const int sy = a.y + y - g_desk.shift;
  if (sy < 0 || sy >= g_desk.limit) return;
  uint16_t* line = clawdScratch();
  for (int i = 0; i < len; i++) line[i] = a.palette[idx[i] & 0x0F];
  clawdSurface()->span(a.x + x, sy, len, line);
}

static void deskStat(uint32_t drawUs, uint32_t lateUs) {
  g_drawSamples[g_statPos] = (uint16_t)(drawUs / 100 > 65535 ? 65535 : drawUs / 100);
  g_lateSamples[g_statPos] = (uint16_t)(lateUs / 100 > 65535 ? 65535 : lateUs / 100);
  g_statPos = (uint16_t)((g_statPos + 1) % DESK_STATS);
  if (g_statN < DESK_STATS) g_statN++;
  g_statTotal++;
}

// Apply delta `d` of the current animation to the panel.
static bool deskDraw(uint16_t d, bool full = false) {
  if (g_desk.index < 0) return false;
  if (!deskPackDraw(g_desk.a, d, deskSpan, nullptr, full)) {
    g_desk.index = -1;               // pack gone or corrupt: stop drawing from it
    return false;
  }
  return true;
}

// A screen rectangle [x0,x1) x [y0,y1); empty when x1 <= x0 or y1 <= y0.
struct DeskRect { int x0, y0, x1, y1; };
static const DeskRect DESK_NONE = {0, 0, 0, 0};

// The current animation's crop on screen (the part it may touch), or empty.
static DeskRect deskCrop() {
  if (g_desk.index < 0) return DESK_NONE;
  const DeskAnim& a = g_desk.a;
  DeskRect r = {a.x, a.y - g_desk.shift, a.x + a.w, a.y - g_desk.shift + a.h};
  if (r.y0 < 0) r.y0 = 0;
  if (r.y1 > g_desk.limit) r.y1 = g_desk.limit;
  return r;
}

static void fillDeskRect(int x0, int y0, int x1, int y1) {
  if (x1 > x0 && y1 > y0) fillRect(x0, y0, x1 - x0, y1 - y0, CLAWD_BG);
}

// Black out `r` except where it overlaps `keep` (up to four bands).
static void deskClearExcept(const DeskRect& r, const DeskRect& keep) {
  const int ix0 = r.x0 > keep.x0 ? r.x0 : keep.x0, ix1 = r.x1 < keep.x1 ? r.x1 : keep.x1;
  const int iy0 = r.y0 > keep.y0 ? r.y0 : keep.y0, iy1 = r.y1 < keep.y1 ? r.y1 : keep.y1;
  if (ix1 <= ix0 || iy1 <= iy0) { fillDeskRect(r.x0, r.y0, r.x1, r.y1); return; }
  fillDeskRect(r.x0, r.y0, r.x1, iy0);       // above
  fillDeskRect(r.x0, iy1, r.x1, r.y1);       // below
  fillDeskRect(r.x0, iy0, ix0, iy1);         // left
  fillDeskRect(ix1, iy0, r.x1, iy1);         // right
}

// Start item g_desk.item of g_desk.seq from its first frame. `old` is the
// screen area that may still show something (the previous crop, or the whole
// scene); empty when it is already black. Frame 0 is painted in full over the
// old picture and only the part of `old` outside the new crop is blacked out,
// so a switch never flashes black (the panel has no framebuffer to hide it).
static void deskStartItem(uint32_t now, const DeskRect& old) {
  int idx = deskPackFind(g_desk.var >= 0 ? g_desk.seq.vars[g_desk.var] : g_desk.seq.names[g_desk.item]);
  if (idx < 0 && deskPackCount() > 0) idx = 0;        // unknown name: still show Clawd
  g_desk.index = (idx >= 0 && deskPackAnim(idx, g_desk.a)) ? (int16_t)idx : (int16_t)-1;
  g_desk.frame = 0;
  g_desk.held = false;
  const bool dirty = old.x1 > old.x0 && old.y1 > old.y0;
  if (dirty) deskClearExcept(old, deskCrop());
  const uint32_t t0 = clawdMicros();
  if (!deskDraw(0, dirty)) return;
  deskStat(clawdMicros() - t0, 0);
  g_desk.due = now + deskPackHold(g_desk.a, 0);
}

// Take over g_deskWant from its first item.
static void deskAdopt(uint32_t now, const DeskRect& old) {
  g_desk.seq = g_deskWant;
  g_desk.item = 0;
  g_desk.passes = 0;
  g_desk.var = -1;
  g_deskSwitch = g_deskSwitchNow = false;
  deskStartItem(now, old);
}

// Variants only mix into a single looping animation.
static bool deskHasVars(const DeskSeq& q) { return q.nv && q.n == 1 && !q.repeat; }

// A variant index at random, never the last one when there is a choice.
static int8_t deskPickVar(uint8_t nv, int8_t last) {
  if (nv < 2 || last < 0 || last >= nv) return (int8_t)clawdRandom(nv);
  const int8_t r = (int8_t)clawdRandom(nv - 1u);
  return r < last ? r : (int8_t)(r + 1);
}

// One step past the last frame: next item, a variant and back, loop back, or hold.
static void deskPassEnd(uint32_t now, uint32_t late) {
  if (g_deskSwitch) { deskAdopt(now, deskCrop()); return; }
  const DeskSeq& q = g_desk.seq;
  if (deskHasVars(q)) {
    if (g_desk.var >= 0) {                     // a variant's one pass: back to the animation
      g_desk.var = -1;
      g_desk.passes = 0;
      deskStartItem(now, deskCrop());
      return;
    }
    if (++g_desk.passes >= CLAWD_VAR_EVERY) {
      g_desk.var = g_desk.lastVar = deskPickVar(q.nv, g_desk.lastVar);
      deskStartItem(now, deskCrop());
      return;
    }
  }
  if (g_desk.item + 1 < q.n || (q.repeat && q.n > 1)) {
    const DeskRect old = deskCrop();
    g_desk.item = (uint8_t)((g_desk.item + 1) % q.n);
    deskStartItem(now, old);
    return;
  }
  if (g_desk.a.flags & DESK_FLAG_ONCE) { g_desk.held = true; return; }
  const uint32_t t0 = clawdMicros();
  if (!deskDraw(g_desk.a.frameCount)) return;          // the wrap delta
  deskStat(clawdMicros() - t0, late);
  g_desk.frame = g_desk.a.loopStart;
  g_desk.due += deskPackHold(g_desk.a, g_desk.frame);
}

static void deskStep(uint32_t now) {
  if (g_desk.index < 0) return;
  if (g_deskSwitch && (g_deskSwitchNow || g_desk.held || now - g_deskSwitchSince >= DESK_SWITCH_WAIT_MS)) {
    deskAdopt(now, deskCrop());
    return;
  }
  if (g_desk.held || (int32_t)(now - g_desk.due) < 0) return;
  const uint32_t late = (now - g_desk.due) * 1000UL;
  if (g_desk.frame + 1u >= g_desk.a.frameCount) {
    deskPassEnd(now, late);
  } else {
    const uint32_t t0 = clawdMicros();
    if (!deskDraw(g_desk.frame + 1)) return;
    deskStat(clawdMicros() - t0, late);
    g_desk.frame++;
    g_desk.due += deskPackHold(g_desk.a, g_desk.frame);
  }
  // Far behind (a long web request, a repaint): drop the debt instead of racing.
  if ((int32_t)(now - g_desk.due) > 250) g_desk.due = now;
}

static void deskLine(uint32_t now, char* out, size_t n) {
  out[0] = 0;
  if (g_cdOn) {
    int32_t left = (int32_t)(g_cdEndMs - now);
    if (left < 0) left = 0;
    const int s = (int)((left + 999) / 1000);
    snprintf(out, n, "%s%s%02d:%02d", g_deskText, g_deskText[0] ? " " : "", s / 60, s % 60);
  } else {
    snprintf(out, n, "%s", g_deskText);
  }
}

static bool deskHasLine() { return g_deskText[0] || g_cdOn; }

enum DeskRestart : uint8_t { DESK_STEP, DESK_ON_BLACK, DESK_IN_PLACE };

// DESK_ON_BLACK: the screen was just cleared; DESK_IN_PLACE: the desk is still
// on screen (new sequence, or the text line came or went). Both restart the
// sequence from its first frame; in place it is painted over the old scene.
static void deskTick(uint32_t now, DeskRestart restart) {
  const bool force = restart != DESK_STEP;
  if (force) {
    g_desk.shift = deskHasLine() ? DESK_TEXT_SHIFT : 0;
    g_desk.limit = deskHasLine() ? DESK_TEXT_TOP : CLAWD_H;
    if (restart == DESK_IN_PLACE) {
      // the line band is redrawn by drawStatus below; the scene above it in place
      if (deskHasLine()) fillDeskRect(0, g_desk.limit, CLAWD_W, CLAWD_H);
      deskAdopt(now, DeskRect{0, 0, CLAWD_W, g_desk.limit});
      if (g_desk.index < 0) fillDeskRect(0, 0, CLAWD_W, CLAWD_H);
    } else {
      deskAdopt(now, DESK_NONE);
    }
    if (g_desk.index < 0) {
      static const char* const msg = "desk.pak missing";
      ClawdText t = {&CF_STYRENE_14, msg,
                     (int16_t)(CLAWD_W / 2 - clawdTextWidth(CF_STYRENE_14, msg) / 2),
                     (int16_t)(CLAWD_H / 2 - 8), CLAWD_DIM};
      clawdRender(0, CLAWD_H / 2 - 8, CLAWD_W, 20, CLAWD_BG, nullptr, 0, &t, 1);
    }
  } else {
    deskStep(now);
  }
  char line[112];
  deskLine(now, line, sizeof(line));
  if (!line[0]) return;
  const bool marquee = clawdTextWidth(CF_MONO_18, line) > CONTENT_W;
  static uint32_t last = 0;
  if (marquee) {
    if (!force && now - last < 50) return;
    last = now;
  } else if (!force && strcmp(line, g_statusDrawn) == 0) {
    return;
  }
  strncpy(g_statusDrawn, line, sizeof(g_statusDrawn) - 1);
  g_statusDrawn[sizeof(g_statusDrawn) - 1] = 0;
  drawStatus(line, marquee, now, g_deskSince);
}

// ---- alert frame -------------------------------------------------------------------
static void drawFrame(bool on) {
  const uint16_t c = on ? CLAWD_ACCENT : CLAWD_BG;
  fillRect(0, 0, CLAWD_W, FRAME_W, c);
  fillRect(0, CLAWD_H - FRAME_W, CLAWD_W, FRAME_W, c);
  fillRect(0, FRAME_W, FRAME_W, CLAWD_H - 2 * FRAME_W, c);
  fillRect(CLAWD_W - FRAME_W, FRAME_W, FRAME_W, CLAWD_H - 2 * FRAME_W, c);
  g_frameOn = on;
}

static void endAlert() {
  if (!g_alert) return;
  g_alert = false;
  g_mascot.setAttention(false);
  if (g_view != VIEW_SPLASH && g_view != VIEW_DESK) {
    drawFrame(false);
    g_statusDrawn[0] = 0;
  }
}

// ---- public ----------------------------------------------------------------------
void clawdUiBegin() {
  memset(&g_data, 0, sizeof(g_data));
  g_data.sessionResetMin = g_data.weeklyResetMin = -1;
  clawdPackOpen();
  deskPackOpen();
  g_desk.index = -1;
  g_deskSwitch = false;
  g_deskDirty = true;
  g_splash.begin();
  g_mascot.begin(MASCOT_X, MASCOT_Y);
  static const ClawdFont* const BUILTIN_FONTS[] = {&CF_STYRENE_14, &CF_STYRENE_24, &CF_MONO_18, &CF_TIEMPOS_34};
  styleSetBuiltinFonts(BUILTIN_FONTS, 4);   // the ids style packs use for linked fonts
  g_mini.begin("cloud", CLAWD_W / 2, IDLE_CY, IDLE_PX);
  g_view = VIEW_NONE;
  g_dirtyAll = true;
}

void clawdUiInvalidate() {
  g_view = VIEW_NONE;
  g_dirtyAll = true;
}

void clawdUiSetAddress(const char* ip) {
  if (!ip) ip = "";
  strncpy(g_addr, ip, sizeof(g_addr) - 1);
  g_addr[sizeof(g_addr) - 1] = 0;
}

// The splash's bottom band (it never paints there while the band is on).
static void drawAddrBand() {
  const ClawdFont& f = CF_STYRENE_14;
  const int y = CLAWD_H - CLAWD_SPLASH_BAND_PX;
  ClawdText t = {&f, g_addr, (int16_t)(CLAWD_W / 2 - clawdTextWidth(f, g_addr) / 2),
                 (int16_t)(y + (CLAWD_SPLASH_BAND_PX - f.lineHeight) / 2), CLAWD_DIM};
  clawdRender(0, y, CLAWD_W, CLAWD_SPLASH_BAND_PX, CLAWD_BG, nullptr, 0, &t, g_addr[0] ? 1 : 0);
  strcpy(g_addrDrawn, g_addr);
}

// The idle screen's IP line (between the cloud and the status), until the
// first payload; then it is cleared for good.
static void drawIdleAddr() {
  const ClawdFont& f = CF_STYRENE_14;
  const char* ip = g_received ? "" : g_addr;
  ClawdText t = {&f, ip, (int16_t)(CLAWD_W / 2 - clawdTextWidth(f, ip) / 2), IDLE_ADDR_Y, CLAWD_DIM};
  clawdRender(MARGIN, IDLE_ADDR_Y, CONTENT_W, f.lineHeight, CLAWD_BG, nullptr, 0, &t, ip[0] ? 1 : 0);
  strcpy(g_addrDrawn, ip);
}

// The wall clock the app sends with every payload (t / tf).
static void setClock(const ClawdData& d) {
  if (d.clockEpoch > 0) {
    g_clockEpoch = d.clockEpoch;
    g_clockBaseMs = clawdNow();
    g_clockFmt = d.clockFmt == 12 ? 12 : 24;
    g_dirtyTitle = true;
  } else if (g_clockEpoch) {
    g_clockEpoch = 0;
    g_dirtyTitle = true;
  }
}

void clawdUiPayload(const ClawdData& d) {
  const uint32_t now = clawdNow();
  g_lastOk = d.ok;
  if (d.alertClear) endAlert();
  if (d.alertMsg[0]) {
    const bool wasOn = g_alert;
    strncpy(g_alertMsg, d.alertMsg, sizeof(g_alertMsg) - 1);
    g_alertMsg[sizeof(g_alertMsg) - 1] = 0;
    g_alert = true;
    g_alertSince = now;
    g_mascot.setAttention(true);
    if (!wasOn) g_statusDrawn[0] = 0;
  }
  const bool off = !d.ok && strcmp(d.source, "off") == 0;
  if (off != g_usageOff) {
    g_usageOff = off;
    g_dirtyAll = true;
  }
  const bool login = !d.ok && !off && strcmp(d.why, "login") == 0;
  if (login != g_loginExpired) {
    g_loginExpired = login;
    g_dirtyAll = true;
    g_statusDrawn[0] = 0;
  }
  if (login) {           // the classic screen says why, not "No data"; the time keeps running
    if (d.clockEpoch > 0) setClock(d);
    return;
  }
  if (off) {             // no usage on purpose: the time and Clawd, no "No data"
    g_received = true;
    setClock(d);
    return;
  }
  if (!d.ok) return;     // "no data" beat: keep the last numbers, go idle when stale

  g_data = d;
  if (!g_received) g_firstDataMs = now;
  g_received = true;
  g_lastDataMs = now;
  setClock(d);
  // The rate thresholds are for a 5-hour window: a week fills 33.6x slower, so its percent
  // is scaled to the same pace (1 % of a week in 5 minutes is heavy use).
  if (!d.enterprise)
    clawdRateSample(d.weekly ? d.sessionPct * ((float)CLAWD_WEEK_MIN / CLAWD_SESSION_MIN) : d.sessionPct);
  const int g = clawdRateGroup();
  if (g != g_rateGroup) {
    g_rateGroup = g;
    g_splash.repickForRate();
  }
  g_dirtyPanels = true;
}

static bool deskSeqEqual(const DeskSeq& a, const DeskSeq& b) {
  if (a.n != b.n || a.repeat != b.repeat || a.nv != b.nv) return false;
  for (uint8_t i = 0; i < a.n; i++)
    if (strcmp(a.names[i], b.names[i]) != 0) return false;
  for (uint8_t i = 0; i < a.nv; i++)
    if (strcmp(a.vars[i], b.vars[i]) != 0) return false;
  return true;
}

void clawdUiState(const ClawdState& s) {
  const uint32_t now = clawdNow();
  const uint32_t ttl = (uint32_t)(s.ttlSec == 0 ? 60 : (s.ttlSec > STATE_TTL_MAX ? STATE_TTL_MAX : s.ttlSec)) * 1000UL;
  g_dim = (s.dim >= 0 && s.dim <= 100) ? s.dim : -1;
  g_dimUntil = now + ttl;
  if (!s.animCount || !s.anim[0][0]) { g_deskOn = false; return; }
  DeskSeq want;
  for (uint8_t i = 0; i < s.animCount && i < CLAWD_SEQ_MAX; i++) {
    strncpy(want.names[i], s.anim[i], sizeof(want.names[i]) - 1);
    want.names[i][sizeof(want.names[i]) - 1] = 0;
    want.n = (uint8_t)(i + 1);
  }
  want.repeat = s.repeat;
  for (uint8_t i = 0; i < s.varCount && i < CLAWD_VAR_MAX; i++) {
    strncpy(want.vars[i], s.var[i], sizeof(want.vars[i]) - 1);
    want.vars[i][sizeof(want.vars[i]) - 1] = 0;
    want.nv = (uint8_t)(i + 1);
  }
  const bool wasLive = deskLive(now);
  if (!wasLive || g_desk.index < 0) {
    g_deskWant = want;
    g_desk.index = -2;                           // (re)start on the next service
  } else if (!deskSeqEqual(want, g_deskWant)) {
    g_deskWant = want;
    g_deskSwitch = true;                         // at the end of the current pass
    g_deskSwitchNow = s.urgent;
    g_deskSwitchSince = now;
  } else if (g_deskSwitch && s.urgent) {
    g_deskSwitchNow = true;
  }
  const bool cd = s.countdownSec > 0;
  const bool hadLine = deskHasLine();
  if (strcmp(s.text, g_deskText) != 0) {
    strncpy(g_deskText, s.text, sizeof(g_deskText) - 1);
    g_deskText[sizeof(g_deskText) - 1] = 0;
    g_deskSince = now;                           // restart the marquee
  }
  g_cdOn = cd;
  // Only a line that appears or goes moves the scene: that needs a repaint.
  // A changed line is just redrawn by deskTick.
  if (deskHasLine() != hadLine) g_deskDirty = true;
  if (cd) g_cdEndMs = now + (uint32_t)s.countdownSec * 1000UL;
  g_deskOn = true;
  g_deskUntil = now + ttl;
}

int clawdUiDim() {
  return (g_dim >= 0 && (int32_t)(g_dimUntil - clawdNow()) > 0) ? g_dim : -1;
}

bool clawdUiOnSplash() { return g_view == VIEW_SPLASH; }

bool clawdUiSpriteBox(int& x, int& y, int& w, int& h) {
  if (g_view != VIEW_USAGE && g_view != VIEW_IDLE) return false;
  x = MASCOT_X;
  y = MASCOT_Y;
  w = 56;                                           // the mascot window: 28 x 21 cells, 2 px each
  h = 42;
  return true;
}
bool clawdUiOnDesk() { return g_view == VIEW_DESK; }
bool clawdUiOnStyle() { return g_view == VIEW_STYLE; }

const char* clawdUiAnimName() {
  static char name[16];
  name[0] = 0;
  if (g_view == VIEW_SPLASH) clawdAnimName(g_splash.current(), name, sizeof(name));
  else if (g_view == VIEW_DESK && g_desk.index >= 0) strncpy(name, g_desk.a.name, sizeof(name) - 1);
  return name;
}

void clawdUiDeskReleased() {
  deskPackClose();
  g_desk.index = -1;
  if (g_view == VIEW_DESK) g_dirtyAll = true;    // shows "desk.pak missing"
}

static uint32_t percentile(const uint16_t* v, uint16_t n, int pct) {
  if (!n) return 0;
  uint16_t s[DESK_STATS];
  memcpy(s, v, n * sizeof(uint16_t));
  for (uint16_t i = 1; i < n; i++)              // insertion sort: 128 values, on request only
    for (uint16_t j = i; j > 0 && s[j - 1] > s[j]; j--) { uint16_t t = s[j]; s[j] = s[j - 1]; s[j - 1] = t; }
  return (uint32_t)s[(uint32_t)(n - 1) * pct / 100] * 100UL;
}

void clawdUiDeskStats(ClawdDeskStats& o) {
  o.frames = g_statN;
  o.drawP50 = percentile(g_drawSamples, g_statN, 50);
  o.drawP95 = percentile(g_drawSamples, g_statN, 95);
  o.drawMax = percentile(g_drawSamples, g_statN, 100);
  o.lateP95 = percentile(g_lateSamples, g_statN, 95);
  o.total = g_statTotal;
}

const char* clawdUiDeskAnimName() {
  if (g_view != VIEW_DESK || g_desk.index < 0) return "";
  return g_desk.var >= 0 ? g_desk.seq.vars[g_desk.var] : g_desk.seq.names[g_desk.item];
}

void clawdUiService(uint8_t screen, int8_t fixedAnim, uint8_t layout) {
  (void)layout;                      // one built-in layout (classic); other looks are style packs
  const uint32_t now = clawdNow();
  if (g_alert && now - g_alertSince >= ALERT_TIMEOUT_MS) endAlert();

  const bool fresh = dataFresh(now);
  View want;
  if (deskLive(now))                       want = VIEW_DESK;
  else if (g_alert)                        want = fresh ? VIEW_USAGE : VIEW_IDLE;
  else if (g_loginExpired)                 want = VIEW_IDLE;     // time + Clawd + "Login expired"
  else if (g_usageOff)                     want = VIEW_IDLE;     // time + Clawd, whatever the screen setting
  else if (screen == CLAWD_SCREEN_SPLASH)  want = VIEW_SPLASH;
  else if (screen == CLAWD_SCREEN_USAGE)   want = fresh ? VIEW_USAGE : VIEW_IDLE;
  else                                     want = fresh ? VIEW_USAGE : VIEW_SPLASH;
  // An installed style pack draws the usage screen, live or stale, once the
  // desktop has sent data since boot; before that the classic waiting screen
  // (cloud, IP, "Waiting") shows. An alert keeps the classic screen (its line
  // and the waving mascot), and so does an Enterprise account (spending /
  // period cards) and an expired login (its status line says so).
  if ((want == VIEW_USAGE || want == VIEW_IDLE) && styleActive() && !g_alert && g_received && !g_data.enterprise
      && !g_usageOff && !g_loginExpired)
    want = VIEW_STYLE;
  if (styleGeneration() != g_styleGen) {   // a pack was installed or removed
    g_styleGen = styleGeneration();
    g_dirtyAll = true;
  }
  // Auto screen + splash means no fresh data: caption the IP under it. A splash
  // picked on purpose (screen = splash) stays full height.
  const bool band = want == VIEW_SPLASH && screen == CLAWD_SCREEN_AUTO;
  if (want == VIEW_SPLASH && g_view == VIEW_SPLASH && band != g_splash.bottomBand())
    g_dirtyAll = true;               // band came or went: repaint the splash

  static int8_t shownAnim = -2;
  if (want == VIEW_SPLASH && g_view == VIEW_SPLASH && fixedAnim != shownAnim) {
    shownAnim = fixedAnim;
    g_splash.show(fixedAnim);
  }

  if (want == VIEW_DESK && g_view == VIEW_DESK && (g_deskDirty || g_desk.index == -2))
    g_dirtyAll = true;               // new animation or text line: repaint the desk

  if (want != g_view || g_dirtyAll) {
    const View was = g_view;
    g_view = want;
    g_dirtyAll = false;
    if (want == VIEW_DESK && was == VIEW_DESK) {   // repaint the desk without a black flash
      g_deskDirty = false;
      g_statusDrawn[0] = 0;
      deskTick(now, DESK_IN_PLACE);
      return;
    }
    if (want == VIEW_STYLE) {        // the pack paints every pixel: no black fill first
      g_splash.hide();
      g_frameOn = false;
      styleService(now, true);
      return;
    }
    fillRect(0, 0, CLAWD_W, CLAWD_H, CLAWD_BG);
    g_frameOn = false;
    if (want == VIEW_DESK) {
      g_splash.hide();
      g_deskDirty = false;
      g_statusDrawn[0] = 0;
      deskTick(now, DESK_ON_BLACK);
      return;
    }
    if (want == VIEW_SPLASH) {
      shownAnim = fixedAnim;
      g_splash.setBottomBand(band);
      g_splash.show(fixedAnim);
      if (band) drawAddrBand();
      if (!clawdPackOk()) {          // animations not uploaded: say so, don't sit black
        static const char* const msg = "clawd.pak missing";
        ClawdText t = {&CF_STYRENE_14, msg,
                       (int16_t)(CLAWD_W / 2 - clawdTextWidth(CF_STYRENE_14, msg) / 2),
                       (int16_t)(CLAWD_H / 2 - 8), CLAWD_DIM};
        clawdRender(0, CLAWD_H / 2 - 8, CLAWD_W, 20, CLAWD_BG, nullptr, 0, &t, 1);
      }
    } else {
      g_splash.hide();
      // the splash borrowed the mascot's frame buffer: reload it
      if (was == VIEW_SPLASH || was == VIEW_NONE || was == VIEW_USAGE || was == VIEW_IDLE || was == VIEW_STYLE)
        g_mascot.reset();
      g_mascot.invalidate();
      g_mini.reset();
      g_dirtyTitle = true;
      g_dirtyPanels = true;
      g_statusDrawn[0] = 0;
      g_addrDrawn[0] = 0;
      if (want == VIEW_IDLE) drawIdleAddr();
      tickStatus(now, true);
    }
  }

  if (g_view == VIEW_DESK) {
    deskTick(now, DESK_STEP);
    return;
  }
  if (g_view == VIEW_SPLASH) {
    if (g_splash.bottomBand() && strcmp(g_addr, g_addrDrawn) != 0) drawAddrBand();
    g_splash.tick();
    return;
  }
  if (g_view == VIEW_STYLE) {
    styleService(now, false);
    return;
  }

  // usage / idle
  if (g_alert) {
    const bool on = ((now - g_alertSince) / 600) % 2 == 0;
    if (on != g_frameOn) drawFrame(on);
  }
  char probe[16];
  int minute;
  titleText(now, probe, sizeof(probe), &minute);
  if (g_dirtyTitle || minute != g_clockMin) {
    g_dirtyTitle = false;
    drawTitle(now);
  }
  if (g_view == VIEW_USAGE) {
    if (g_dirtyPanels) {
      g_dirtyPanels = false;
      drawPanels();
    }
  } else {
    g_dirtyPanels = true;          // repaint the panels when data comes back
    if (strcmp(g_received ? "" : g_addr, g_addrDrawn) != 0) drawIdleAddr();
    g_mini.tick();
  }
  g_mascot.tick(g_rateGroup);
  tickStatus(now, false);
}
