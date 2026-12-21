#include "xcore/Ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "xcore/FontData.h"

namespace xcore::ui {

namespace {
constexpr int kBarPad = 5;   // vertical padding inside status/hint bars
constexpr int kRowPad = 7;        // vertical padding inside menu rows
constexpr int kTouchRowPad = 18;  // extra vertical padding for touch tap targets
constexpr int kListTouchRowPad = 11;  // the list look by touch: rows a finger can hit
constexpr int kSideBarW = 36;  // width of vertical button indicator bar in landscape
constexpr int kTextTopGap = 6;
constexpr int kTextBottomGap = 4;

// Full-width area between status bar and bottom hint strip (dialogs and QR).
TextArea dialogArea(const Canvas& c) {
  const int top = statusBarHeight() + 10;
  return {kMargin, top, c.width() - 2 * kMargin, c.height() - top - hintBarHeight() - 6};
}
}  // namespace

TextArea controlArea(const Canvas& c, bool reserveButtonBar) {
  const int baseTop = statusBarHeight() + 10;
  if (!reserveButtonBar) {
    return {kMargin, baseTop, c.width() - 2 * kMargin, c.height() - baseTop - 10};
  }
  const int bottomPad = hintBarHeight() + 6;
  switch (c.orientation()) {
    case Orientation::Portrait:
      return {kMargin, baseTop, c.width() - 2 * kMargin, c.height() - baseTop - bottomPad};
    case Orientation::PortraitFlipped: {
      // Button bar sits directly below the status bar along the top bezel.
      const int top = statusBarHeight() + hintBarHeight() + 10;
      return {kMargin, top, c.width() - 2 * kMargin, c.height() - top - bottomPad};
    }
    case Orientation::Landscape:
      // Button bar sits along the right edge.
      return {kMargin, baseTop, c.width() - kMargin - (kSideBarW + 2 + kMargin), c.height() - baseTop - bottomPad};
    case Orientation::LandscapeFlipped: {
      // Button bar sits along the left edge.
      const int left = kSideBarW + 2 + kMargin;
      return {left, baseTop, c.width() - left - kMargin, c.height() - baseTop - bottomPad};
    }
  }
  return dialogArea(c);
}

namespace {
bool g_plainUi = false;
}

void setPlainUi(bool on) { g_plainUi = on; }
bool plainUi() { return g_plainUi; }

const Font& uiFont() { return g_plainUi ? uiFace(1) : face(Face::Bold, 1); }
const Font& uiBoldFont() { return face(Face::Bold, 1); }
const Font& smallFont() { return g_plainUi ? uiFace(0) : face(Face::Bold, 0); }

int statusBarHeight() { return smallFont().lineHeight + 2 * kBarPad; }
int hintBarHeight() { return smallFont().lineHeight + 2 * kBarPad; }

namespace {
constexpr int kKbIconW = 28;
constexpr int kKbIconH = 18;
void drawKeyboardIcon(Canvas& c, int x, int y, bool active) {
  if (active) {
    c.fillRect(x, y, kKbIconW, kKbIconH, true);
  } else {
    c.drawRect(x, y, kKbIconW, kKbIconH, true);
  }
  const bool fg = !active;
  // 3 compact key rows inside the 28x18 frame
  for (int col = 0; col < 5; ++col) {
    c.fillRect(x + 4 + col * 4, y + 4, 3, 2, fg);
    c.fillRect(x + 5 + col * 4, y + 8, 3, 2, fg);
  }
  c.fillRect(x + 4, y + 12, 3, 2, fg);
  c.fillRect(x + 9, y + 12, 10, 2, fg);
  c.fillRect(x + 21, y + 12, 3, 2, fg);
}

constexpr int kTriHalfH = 6;       // 13 px tall, 10 px wide (UI menus)
constexpr int kTriW = (kTriHalfH * 3) / 2 + 1;
constexpr int kSmallTriHalfH = 5;  // 11 px tall, 8 px wide (status bar / paging)
constexpr int kSmallTriW = (kSmallTriHalfH * 3) / 2 + 1;

void drawTriangleRight(Canvas& c, int x, int cy, int halfH) {
  for (int r = -halfH; r <= halfH; ++r) {
    const int d = halfH - (r < 0 ? -r : r);
    c.hline(x, cy + r, (d * 3) / 2 + 1);
  }
}

void drawTriangleLeft(Canvas& c, int x, int cy, int halfH) {
  const int maxW = (halfH * 3) / 2 + 1;
  for (int r = -halfH; r <= halfH; ++r) {
    const int d = halfH - (r < 0 ? -r : r);
    const int len = (d * 3) / 2 + 1;
    c.hline(x + maxW - len, cy + r, len);
  }
}

// Computes the horizontal inset for row `dy` from either top or bottom edge
// of a rounded rectangle with corner radius `r`.
int roundedInset(int r, int dy) {
  const int ey = 2 * (r - dy) - 1;
  int inset = 0;
  while (inset < r) {
    const int ex = 2 * (r - inset) - 1;
    if (ex * ex + ey * ey <= 4 * r * r) break;
    ++inset;
  }
  return inset;
}

// A filled rectangle with quarter-circle corners of radius r (leaves exterior pixels untouched).
void fillRounded(Canvas& c, int x, int y, int w, int h, int r, bool black) {
  if (w <= 0 || h <= 0) return;
  if (r < 0) r = 0;
  if (2 * r > w) r = w / 2;
  if (2 * r > h) r = h / 2;
  if (h > 2 * r) c.fillRect(x, y + r, w, h - 2 * r, black);
  for (int dy = 0; dy < r; ++dy) {
    const int inset = roundedInset(r, dy);
    const int span = w - 2 * inset;
    if (span > 0) {
      c.fillRect(x + inset, y + dy, span, 1, black);
      c.fillRect(x + inset, y + h - 1 - dy, span, 1, black);
    }
  }
}

// Fills a rounded rectangle with CrossPoint's 25% 1-bit LightGray dot stipple
// (`(x & 1) == 0 && (y & 1) == 0`), leaving exterior pixels untouched.
void fillRoundedStipple(Canvas& c, int x, int y, int w, int h, int r) {
  if (w <= 0 || h <= 0) return;
  if (r < 0) r = 0;
  if (2 * r > w) r = w / 2;
  if (2 * r > h) r = h / 2;
  auto stippleSpan = [&](int sx, int sy, int span) {
    for (int xx = sx; xx < sx + span; ++xx) {
      c.pixel(xx, sy, ((xx & 1) == 0) && ((sy & 1) == 0));
    }
  };
  for (int dy = 0; dy < r; ++dy) {
    const int inset = roundedInset(r, dy);
    const int span = w - 2 * inset;
    if (span > 0) {
      stippleSpan(x + inset, y + dy, span);
      stippleSpan(x + inset, y + h - 1 - dy, span);
    }
  }
  for (int yy = y + r; yy < y + h - r; ++yy) {
    stippleSpan(x, yy, w);
  }
}

// Draws a rounded rectangular card with `borderW` black outline and either a
// CrossPoint LightGray stipple interior or crisp white interior.
void drawRoundedCard(Canvas& c, int x, int y, int w, int h, int r, int borderW, bool stipple) {
  if (w <= 0 || h <= 0) return;
  fillRounded(c, x, y, w, h, r, true);
  if (w > 2 * borderW && h > 2 * borderW) {
    const int innerR = r > borderW ? r - borderW : 0;
    if (stipple) {
      fillRoundedStipple(c, x + borderW, y + borderW, w - 2 * borderW, h - 2 * borderW, innerR);
    } else {
      fillRounded(c, x + borderW, y + borderW, w - 2 * borderW, h - 2 * borderW, innerR, false);
    }
  }
}

// Crisp 48x48 1-bit monochrome Google Drive folded triangle ribbon mark.
// Leaves fold seams and center triangle transparent so underlying stipple shows through.
void drawDriveLogo(Canvas& c, int ox, int oy) {
  auto inQuad = [](float fx, float fy, float x0, float y0, float x1, float y1, float x2, float y2, float x3,
                   float y3) {
    return ((x1 - x0) * (fy - y0) - (y1 - y0) * (fx - x0)) >= 0.0f &&
           ((x2 - x1) * (fy - y1) - (y2 - y1) * (fx - x1)) >= 0.0f &&
           ((x3 - x2) * (fy - y2) - (y3 - y2) * (fx - x2)) >= 0.0f &&
           ((x0 - x3) * (fy - y3) - (y0 - y3) * (fx - x3)) >= 0.0f;
  };
  auto distToSegSq = [](float fx, float fy, float ax, float ay, float bx, float by) {
    const float vx = bx - ax;
    const float vy = by - ay;
    const float lenSq = vx * vx + vy * vy;
    float t = lenSq > 0.0f ? ((fx - ax) * vx + (fy - ay) * vy) / lenSq : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    const float dx = fx - (ax + t * vx);
    const float dy = fy - (ay + t * vy);
    return dx * dx + dy * dy;
  };
  constexpr float kSeamSq = 1.2f * 1.2f;
  for (int py = 0; py < 48; ++py) {
    const float fy = static_cast<float>(py) + 0.5f;
    for (int px = 0; px < 48; ++px) {
      const float fx = static_cast<float>(px) + 0.5f;
      const bool inRibbon = inQuad(fx, fy, 16.5f, 4.5f, 31.5f, 4.5f, 46.5f, 30.5f, 31.5f, 30.5f) ||
                            inQuad(fx, fy, 16.5f, 30.5f, 46.5f, 30.5f, 39.0f, 43.5f, 9.0f, 43.5f) ||
                            inQuad(fx, fy, 16.5f, 4.5f, 24.0f, 17.5f, 9.0f, 43.5f, 1.5f, 30.5f);
      if (!inRibbon) continue;
      if (distToSegSq(fx, fy, 16.5f, 4.5f, 24.0f, 17.5f) < kSeamSq ||
          distToSegSq(fx, fy, 31.5f, 30.5f, 46.5f, 30.5f) < kSeamSq ||
          distToSegSq(fx, fy, 16.5f, 30.5f, 9.0f, 43.5f) < kSeamSq) {
        continue;
      }
      c.pixel(ox + px, oy + py, true);
    }
  }
}

// Crisp 48x48 1-bit monochrome cloud mark for Nextcloud Notes.
void drawCloudLogo(Canvas& c, int ox, int oy) {
  for (int py = 0; py < 48; ++py) {
    const float fy = static_cast<float>(py) + 0.5f;
    for (int px = 0; px < 48; ++px) {
      const float fx = static_cast<float>(px) + 0.5f;
      auto inCircle = [&](float cx, float cy, float r) {
        const float dx = fx - cx;
        const float dy = fy - cy;
        return dx * dx + dy * dy <= r * r;
      };
      const bool inCloud = inCircle(16.5f, 29.5f, 8.5f) || inCircle(25.5f, 21.5f, 11.0f) ||
                           inCircle(35.5f, 29.5f, 8.5f) || (fx >= 16.0f && fx <= 36.0f && fy >= 27.0f && fy <= 38.5f);
      if (inCloud) c.pixel(ox + px, oy + py, true);
    }
  }
}

// Opposing circular sync arrows glyph centered at (cx, cy), leaving background transparent.
void drawSyncGlyph(Canvas& c, int cx, int cy, int r) {
  auto inTri = [](float fx, float fy, float x0, float y0, float x1, float y1, float x2, float y2) {
    return ((x1 - x0) * (fy - y0) - (y1 - y0) * (fx - x0)) >= 0.0f &&
           ((x2 - x1) * (fy - y1) - (y2 - y1) * (fx - x1)) >= 0.0f &&
           ((x0 - x2) * (fy - y2) - (y0 - y2) * (fx - x2)) >= 0.0f;
  };
  const float fr = static_cast<float>(r);
  const float s = fr / 11.0f;
  const int span = r + 4;
  for (int dy = -span; dy <= span; ++dy) {
    const float fy = static_cast<float>(dy);
    for (int dx = -span; dx <= span; ++dx) {
      const float fx = static_cast<float>(dx);
      const float dist = std::sqrt(fx * fx + fy * fy);
      const float ang = std::atan2(fy, fx);
      const bool onArc = dist >= fr - 1.2f && dist <= fr + 1.2f &&
                         ((ang >= -2.75f && ang <= -0.45f) || (ang >= 0.39f && ang <= 2.69f));
      const bool onArrow = inTri(fx, fy, 10.6f * s, -1.6f * s, 5.2f * s, -3.8f * s, 11.8f * s, -7.2f * s) ||
                           inTri(fx, fy, -10.6f * s, 1.6f * s, -5.2f * s, 3.8f * s, -11.8f * s, 7.2f * s);
      if (onArc || onArrow) c.pixel(cx + dx, cy + dy, true);
    }
  }
}

// Pieces the other card marks are drawn from, tested a pixel at a time like
// the Drive mark, so that they stay crisp at 48 px and leave the card's
// background (white, or the stipple of a selected card) showing between strokes.
// On an arc of radius r about (cx, cy), `half` either side of it, between two
// angles (radians, clockwise from east as y grows downwards; up is negative).
bool onArc(float fx, float fy, float cx, float cy, float r, float half, float a0, float a1) {
  const float dx = fx - cx;
  const float dy = fy - cy;
  const float dist = std::sqrt(dx * dx + dy * dy);
  if (dist < r - half || dist > r + half) return false;
  const float ang = std::atan2(dy, dx);
  return ang >= a0 && ang <= a1;
}

bool inRoundRect(float fx, float fy, float x0, float y0, float x1, float y1, float r) {
  if (fx < x0 || fx > x1 || fy < y0 || fy > y1) return false;
  const float cx = fx < x0 + r ? x0 + r : (fx > x1 - r ? x1 - r : fx);
  const float cy = fy < y0 + r ? y0 + r : (fy > y1 - r ? y1 - r : fy);
  const float dx = fx - cx;
  const float dy = fy - cy;
  return dx * dx + dy * dy <= r * r;
}

// The device as its own Wi-Fi network: the writing tablet in silhouette, lines
// of text on its screen, and waves coming off its corner. 48x48, as heavy as
// the Drive mark beside which it is seen.
void drawHotspotIcon(Canvas& c, int ox, int oy) {
  constexpr float kUp = -1.5708f;
  for (int py = 0; py < 48; ++py) {
    const float fy = static_cast<float>(py) + 0.5f;
    for (int px = 0; px < 48; ++px) {
      const float fx = static_cast<float>(px) + 0.5f;
      const bool body = inRoundRect(fx, fy, 3.0f, 19.0f, 26.0f, 47.0f, 3.5f);
      // What is written on it, left white.
      const bool text = (fx >= 8.0f && fx <= 21.0f && ((py >= 26 && py <= 27) || (py >= 31 && py <= 32))) ||
                        (fx >= 8.0f && fx <= 16.0f && py >= 36 && py <= 37);
      // Waves from its top right corner, up and to the right.
      const bool waves = onArc(fx, fy, 26.0f, 19.0f, 7.0f, 1.5f, kUp + 0.14f, -0.14f) ||
                         onArc(fx, fy, 26.0f, 19.0f, 12.5f, 1.5f, kUp + 0.14f, -0.14f) ||
                         onArc(fx, fy, 26.0f, 19.0f, 18.0f, 1.5f, kUp + 0.14f, -0.14f);
      if (body && text) {
        c.pixel(ox + px, oy + py, false);
      } else if (body || waves) {
        c.pixel(ox + px, oy + py, true);
      }
    }
  }
}

// The network that is already there: a house in silhouette, with a Wi-Fi fan
// left white inside it. 48x48.
void drawHomeWifiIcon(Canvas& c, int ox, int oy) {
  for (int py = 0; py < 48; ++py) {
    const float fy = static_cast<float>(py) + 0.5f;
    for (int px = 0; px < 48; ++px) {
      const float fx = static_cast<float>(px) + 0.5f;
      // The roof: a triangle from the ridge at (24, 3) to eaves that overhang the walls.
      const float half = (fy - 3.0f) * (22.0f / 19.0f);
      const bool roof = fy >= 3.0f && fy <= 22.0f && fx >= 24.0f - half && fx <= 24.0f + half;
      const bool walls = fx >= 8.0f && fx <= 40.0f && fy > 22.0f && fy <= 46.0f;
      // The fan: a dot, and two arcs opening upwards from it.
      const float dx = fx - 24.0f;
      const float dy = fy - 40.0f;
      const bool dot = dx * dx + dy * dy <= 3.0f * 3.0f;
      const bool fan = onArc(fx, fy, 24.0f, 40.0f, 8.5f, 1.5f, -2.42f, -0.72f) ||
                       onArc(fx, fy, 24.0f, 40.0f, 14.5f, 1.5f, -2.42f, -0.72f);
      if (!roof && !walls) continue;
      c.pixel(ox + px, oy + py, !(dot || fan));
    }
  }
}

// Files going both ways: an arrow up and an arrow down, side by side, centered
// at (cx, cy) in the room the sync glyph takes.
void drawTransferGlyph(Canvas& c, int cx, int cy, int r) {
  const int gap = r / 2 + 1;  // each arrow's distance from the middle
  const int head = r / 2 + 1;
  for (int side = -1; side <= 1; side += 2) {
    const int x = cx + side * gap;
    const bool up = side < 0;
    // The shaft, two pixels wide, from the base of the head to the far end.
    const int y0 = up ? cy - r + head : cy - r;
    const int y1 = up ? cy + r : cy + r - head;
    c.fillRect(x - 1, y0, 2, y1 - y0 + 1, true);
    // The head: a triangle that widens away from its point.
    for (int i = 0; i <= head; ++i) {
      const int y = up ? cy - r + i : cy + r - i;
      c.fillRect(x - i, y, 2 * i, 1, true);
    }
  }
}

// The plain look's button or box: a square 1 px outline, filled when selected.
void drawPlainBox(Canvas& c, int x, int y, int w, int h, bool selected) {
  c.fillRect(x, y, w, h, true);
  if (!selected && w > 2 && h > 2) c.fillRect(x + 1, y + 1, w - 2, h - 2, false);
}

// fillRounded, or a plain rectangle in the plain look.
void fillShape(Canvas& c, int x, int y, int w, int h, int r, bool black) {
  if (g_plainUi) {
    c.fillRect(x, y, w, h, black);
  } else {
    fillRounded(c, x, y, w, h, r, black);
  }
}

void drawShadowCard(Canvas& c, int x, int y, int w, int h, int r, bool selected) {
  if (g_plainUi) {
    drawPlainBox(c, x, y, w, h, selected);
    return;
  }
  fillRounded(c, x + 4, y + 4, w, h, r, true);
  fillRounded(c, x, y, w, h, r, true);
  fillRounded(c, x + 2, y + 2, w - 4, h - 4, r - 2, selected);
}

void drawShadowPill(Canvas& c, int x, int y, int w, int h, bool selected) {
  drawShadowCard(c, x, y, w, h, h / 2, selected);
}

void drawTinyPill(Canvas& c, int x, int y, int w, int h, bool selected) {
  if (g_plainUi) {
    drawPlainBox(c, x, y, w, h, selected);
    return;
  }
  const int r = h / 2;
  fillRounded(c, x + 2, y + 2, w, h, r, true);
  fillRounded(c, x, y, w, h, r, true);
  fillRounded(c, x + 2, y + 2, w - 4, h - 4, r - 2, selected);
}

void drawSmallChevron(Canvas& c, int cx, int cy, bool right, bool fg) {
  constexpr int kHalf = 5;
  for (int i = 0; i <= kHalf; ++i) {
    const int px = right ? (cx + 2 - i) : (cx - 3 + i);
    c.fillRect(px, cy - 1 - i, 2, 2, fg);
    c.fillRect(px, cy - 1 + i, 2, 2, fg);
  }
}

void drawMiniKeyboardIcon(Canvas& c, int cx, int cy, bool fg) {
  const int kx = cx - 10;
  const int ky = cy - 7;
  c.drawRect(kx, ky, 20, 14, fg);
  for (int col = 0; col < 4; ++col) {
    c.fillRect(kx + 3 + col * 4, ky + 3, 2, 2, fg);
  }
  for (int col = 0; col < 3; ++col) {
    c.fillRect(kx + 5 + col * 4, ky + 6, 2, 2, fg);
  }
  c.fillRect(kx + 4, ky + 9, 12, 2, fg);
}

void drawBackArrowIcon(Canvas& c, int cx, int cy, bool fg) {
  c.fillRect(cx - 8, cy - 1, 17, 2, fg);
  for (int i = 0; i <= 6; ++i) {
    c.fillRect(cx - 8 + i, cy - 1 - i, 2, 2, fg);
    c.fillRect(cx - 8 + i, cy - 1 + i, 2, 2, fg);
  }
}

void drawSunshineIcon(Canvas& c, int cx, int cy, bool backlightOn, bool fg) {
  fillRounded(c, cx - 6, cy - 6, 12, 12, 6, fg);
  if (!backlightOn) {
    fillRounded(c, cx - 4, cy - 4, 8, 8, 4, !fg);
  }
  c.fillRect(cx - 1, cy - 13, 2, 5, fg);
  c.fillRect(cx - 1, cy + 8, 2, 5, fg);
  c.fillRect(cx - 13, cy - 1, 5, 2, fg);
  c.fillRect(cx + 8, cy - 1, 5, 2, fg);
  for (int d = 6; d <= 8; ++d) {
    c.fillRect(cx - 2 - d, cy - 2 - d, 2, 2, fg);
    c.fillRect(cx + d, cy - 2 - d, 2, 2, fg);
    c.fillRect(cx - 2 - d, cy + d, 2, 2, fg);
    c.fillRect(cx + d, cy + d, 2, 2, fg);
  }
}

void drawBoldKeyboardIcon(Canvas& c, int cx, int cy, bool fg) {
  const int kx = cx - 13;
  const int ky = cy - 9;
  c.drawRect(kx, ky, 26, 18, fg);
  c.drawRect(kx + 1, ky + 1, 24, 16, fg);
  for (int col = 0; col < 5; ++col) {
    c.fillRect(kx + 4 + col * 4, ky + 4, 2, 2, fg);
  }
  for (int col = 0; col < 4; ++col) {
    c.fillRect(kx + 6 + col * 4, ky + 8, 2, 2, fg);
  }
  c.fillRect(kx + 4, ky + 12, 2, 2, fg);
  c.fillRect(kx + 7, ky + 12, 12, 2, fg);
  c.fillRect(kx + 20, ky + 12, 2, 2, fg);
}

int drawFormatBadges(Canvas& c, int rightX, int centerY, int boxSize, uint8_t styleMask) {
  const uint8_t bits[3] = {rt::kUnderline, rt::kItalic, rt::kBold};
  int x = rightX;
  bool anyDrawn = false;
  for (uint8_t bit : bits) {
    if ((styleMask & bit) == 0) continue;
    const int bx = anyDrawn ? (x - 4 - boxSize) : (x - boxSize);
    if (bx < kMargin) break;
    const int by = centerY - boxSize / 2;
    const int cx = bx + boxSize / 2;
    const int cy = by + boxSize / 2;
    c.fillRect(bx, by, boxSize, boxSize, true);
    if (bit == rt::kBold) {
      const Font& bf = face(Face::Bold, 0);
      const Glyph& g = bf.glyph('B');
      c.drawGlyph(bf, cx - static_cast<int>(g.width) / 2 - g.left, cy - static_cast<int>(g.height) / 2 + g.top, 'B',
                  false);
    } else if (bit == rt::kItalic) {
      c.fillRect(cx - 2, cy - 6, 7, 2, false);
      c.fillRect(cx - 5, cy + 5, 7, 2, false);
      for (int i = 0; i <= 9; ++i) {
        const int sx = cx + 1 - (i * 3 + 4) / 9;
        c.fillRect(sx, cy - 4 + i, 2, 1, false);
      }
    } else {
      const Font& bf = face(Face::Bold, 0);
      const Glyph& g = bf.glyph('U');
      c.drawGlyph(bf, cx - static_cast<int>(g.width) / 2 - g.left, cy - 2 - static_cast<int>(g.height) / 2 + g.top,
                  'U', false);
      c.fillRect(cx - 6, cy + 6, 13, 2, false);
    }
    x = bx;
    anyDrawn = true;
  }
  return x;
}
}  // namespace

void drawBackButton(Canvas& c, int x, int y, bool selected) {
  drawShadowPill(c, x, y, kBackBtnD, kBackBtnD, selected);
  drawBackArrowIcon(c, x + kBackBtnD / 2, y + kBackBtnD / 2, !selected);
}

int PageNavLayout::hitTest(int x, int y) const {
  if (prevW > 0 && x >= prevX - 4 && x < prevX + prevW + 4 && y >= prevY - 4 && y < prevY + prevH + 4) return -1;
  if (nextW > 0 && x >= nextX - 4 && x < nextX + nextW + 4 && y >= nextY - 4 && y < nextY + nextH + 4) return 1;
  return 0;
}

PageNavLayout drawPageNav(Canvas& c, int rightX, int centerY, int page, int pages) {
  PageNavLayout nav;
  if (pages <= 1) return nav;
  constexpr int kBtnD = 34;
  constexpr int kShadow = 2;
  constexpr int kGap = 8;
  char buf[24];
  snprintf(buf, sizeof(buf), "%d/%d", page + 1, pages);
  const Font& sf = smallFont();
  const int numW = sf.textWidth(buf);
  const int totalW = kBtnD + kGap + numW + kGap + kBtnD + kShadow;
  const int prevX = rightX - totalW;
  const int btnY = centerY - kBtnD / 2;
  const int nextX = prevX + kBtnD + kGap + numW + kGap;

  drawTinyPill(c, prevX, btnY, kBtnD, kBtnD, false);
  drawSmallChevron(c, prevX + kBtnD / 2, centerY, false, true);

  c.drawText(sf, prevX + kBtnD + kGap, centerY - sf.lineHeight / 2 + sf.ascent, buf);

  drawTinyPill(c, nextX, btnY, kBtnD, kBtnD, false);
  drawSmallChevron(c, nextX + kBtnD / 2, centerY, true, true);

  nav.prevX = prevX;
  nav.prevY = btnY;
  nav.prevW = kBtnD;
  nav.prevH = kBtnD;
  nav.nextX = nextX;
  nav.nextY = btnY;
  nav.nextW = kBtnD;
  nav.nextH = kBtnD;
  return nav;
}

NoteBarAction NoteBarLayout::hitTest(int x, int y) const {
  if (y < 0 || y >= barH + 4) return NoteBarAction::None;
  for (const NoteBarTarget& t : targets) {
    if (x >= t.x - 4 && x < t.x + t.w + 4 && y >= t.y - 4 && y < t.y + t.h + 4) return t.action;
  }
  return NoteBarAction::None;
}

NoteBarLayout drawNoteTopBar(Canvas& c, const char* title, const char* page, bool kbActive, const char* notices,
                             bool kbMissing, uint8_t styleMask, bool canPageUp) {
  NoteBarLayout layout;
  layout.barH = kNoteBarH;
  const Font& sf = smallFont();
  constexpr int kBtnD = 34;
  constexpr int kShadow = 2;
  const int btnY = 5;
  const int btnCenterY = btnY + kBtnD / 2;
  const int base = btnCenterY - sf.lineHeight / 2 + sf.ascent;

  int x = c.width() - kMargin - kShadow;

  // Far right -> left: PageDown (>), page number (without "Page "), PageUp (<),
  // Keyboard circle button. On the first page there is nothing to go back to,
  // so PageUp is left out and the rest closes up.
  x -= kBtnD;
  drawTinyPill(c, x, btnY, kBtnD, kBtnD, false);
  drawSmallChevron(c, x + kBtnD / 2, btnCenterY, true, true);
  layout.targets.push_back({NoteBarAction::PageDown, x, btnY, kBtnD, kBtnD});

  if (page && *page) {
    x -= 7;
    x -= sf.textWidth(page);
    c.drawText(sf, x, base, page);
  }

  if (canPageUp) {
    x -= 7;
    x -= kBtnD;
    drawTinyPill(c, x, btnY, kBtnD, kBtnD, false);
    drawSmallChevron(c, x + kBtnD / 2, btnCenterY, false, true);
    layout.targets.push_back({NoteBarAction::PageUp, x, btnY, kBtnD, kBtnD});
  }

  x -= 10;
  x -= kBtnD;
  drawTinyPill(c, x, btnY, kBtnD, kBtnD, kbActive);
  drawMiniKeyboardIcon(c, x + kBtnD / 2, btnCenterY, !kbActive);
  layout.targets.push_back({NoteBarAction::Keyboard, x, btnY, kBtnD, kBtnD});

  if (kbMissing) {
    // The full wording where the title still gets a fair share of the bar.
    static const char kFull[] = "Keyboard not connected";
    static const char kShort[] = "No keyboard";
    constexpr int kPad = 12;
    constexpr int kTitleMin = 110;
    const int fullW = sf.textWidth(kFull) + 2 * kPad;
    const bool roomForFull = x - 10 - fullW - 12 - kMargin >= kTitleMin;
    const char* label = roomForFull ? kFull : kShort;
    const int w = roomForFull ? fullW : sf.textWidth(kShort) + 2 * kPad;
    x -= 10;
    x -= w;
    drawTinyPill(c, x, btnY, w, kBtnD, false);
    c.drawText(sf, x + kPad, base, label);
    layout.targets.push_back({NoteBarAction::KeyboardSetup, x, btnY, w, kBtnD});
  }

  if (styleMask & (rt::kBold | rt::kItalic | rt::kUnderline)) {
    x -= 10;
    x = drawFormatBadges(c, x, btnCenterY, 26, styleMask);
  }

  if (notices && *notices) {
    x -= 10;
    x -= sf.textWidth(notices);
    c.drawText(sf, x, base, notices);
  }

  const int titleMax = x - 12 - kMargin;
  if (title && *title && titleMax > 0) {
    c.drawTextEllipsis(sf, kMargin, base, title, titleMax);
  }
  c.hline(0, kNoteBarH - 1, c.width());
  return layout;
}

void drawStatusBar(Canvas& c, const char* left, const char* right, const char* notices, const char* page,
                   bool kbButton, bool kbActive, bool backArrow, uint8_t styleMask) {
  const Font& f = smallFont();
  const int baseline = kBarPad + f.ascent;
  int x = c.width() - kMargin;  // everything on the right is laid out leftwards from here
  if (kbButton) {
    x -= kKbIconW;
    const int iconTop = (statusBarHeight() - 1 - kKbIconH) / 2;
    drawKeyboardIcon(c, x, iconTop, kbActive);
    x -= 10;
  }
  if (right && *right) {
    x -= f.textWidth(right);
    c.drawText(f, x, baseline, right);
    x -= 12;
  }
  if (page && *page) {
    x -= f.textWidth(page);
    c.drawText(f, x, baseline, page);
    x -= 12;
  }
  if (styleMask & (rt::kBold | rt::kItalic | rt::kUnderline)) {
    const int barH = statusBarHeight() - 1;
    const int boxSize = std::min(22, std::max(18, barH - 6));
    x = drawFormatBadges(c, x, barH / 2, boxSize, styleMask);
    x -= 12;
  }
  if (notices && *notices) {
    x -= f.textWidth(notices);
    c.drawText(f, x, baseline, notices);
    x -= 12;
  }
  int leftX = kMargin;
  if (backArrow) {
    drawTriangleLeft(c, leftX, baseline - (f.ascent * 2) / 5, kSmallTriHalfH);
    leftX += kSmallTriW + 8;
  }
  if (left && *left && x > leftX) c.drawTextEllipsis(f, leftX, baseline, left, x - leftX);
  c.hline(0, statusBarHeight() - 1, c.width());
}

bool hitTestKeyboardToggle(const Canvas& c, int x, int y) {
  return x >= c.width() - 72 && x < c.width() && y >= 0 && y < statusBarHeight() + 24;
}

void drawHintBar(Canvas& c, const char* text) {
  const Font& f = smallFont();
  const int top = c.height() - hintBarHeight();
  c.hline(0, top, c.width());
  if (text && *text) c.drawTextEllipsis(f, kMargin, top + 1 + kBarPad + f.ascent, text, c.width() - 2 * kMargin);
}

namespace {

void drawBitmask(Canvas& c, int x, int y, int w, int h, const uint32_t* rows) {
  for (int r = 0; r < h; ++r) {
    for (int col = 0; col < w; ++col) {
      if (rows[r] & (1u << (w - 1 - col))) c.pixel(x + col, y + r);
    }
  }
}

constexpr int kCheckIconW = 18;
constexpr int kCheckIconH = 13;
constexpr uint32_t kCheckIconRows[kCheckIconH] = {
    0x00006, 0x0000F, 0x0001E, 0x0003C, 0x00078, 0x180F0, 0x3C1E0,
    0x1E3C0, 0x0F780, 0x07F00, 0x03E00, 0x01C00, 0x00800,
};

void drawCheckIcon(Canvas& c, int x, int y) {
  drawBitmask(c, x, y, kCheckIconW, kCheckIconH, kCheckIconRows);
}

void drawButtonIcon(Canvas& c, ButtonIcon icon, int cx, int cy) {
  switch (icon) {
    case ButtonIcon::Back: {
      // 18 x 13 curved return arrow (↩)
      constexpr int kW = 18;
      constexpr int kH = 13;
      constexpr uint32_t kRows[kH] = {
          0x03000, 0x07000, 0x0F000, 0x1FFF0, 0x3FFF8, 0x1FFFC, 0x0F00E,
          0x0700E, 0x0300E, 0x0000E, 0x01FFC, 0x01FF8, 0x00000,
      };
      drawBitmask(c, cx - kW / 2, cy - kH / 2, kW, kH, kRows);
      break;
    }
    case ButtonIcon::Confirm:
      drawCheckIcon(c, cx - kCheckIconW / 2, cy - kCheckIconH / 2);
      break;
    case ButtonIcon::Up:
      for (int r = 0; r < 8; ++r) c.hline(cx - r, cy - 4 + r, 2 * r + 1);
      break;
    case ButtonIcon::Down:
      for (int r = 0; r < 8; ++r) c.hline(cx - (7 - r), cy - 4 + r, 2 * (7 - r) + 1);
      break;
    case ButtonIcon::None:
      break;
  }
}

}  // namespace

void drawButtonBar(Canvas& c, const ButtonIcon icons[4]) {
  // Physical positions along the button edge, mapped from portrait X = {25, 130, 245, 350}, W = 106.
  constexpr int kPortraitX[4] = {25, 130, 245, 350};
  constexpr int kBoxSpan = 106;
  const int barH = hintBarHeight() - 2;
  const int topClamp = statusBarHeight() + 2;

  for (int i = 0; i < 4; ++i) {
    if (icons[i] == ButtonIcon::None) continue;
    int bx = 0, by = 0, bw = 0, bh = 0;
    const int p0 = (kPortraitX[i] * Canvas::kPanelH) / 480;
    const int span = (kBoxSpan * Canvas::kPanelH) / 480;
    const int p1 = p0 + span;
    switch (c.orientation()) {
      case Orientation::Portrait:
        bx = p0;
        by = c.height() - hintBarHeight() + 1;
        bw = span;
        bh = barH;
        break;
      case Orientation::PortraitFlipped:
        // Horizontally mirrored (x_flipped = kPanelH - 1 - x_portrait) at the top under the status bar.
        bx = Canvas::kPanelH - p1;
        by = topClamp;
        bw = span;
        bh = barH;
        break;
      case Orientation::LandscapeFlipped:
        // Left edge (physical bottom of portrait = right edge of panel = left edge when flipped).
        bx = 2;
        by = p0 < topClamp ? topClamp : p0;
        bw = kSideBarW;
        bh = p1 - by;
        break;
      case Orientation::Landscape: {
        // Right edge (panel py = 479 - x_portrait, so inverted top-to-bottom).
        const int y0 = Canvas::kPanelH - p1;
        const int y1 = Canvas::kPanelH - p0;
        bx = c.width() - kSideBarW - 2;
        by = y0 < topClamp ? topClamp : y0;
        bw = kSideBarW;
        bh = y1 - by;
        break;
      }
    }
    if (bw <= 0 || bh <= 0) continue;
    c.drawRect(bx, by, bw, bh);
    drawButtonIcon(c, icons[i], bx + bw / 2, by + bh / 2);
  }
}

namespace {
// Lays text out wrapped to `width`, drawing it if there is a canvas to draw on.
// Returns the y below the last line.
int wrapText(Canvas* c, const Font& font, int x, int y, int width, const char* text) {
  const int lineH = font.lineHeight + font.px / 8;
  const size_t len = std::strlen(text);
  size_t i = 0;
  while (i < len) {
    // Find the end of this visual line: [i, end), continuing at `next`.
    size_t end = i;
    size_t next = len;
    size_t brk = 0;
    bool haveBrk = false;
    int w = 0;
    size_t k = i;
    bool wrapped = false;
    while (k < len) {
      if (text[k] == '\n') {
        end = k;
        next = k + 1;
        wrapped = true;
        break;
      }
      size_t j = k;
      const uint32_t cp = utf8Next(text, len, j);
      const int adv = font.advance(cp);
      if (cp == ' ') {
        brk = j;
        haveBrk = true;
      } else if (w + adv > width && k > i) {
        end = haveBrk ? brk : k;
        next = end;
        wrapped = true;
        break;
      }
      w += adv;
      k = j;
    }
    if (!wrapped) end = len;
    if (c) c->drawText(font, x, y + font.ascent, text + i, end - i);
    y += lineH;
    i = next;
  }
  return y;
}
}  // namespace

int drawWrapped(Canvas& c, const Font& font, int x, int y, int width, const char* text) {
  return wrapText(&c, font, x, y, width, text);
}

TextArea textArea(const Canvas& c) {
  return noteTextArea(c, false);
}

TextArea noteTextArea(const Canvas& c, bool useNoteBar) {
  const int top = (useNoteBar ? kNoteBarH : statusBarHeight()) + kTextTopGap;
  return {kMargin, top, c.width() - 2 * kMargin, c.height() - top - kTextBottomGap};
}

int editorRows(const Canvas& c, const Font& font) {
  const int lineH = font.lineHeight + font.px / 8;
  const int rows = textArea(c).height / lineH;
  return rows < 1 ? 1 : rows;
}

namespace {
constexpr int kNoteIconW = 14;
constexpr int kNoteIconH = 18;

// A sheet of paper with a folded corner and two lines of writing.
void drawNoteIcon(Canvas& c, int x, int y, bool fg = true) {
  constexpr int kFold = 5;
  c.vline(x, y, kNoteIconH, fg);
  c.hline(x, y + kNoteIconH - 1, kNoteIconW, fg);
  c.hline(x, y, kNoteIconW - kFold, fg);
  c.vline(x + kNoteIconW - 1, y + kFold, kNoteIconH - kFold, fg);
  for (int i = 0; i <= kFold; ++i) c.pixel(x + kNoteIconW - 1 - kFold + i, y + i, fg);  // the fold
  c.vline(x + kNoteIconW - 1 - kFold, y, kFold, fg);
  c.hline(x + kNoteIconW - 1 - kFold, y + kFold, kFold, fg);
  c.hline(x + 3, y + 9, kNoteIconW - 6, fg);
  c.hline(x + 3, y + 13, kNoteIconW - 6, fg);
}

constexpr int kHomeIconW = 16;
constexpr int kHomeIconH = 16;

void drawHomeIcon(Canvas& c, int x, int y) {
  for (int i = 0; i <= 7; ++i) {
    c.hline(x + 7 - i, y + i, 2);
    c.hline(x + 7 + i, y + i, 2);
  }
  c.vline(x + 2, y + 7, 9);
  c.vline(x + 13, y + 7, 9);
  c.hline(x + 2, y + 15, 12);
  c.vline(x + 6, y + 10, 6);
  c.vline(x + 9, y + 10, 6);
  c.hline(x + 6, y + 10, 4);
}

constexpr int kRowIconW = 18;
constexpr int kRowIconH = 18;

// Two arrows passing each other, the upper one to the right and the lower one
// to the left: change over.
void drawSwitchIcon(Canvas& c, int x, int y) {
  c.fillRect(x, y + 4, 16, 2);
  c.fillRect(x + 2, y + 12, 16, 2);
  for (int i = 0; i <= 3; ++i) {
    c.hline(x + 16 - i, y + 4 - i, 2);   // the head of the upper arrow
    c.hline(x + 16 - i, y + 5 + i, 2);
    c.hline(x + i, y + 12 - i, 2);       // the head of the lower arrow
    c.hline(x + i, y + 13 + i, 2);
  }
}

// A bin with its lid and handle: forget, remove.
void drawTrashIcon(Canvas& c, int x, int y) {
  c.hline(x + 6, y, 6);           // handle
  c.vline(x + 6, y, 3);
  c.vline(x + 11, y, 3);
  c.fillRect(x + 1, y + 3, 16, 2);  // lid
  c.vline(x + 3, y + 5, 13);      // sides
  c.vline(x + 14, y + 5, 13);
  c.hline(x + 3, y + 17, 12);     // bottom
  c.vline(x + 7, y + 8, 7);       // ribs
  c.vline(x + 10, y + 8, 7);
}

void drawRowIcon(Canvas& c, RowIcon icon, int x, int y) {
  if (icon == RowIcon::Switch) drawSwitchIcon(c, x, y);
  if (icon == RowIcon::Trash) drawTrashIcon(c, x, y);
}

std::vector<std::string> wrapDetailLines(const Font& font, const std::string& detail, int maxWidth) {
  static const char kSep[] = " \xC2\xB7 ";
  if (detail.find(kSep) != std::string::npos) return wrapDetail(font, detail, maxWidth);
  std::vector<std::string> lines;
  const size_t len = detail.size();
  size_t i = 0;
  while (i < len) {
    size_t k = i;
    size_t brk = i;
    bool haveBrk = false;
    size_t end = i;
    size_t next = len;
    int w = 0;
    bool wrapped = false;
    while (k < len) {
      if (detail[k] == '\n') {
        end = k;
        next = k + 1;
        wrapped = true;
        break;
      }
      size_t j = k;
      const uint32_t cp = utf8Next(detail.data(), len, j);
      const int adv = font.advance(cp);
      if (cp == ' ') {
        brk = j;
        haveBrk = true;
      } else if (w + adv > maxWidth && k > i) {
        end = haveBrk ? brk : k;
        next = end;
        wrapped = true;
        break;
      }
      w += adv;
      k = j;
    }
    if (!wrapped) end = len;
    while (end > i && detail[end - 1] == ' ') --end;
    lines.emplace_back(detail, i, end - i);
    i = next;
  }
  return lines;
}
}  // namespace

std::vector<std::string> wrapDetail(const Font& font, const std::string& detail, int maxWidth) {
  static const char kSep[] = " \xC2\xB7 ";
  constexpr size_t kSepLen = sizeof(kSep) - 1;
  std::vector<std::string> lines;
  size_t lineStart = 0;  // where the current line begins
  size_t lineEnd = std::string::npos;  // end of the last part known to fit on it
  size_t pos = 0;
  while (lineStart < detail.size()) {
    const size_t sep = detail.find(kSep, pos);
    const size_t partEnd = sep == std::string::npos ? detail.size() : sep;
    const bool fits = font.textWidth(detail.data() + lineStart, partEnd - lineStart) <= maxWidth;
    if (!fits && lineEnd != std::string::npos) {
      // This part does not fit after the ones before it: it starts the next line.
      lines.emplace_back(detail, lineStart, lineEnd - lineStart);
      lineStart = lineEnd + kSepLen;
      lineEnd = std::string::npos;
      pos = lineStart;
      continue;
    }
    lineEnd = partEnd;  // fits, or is alone on the line and too wide whatever is done
    if (sep == std::string::npos) {
      lines.emplace_back(detail, lineStart, lineEnd - lineStart);
      break;
    }
    pos = sep + kSepLen;
  }
  return lines;
}

void Menu::moveUp() {
  if (items.empty()) return;
  selected = selected > 0 ? selected - 1 : static_cast<int>(items.size()) - 1;
}

void Menu::moveDown() {
  if (items.empty()) return;
  selected = selected + 1 < static_cast<int>(items.size()) ? selected + 1 : 0;
}

int MenuLayout::hitTestRow(int x, int y) const {
  if (x < area.x - kMargin || x >= area.x + area.width + kMargin) return -1;
  for (const MenuRowHit& r : rows) {
    if (y >= r.y && y < r.y + r.h) return r.index;
  }
  return -1;
}

MenuLayout Menu::draw(Canvas& c, bool reserveButtonBar, bool showBackChevron) const {
  MenuLayout layout;
  const TextArea area = controlArea(c, reserveButtonBar);
  layout.area = area;
  const Font& tf = uiBoldFont();
  const Font& f = uiFont();
  const Font& df = smallFont();
  const Font& vf = face(Face::Bold, 0);
  int y = area.y;
  const bool touch = !reserveButtonBar;
  // Two looks. Bubble: the rounded touch UI, with note cards and dotted rules.
  // List: plain rows under a bold title, worked with buttons or by touch.
  const bool bubble = touch && !g_plainUi;
  const int rowPad = bubble ? kTouchRowPad : touch ? kListTouchRowPad : kRowPad;
  const int rowH = f.lineHeight + 2 * rowPad;
  const int detailH = df.lineHeight + 2;
  // With buttons (no touch screen) the menu is plain text: a bold title, then
  // one row per item, notes included.
  const bool textTitle = !bubble && !title.empty();
  const int listTitleH = touch ? std::max(tf.lineHeight + 12, 46) : tf.lineHeight + 12;
  int titleH = showBackChevron ? (kBackBtnD + 4 + 10) : textTitle ? listTitleH : 0;
  layout.titleY = y;
  layout.titleH = titleH;
  const int statCols =
      (stats.size() == 1) ? 1 : ((area.width >= 600 && stats.size() <= 4) ? static_cast<int>(stats.size()) : 2);
  const int statRows = stats.empty() ? 0 : (static_cast<int>(stats.size()) + statCols - 1) / statCols;
  bool hasSub = false;
  for (const MenuStat& s : stats) {
    if (!s.subvalue.empty()) hasSub = true;
  }
  const int headH = hasSub ? vf.lineHeight + 12 : 0;
  const int cellH = hasSub ? headH + f.lineHeight + df.lineHeight + 16 : df.lineHeight + vf.lineHeight + 16;
  const int cardH = statRows * cellH;
  const int cardBlockH = stats.empty() ? 0 : cardH + (bubble ? 10 : 8);
  const int count = static_cast<int>(items.size());
  constexpr int kMarkerW = 6;
  constexpr int kLabelIndent = 16;
  constexpr int kCardR = 22;
  constexpr int kCardShadow = 4;
  constexpr int kCardPadX = 18;
  constexpr int kCardPadY = 10;
  constexpr int kCardGap = 10;
  // Plain menus: each note sits in a thin outline with a folded corner.
  constexpr int kNoteBoxX = 12;    // left edge of the outline, past the selection bar
  constexpr int kNoteBoxPad = 8;   // outline to its contents
  constexpr int kNoteBoxGap = 4;   // above and below the row's text, inside the outline
  constexpr int kNoteFold = 10;
  constexpr int kPlusW = 13;
  constexpr int kSyncBoxX = 14;         // past the 6px selection bar
  constexpr int kSyncCardR = 8;
  constexpr int kSyncLogoSize = 48;
  constexpr int kSyncLogoPadX = 18;
  constexpr int kSyncLogoGap = 16;
  constexpr int kSyncGlyphR = 11;
  constexpr int kSyncGlyphRight = 34;   // glyph center distance from card right edge
  // The cards of Sync / Save are set close: three of them, and a row between,
  // fit on one page of the smallest screen held sideways (480 pixels high).
  constexpr int kSyncPadY = 5;
  constexpr int kSyncTopGap = 1;
  constexpr int kSyncBottomGap = 2;
  const int syncTitleAsc = (tf.px * 4) / 5;  // a card's padding to the baseline of its title
  const int syncLineStep = df.px + 5;        // one line of a card to the next
  const int syncDescent = (df.px * 3) / 10;  // room under the last line
  constexpr int kStippleRuleGap = 10;   // vertical gap below ruleAbove before stipple row
  constexpr int kBodyGap = 14;          // vertical gap below Menu::body before items
  const int cardW = area.width - kCardShadow;
  const int labelIndent = bubble ? 0 : kLabelIndent;
  auto labelXOf = [&](const MenuItem& it) {
    if (it.syncCard) return (bubble ? area.x : area.x + kSyncBoxX) + kSyncLogoPadX + kSyncLogoSize + kSyncLogoGap;
    if (it.stippleSelect) return (bubble ? area.x : area.x + kSyncBoxX) + 16;
    if (it.note && bubble) return area.x + kCardPadX + kNoteIconW + 10;
    if (it.note) return area.x + kNoteBoxX + kNoteBoxPad + kNoteIconW + 8;
    if (it.boxed && !bubble) {
      return area.x + kNoteBoxX + kNoteBoxPad + (it.icon != RowIcon::None ? kRowIconW + 8 : 0);
    }
    if (it.icon != RowIcon::None) return area.x + labelIndent + kRowIconW + 8;
    if (it.plus && !bubble) return area.x + labelIndent + kPlusW + 8;
    if (it.check) return area.x + labelIndent + kCheckIconW + 8;
    return area.x + labelIndent + (it.home ? kHomeIconW + 8 : 0);
  };
  auto detailOf = [&](const MenuItem& it) {
    if (it.syncCard) {
      std::vector<std::string> lines;
      size_t start = 0;
      while (start < it.detail.size()) {
        const size_t nl = it.detail.find('\n', start);
        const size_t end = nl == std::string::npos ? it.detail.size() : nl;
        if (end > start) lines.emplace_back(it.detail, start, end - start);
        if (nl == std::string::npos) break;
        start = nl + 1;
      }
      return lines;
    }
    const int rightLimit = !it.note ? (area.x + area.width)
                           : bubble  ? (area.x + cardW - kCardPadX)
                                    : (area.x + area.width - kNoteBoxPad);
    return wrapDetailLines(df, it.detail, rightLimit - labelXOf(it));
  };
  // Row heights are needed several times over for paging; work the wrapping out once.
  std::vector<uint8_t> detailRows(items.size(), 0);
  for (size_t i = 0; i < items.size(); ++i) {
    if (items[i].detail.empty()) continue;
    const size_t n = detailOf(items[i]).size();
    detailRows[i] = static_cast<uint8_t>(n > 255 ? 255 : n);
  }
  auto cardHeightOf = [&](int i) {
    const int lines = detailRows[static_cast<size_t>(i)];
    int ch = kCardPadY + f.lineHeight + (lines > 0 ? (4 + lines * detailH) : 0) + kCardPadY;
    if (ch < 56) ch = 56;
    return ch;
  };
  auto syncCardHeightOf = [&](int i) {
    const int lines = detailRows[static_cast<size_t>(i)];
    int ch = 2 * kSyncPadY + syncTitleAsc + lines * syncLineStep + syncDescent;
    if (ch < kSyncLogoSize + 8) ch = kSyncLogoSize + 8;  // never less than its mark
    return ch;
  };
  auto heightOf = [&](int i) {
    const MenuItem& it = items[static_cast<size_t>(i)];
    if (it.syncCard) return kSyncTopGap + syncCardHeightOf(i) + kSyncBottomGap;
    if (bubble && it.note) return cardHeightOf(i) + kCardShadow + kCardGap;
    return rowH + detailRows[static_cast<size_t>(i)] * detailH + ((it.note || it.boxed) ? 2 * kNoteBoxGap : 0) +
           (it.stippleSelect && it.ruleAbove ? kStippleRuleGap : 0);
  };

  // Rows differ in height, so pages are found by filling the space top-down. A
  // page always takes at least one row, however tall.
  std::vector<int> pageStarts;
  int page = 0;
  int first = 0;  // first row of the page that holds the selection
  auto computePages = [&](int hAvail) {
    pageStarts.clear();
    page = 0;
    first = 0;
    for (int i = 0; i < count;) {
      const int start = i;
      pageStarts.push_back(start);
      int used = 0;
      do {
        used += heightOf(i);
        ++i;
      } while (i < count && used + heightOf(i) <= hAvail);
      if (selected >= start && selected < i) {
        page = static_cast<int>(pageStarts.size()) - 1;
        first = start;
      }
    }
  };
  const int bodyBlockH = body.empty() ? 0 : (wrapText(nullptr, df, area.x, 0, area.width, body.c_str()) + kBodyGap);
  const bool noteCards = bubble && !items.empty() && items[0].note;
  int avail = area.height - titleH - cardBlockH - bodyBlockH - (noteCards ? 4 : 0);
  computePages(avail);
  if (!showBackChevron && !textTitle && pageStarts.size() > 1) {
    titleH = bubble ? 40 : (df.lineHeight + 8);
    layout.titleH = titleH;
    avail = area.height - titleH - cardBlockH - bodyBlockH - (noteCards ? 4 : 0);
    computePages(avail);
  }
  // The Back button is on the first page only: it is reached by going up from
  // the first row, which no other page has. So when it has the focus, the first
  // page is the one shown.
  if (showBackChevron && backFocused) {
    page = 0;
    first = 0;
  }
  const bool drawBack = showBackChevron && page == 0;
  const int pages = pageStarts.empty() ? 1 : static_cast<int>(pageStarts.size());
  layout.page = page;
  layout.pages = pages;
  if (pages > 1) {
    layout.prevPageIndex = pageStarts[static_cast<size_t>((page + pages - 1) % pages)];
    layout.nextPageIndex = pageStarts[static_cast<size_t>((page + 1) % pages)];
  }

  if (drawBack) {
    drawBackButton(c, area.x, y, backFocused);
    layout.backX = area.x;
    layout.backY = y;
    layout.backW = kBackBtnD;
    layout.backH = kBackBtnD;
  }
  // By bubble, the title sits beside the Back button, level with the page buttons.
  // On later pages, where there is no Back button, it starts at the left edge;
  // the height of the heading is the same on every page.
  const int headCy = showBackChevron ? (y + kBackBtnD / 2) : (y + titleH / 2 - (textTitle ? 5 : 0));
  const int headX = area.x + (drawBack ? kBackBtnD + 12 : 0);
  const int headBase = headCy - tf.lineHeight / 2 + tf.ascent;
  int rightX = area.x + area.width;
  if (pages > 1) {
    if (touch) {
      layout.pageNav = drawPageNav(c, rightX, headCy, page, pages);
      rightX = layout.pageNav.prevX - 12;
    } else {
      char buf[24];
      snprintf(buf, sizeof(buf), "%d/%d", page + 1, pages);
      const Font& sf = smallFont();
      const int numW = sf.textWidth(buf);
      const int pageBase = showBackChevron ? (headCy - sf.lineHeight / 2 + sf.ascent)
                                           : (y + (textTitle ? tf.ascent : sf.ascent));
      c.drawText(sf, rightX - numW, pageBase, buf);
      rightX -= numW + 16;
    }
  }
  if (!badge.empty()) {
    const int titleW = textTitle ? tf.textWidth(title.c_str()) : 0;
    const int minBadgeX = headX + (textTitle ? titleW + 16 : 0);
    const int iconW = badgeCheck ? (kCheckIconW + 8) : 0;
    const int maxTextW = rightX - minBadgeX - iconW;
    if (maxTextW > 0) {
      const int rawW = f.textWidth(badge.c_str());
      const int drawW = rawW < maxTextW ? rawW : maxTextW;
      const int badgeX = rightX - drawW - iconW;
      const int badgeBase = showBackChevron ? (headCy - f.lineHeight / 2 + f.ascent)
                                            : (y + (textTitle ? tf.ascent : f.ascent));
      if (badgeCheck) {
        const int cy = badgeBase - (f.ascent * 2) / 5;
        drawCheckIcon(c, badgeX, cy - kCheckIconH / 2);
      }
      c.drawTextEllipsis(f, badgeX + iconW, badgeBase, badge.c_str(), drawW);
      rightX = badgeX - 16;
    }
  }
  if (textTitle) {
    const int titleBase = (touch || showBackChevron) ? headBase : (y + tf.ascent);
    const int titleX = (touch || showBackChevron) ? headX : area.x;
    c.drawTextEllipsis(tf, titleX, titleBase, title.c_str(), rightX - titleX);
  }
  if (showBackChevron && bubble) c.hline(area.x, y + titleH - 6, area.width);
  y += titleH;
  if (!stats.empty()) {
    c.drawRect(area.x, y, area.width, cardH);
    const int colW = area.width / statCols;
    for (int col = 1; col < statCols; ++col) {
      c.vline(area.x + col * colW, y, cardH);
    }
    for (int r = 1; r < statRows; ++r) {
      c.hline(area.x, y + r * cellH, area.width);
    }
    if (hasSub) {
      for (int r = 0; r < statRows; ++r) {
        c.hline(area.x, y + r * cellH + headH, area.width);
      }
    }
    constexpr int kCellPadX = 12;
    for (size_t si = 0; si < stats.size(); ++si) {
      const int r = static_cast<int>(si) / statCols;
      const int col = static_cast<int>(si) % statCols;
      const int cx = area.x + col * colW;
      const int cy = y + r * cellH;
      const int cw = (col + 1 == statCols) ? (area.width - col * colW) : colW;
      const int maxTextW = cw - 2 * kCellPadX;
      if (maxTextW <= 0) continue;
      if (hasSub) {
        c.drawTextEllipsis(vf, cx + kCellPadX, cy + 6 + vf.ascent, stats[si].label.c_str(), maxTextW);
        const int bodyTop = cy + headH + 6;
        c.drawTextEllipsis(f, cx + kCellPadX, bodyTop + f.ascent, stats[si].value.c_str(), maxTextW);
        if (!stats[si].subvalue.empty()) {
          c.drawTextEllipsis(df, cx + kCellPadX, bodyTop + f.lineHeight + 4 + df.ascent, stats[si].subvalue.c_str(),
                             maxTextW);
        }
      } else {
        c.drawTextEllipsis(df, cx + kCellPadX, cy + 6 + df.ascent, stats[si].label.c_str(), maxTextW);
        c.drawTextEllipsis(vf, cx + kCellPadX, cy + 6 + df.lineHeight + 4 + vf.ascent, stats[si].value.c_str(),
                           maxTextW);
      }
    }
    y += cardBlockH;
  }
  if (!body.empty()) {
    y = drawWrapped(c, df, area.x, y, area.width, body.c_str()) + kBodyGap;
  }
  // The selected row is marked only by a bar at its left. Moving the selection
  // then changes two small rectangles and no text, which is what a quick
  // e-paper update handles best.
  if (noteCards) y += 4;
  int used = 0;
  for (int i = first; i < count; ++i) {
    const MenuItem& it = items[static_cast<size_t>(i)];
    const int h = heightOf(i);
    if (i > first && used + h > avail) break;
    used += h;
    if (it.note && bubble) {
      const int noteCardH = cardHeightOf(i);
      const bool sel = !bubble && i == selected;
      drawShadowCard(c, area.x, y, cardW, noteCardH, kCardR, sel);
      const bool fg = !sel;
      const int labelX = labelXOf(it);
      const int maxTextW = area.x + cardW - kCardPadX - labelX;
      const int baseline = y + kCardPadY + f.ascent;
      drawNoteIcon(c, area.x + kCardPadX, baseline - kNoteIconH, fg);
      int titleMaxW = maxTextW;
      if (!it.value.empty() && it.value != ">") {
        const int tagW = df.textWidth(it.value.c_str());
        c.drawText(df, area.x + cardW - kCardPadX - tagW, baseline, it.value.c_str(), fg);
        titleMaxW -= tagW + 10;
      }
      c.drawTextEllipsis(f, labelX, baseline, it.label.c_str(), titleMaxW, fg);
      if (!it.detail.empty()) {
        int detailBase = y + kCardPadY + f.lineHeight + 4 + df.ascent;
        for (const std::string& line : detailOf(it)) {
          c.drawTextEllipsis(df, labelX, detailBase, line.c_str(), maxTextW, fg);
          detailBase += detailH;
        }
      }
      layout.rows.push_back({i, y, noteCardH});
      y += h;
      continue;
    }
    if (it.syncCard) {
      const int ch = syncCardHeightOf(i);
      const int boxX = bubble ? area.x : (area.x + kSyncBoxX);
      const int boxW = area.x + area.width - boxX;
      const int boxY = y + kSyncTopGap;
      const bool focused = !bubble && i == selected && !backFocused;
      const bool highlighted = bubble || focused;
      if (focused) c.fillRect(area.x, boxY, kMarkerW, ch);
      drawRoundedCard(c, boxX, boxY, boxW, ch, kSyncCardR, highlighted ? 2 : 1, highlighted);
      const int logoX = boxX + kSyncLogoPadX;
      const int logoY = boxY + (ch - kSyncLogoSize) / 2;
      if (it.cardIcon == CardIcon::Hotspot) {
        drawHotspotIcon(c, logoX, logoY);
      } else if (it.cardIcon == CardIcon::HomeWifi) {
        drawHomeWifiIcon(c, logoX, logoY);
      } else if (it.cardIcon == CardIcon::Nextcloud) {
        drawCloudLogo(c, logoX, logoY);
      } else {
        drawDriveLogo(c, logoX, logoY);
      }
      const int labelX = labelXOf(it);
      const int maxTextW = (boxX + boxW - (kSyncGlyphRight + kSyncGlyphR + 14)) - labelX;
      const std::vector<std::string> detailLines = it.detail.empty() ? std::vector<std::string>{} : detailOf(it);
      const int textBlockH = syncTitleAsc + static_cast<int>(detailLines.size()) * syncLineStep + syncDescent;
      const int titleBase = boxY + (ch - textBlockH) / 2 + syncTitleAsc;
      c.drawTextEllipsis(tf, labelX, titleBase, it.label.c_str(), maxTextW);
      int detailBase = titleBase;
      for (const std::string& line : detailLines) {
        detailBase += syncLineStep;
        c.drawTextEllipsis(df, labelX, detailBase, line.c_str(), maxTextW);
      }
      if (it.cardIcon == CardIcon::Drive || it.cardIcon == CardIcon::Nextcloud) {
        drawSyncGlyph(c, boxX + boxW - kSyncGlyphRight, boxY + ch / 2, kSyncGlyphR);
      } else {
        drawTransferGlyph(c, boxX + boxW - kSyncGlyphRight, boxY + ch / 2, kSyncGlyphR);
      }
      layout.rows.push_back({i, boxY, ch});
      y += h;
      continue;
    }
    const int ruleGap = (it.stippleSelect && it.ruleAbove && i > first) ? kStippleRuleGap : 0;
    if (it.ruleAbove && i > first) {
      const int ruleX = it.stippleSelect ? (bubble ? area.x : area.x + kSyncBoxX) : (area.x + labelIndent);
      c.hline(ruleX, y, area.x + area.width - ruleX);
    }
    const int rowTop = y + ruleGap;
    const int rowBodyH = h - ruleGap;
    layout.rows.push_back({i, rowTop, rowBodyH});
    if (!bubble && i == selected && !backFocused) {
      c.fillRect(area.x, rowTop + 3, kMarkerW, rowBodyH - 6);
      if (it.stippleSelect) {
        fillRoundedStipple(c, area.x + kSyncBoxX, rowTop + 2, area.width - kSyncBoxX, rowBodyH - 4, kSyncCardR);
      }
    }
    const bool boxed = it.boxed && !bubble && !it.note;
    const int textTop = rowTop + ((it.note || boxed) ? kNoteBoxGap : 0);
    const int baseline = textTop + rowPad + f.ascent;
    if (boxed) {
      // A full rectangle round the row, as wide as a note's outline.
      const int x0 = area.x + kNoteBoxX, x1 = area.x + area.width - 1;
      const int y0 = y + 2, y1 = y + h - 3;
      c.hline(x0, y0, x1 - x0 + 1);
      c.hline(x0, y1, x1 - x0 + 1);
      c.vline(x0, y0, y1 - y0 + 1);
      c.vline(x1, y0, y1 - y0 + 1);
    }
    if (it.note) {
      const int x0 = area.x + kNoteBoxX, x1 = area.x + area.width - 1;
      const int y0 = y + 2, y1 = y + h - 3;
      c.vline(x0, y0, y1 - y0 + 1);
      c.hline(x0, y1, x1 - x0 + 1);
      c.hline(x0, y0, x1 - x0 + 1 - kNoteFold);
      c.vline(x1, y0 + kNoteFold, y1 - y0 + 1 - kNoteFold);
      for (int k = 0; k <= kNoteFold; ++k) c.pixel(x1 - kNoteFold + k, y0 + k);  // the fold
      c.vline(x1 - kNoteFold, y0, kNoteFold);
      c.hline(x1 - kNoteFold, y0 + kNoteFold, kNoteFold);
    }
    const bool showSubmenu = it.submenu || it.value == ">";
    const bool hasValue = !it.value.empty() && it.value != ">";
    // Inside a rectangle, what is on the right keeps clear of its line.
    int rightUsed = boxed ? kNoteBoxPad : 0;
    if (showSubmenu) {
      drawTriangleRight(c, area.x + area.width - rightUsed - kTriW, baseline - (f.ascent * 2) / 5, kTriHalfH);
      rightUsed += kTriW + 12;
    }
    if (hasValue) {
      if (it.note) {
        // Small file-format tag (e.g. ".rtf" / ".md") tucked into the upper right
        // of the note card, just left of the dog-eared corner fold.
        const int tagW = df.textWidth(it.value.c_str());
        const int tagX = area.x + area.width - 1 - kNoteFold - 6 - tagW;
        const int tagY = (y + 2) + 4 + df.ascent;
        c.drawText(df, tagX, tagY, it.value.c_str());
        rightUsed = kNoteFold + 6 + tagW + 10;
      } else {
        const int valueW = f.textWidth(it.value.c_str());
        c.drawText(f, area.x + area.width - rightUsed - valueW, baseline, it.value.c_str());
        rightUsed += valueW + 16;
      }
    }
    const int labelX = labelXOf(it);
    if (it.home) drawHomeIcon(c, area.x + labelIndent, baseline - kHomeIconH + 1);
    if (it.note) drawNoteIcon(c, area.x + kNoteBoxX + kNoteBoxPad, baseline - kNoteIconH);
    if (it.plus && !bubble) {
      const int px = area.x + labelIndent, cy = baseline - (f.ascent * 2) / 5;
      c.fillRect(px, cy - 1, kPlusW, 2);
      c.fillRect(px + kPlusW / 2 - 1, cy - kPlusW / 2, 2, kPlusW);
    }
    if (it.check) {
      const int cy = baseline - (f.ascent * 2) / 5;
      drawCheckIcon(c, area.x + labelIndent, cy - kCheckIconH / 2);
    }
    if (it.icon != RowIcon::None && !it.note) {
      const int cy = baseline - (f.ascent * 2) / 5;
      drawRowIcon(c, it.icon, labelX - kRowIconW - 8, cy - kRowIconH / 2);
    }
    c.drawTextEllipsis(f, labelX, baseline, it.label.c_str(),
                       area.x + area.width - labelX - (it.note && hasValue ? rightUsed : rightUsed + (it.note ? kNoteFold + 2 : 0)));
    if (!it.detail.empty()) {
      int detailBase = textTop + rowH - rowPad + 2 + df.ascent;
      const int detailRight = area.x + area.width - (it.note ? kNoteBoxPad : 0);
      for (const std::string& line : detailOf(it)) {
        c.drawTextEllipsis(df, labelX, detailBase, line.c_str(), detailRight - labelX);
        detailBase += detailH;
      }
    }
    if (bubble) {
      for (int dx = area.x + labelIndent; dx < area.x + area.width; dx += 4) {
        c.pixel(dx, y + h - 1);
      }
    }
    y += h;
  }
  return layout;
}

bool TextField::insert(char ch) {
  if (ch < 0x20 || ch > 0x7E || text.size() >= maxLen) return false;
  text.push_back(ch);
  return true;
}

bool TextField::backspace() {
  if (text.empty()) return false;
  text.pop_back();
  return true;
}

TextEntryLayout drawTextEntry(Canvas& c, const char* title, const char* prompt, const TextField& field,
                              const char* error, bool reserveButtonBar) {
  const TextArea area = controlArea(c, reserveButtonBar);
  const Font& tf = uiBoldFont();
  const Font& f = uiFont();
  int y = area.y;
  if (title && *title) {
    c.drawTextEllipsis(tf, area.x, y + tf.ascent, title, area.width);
    y += tf.lineHeight + 12;
  }
  if (prompt && *prompt) y = drawWrapped(c, f, area.x, y, area.width, prompt) + 8;

  const int boxTop = y;
  const int boxH = f.lineHeight + 16;
  c.drawRect(area.x, boxTop, area.width, boxH);
  c.drawRect(area.x + 1, boxTop + 1, area.width - 2, boxH - 2);
  const int innerW = area.width - 24;
  const int baseline = boxTop + 8 + f.ascent;

  // Masked fields show bullets for everything but the character just typed.
  std::string shown;
  if (field.masked) {
    for (size_t i = 0; i + 1 < field.text.size(); ++i) shown += "\xE2\x80\xA2";
    if (!field.text.empty()) shown.push_back(field.text.back());
  } else {
    shown = field.text;
  }
  // Keep the end of long input visible: drop characters from the front until it fits.
  size_t start = 0;
  const size_t len = shown.size();
  while (start < len && f.textWidth(shown.c_str() + start, len - start) > innerW) {
    start += utf8Len(shown.c_str(), len, start);
  }
  const int endX = c.drawText(f, area.x + 12, baseline, shown.c_str() + start, len - start);
  c.fillRect(endX + 1, boxTop + 8, 2, f.lineHeight);
  y += boxH + 12;

  if (error && *error) y = drawWrapped(c, f, area.x, y, area.width, error) + 12;
  return {area.x, boxTop, area.width, boxH, y};
}

TextEntryAction TextEntryActionsLayout::hitTest(int x, int y) const {
  constexpr int kPad = 4;
  for (const TextEntryTarget& t : targets) {
    if (x >= t.x - kPad && x < t.x + t.w + kPad && y >= t.y - kPad && y < t.y + t.h + kPad) {
      return t.action;
    }
  }
  return TextEntryAction::None;
}

TextEntryActionsLayout drawTextEntryActions(Canvas& c, int y, const char* okLabel, bool kbActive,
                                            bool reserveButtonBar) {
  TextEntryActionsLayout layout;
  const TextArea area = controlArea(c, reserveButtonBar);
  const Font& f = uiFont();
  const Font& bf = uiBoldFont();

  constexpr int kBtnH = 48;
  constexpr int kShadow = 4;
  constexpr int kGap = 14;
  const int fullW = area.width - kShadow;
  const int kbD = kBtnH;
  const int remW = fullW - kbD - 2 * kGap;
  const int cancelW = remW / 2;
  const int okW = remW - cancelW;

  const int cancelX = area.x;
  drawShadowPill(c, cancelX, y, cancelW, kBtnH, false);
  const char* cancelLbl = "Cancel";
  const int cw = f.textWidth(cancelLbl);
  c.drawText(f, cancelX + (cancelW - cw) / 2, y + (kBtnH - f.lineHeight) / 2 + f.ascent, cancelLbl, true);
  layout.targets.push_back({TextEntryAction::Cancel, cancelX, y, cancelW, kBtnH});

  const int okX = cancelX + cancelW + kGap;
  drawShadowPill(c, okX, y, okW, kBtnH, true);
  const char* confirmLbl = (okLabel && *okLabel) ? okLabel : "OK";
  const int ow = bf.textWidth(confirmLbl);
  c.drawText(bf, okX + (okW - ow) / 2, y + (kBtnH - bf.lineHeight) / 2 + bf.ascent, confirmLbl, false);
  layout.targets.push_back({TextEntryAction::Confirm, okX, y, okW, kBtnH});

  const int kbX = okX + okW + kGap;
  drawShadowPill(c, kbX, y, kbD, kbD, kbActive);
  drawBoldKeyboardIcon(c, kbX + kbD / 2, y + kbD / 2, !kbActive);
  layout.targets.push_back({TextEntryAction::Keyboard, kbX, y, kbD, kbD});

  return layout;
}

int TextEntryListLayout::hitTestRow(int /*x*/, int y) const {
  for (const MenuRowHit& r : rows) {
    if (y >= r.y && y < r.y + r.h) return r.index;
  }
  return -1;
}

TextEntryListLayout drawTextEntryList(Canvas& c, int y, int selected, const char* okLabel,
                                      const char* formatLabel, const char* formatValue,
                                      bool reserveButtonBar) {
  TextEntryListLayout layout;
  const TextArea area = controlArea(c, reserveButtonBar);
  const Font& f = uiFont();
  constexpr int kMarkerW = 5;
  constexpr int kLabelX = 14;
  constexpr int kPad = 10;
  constexpr int kTriW = 8;
  constexpr int kTriHalfH = 5;
  const int rowH = f.lineHeight + 2 * kPad;

  // Row 0: Create (plain row with right-pointing triangle, matching submenu rows).
  {
    if (selected == 0) c.fillRect(area.x, y + 3, kMarkerW, rowH - 6);
    const int baseline = y + kPad + f.ascent;
    drawTriangleRight(c, area.x + area.width - kTriW, baseline - (f.ascent * 2) / 5, kTriHalfH);
    const char* lbl = (okLabel && *okLabel) ? okLabel : "Create";
    c.drawTextEllipsis(f, area.x + kLabelX, baseline, lbl, area.width - kLabelX - kTriW - 12);
    layout.rows.push_back({0, y, rowH});
    y += rowH;
  }

  // Row 1: File format | Rich Text (.rtf) / Markdown (.md)
  {
    if (selected == 1) c.fillRect(area.x, y + 3, kMarkerW, rowH - 6);
    const int baseline = y + kPad + f.ascent;
    const char* val = formatValue ? formatValue : "";
    const int valW = f.textWidth(val);
    const int valX = area.x + area.width - valW;
    if (*val) c.drawText(f, valX, baseline, val);
    const int labelX = area.x + kLabelX;
    const int maxLabelW = (valW > 0 ? valX - 16 : area.x + area.width) - labelX;
    c.drawTextEllipsis(f, labelX, baseline, formatLabel ? formatLabel : "File format", maxLabelW);
    layout.rows.push_back({1, y, rowH});
  }

  return layout;
}

void drawMessage(Canvas& c, const char* title, const char* body) {
  const TextArea area = dialogArea(c);
  const Font& tf = uiBoldFont();
  int y = area.y;
  if (title && *title) {
    c.drawTextEllipsis(tf, area.x, y + tf.ascent, title, area.width);
    y += tf.lineHeight + 12;
  }
  if (body && *body) drawWrapped(c, uiFont(), area.x, y, area.width, body);
}

std::string shareQrText(const ShareScreen& s) {
  if (!s.hotspot) return "http://" + s.ip + "/";
  // In a Wi-Fi code these characters are escaped (the names made here have none).
  auto escaped = [](const std::string& v) {
    std::string out;
    for (const char ch : v) {
      if (ch == '\\' || ch == ';' || ch == ',' || ch == ':' || ch == '"') out += '\\';
      out += ch;
    }
    return out;
  };
  return "WIFI:T:WPA;S:" + escaped(s.network) + ";P:" + escaped(s.password) + ";;";
}

void drawShareScreen(Canvas& c, const ShareScreen& s, int size, QrModuleFn module, void* ctx) {
  std::string title;
  std::string body;
  if (s.hotspot) {
    title = "Sharing from this device's hotspot";
    body = "1. On your computer, join this Wi-Fi network (a phone can scan the code):\n" + s.network +
           "\nPassword: " + s.password + "\n2. Open this address in a browser:";
  } else {
    title = "Sharing on \"" + s.network + "\"";
    body = "On a computer or phone on the same Wi-Fi network, open ";
    if (!s.host.empty()) body += "http://" + s.host + " in a browser, or ";
    body += s.host.empty() ? "this address in a browser (a phone can scan the code):"
                           : "this address (a phone can scan the code):";
  }
  if (size > 0 && module) {
    drawQr(c, title.c_str(), body.c_str(), s.ip.c_str(), size, module, ctx);
  } else {
    body += "\n\n" + s.ip;
    drawMessage(c, title.c_str(), body.c_str());
  }
  char hint[96];
  const char* stop = s.touch ? "Tap to stop" : "Any button: stop";
  if (s.received + s.sent + s.removed == 0) {
    snprintf(hint, sizeof(hint), "Sharing...   %s", stop);
  } else {
    snprintf(hint, sizeof(hint), "Received %u, sent %u, deleted %u   %s", static_cast<unsigned>(s.received),
             static_cast<unsigned>(s.sent), static_cast<unsigned>(s.removed), stop);
  }
  drawHintBar(c, hint);
}

void drawQr(Canvas& c, const char* title, const char* body, const char* code, int size, QrModuleFn module,
            void* ctx) {
  const TextArea area = dialogArea(c);
  const Font& tf = uiBoldFont();
  int y = area.y;
  c.drawTextEllipsis(tf, area.x, y + tf.ascent, title, area.width);
  y += tf.lineHeight + 12;
  const int availH = area.y + area.height - y;

  constexpr int kQuiet = 4;  // quiet-zone modules on each side, per the QR spec
  const bool sideBySide = !c.isPortrait();
  const int maxPx = sideBySide ? availH : (availH * 55 / 100 < area.width ? availH * 55 / 100 : area.width);
  int scale = maxPx / (size + 2 * kQuiet);
  if (scale < 1) scale = 1;
  const int qrPx = scale * (size + 2 * kQuiet);
  const int qx = sideBySide ? area.x : area.x + (area.width - qrPx) / 2;
  for (int my = 0; my < size; ++my) {
    for (int mx = 0; mx < size; ++mx) {
      if (module(ctx, mx, my)) c.fillRect(qx + (mx + kQuiet) * scale, y + (my + kQuiet) * scale, scale, scale);
    }
  }

  int tx = area.x;
  int ty = y + qrPx + 8;
  int tw = area.width;
  if (sideBySide) {
    tx = area.x + qrPx + 16;
    ty = y + 4;
    tw = area.x + area.width - tx;
  }
  if (body && *body) ty = drawWrapped(c, uiFont(), tx, ty, tw, body) + 10;
  if (code && *code) {
    const Font& cf = face(Face::Bold, 4);
    c.drawText(cf, tx, ty + cf.ascent, code);
  }
}

namespace {
// Text with extra space between its letters; returns its width. Draws nothing when c is null.
int drawSpaced(Canvas* c, const Font& f, int x, int baseline, const char* text, int extra, bool black) {
  const int start = x;
  for (const char* p = text; *p; ++p) {
    if (c) c->drawGlyph(f, x, baseline, static_cast<unsigned char>(*p), black);
    x += f.advance(static_cast<unsigned char>(*p)) + extra;
  }
  return x - start - (*text ? extra : 0);
}
}  // namespace

void drawSleepScreen(Canvas& c, const char* warning) {
  const int w = c.width();
  const int h = c.height();
  const bool tall = h > w;
  const bool white = false;  // the `black` argument of the drawing calls
  c.fillRect(0, 0, w, h);
  c.drawRect(12, 12, w - 24, h - 24, white);
  c.drawRect(13, 13, w - 26, h - 26, white);

  // The mark: X, black in a white block, then "Type" and a text cursor.
  const Font& logo = kFont_logo;
  const Glyph& gx = logo.glyph('X');
  const int cap = gx.top;  // height of a capital
  const int pad = 14;
  const int block = cap + 2 * pad;
  const int gap = 10;
  const int typeW = logo.textWidth("Type");
  const int cursorGap = 8;
  const int cursorW = 9;
  const int x = (w - (block + gap + typeW + cursorGap + cursorW)) / 2;
  const int base = h * (tall ? 40 : 44) / 100;
  fillRounded(c, x, base - cap - pad, block, block, 10, white);
  c.drawGlyph(logo, x + (block - gx.width) / 2 - gx.left, base, 'X', true);
  c.drawText(logo, x + block + gap, base, "Type", white);
  c.fillRect(x + block + gap + typeW + cursorGap, base - cap - pad, cursorW, block, white);

  // A page of writing under it, the last line stopped short.
  static const int kLines[] = {100, 93, 100, 80, 100, 42};
  const int lines = tall ? 6 : 3;
  const int lineW = 320;
  int y = base + pad + (tall ? 64 : 38);
  for (int i = 0; i < lines; ++i) {
    const int pct = i == lines - 1 ? 42 : kLines[i];
    c.fillRect((w - lineW) / 2, y, lineW * pct / 100, 2, white);
    y += 24;
  }

  const Font& f = smallFont();
  static const char kTag[] = "WRITE. NOTHING ELSE.";
  const int tagW = drawSpaced(nullptr, f, 0, 0, kTag, 6, white);
  drawSpaced(&c, f, (w - tagW) / 2, y + (tall ? 30 : 14) + f.ascent, kTag, 6, white);

  static const char kHint[] = "Hold the power button to wake";
  const int hintBase = h - (tall ? 70 : 44) + f.ascent;
  c.drawText(f, (w - f.textWidth(kHint)) / 2, hintBase, kHint, white);
  if (warning && *warning) {
    const Font& bold = face(Face::Bold, 0);
    const int ww = bold.textWidth(warning);
    c.drawTextEllipsis(bold, ww < w - 48 ? (w - ww) / 2 : 24, hintBase - f.lineHeight - 8, warning, w - 48, white);
  }
}

BacklightAction BacklightLayout::sliderAt(int x, int y) const {
  if (briBarW > 0 && y >= briRowY - 8 && y < briRowY + briRowH + 8 && x >= briBarX - 8 && x < briBarX + briBarW + 8) {
    return BacklightAction::BrightnessSet;
  }
  if (hasWarmth && warmBarW > 0 && y >= warmRowY - 8 && y < warmRowY + warmRowH + 8 && x >= warmBarX - 8 &&
      x < warmBarX + warmBarW + 8) {
    return BacklightAction::WarmthSet;
  }
  return BacklightAction::None;
}

int BacklightLayout::sliderValue(BacklightAction slider, int x, int step) const {
  int barX = 0;
  int barW = 0;
  if (slider == BacklightAction::BrightnessSet) {
    barX = briBarX;
    barW = briBarW;
  } else if (slider == BacklightAction::WarmthSet) {
    barX = warmBarX;
    barW = warmBarW;
  }
  if (barW <= 0) return 0;
  int raw = ((x - barX) * 100 + barW / 2) / barW;
  if (raw < 0) raw = 0;
  if (raw > 100) raw = 100;
  if (step > 1) {
    raw = ((raw + step / 2) / step) * step;
    if (raw > 100) raw = 100;
  }
  return raw;
}

BacklightHit BacklightLayout::hitTest(int x, int y) const {
  if (x < panelX || x >= panelX + panelW || y < panelY || y >= panelY + panelH) {
    return {BacklightAction::Close, 0};
  }
  if (doneW > 0 && x >= doneX && x < doneX + doneW && y >= doneY - 4 && y < doneY + doneH + 4) {
    return {BacklightAction::Close, 0};
  }
  if (x >= toggleX - 6 && x < toggleX + toggleW + 6 && y >= toggleY - 6 && y < toggleY + toggleH + 6) {
    return {BacklightAction::Toggle, 0};
  }
  auto checkRow = [&](int rowY, int rowH, int minusX, int plusX, int barX, int barW, BacklightAction deltaAct,
                      BacklightAction setAct) -> BacklightHit {
    if (y < rowY - 4 || y >= rowY + rowH + 4) return {};
    if (x >= minusX - 4 && x < minusX + btnW + 4) return {deltaAct, -10};
    if (x >= plusX - 4 && x < plusX + btnW + 4) return {deltaAct, 10};
    if (barW > 0 && x >= barX - 6 && x < barX + barW + 6) {
      return {setAct, sliderValue(setAct, x, 5)};
    }
    return {};
  };
  const BacklightHit briHit = checkRow(briRowY, briRowH, briMinusX, briPlusX, briBarX, briBarW,
                                       BacklightAction::BrightnessDelta, BacklightAction::BrightnessSet);
  if (briHit.action != BacklightAction::None) return briHit;
  if (hasWarmth) {
    const BacklightHit warmHit = checkRow(warmRowY, warmRowH, warmMinusX, warmPlusX, warmBarX, warmBarW,
                                          BacklightAction::WarmthDelta, BacklightAction::WarmthSet);
    if (warmHit.action != BacklightAction::None) return warmHit;
  }
  return {};
}

BacklightLayout drawBacklightPanel(Canvas& c, bool on, int brightness, int warmth, bool hasWarmth, int focus) {
  BacklightLayout layout;
  const Font& f = uiFont();
  const Font& bf = uiBoldFont();
  const int clampBri = brightness < 0 ? 0 : (brightness > 100 ? 100 : brightness);
  const int clampWarm = warmth < 0 ? 0 : (warmth > 100 ? 100 : warmth);

  constexpr int kOuterX = 16;
  constexpr int kOuterY = 12;
  constexpr int kPadX = 22;
  constexpr int kHeadH = 58;
  constexpr int kRowH = 44;
  constexpr int kBtnD = 44;
  constexpr int kCardR = kBtnD / 2;
  constexpr int kShadow = 4;
  constexpr int kGap = 16;
  constexpr int kDoneH = 44;

  const int panelW = c.width() - 2 * kOuterX;
  const int panelH = kHeadH + 14 + f.lineHeight + 10 + kRowH +
                     (hasWarmth ? (12 + f.lineHeight + 10 + kRowH) : 0) + 18 + kDoneH + 16 + kShadow;

  layout.panelX = kOuterX;
  layout.panelY = kOuterY;
  layout.panelW = panelW;
  layout.panelH = panelH;
  layout.btnW = kBtnD;
  layout.hasWarmth = hasWarmth;

  // White card with 2px frame, corners matched to circle button radius, and drop shadow.
  if (!g_plainUi) fillRounded(c, kOuterX + kShadow, kOuterY + kShadow, panelW, panelH, kCardR, true);
  fillShape(c, kOuterX, kOuterY, panelW, panelH, kCardR, true);
  fillShape(c, kOuterX + 2, kOuterY + 2, panelW - 4, panelH - 4, kCardR - 2, false);

  // Header: title + sliding toggle switch.
  c.drawText(bf, kOuterX + kPadX, kOuterY + (kHeadH - bf.lineHeight) / 2 + bf.ascent, "Backlight");
  layout.toggleW = 68;
  layout.toggleH = 34;
  layout.toggleX = kOuterX + panelW - kPadX - layout.toggleW;
  layout.toggleY = kOuterY + (kHeadH - layout.toggleH) / 2;
  fillShape(c, layout.toggleX, layout.toggleY, layout.toggleW, layout.toggleH, 17, true);
  if (!on) {
    fillShape(c, layout.toggleX + 2, layout.toggleY + 2, layout.toggleW - 4, layout.toggleH - 4, 15, false);
  }
  constexpr int kKnob = 26;
  constexpr int kKnobR = 13;
  const int knobY = layout.toggleY + 4;
  const int knobX = on ? (layout.toggleX + layout.toggleW - kKnob - 4) : (layout.toggleX + 4);
  fillShape(c, knobX, knobY, kKnob, kKnob, kKnobR, !on);
  c.hline(kOuterX, kOuterY + kHeadH, panelW);

  auto drawSliderRow = [&](int y, const char* label, const char* valText, int pct, int& minusX, int& plusX,
                           int& barX, int& barW, int& rowY) {
    c.drawText(f, kOuterX + kPadX, y + f.ascent, label);
    const int vw = bf.textWidth(valText);
    c.drawText(bf, kOuterX + panelW - kPadX - vw, y + bf.ascent, valText);
    rowY = y + f.lineHeight + 10;
    minusX = kOuterX + kPadX;
    barX = minusX + kBtnD + kGap;
    barW = panelW - 2 * kPadX - 2 * kBtnD - 2 * kGap - kShadow;
    plusX = barX + barW + kGap;

    auto drawCircleStepBtn = [&](int bx, bool isPlus) {
      drawShadowPill(c, bx, rowY, kBtnD, kBtnD, false);
      const int cx = bx + kBtnD / 2;
      const int cy = rowY + kBtnD / 2;
      c.fillRect(cx - 7, cy - 1, 14, 3, true);
      if (isPlus) c.fillRect(cx - 1, cy - 7, 3, 14, true);
    };
    drawCircleStepBtn(minusX, false);
    drawCircleStepBtn(plusX, true);

    constexpr int kTrackH = 12;
    const int trackY = rowY + (kRowH - kTrackH) / 2;
    fillShape(c, barX, trackY, barW, kTrackH, kTrackH / 2, true);
    fillShape(c, barX + 2, trackY + 2, barW - 4, kTrackH - 4, (kTrackH - 4) / 2, false);

    constexpr int kThumbD = 26;
    constexpr int kThumbR = 13;
    int thumbCx = barX + (barW * pct) / 100;
    if (thumbCx < barX + kThumbR) thumbCx = barX + kThumbR;
    if (thumbCx > barX + barW - kThumbR) thumbCx = barX + barW - kThumbR;
    const int fillW = thumbCx - barX - 2;
    if (fillW > 0) fillShape(c, barX + 2, trackY + 2, fillW, kTrackH - 4, (kTrackH - 4) / 2, true);

    const int thumbX = thumbCx - kThumbR;
    const int thumbY = rowY + (kRowH - kThumbD) / 2;
    if (!g_plainUi) fillRounded(c, thumbX + 2, thumbY + 2, kThumbD, kThumbD, kThumbR, true);
    fillShape(c, thumbX, thumbY, kThumbD, kThumbD, kThumbR, true);
    fillShape(c, thumbX + 3, thumbY + 3, kThumbD - 6, kThumbD - 6, kThumbR - 3, false);
    fillRounded(c, thumbCx - 4, rowY + kRowH / 2 - 4, 8, 8, 4, true);
  };

  int y = kOuterY + kHeadH + 14;
  char briVal[16];
  if (!on || clampBri == 0) {
    snprintf(briVal, sizeof(briVal), "Off");
  } else {
    snprintf(briVal, sizeof(briVal), "%d%%", clampBri);
  }
  layout.briRowH = kRowH;
  drawSliderRow(y, "Brightness", briVal, on ? clampBri : 0, layout.briMinusX, layout.briPlusX, layout.briBarX,
                layout.briBarW, layout.briRowY);
  y = layout.briRowY + kRowH;

  if (hasWarmth) {
    y += 12;
    char warmVal[16];
    if (clampWarm <= 0) {
      snprintf(warmVal, sizeof(warmVal), "Cool");
    } else if (clampWarm >= 100) {
      snprintf(warmVal, sizeof(warmVal), "Warm");
    } else {
      snprintf(warmVal, sizeof(warmVal), "%d%%", clampWarm);
    }
    layout.warmRowH = kRowH;
    drawSliderRow(y, "Warmth", warmVal, clampWarm, layout.warmMinusX, layout.warmPlusX, layout.warmBarX,
                  layout.warmBarW, layout.warmRowY);
    y = layout.warmRowY + kRowH;
  }

  // Done, the full width of the panel: closes it by touch, or with Enter once
  // the arrow keys have reached it.
  layout.doneX = kOuterX + kPadX;
  layout.doneY = y + 18;
  layout.doneW = panelW - 2 * kPadX - kShadow;
  layout.doneH = kDoneH;
  drawShadowPill(c, layout.doneX, layout.doneY, layout.doneW, layout.doneH, focus == 3);
  c.drawText(bf, layout.doneX + (layout.doneW - bf.textWidth("Done")) / 2,
             layout.doneY + (kDoneH - bf.lineHeight) / 2 + bf.ascent, "Done", focus != 3);

  // The row the arrow keys act on: a bar at its left, as in the menus.
  if (focus == 0) {
    c.fillRect(kOuterX + 7, kOuterY + 10, 6, kHeadH - 20);
  } else if (focus == 1 || (focus == 2 && hasWarmth)) {
    const int rowY = focus == 1 ? layout.briRowY : layout.warmRowY;
    const int top = rowY - (f.lineHeight + 10);
    c.fillRect(kOuterX + 7, top, 6, rowY + kRowH - top);
  }
  return layout;
}

namespace {

void drawFilledNoteIcon(Canvas& c, int x, int y, bool fg) {
  constexpr int kW = 16;
  constexpr int kH = 20;
  constexpr int kFold = 5;
  // Fill body interior first so stacked sheets cleanly mask the sheet behind.
  c.fillRect(x, y + kFold, kW, kH - kFold, !fg);
  c.fillRect(x, y, kW - kFold, kFold, !fg);
  c.fillRect(x, y, 2, kH, fg);
  c.fillRect(x, y + kH - 2, kW, 2, fg);
  c.fillRect(x, y, kW - kFold, 2, fg);
  c.fillRect(x + kW - 2, y + kFold, 2, kH - kFold, fg);
  c.vline(x + kW - 1 - kFold, y, kFold + 1, fg);
  c.hline(x + kW - 1 - kFold, y + kFold, kFold + 1, fg);
  for (int i = 0; i <= kFold; ++i) {
    c.pixel(x + kW - 1 - kFold + i, y + i, fg);
    if (i < kFold) c.pixel(x + kW - kFold + i, y + i, fg);
  }
  c.fillRect(x + 3, y + 10, kW - 7, 2, fg);
  c.fillRect(x + 3, y + 14, kW - 7, 2, fg);
}

void drawStatusGlyph(Canvas& c, int cx, int cy, ConnState st, bool fg) {
  switch (st) {
    case ConnState::Connected: {
      constexpr int kW = 16;
      constexpr int kH = 13;
      constexpr uint16_t kRows[kH] = {
          0x0003, 0x0007, 0x000E, 0x001C, 0x0038, 0x6070, 0xF0E0,
          0xF9C0, 0x7F80, 0x3F00, 0x1E00, 0x0C00, 0x0000,
      };
      const int x0 = cx - kW / 2;
      const int y0 = cy - kH / 2;
      for (int r = 0; r < kH; ++r) {
        for (int col = 0; col < kW; ++col) {
          if (kRows[r] & (1u << (kW - 1 - col))) c.pixel(x0 + col, y0 + r, fg);
        }
      }
      break;
    }
    case ConnState::Searching:
      fillRounded(c, cx - 9, cy - 2, 4, 4, 2, fg);
      fillRounded(c, cx - 2, cy - 2, 4, 4, 2, fg);
      fillRounded(c, cx + 5, cy - 2, 4, 4, 2, fg);
      break;
    case ConnState::Disconnected:
      for (int i = 0; i <= 10; ++i) {
        c.fillRect(cx - 6 + i, cy - 6 + i, 2, 2, fg);
        c.fillRect(cx + 4 - i, cy - 6 + i, 2, 2, fg);
      }
      break;
  }
}

void drawSyncIcon(Canvas& c, int cx, int cy, bool fg) {
  for (int dy = -11; dy <= 11; ++dy) {
    for (int dx = -11; dx <= 11; ++dx) {
      const int d2 = dx * dx + dy * dy;
      if (d2 < 64 || d2 > 121) continue;
      const bool topArc = (dy <= -2 && dx <= 0) || (dy <= -3 && dx > 0 && dx <= 10);
      const bool botArc = (dy >= 2 && dx >= 0) || (dy >= 3 && dx < 0 && dx >= -10);
      if (topArc || botArc) c.pixel(cx + dx, cy + dy, fg);
    }
  }
  // Clockwise arrowheads at right (pointing down) and left (pointing up).
  for (int r = 0; r < 4; ++r) {
    c.hline(cx + 6 + r, cy - 4 + r, 7 - 2 * r, fg);
    c.hline(cx - 12 + r, cy + 4 - r, 7 - 2 * r, fg);
  }
}


void drawBoldHomeIcon(Canvas& c, int cx, int cy, bool fg) {
  // Pitched 2px roof gable from peak (cx, cy - 10) down to eaves at (cx +- 11, cy - 1).
  for (int i = 0; i <= 10; ++i) {
    c.fillRect(cx - i - 1, cy - 10 + i, 2, 2, fg);
    c.fillRect(cx + i, cy - 10 + i, 2, 2, fg);
  }
  // Outer walls + base.
  c.fillRect(cx - 8, cy - 2, 2, 12, fg);
  c.fillRect(cx + 7, cy - 2, 2, 12, fg);
  c.fillRect(cx - 8, cy + 8, 17, 2, fg);
  // Centered door frame.
  c.fillRect(cx - 3, cy + 1, 7, 2, fg);
  c.fillRect(cx - 3, cy + 1, 2, 8, fg);
  c.fillRect(cx + 2, cy + 1, 2, 8, fg);
}

void drawHomeButton(Canvas& c, HomeAction act, int x, int y, int w, int h, const HomeState& state, bool selected) {
  drawShadowPill(c, x, y, w, h, selected);
  const bool fg = !selected;
  const int cx = x + w / 2;
  const int cy = y + h / 2;

  switch (act) {
    case HomeAction::NewNote:
      c.fillRect(cx - 11, cy - 2, 22, 4, fg);
      c.fillRect(cx - 2, cy - 11, 4, 22, fg);
      break;
    case HomeAction::AllNotes:
      drawFilledNoteIcon(c, cx - 17, cy - 13, fg);
      drawFilledNoteIcon(c, cx - 8, cy - 10, fg);
      drawFilledNoteIcon(c, cx + 1, cy - 7, fg);
      break;
    case HomeAction::Sync:
      drawSyncIcon(c, cx, cy, fg);
      break;
    case HomeAction::Keyboard: {
      const int kx = x + 15;
      const int ky = cy - 10;
      c.drawRect(kx, ky, 30, 20, fg);
      c.drawRect(kx + 1, ky + 1, 28, 18, fg);
      for (int col = 0; col < 5; ++col) {
        c.fillRect(kx + 5 + col * 4, ky + 4, 3, 2, fg);
        c.fillRect(kx + 6 + col * 4, ky + 8, 2, 2, fg);
      }
      c.fillRect(kx + 5, ky + 13, 3, 2, fg);
      c.fillRect(kx + 10, ky + 13, 10, 2, fg);
      c.fillRect(kx + 22, ky + 13, 3, 2, fg);
      drawStatusGlyph(c, x + 69, cy, state.keyboard, fg);
      break;
    }
    case HomeAction::Wifi: {
      const int icx = x + 31;
      const int icy = cy + 7;
      fillRounded(c, icx - 2, icy - 2, 4, 4, 2, fg);
      for (int dy = -17; dy <= -1; ++dy) {
        for (int dx = dy; dx <= -dy; ++dx) {
          const int d2 = dx * dx + dy * dy;
          if ((d2 >= 25 && d2 <= 49) || (d2 >= 100 && d2 <= 144) || (d2 >= 225 && d2 <= 289)) {
            c.pixel(icx + dx, icy + dy, fg);
          }
        }
      }
      drawStatusGlyph(c, x + 69, cy, state.wifi, fg);
      break;
    }
    case HomeAction::Backlight:
      drawSunshineIcon(c, cx, cy, state.backlightOn, fg);
      break;
    case HomeAction::Settings: {
      for (int dy = -12; dy <= 12; ++dy) {
        for (int dx = -12; dx <= 12; ++dx) {
          const int d2 = dx * dx + dy * dy;
          if (d2 > 144) continue;
          const int adx = dx < 0 ? -dx : dx;
          const int ady = dy < 0 ? -dy : dy;
          const int diff = adx - ady;
          if (adx <= 2 || ady <= 2 || (diff >= -2 && diff <= 2)) {
            c.pixel(cx + dx, cy + dy, fg);
          }
        }
      }
      fillRounded(c, cx - 8, cy - 8, 16, 16, 8, fg);
      fillRounded(c, cx - 4, cy - 4, 8, 8, 4, !fg);
      break;
    }
    default:
      break;
  }
}

}  // namespace

int HomeLayout::hitTest(int x, int y) const {
  for (size_t i = 0; i < targets.size(); ++i) {
    const HomeTarget& t = targets[i];
    const int pad = (t.action == HomeAction::RecentNote) ? 0 : 4;
    if (x >= t.x - pad && x < t.x + t.w + pad && y >= t.y - pad && y < t.y + t.h + pad) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

HomeLayout drawHomeScreen(Canvas& c, const HomeState& state, bool reserveButtonBar) {
  HomeLayout layout;
  const TextArea area = controlArea(c, reserveButtonBar);
  const bool touch = !reserveButtonBar;
  const bool showFocus = state.showFocus || !touch;
  const Font& f = uiFont();
  const Font& df = smallFont();

  constexpr int kBtnH = 54;
  constexpr int kCircleW = 54;
  constexpr int kPillW = 94;
  constexpr int kShadow = 4;

  struct BtnSpec {
    HomeAction action;
    int w;
  };
  std::vector<BtnSpec> btns = {
      {HomeAction::NewNote, kCircleW},
      {HomeAction::AllNotes, kPillW},
      {HomeAction::Sync, kCircleW},
      {HomeAction::Keyboard, kPillW},
      {HomeAction::Wifi, kPillW},
  };
  if (state.hasBacklight) btns.push_back({HomeAction::Backlight, kCircleW});
  btns.push_back({HomeAction::Settings, kCircleW});

  const int btnCount = static_cast<int>(btns.size());
  int toolbarBottomY = area.y;

  if (area.width >= 560) {
    int totalW = 0;
    for (const BtnSpec& b : btns) totalW += b.w;
    int gap = btnCount > 1 ? (area.width - totalW - kShadow) / (btnCount - 1) : 0;
    if (gap > 30) gap = 30;
    if (gap < 8) gap = 8;
    const int rowW = totalW + gap * (btnCount - 1);
    int bx = area.x + (area.width - rowW - kShadow) / 2;
    const int by = area.y + 12;
    for (int i = 0; i < btnCount; ++i) {
      const bool sel = showFocus && state.selected == i;
      drawHomeButton(c, btns[static_cast<size_t>(i)].action, bx, by, btns[static_cast<size_t>(i)].w, kBtnH, state,
                     sel);
      layout.targets.push_back({btns[static_cast<size_t>(i)].action, 0, bx, by, btns[static_cast<size_t>(i)].w, kBtnH});
      bx += btns[static_cast<size_t>(i)].w + gap;
    }
    toolbarBottomY = by + kBtnH + kShadow;
  } else {
    constexpr int kSplit = 3;
    constexpr int kGapX = 22;
    constexpr int kGapY = 18;
    auto drawRow = [&](int startIdx, int endIdx, int rowY) {
      int rowW = 0;
      for (int i = startIdx; i < endIdx; ++i) rowW += btns[static_cast<size_t>(i)].w;
      const int rowCount = endIdx - startIdx;
      rowW += (rowCount > 1 ? (rowCount - 1) * kGapX : 0);
      int bx = area.x + (area.width - rowW - kShadow) / 2;
      for (int i = startIdx; i < endIdx; ++i) {
        const bool sel = showFocus && state.selected == i;
        drawHomeButton(c, btns[static_cast<size_t>(i)].action, bx, rowY, btns[static_cast<size_t>(i)].w, kBtnH, state,
                       sel);
        layout.targets.push_back(
            {btns[static_cast<size_t>(i)].action, 0, bx, rowY, btns[static_cast<size_t>(i)].w, kBtnH});
        bx += btns[static_cast<size_t>(i)].w + kGapX;
      }
    };
    const int row1Y = area.y + 12;
    const int row2Y = row1Y + kBtnH + kGapY;
    drawRow(0, kSplit, row1Y);
    drawRow(kSplit, btnCount, row2Y);
    toolbarBottomY = row2Y + kBtnH + kShadow;
  }

  const int ruleY = toolbarBottomY + 14;
  c.hline(area.x, ruleY, area.width);

  // Reserve bottom text link row(s) before laying out recent notes so nothing collides.
  const bool hasLinks = state.showLauncher || state.showOtherApp;
  constexpr int kLinkAreaH = 38;
  const int notesBottom = hasLinks ? (area.y + area.height - kLinkAreaH) : (area.y + area.height);

  int y = ruleY + 12;
  const int detailH = df.lineHeight + 2;
  constexpr int kCardR = 22;
  constexpr int kCardShadow = 4;
  constexpr int kCardPadX = 18;
  constexpr int kCardPadY = 10;
  constexpr int kCardGap = 10;
  const int cardW = area.width - kCardShadow;
  const int iconX = area.x + kCardPadX;
  const int labelX = iconX + kNoteIconW + 10;
  const int maxTextW = area.x + cardW - kCardPadX - labelX;

  for (size_t k = 0; k < state.recent.size(); ++k) {
    const HomeNoteItem& note = state.recent[k];
    std::vector<std::string> detailLines;
    if (!note.detail.empty()) detailLines = wrapDetailLines(df, note.detail, maxTextW);
    int cardH = kCardPadY + f.lineHeight +
                (detailLines.empty() ? 0 : (4 + static_cast<int>(detailLines.size()) * detailH)) + kCardPadY;
    if (cardH < 56) cardH = 56;
    if (y + cardH + kCardShadow > notesBottom) break;

    const int targetIdx = static_cast<int>(layout.targets.size());
    const bool sel = showFocus && state.selected == targetIdx;
    drawShadowCard(c, area.x, y, cardW, cardH, kCardR, sel);
    const bool fg = !sel;
    const int baseline = y + kCardPadY + f.ascent;
    drawNoteIcon(c, iconX, baseline - kNoteIconH, fg);
    c.drawTextEllipsis(f, labelX, baseline, note.name.c_str(), maxTextW, fg);
    if (!detailLines.empty()) {
      int detailBase = y + kCardPadY + f.lineHeight + 4 + df.ascent;
      for (const std::string& line : detailLines) {
        c.drawTextEllipsis(df, labelX, detailBase, line.c_str(), maxTextW, fg);
        detailBase += detailH;
      }
    }
    layout.targets.push_back({HomeAction::RecentNote, static_cast<int>(k), area.x, y, cardW, cardH});
    y += cardH + kCardShadow + kCardGap;
  }

  if (hasLinks) {
    struct LinkSpec {
      HomeAction action;
      const char* text;
      int w;
    };
    std::vector<LinkSpec> links;
    if (state.showLauncher) {
      static const char kLaunch[] = "Exit to Launcher";
      links.push_back({HomeAction::Launcher, kLaunch, df.textWidth(kLaunch)});
    }
    if (state.showOtherApp) {
      static const char kOther[] = "Switch to CrossPoint";
      links.push_back({HomeAction::OtherApp, kOther, df.textWidth(kOther)});
    }
    constexpr int kLinkGap = 28;
    int totalLinkW = 0;
    for (const LinkSpec& l : links) totalLinkW += l.w;
    if (links.size() > 1) totalLinkW += kLinkGap * (static_cast<int>(links.size()) - 1);
    int lx = area.x + (area.width - totalLinkW) / 2;
    const int linkTop = area.y + area.height - kLinkAreaH;
    const int linkBase = linkTop + (kLinkAreaH - df.lineHeight) / 2 + df.ascent;
    for (const LinkSpec& l : links) {
      const int targetIdx = static_cast<int>(layout.targets.size());
      const bool sel = showFocus && state.selected == targetIdx;
      const int hitX = lx - 12;
      const int hitY = linkTop + 1;
      const int hitW = l.w + 24;
      const int hitH = kLinkAreaH - 2;
      if (sel) {
        fillRounded(c, hitX, hitY + 4, hitW, hitH - 8, (hitH - 8) / 2, true);
      }
      c.drawText(df, lx, linkBase, l.text, !sel);
      c.hline(lx, linkBase + 2, l.w, !sel);
      layout.targets.push_back({l.action, 0, hitX, hitY, hitW, hitH});
      lx += l.w + kLinkGap;
    }
  }

  return layout;
}

int NoteSettingsLayout::hitTest(int x, int y) const {
  for (size_t i = 0; i < targets.size(); ++i) {
    const NoteSettingsTarget& t = targets[i];
    if (x >= t.x - 4 && x < t.x + t.w + 4 && y >= t.y - 4 && y < t.y + t.h + 4) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

void drawSegmentedPill(Canvas& c, int x, int y, int w, int h, int count, int activeIdx) {
  drawShadowPill(c, x, y, w, h, false);
  if (count <= 0) return;
  if (activeIdx >= 0 && activeIdx < count) {
    const int sx0 = x + (activeIdx * w) / count;
    const int sx1 = x + ((activeIdx + 1) * w) / count;
    const int innerH = h - 4;
    const int rIn = h / 2 - 2;
    for (int ry = 0; ry < innerH; ++ry) {
      const int dy = ry < rIn ? ry : (innerH - 1 - ry);
      int inset = 0;
      if (dy < rIn) {
        const int ey = 2 * (rIn - dy) - 1;
        while (inset < rIn) {
          const int ex = 2 * (rIn - inset) - 1;
          if (ex * ex + ey * ey <= 4 * rIn * rIn) break;
          ++inset;
        }
      }
      const int minX = x + 2 + inset;
      const int maxX = x + w - 2 - inset;
      const int rx0 = sx0 > minX ? sx0 : minX;
      const int rx1 = sx1 < maxX ? sx1 : maxX;
      if (rx1 > rx0) c.hline(rx0, y + 2 + ry, rx1 - rx0, true);
    }
  }
  for (int i = 1; i < count; ++i) {
    const int dx = x + (i * w) / count;
    c.fillRect(dx - 1, y + 2, 2, h - 4, true);
  }
}

void drawOrientGlyph(Canvas& c, int cx, int cy, int orient, bool fg) {
  const bool tall = (orient % 2 == 0);
  const int w = tall ? 14 : 20;
  const int h = tall ? 20 : 14;
  const int x0 = cx - w / 2;
  const int y0 = cy - h / 2;
  c.drawRect(x0, y0, w, h, fg);
  c.drawRect(x0 + 1, y0 + 1, w - 2, h - 2, fg);
  switch (orient) {
    case 0:
      c.fillRect(x0, y0 + h - 4, w, 4, fg);
      break;
    case 1:
      c.fillRect(x0 + w - 4, y0, 4, h, fg);
      break;
    case 2:
      c.fillRect(x0, y0, w, 4, fg);
      break;
    case 3:
      c.fillRect(x0, y0, 4, h, fg);
      break;
  }
}

NoteSettingsLayout drawNoteSettingsScreen(Canvas& c, const NoteSettingsState& state, bool reserveButtonBar) {
  NoteSettingsLayout layout;
  const TextArea area = controlArea(c, reserveButtonBar);
  const bool touch = !reserveButtonBar;
  const bool showFocus = state.showFocus || !touch;
  const Font& f = uiFont();
  const Font& df = smallFont();
  const Font& vf = face(Face::Bold, 0);

  constexpr int kTopD = kBackBtnD;
  constexpr int kShadow = 4;
  int y = area.y;
  const bool backSel = showFocus && state.selected == 3;
  drawBackButton(c, area.x, y, backSel);

  const int blX = area.x + kTopD + 16;
  if (state.hasBacklight) {
    const bool blSel = showFocus && state.selected == 4;
    drawShadowPill(c, blX, y, kTopD, kTopD, blSel);
    drawSunshineIcon(c, blX + kTopD / 2, y + kTopD / 2, state.backlightOn, !blSel);
  }

  const int syncX = area.x + area.width - kTopD - kShadow;
  const bool syncSel = showFocus && state.selected == 0;
  drawShadowPill(c, syncX, y, kTopD, kTopD, syncSel);
  drawSyncIcon(c, syncX + kTopD / 2, y + kTopD / 2, !syncSel);
  layout.targets.push_back({NoteSettingsAction::Sync, syncX, y, kTopD, kTopD});

  y += kTopD + kShadow + 12;

  // 2-column Last saved / Last synced card matching the circular button radius.
  constexpr int kCardR = kTopD / 2;
  const int cardW = area.width - kShadow;
  const int headH = vf.lineHeight + 14;
  const int cellH = headH + f.lineHeight + df.lineHeight + 18;
  const int colW = cardW / 2;
  fillRounded(c, area.x + kShadow, y + kShadow, cardW, cellH, kCardR, true);
  fillRounded(c, area.x, y, cardW, cellH, kCardR, true);
  fillRounded(c, area.x + 2, y + 2, cardW - 4, cellH - 4, kCardR - 2, false);
  c.vline(area.x + colW, y + 2, cellH - 4);
  c.hline(area.x + 2, y + headH, cardW - 4);
  struct StatCol {
    const char* label;
    const std::string& value;
    const std::string& sub;
  };
  const StatCol cols[2] = {
      {"Last saved", state.savedWords, state.savedWhen},
      {"Last synced", state.syncedWords, state.syncedWhen},
  };
  constexpr int kCellPadX = 16;
  for (int col = 0; col < 2; ++col) {
    const int cx = area.x + col * colW;
    const int cw = (col == 1) ? (cardW - colW) : colW;
    const int maxW = cw - 2 * kCellPadX;
    if (maxW <= 0) continue;
    c.drawTextEllipsis(vf, cx + kCellPadX, y + 8 + vf.ascent, cols[col].label, maxW);
    const int bodyTop = y + headH + 6;
    c.drawTextEllipsis(f, cx + kCellPadX, bodyTop + f.ascent, cols[col].value.c_str(), maxW);
    if (!cols[col].sub.empty()) {
      c.drawTextEllipsis(df, cx + kCellPadX, bodyTop + f.lineHeight + 4 + df.ascent, cols[col].sub.c_str(), maxW);
    }
  }
  y += cellH + kShadow + 22;

  // 2 neo-brutalist action buttons below the card: Rename (pill) and Home (circle).
  constexpr int kBtnH = 54;
  constexpr int kCircleW = 54;
  constexpr int kBtnGap = 28;
  static const char kRename[] = "Rename";
  const int renameTxtW = f.textWidth(kRename);
  int renameW = renameTxtW + 48;
  if (renameW < 120) renameW = 120;
  const int rowW = renameW + kBtnGap + kCircleW;
  const int renameX = area.x + (area.width - rowW - kShadow) / 2;
  const int homeX = renameX + renameW + kBtnGap;

  const bool renameSel = showFocus && state.selected == 1;
  drawShadowPill(c, renameX, y, renameW, kBtnH, renameSel);
  c.drawText(f, renameX + (renameW - renameTxtW) / 2, y + (kBtnH - f.lineHeight) / 2 + f.ascent, kRename, !renameSel);
  layout.targets.push_back({NoteSettingsAction::Rename, renameX, y, renameW, kBtnH});

  const bool homeSel = showFocus && state.selected == 2;
  drawShadowPill(c, homeX, y, kCircleW, kBtnH, homeSel);
  drawBoldHomeIcon(c, homeX + kCircleW / 2, y + kBtnH / 2, !homeSel);
  layout.targets.push_back({NoteSettingsAction::Home, homeX, y, kCircleW, kBtnH});
  const int buttonsBottomY = y + kBtnH + kShadow;

  layout.targets.push_back({NoteSettingsAction::Back, area.x, area.y, kTopD, kTopD});
  if (state.hasBacklight) {
    layout.targets.push_back({NoteSettingsAction::Backlight, blX, area.y, kTopD, kTopD});
  }

  if (!state.note.empty()) {
    const int noteY = buttonsBottomY + 20;
    if (noteY + df.lineHeight <= area.y + area.height) {
      drawWrapped(c, df, area.x, noteY, area.width, state.note.c_str());
    }
  }

  return layout;
}

int SettingsLayout::hitTest(int x, int y) const {
  for (size_t i = 0; i < targets.size(); ++i) {
    const SettingsTarget& t = targets[i];
    const bool segmented =
        t.action == SettingsAction::FontFamily || t.action == SettingsAction::FontSize ||
        t.action == SettingsAction::Orientation;
    const int pad = segmented ? 0 : 3;
    if (x >= t.x - pad && x < t.x + t.w + pad && y >= t.y - pad && y < t.y + t.h + pad) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

SettingsLayout drawSettingsScreen(Canvas& c, const SettingsState& state, bool reserveButtonBar) {
  SettingsLayout layout;
  const TextArea area = controlArea(c, reserveButtonBar);
  const bool touch = !reserveButtonBar;
  const bool showFocus = state.showFocus || !touch;
  const Font& f = uiFont();
  const Font& df = smallFont();

  constexpr int kPillH = 44;
  constexpr int kShadow = 4;
  const int labelH = df.lineHeight + 6;

  // Top row: Back circle button.
  drawBackButton(c, area.x, area.y, showFocus && state.focusedRow == 4);
  layout.targets.push_back({SettingsAction::Back, 0, area.x, area.y, kPillH, kPillH});

  auto drawLabel = [&](int x, int y, const char* text, int rowIdx) {
    const bool rowFocused = showFocus && state.focusedRow == rowIdx;
    int tx = x;
    if (rowFocused) {
      c.fillRect(x, y + 2, 5, df.lineHeight - 4, true);
      tx += 10;
    }
    c.drawText(df, tx, y + df.ascent, text);
  };

  auto drawFontSection = [&](int x, int y, int w) {
    drawLabel(x, y, "Font", 0);
    const int py = y + labelH;
    const int activeSeg = (state.fontFamily == 1) ? 0 : 1;
    drawSegmentedPill(c, x, py, w, kPillH, 2, activeSeg);
    const char* labels[2] = {"Sans", "Serif"};
    const int values[2] = {1, 0};
    for (int i = 0; i < 2; ++i) {
      const int sx0 = x + (i * w) / 2;
      const int sx1 = x + ((i + 1) * w) / 2;
      const int sw = sx1 - sx0;
      const bool sel = (i == activeSeg);
      const Font& gf = *kFamilyFonts[values[i]][1][1];
      const int tw = gf.textWidth(labels[i]);
      c.drawText(gf, sx0 + (sw - tw) / 2, py + (kPillH - gf.lineHeight) / 2 + gf.ascent, labels[i], !sel);
      layout.targets.push_back({SettingsAction::FontFamily, values[i], sx0, py, sw, kPillH});
    }
  };

  auto drawSizeSection = [&](int x, int y, int w) {
    drawLabel(x, y, "Font size", 1);
    const int py = y + labelH;
    drawSegmentedPill(c, x, py, w, kPillH, 6, state.fontSize);
    const char* names[6] = {"XS", "S", "M", "L", "XL", "XXL"};
    for (int i = 0; i < 6; ++i) {
      const int sx0 = x + (i * w) / 6;
      const int sx1 = x + ((i + 1) * w) / 6;
      const int sw = sx1 - sx0;
      const bool sel = (i == state.fontSize);
      const Font& prefF = sel ? uiBoldFont() : f;
      const Font& sf = (prefF.textWidth(names[i]) <= sw - 6) ? prefF : df;
      const int tw = sf.textWidth(names[i]);
      c.drawText(sf, sx0 + (sw - tw) / 2, py + (kPillH - sf.lineHeight) / 2 + sf.ascent, names[i], !sel);
      layout.targets.push_back({SettingsAction::FontSize, i, sx0, py, sw, kPillH});
    }
  };

  auto drawOrientSection = [&](int x, int y, int w) {
    drawLabel(x, y, "Orientation", 2);
    const int py = y + labelH;
    drawSegmentedPill(c, x, py, w, kPillH, 4, state.orientation);
    const char* names[4] = {"0", "90", "180", "270"};
    for (int i = 0; i < 4; ++i) {
      const int sx0 = x + (i * w) / 4;
      const int sx1 = x + ((i + 1) * w) / 4;
      const int sw = sx1 - sx0;
      const bool sel = (i == state.orientation);
      const char* name = names[i];
      const int glyphW = (i % 2 == 0) ? 14 : 20;
      const Font& prefF = sel ? uiBoldFont() : f;
      const Font& sf = (glyphW + 7 + prefF.textWidth(name) <= sw - 8) ? prefF : df;
      const int tw = sf.textWidth(name);
      constexpr int kOGap = 7;
      if (glyphW + kOGap + tw <= sw - 8) {
        const int comboW = glyphW + kOGap + tw;
        const int gx = sx0 + (sw - comboW) / 2;
        drawOrientGlyph(c, gx + glyphW / 2, py + kPillH / 2, i, !sel);
        c.drawText(sf, gx + glyphW + kOGap, py + (kPillH - sf.lineHeight) / 2 + sf.ascent, name, !sel);
      } else {
        c.drawTextEllipsis(sf, sx0 + 4, py + (kPillH - sf.lineHeight) / 2 + sf.ascent, name, sw - 8, !sel);
      }
      layout.targets.push_back({SettingsAction::Orientation, i, sx0, py, sw, kPillH});
    }
  };

  int actionRowY = area.y;
  const int fullW = area.width - kShadow;
  if (area.width >= 560) {
    constexpr int kRowStep = 80;
    const int row2Y = area.y + 52;
    drawFontSection(area.x, row2Y, fullW);
    drawSizeSection(area.x, row2Y + kRowStep, fullW);
    drawOrientSection(area.x, row2Y + 2 * kRowStep, fullW);
    actionRowY = (row2Y + 2 * kRowStep + labelH) + kRowStep;
  } else {
    constexpr int kRowStep = 86;
    const int y0 = area.y + 60;
    drawFontSection(area.x, y0, fullW);
    drawSizeSection(area.x, y0 + kRowStep, fullW);
    drawOrientSection(area.x, y0 + 2 * kRowStep, fullW);
    actionRowY = (y0 + 2 * kRowStep + labelH) + kRowStep;
  }

  // Bottom row: the time zone pill, as wide as the pills above.
  std::string tzText = state.timezoneShort.empty() ? "Time zone" : ("Time zone: " + state.timezoneShort);
  const bool tzSel = showFocus && state.focusedRow == 3;
  drawShadowPill(c, area.x, actionRowY, fullW, kPillH, tzSel);
  const int tw = f.textWidth(tzText.c_str());
  const int tx = tw <= fullW - 24 ? area.x + (fullW - tw) / 2 : area.x + 12;
  c.drawTextEllipsis(f, tx, actionRowY + (kPillH - f.lineHeight) / 2 + f.ascent, tzText.c_str(), fullW - 24, !tzSel);
  layout.targets.push_back({SettingsAction::Timezone, 0, area.x, actionRowY, fullW, kPillH});

  return layout;
}

bool SelectionMenuLayout::contains(int x, int y) const {
  return barW > 0 && barH > 0 && x >= barX && x < barX + barW && y >= barY && y < barY + barH;
}

SelectionAction SelectionMenuLayout::hitTest(int x, int y) const {
  constexpr int kPad = 6;
  int bestDist = -1;
  SelectionAction best = SelectionAction::None;
  for (const SelectionTarget& t : targets) {
    if (x < t.x - kPad || x >= t.x + t.w + kPad || y < t.y - kPad || y >= t.y + t.h + kPad) continue;
    const int cx = t.x + t.w / 2;
    const int cy = t.y + t.h / 2;
    const int d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
    if (bestDist < 0 || d2 < bestDist) {
      bestDist = d2;
      best = t.action;
    }
  }
  return best;
}

namespace {

void drawSmallCircleBtn(Canvas& c, int x, int y, int d, bool active) {
  if (g_plainUi) {
    drawPlainBox(c, x, y, d, d, active);
    return;
  }
  const int r = d / 2;
  fillRounded(c, x + 3, y + 3, d, d, r, true);
  fillRounded(c, x, y, d, d, r, true);
  fillRounded(c, x + 2, y + 2, d - 4, d - 4, r - 2, active);
}

void drawSelectionActionIcon(Canvas& c, SelectionAction act, int cx, int cy, bool fg) {
  switch (act) {
    case SelectionAction::Bold: {
      const Font& bf = face(Face::Bold, 0);
      const Glyph& g = bf.glyph('B');
      c.drawGlyph(bf, cx - g.width / 2 - g.left, cy - g.height / 2 + g.top, 'B', fg);
      break;
    }
    case SelectionAction::Italic:
      c.fillRect(cx - 2, cy - 8, 9, 2, fg);
      c.fillRect(cx - 7, cy + 6, 9, 2, fg);
      for (int i = 0; i <= 12; ++i) {
        const int sx = cx + 2 - (i * 5 + 6) / 12;
        c.fillRect(sx, cy - 6 + i, 2, 1, fg);
      }
      break;
    case SelectionAction::Underline: {
      const Font& bf = face(Face::Bold, 0);
      const Glyph& g = bf.glyph('U');
      c.drawGlyph(bf, cx - g.width / 2 - g.left, cy - 2 - g.height / 2 + g.top, 'U', fg);
      c.fillRect(cx - 7, cy + 7, 15, 2, fg);
      break;
    }
    case SelectionAction::Heading1:
    case SelectionAction::Heading2:
    case SelectionAction::Heading3: {
      const char* lbl = act == SelectionAction::Heading1 ? "H1" : (act == SelectionAction::Heading2 ? "H2" : "H3");
      const Font& bf = face(Face::Bold, 0);
      const Glyph& gh = bf.glyph('H');
      const int tw = bf.textWidth(lbl);
      c.drawText(bf, cx - tw / 2, cy - gh.height / 2 + gh.top, lbl, fg);
      break;
    }
    case SelectionAction::Copy:
      // Two sheets, the front one overlapping the back.
      c.fillRect(cx - 8, cy - 9, 11, 2, fg);
      c.fillRect(cx - 8, cy - 9, 2, 13, fg);
      c.fillRect(cx - 8, cy + 2, 4, 2, fg);
      c.fillRect(cx + 1, cy - 9, 2, 4, fg);
      c.fillRect(cx - 3, cy - 4, 12, 2, fg);
      c.fillRect(cx - 3, cy + 8, 12, 2, fg);
      c.fillRect(cx - 3, cy - 4, 2, 14, fg);
      c.fillRect(cx + 7, cy - 4, 2, 14, fg);
      break;
    case SelectionAction::Cut: {
      for (int t = 0; t <= 11; ++t) {
        const int y = cy + 2 - t;
        c.fillRect(cx - 4 + (t * 9) / 11, y, 2, 1, fg);
        c.fillRect(cx + 3 - (t * 9) / 11, y, 2, 1, fg);
      }
      fillRounded(c, cx - 8, cy + 2, 7, 7, 3, fg);
      fillRounded(c, cx - 6, cy + 4, 3, 3, 1, !fg);
      fillRounded(c, cx + 1, cy + 2, 7, 7, 3, fg);
      fillRounded(c, cx + 3, cy + 4, 3, 3, 1, !fg);
      break;
    }
    case SelectionAction::Paste:
      c.fillRect(cx - 8, cy - 6, 16, 2, fg);
      c.fillRect(cx - 8, cy + 8, 16, 2, fg);
      c.fillRect(cx - 8, cy - 6, 2, 16, fg);
      c.fillRect(cx + 6, cy - 6, 2, 16, fg);
      c.fillRect(cx - 4, cy - 9, 8, 4, !fg);
      c.fillRect(cx - 4, cy - 8, 8, 3, fg);
      c.fillRect(cx - 2, cy - 10, 4, 2, fg);
      c.fillRect(cx - 4, cy - 1, 8, 2, fg);
      c.fillRect(cx - 4, cy + 3, 6, 2, fg);
      break;
    case SelectionAction::Delete:
      c.fillRect(cx - 3, cy - 9, 6, 2, fg);
      c.fillRect(cx - 3, cy - 9, 2, 3, fg);
      c.fillRect(cx + 1, cy - 9, 2, 3, fg);
      c.fillRect(cx - 8, cy - 6, 16, 2, fg);
      c.fillRect(cx - 6, cy - 3, 2, 12, fg);
      c.fillRect(cx + 4, cy - 3, 2, 12, fg);
      c.fillRect(cx - 6, cy + 7, 12, 2, fg);
      c.fillRect(cx - 3, cy - 1, 2, 6, fg);
      c.fillRect(cx + 1, cy - 1, 2, 6, fg);
      break;
    case SelectionAction::DismissClipboard:
      for (int i = 0; i <= 10; ++i) {
        c.fillRect(cx - 6 + i, cy - 6 + i, 2, 2, fg);
        c.fillRect(cx + 4 - i, cy - 6 + i, 2, 2, fg);
      }
      break;
    case SelectionAction::None:
      break;
  }
}

}  // namespace

namespace {
// The formatting key commands, shown where there are no buttons to tap.
constexpr char kFormatHelp[] =
    "Cmd/Ctrl +B=Bold, +I=Italic, +U=Underline.\nCmd/Ctrl +Shift +1=H1, +2=H2, +3=H3, +7=Numbers, +8=Bullets.";
constexpr int kSelBarH = 67;  // with buttons
constexpr int kSelSideMargin = 12;
constexpr int kSelPadY = 10;
}  // namespace

int selectionBarHeight(const Canvas& c, bool helpOnly) {
  if (!helpOnly) return kSelBarH;
  return wrapText(nullptr, smallFont(), 0, 0, c.width() - 2 * kSelSideMargin, kFormatHelp) + 2 * kSelPadY;
}

SelectionMenuLayout drawSelectionMenu(Canvas& c, const SelectionMenuState& state, int bottomY) {
  SelectionMenuLayout layout;
  if (!state.hasSelection && !state.hasClipboard) return layout;

  constexpr int kBtnD = 44;
  constexpr int kShadow = 3;

  if (state.hasSelection) {
    const int barH = selectionBarHeight(c, state.helpOnly);
    const int barY = bottomY - barH;
    layout.barX = 0;
    layout.barY = barY;
    layout.barW = c.width();
    layout.barH = barH;

    c.fillRect(0, barY, c.width(), barH, false);
    c.fillRect(0, barY, c.width(), 2, true);

    if (state.helpOnly) {
      wrapText(&c, smallFont(), kSelSideMargin, barY + kSelPadY, c.width() - 2 * kSelSideMargin, kFormatHelp);
      return layout;
    }

    constexpr int kCount = 9;
    const int avail = c.width() - 2 * kSelSideMargin - kCount * kBtnD - kShadow;
    int gap = avail / (kCount - 1);
    if (gap > 20) gap = 20;
    if (gap < 4) gap = 4;
    const int rowW = kCount * kBtnD + (kCount - 1) * gap;
    int bx = (c.width() - rowW - kShadow) / 2;
    const int by = barY + 11;

    const SelectionAction actions[kCount] = {
        SelectionAction::Bold,
        SelectionAction::Italic,
        SelectionAction::Underline,
        SelectionAction::Heading1,
        SelectionAction::Heading2,
        SelectionAction::Heading3,
        SelectionAction::Copy,
        SelectionAction::Cut,
        state.hasClipboard ? SelectionAction::Paste : SelectionAction::Delete,
    };
    const bool active[kCount] = {
        state.bold,
        state.italic,
        state.underline,
        state.headingLevel == 1,
        state.headingLevel == 2,
        state.headingLevel == 3,
        false,
        false,
        false,
    };

    for (int i = 0; i < kCount; ++i) {
      drawSmallCircleBtn(c, bx, by, kBtnD, active[i]);
      drawSelectionActionIcon(c, actions[i], bx + kBtnD / 2, by + kBtnD / 2, !active[i]);
      layout.targets.push_back({actions[i], bx, by, kBtnD, kBtnD});
      bx += kBtnD + gap;
    }
    return layout;
  }

  // Compact bottom-right 2-part segmented pill (Paste | Dismiss) when clipboard holds text without selection.
  constexpr int kPillW = 104;
  constexpr int kPillH = 44;
  constexpr int kPillShadow = 4;
  const int barX = c.width() - kPillW - kPillShadow - 14;
  const int barY = bottomY - kPillH - kPillShadow - 12;
  layout.barX = barX;
  layout.barY = barY;
  layout.barW = kPillW + kPillShadow;
  layout.barH = kPillH + kPillShadow;

  c.fillRect(barX - 4, barY - 4, layout.barW + 8, layout.barH + 8, false);
  drawSegmentedPill(c, barX, barY, kPillW, kPillH, 2, -1);

  const int leftW = kPillW / 2;
  const int rightW = kPillW - leftW;
  drawSelectionActionIcon(c, SelectionAction::Paste, barX + leftW / 2 + 2, barY + kPillH / 2, true);
  drawSelectionActionIcon(c, SelectionAction::DismissClipboard, barX + leftW + rightW / 2 - 2, barY + kPillH / 2, true);
  layout.targets.push_back({SelectionAction::Paste, barX, barY, leftW, kPillH});
  layout.targets.push_back({SelectionAction::DismissClipboard, barX + leftW, barY, rightW, kPillH});
  return layout;
}

}  // namespace xcore::ui
