// Host tests for the portable core. Build and run with tests/host/run.sh
// (AddressSanitizer + UBSan are on, so memory errors fail the run).
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>
#include <string>
#include <vector>

#include "BlePairingReason.h"
#include "xcore/Canvas.h"
#include "xcore/DrivePlan.h"
#include "xcore/Editor.h"
#include "xcore/FileShare.h"
#include "xcore/Font.h"
#include "xcore/FontData.h"
#include "xcore/HidKeyboard.h"
#include "xcore/KeyLayout.h"
#include "xcore/Nextcloud.h"
#include "xcore/RichText.h"
#include "xcore/Rtf.h"
#include "xcore/TextBuffer.h"
#include "xcore/TouchKeyboard.h"
#include "xcore/Ui.h"
#include "xcore/Util.h"

using namespace xcore;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                         \
      ++g_failures;                                                        \
      if (g_failures <= 25) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                      \
  } while (0)

static std::string contents(const TextBuffer& b) {
  std::string s(b.size(), '\0');
  if (b.size()) b.copy(0, b.size(), s.data());
  return s;
}

// The text as read through span(), which is how a note is written to a file.
static std::string spans(const TextBuffer& b) {
  std::string s;
  for (size_t pos = 0;;) {
    const TextBuffer::Span sp = b.span(pos);
    if (sp.len == 0) break;
    s.append(sp.data, sp.len);
    pos += sp.len;
  }
  return s;
}

static int g_guardBudget = 0;  // blocks the grow guard will still allow
static bool budgetGuard() {
  if (g_guardBudget <= 0) return false;
  --g_guardBudget;
  return true;
}

// ---------------------------------------------------------------------------

static void testUtf8() {
  const char* s = "a\xC3\xA9\xE2\x80\x94z";  // a é — z
  const size_t len = std::strlen(s);
  size_t i = 0;
  CHECK(utf8Next(s, len, i) == 'a' && i == 1);
  CHECK(utf8Next(s, len, i) == 0xE9 && i == 3);
  CHECK(utf8Next(s, len, i) == 0x2014 && i == 6);
  CHECK(utf8Next(s, len, i) == 'z' && i == 7);
  CHECK(utf8Prev(s, 7) == 6);
  CHECK(utf8Prev(s, 6) == 3);
  CHECK(utf8Prev(s, 3) == 1);
  CHECK(utf8Prev(s, 1) == 0);

  // Malformed input: every byte must be consumed one at a time as U+FFFD.
  const char bad[] = {'\x80', '\xC3', '\xE2', '\x80', 'x', '\xF0', '\x9F'};
  i = 0;
  int n = 0;
  while (i < sizeof(bad)) {
    const size_t before = i;
    const uint32_t cp = utf8Next(bad, sizeof(bad), i);
    CHECK(i > before && i <= sizeof(bad));
    if (bad[before] != 'x') CHECK(cp == 0xFFFD);
    ++n;
  }
  CHECK(n == 7);
  // Overlong lead bytes are rejected.
  const char overlong[] = {'\xC0', '\xAF'};
  i = 0;
  CHECK(utf8Next(overlong, 2, i) == 0xFFFD && i == 1);
}

static void testFonts() {
  const Font* all[] = {&kFont_regular_20,      &kFont_bold_54,        &kFont_italic_28,         &kFont_bolditalic_39,
                       &kFont_mono_28,         &kFont_sans_regular_20, &kFont_sans_bold_54,     &kFont_sans_italic_28,
                       &kFont_sans_bolditalic_39};
  for (const Font* f : all) {
    // The ASCII fast path in Font::glyph depends on this layout.
    for (uint32_t cp = 0x20; cp <= 0x7E; ++cp) CHECK(f->glyphs[cp - 0x20].codepoint == cp);
    for (int k = 1; k < f->glyphCount; ++k) CHECK(f->glyphs[k - 1].codepoint < f->glyphs[k].codepoint);
    CHECK(f->glyph(0xE9).codepoint == 0xE9);
    CHECK(f->glyph(0x2014).codepoint == 0x2014);
    CHECK(f->glyph(0x4E2D).codepoint == 0xFFFD);  // CJK is not in the font
    CHECK(f->glyph(0x1F600).codepoint == 0xFFFD);
    CHECK(f->advance('m') > 0);
  }
  CHECK(kFont_regular_28.textWidth("ab") == kFont_regular_28.advance('a') + kFont_regular_28.advance('b'));

  // Family selection: every family/face/size exists, and out-of-range requests
  // are clamped rather than read out of bounds.
  CHECK(fontFamilyCount() == 2);
  CHECK(kNumBodySizes == 6);
  CHECK(kNumSizes == 8);
  CHECK(kSizePx[5] == 46 && kSizePx[5] > kSizePx[4] && kSizePx[7] == 64);
  for (int fam = -1; fam <= fontFamilyCount(); ++fam) {
    setFontFamily(fam);
    CHECK(fontFamily() >= 0 && fontFamily() < fontFamilyCount());
    CHECK(fontFamilyName(fam) != nullptr);
    for (int f = 0; f < 4; ++f) {
      for (int size = -2; size < kNumSizes + 2; ++size) {
        const Font& font = face(static_cast<Face>(f), size);
        CHECK(font.glyphCount > 100 && font.lineHeight > 0);
      }
    }
    for (int size = -2; size < kNumBodySizes + 2; ++size) CHECK(monoFace(size).glyphCount > 100);
  }
  setFontFamily(0);
  CHECK(&face(Face::Regular, 2) == &kFont_regular_28 && &face(Face::Bold, 6) == &kFont_bold_54 &&
        &face(Face::Bold, 7) == &kFont_bold_64);
  setFontFamily(1);
  CHECK(&face(Face::Regular, 2) == &kFont_sans_regular_28 && &face(Face::BoldItalic, 4) == &kFont_sans_bolditalic_39 &&
        &face(Face::Regular, 5) == &kFont_sans_regular_46 && &face(Face::Bold, 7) == &kFont_sans_bold_64);
  CHECK(&monoFace(5) == &kFont_mono_46);
  setFontFamily(0);
}

static void testTextBuffer() {
  TextBuffer b;
  CHECK(b.allocate(16));
  CHECK(b.insert(0, "hello", 5));
  CHECK(b.insert(5, " world", 6));
  CHECK(contents(b) == "hello world");
  CHECK(b.insert(5, ",", 1));
  CHECK(contents(b) == "hello, world");
  CHECK(spans(b) == "hello, world");
  CHECK(!b.insert(0, "12345", 5));  // 12 + 5 > 16: refused, unchanged
  CHECK(contents(b) == "hello, world");
  CHECK(b.insert(0, "1234", 4));
  CHECK(b.size() == b.capacity());
  CHECK(!b.insert(3, "x", 1));
  b.erase(0, 4);
  b.erase(5, 100);  // clamped
  CHECK(contents(b) == "hello");
  b.erase(99, 1);  // out of range: no-op
  CHECK(contents(b) == "hello");
  char out[8];
  CHECK(b.copy(1, 3, out) == 3 && std::memcmp(out, "ell", 3) == 0);
  CHECK(b.copy(4, 10, out) == 1 && out[0] == 'o');
  CHECK(b.copy(5, 1, out) == 0);

  // Random edits against std::string.
  std::mt19937 rng(1234);
  TextBuffer f;
  CHECK(f.allocate(512));
  std::string model;
  for (int step = 0; step < 20000; ++step) {
    const int op = static_cast<int>(rng() % 3);
    if (op < 2) {
      const size_t pos = model.empty() ? 0 : rng() % (model.size() + 1);
      std::string ins(rng() % 9, 'a');
      for (auto& ch : ins) ch = static_cast<char>('a' + rng() % 26);
      const bool fits = model.size() + ins.size() <= 512;
      CHECK(f.insert(pos, ins.data(), ins.size()) == fits);
      if (fits) model.insert(pos, ins);
    } else if (!model.empty()) {
      const size_t pos = rng() % model.size();
      const size_t len = rng() % 12;
      f.erase(pos, len);
      model.erase(pos, len);
    }
    if (step % 97 == 0) {
      CHECK(contents(f) == model);
      CHECK(spans(f) == model);
      CHECK(f.size() == model.size());
    }
  }
  CHECK(contents(f) == model);

  // The same against a buffer spanning many blocks, with inserts and erases
  // that straddle block boundaries and move the gap across them.
  TextBuffer big;
  CHECK(big.allocate(5 * TextBuffer::kBlockSize + 123));
  std::string bm;
  for (int step = 0; step < 6000; ++step) {
    const int op = static_cast<int>(rng() % 5);
    if (op < 3) {
      const size_t pos = bm.empty() ? 0 : rng() % (bm.size() + 1);
      std::string ins(rng() % 3 == 0 ? rng() % 6000 : rng() % 200, 'a');
      for (auto& ch : ins) ch = static_cast<char>(rng());
      const bool fits = bm.size() + ins.size() <= big.capacity();
      CHECK(big.insert(pos, ins.data(), ins.size()) == fits);
      if (fits) bm.insert(pos, ins);
    } else if (!bm.empty()) {
      const size_t pos = rng() % bm.size();
      const size_t len = rng() % 3 == 0 ? rng() % 9000 : rng() % 300;
      big.erase(pos, len);
      bm.erase(pos, len);
    }
    CHECK(big.size() == bm.size());
    if (step % 23 == 0) {
      CHECK(contents(big) == bm);
      CHECK(spans(big) == bm);
      if (!bm.empty()) {
        const size_t i = rng() % bm.size();
        CHECK(big.at(i) == bm[i]);
        CHECK(big.span(i).len > 0 && *big.span(i).data == bm[i]);
      }
      CHECK(big.span(bm.size()).len == 0);
    }
  }
  CHECK(contents(big) == bm && spans(big) == bm);
  big.clear();
  CHECK(big.size() == 0 && big.span(0).len == 0);
  CHECK(big.insert(0, "after clear", 11) && contents(big) == "after clear");

  // Limits: capacity is clamped, and nothing is allocated before text arrives.
  TextBuffer lim;
  CHECK(!lim.allocate(0));
  CHECK(lim.allocate(10 * 1000 * 1000) && lim.capacity() == TextBuffer::kMaxCapacity);
  CHECK(!lim.insert(1, "x", 1));  // past the end
  lim.release();
  CHECK(lim.capacity() == 0 && !lim.insert(0, "x", 1));

  // Grow guard (low memory): an insert needing a block the guard refuses fails
  // and leaves the text exactly as it was, however many blocks it needed.
  TextBuffer g;
  CHECK(g.allocate(TextBuffer::kMaxCapacity));
  g.setGrowGuard(budgetGuard);
  g_guardBudget = 2;
  const std::string fill(TextBuffer::kBlockSize, 'f');
  CHECK(g.insert(0, fill.data(), fill.size()));
  CHECK(g.insert(100, fill.data(), fill.size()));
  CHECK(g_guardBudget == 0);
  const std::string before = contents(g);
  CHECK(!g.insert(50, "x", 1));
  CHECK(!g.insert(0, fill.data(), fill.size()));
  CHECK(contents(g) == before && spans(g) == before);
  g.erase(10, 20);  // room appears again without a new block
  CHECK(g.insert(5, "0123456789", 10));
  g_guardBudget = 1;
  const std::string twoBlocks(2 * TextBuffer::kBlockSize, 'g');
  const std::string before2 = contents(g);
  CHECK(!g.insert(7, twoBlocks.data(), twoBlocks.size()));  // needs two blocks, gets one
  CHECK(contents(g) == before2);
  CHECK(g.insert(7, fill.data(), fill.size() - 50));  // fits in the block it did get
  CHECK(contents(g).size() == before2.size() + fill.size() - 50);
}

// ---------------------------------------------------------------------------

// Checks the line model for the whole buffer: lines tile the text exactly,
// fit the width, and prevLine inverts nextLine.
static void checkLineModel(const Editor& ed, const TextBuffer& buf, int width) {
  const Font& f = *ed.font();
  Line line = ed.lineAt(0);
  size_t expectStart = 0;
  int guard = 0;
  for (;;) {
    CHECK(line.start == expectStart);
    CHECK(line.end >= line.start && line.end <= buf.size());
    if (line.hard) CHECK(buf.at(line.end) == '\n');
    for (size_t i = line.start; i < line.end; ++i) CHECK(buf.at(i) != '\n');

    // Width, not counting trailing spaces (they hang) — unless the line is a
    // single over-wide character.
    std::string text(line.end - line.start, '\0');
    if (!text.empty()) buf.copy(line.start, text.size(), text.data());
    size_t trimmed = text.size();
    while (trimmed > 0 && text[trimmed - 1] == ' ') --trimmed;
    int w = 0;
    int chars = 0;
    for (size_t i = 0; i < trimmed; ++chars) {
      const uint32_t cp = utf8Next(text.data(), trimmed, i);
      w += cp == '\t' ? 4 * f.advance(' ') : (cp < 0x20 ? 0 : f.advance(cp));
    }
    if (chars > 1) {
      // Interior spaces also hang if the whole tail was spaces at break time, so
      // allow width overflow only when it is attributable to spaces.
      int nonSpaceW = 0;
      for (size_t i = 0; i < trimmed;) {
        const uint32_t cp = utf8Next(text.data(), trimmed, i);
        if (cp != ' ') nonSpaceW += cp == '\t' ? 4 * f.advance(' ') : (cp < 0x20 ? 0 : f.advance(cp));
      }
      CHECK(w <= width || nonSpaceW <= width);
    }

    CHECK(ed.lineContaining(line.start).start == line.start);
    if (line.start > 0) {
      Line back = line;
      CHECK(ed.prevLine(back));
      CHECK(back.next() == line.start);
    }
    if (line.last) {
      CHECK(line.end == buf.size());
      break;
    }
    expectStart = line.next();
    CHECK(expectStart > line.start);  // progress
    CHECK(ed.nextLine(line));
    if (++guard > 200000) {
      std::printf("line walk did not terminate\n");
      CHECK(false);
      break;
    }
  }
}

static bool isBoundary(const std::string& s, size_t i) {
  return i == s.size() || (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80;
}

static void testEditorBasics() {
  TextBuffer buf;
  CHECK(buf.allocate(4096));
  Editor ed(buf);
  const Font& f = kFont_regular_28;
  ed.setLayout(&f, 300, 5);
  ed.reset();

  const char* text = "The quick brown fox jumps over the lazy dog.\n\nSecond paragraph here.";
  CHECK(ed.insert(text, std::strlen(text)));
  CHECK(contents(buf) == text);
  CHECK(ed.cursor() == std::strlen(text));
  checkLineModel(ed, buf, 300);
  CHECK(ed.wordCount() == 12);

  // Empty line between paragraphs is its own (hard, empty) line.
  const size_t blank = std::string(text).find("\n\n") + 1;
  const Line bl = ed.lineContaining(blank);
  CHECK(bl.start == blank && bl.end == blank && bl.hard);

  ed.docStart();
  CHECK(ed.cursor() == 0);
  ed.wordRight();
  CHECK(ed.cursor() == 4);
  ed.lineEnd();
  const Line first = ed.lineAt(0);
  CHECK(!first.hard);                 // wrapped
  CHECK(ed.cursor() == first.end - 1);  // stays on the first line (before the hanging space)
  ed.down();
  CHECK(ed.lineContaining(ed.cursor()).start == first.next());
  ed.up();
  CHECK(ed.lineContaining(ed.cursor()).start == 0);

  // Backspace across a multi-byte character removes all of it.
  ed.docEnd();
  CHECK(ed.insert("\xE2\x80\x94", 3));
  CHECK(ed.backspace());
  CHECK(contents(buf) == text);
  ed.left();
  CHECK(ed.del());
  CHECK(contents(buf) == std::string(text).substr(0, std::strlen(text) - 1));

  CHECK(ed.deleteWordBack());  // removes "here"
  CHECK(contents(buf) == "The quick brown fox jumps over the lazy dog.\n\nSecond paragraph ");

  // Text ending in a newline has a final empty line the cursor can sit on.
  ed.docEnd();
  CHECK(ed.insert("\n", 1));
  const Line tail = ed.lineContaining(buf.size());
  CHECK(tail.start == buf.size() && tail.last && !tail.hard);

  // Scrolling. Row of the cursor's line on screen, or -1 if it is off screen.
  {
    TextBuffer lb;
    CHECK(lb.allocate(8192));
    Editor le(lb);
    const int rows = 9;
    le.setLayout(&f, 300, rows);
    le.reset();
    std::vector<uint8_t> fb(Canvas::kBufferBytes);
    Canvas canvas(fb.data());
    auto cursorRow = [&]() {
      le.draw(canvas, 0, 0);
      const size_t want = le.lineContaining(le.cursor()).start;
      Line line = le.lineAt(le.top());
      for (int r = 0; r < rows; ++r) {
        if (line.start == want) return r;
        if (!le.nextLine(line)) break;
      }
      return -1;
    };
    // Line of the note the view starts at.
    auto topLine = [&]() {
      int n = 0;
      for (Line line = le.lineAt(0); line.start != le.top(); ++n) {
        if (!le.nextLine(line)) return -1;
      }
      return n;
    };
    const int half = rows / 2;  // 4: the view moves four lines at a time
    // Typing down the screen: no move until the bottom row is passed, then the
    // view goes down half a page, leaving the cursor in the middle with the last
    // half page of text above it. Each further half page of typing does it again.
    for (int i = 0; i < rows - 1; ++i) CHECK(le.insert("x\n", 2));
    CHECK(le.top() == 0 && cursorRow() == rows - 1 && le.halfPage() == 0);
    CHECK(le.insert("x\n", 2));
    CHECK(cursorRow() == rows - half && le.halfPage() == 1 && topLine() == half);
    for (int i = 0; i < half - 1; ++i) CHECK(le.insert("x\n", 2));
    CHECK(cursorRow() == rows - 1 && le.halfPage() == 1);
    CHECK(le.insert("x\n", 2));
    CHECK(cursorRow() == rows - half && le.halfPage() == 2 && topLine() == 2 * half);
    // A jump to a far-away position lands on a half-page boundary too, with the
    // text leading up to the cursor above it.
    for (int i = 0; i < 60; ++i) CHECK(le.insert("line\n", 5));
    le.docStart();
    CHECK(cursorRow() == 0 && le.top() == 0 && le.halfPage() == 0);
    le.docEnd();
    const int endRow = cursorRow();
    const int endPage = le.halfPage();
    CHECK(endRow > rows - 1 - half && endRow <= rows - 1 && topLine() == endPage * half);
    // Reopening at a saved cursor does the same.
    le.reset(lb.size());
    CHECK(cursorRow() == endRow && le.halfPage() == endPage);
    // Near the start there are not enough lines above: the view starts at the top.
    le.reset(4);
    CHECK(le.top() == 0 && cursorRow() == 2 && le.halfPage() == 0);
    // Moving up off the top of the screen moves the view up half a page.
    le.docEnd();
    cursorRow();
    for (int i = 0; i < endRow + 1; ++i) le.up();
    CHECK(cursorRow() == half - 1 && le.halfPage() == endPage - 1 && topLine() == (endPage - 1) * half);
    // Page Up and Page Down move the view half a page and the cursor with it,
    // so it keeps its row; at the start of the note Page Up only moves the cursor.
    le.pageDown();
    CHECK(cursorRow() == half - 1 && le.halfPage() == endPage);
    le.pageUp();
    le.pageUp();
    CHECK(cursorRow() == half - 1 && le.halfPage() == endPage - 2);
    for (int i = 0; i < 100; ++i) {
      le.pageUp();
      const int r = cursorRow();
      CHECK(r >= 0 && r < rows && topLine() == le.halfPage() * half);
    }
    CHECK(le.halfPage() == 0 && le.cursor() < 4);
    // From the start, every Page Down moves the view exactly half a page, with
    // the cursor keeping its row, until the end of the note is in view; after
    // that only the cursor moves, down to the last line.
    le.docStart();
    cursorRow();
    for (int k = 1; k <= endPage; ++k) {
      le.pageDown();
      CHECK(cursorRow() == 0 && le.halfPage() == k && topLine() == k * half);
    }
    le.pageDown();
    CHECK(le.halfPage() == endPage && cursorRow() == half);
    for (int i = 0; i < 4; ++i) le.pageDown();
    CHECK(le.halfPage() == endPage && le.cursor() == lb.size());
    // And Page Up all the way back, the same.
    for (int k = endPage - 1; k >= 0; --k) {
      le.pageUp();
      CHECK(cursorRow() == endRow && le.halfPage() == k && topLine() == k * half);
    }
    for (int i = 0; i < 4; ++i) le.pageUp();
    CHECK(le.halfPage() == 0 && le.cursor() < 2);
    // A new layout puts the view back on a boundary of the new half page.
    le.docEnd();
    cursorRow();
    le.setLayout(&f, 300, 6);
    le.draw(canvas, 0, 0);
    CHECK(topLine() == le.halfPage() * 3);
    le.setLayout(&f, 300, rows);
  }

  // Full buffer: insert is refused and nothing changes.
  TextBuffer tiny;
  CHECK(tiny.allocate(4));
  Editor te(tiny);
  te.setLayout(&f, 300, 5);
  te.reset();
  CHECK(te.insert("abcd", 4));
  CHECK(!te.insert("e", 1));
  CHECK(contents(tiny) == "abcd" && te.cursor() == 4);

  // Empty document.
  TextBuffer empty;
  CHECK(empty.allocate(16));
  Editor ee(empty);
  ee.setLayout(&f, 300, 5);
  ee.reset();
  CHECK(!ee.backspace() && !ee.del() && !ee.deleteWordBack());
  ee.up();
  ee.down();
  ee.left();
  ee.right();
  ee.pageDown();
  ee.pageUp();
  ee.lineEnd();
  CHECK(ee.cursor() == 0);
  CHECK(ee.wordCount() == 0);
}

static void testEditorFuzz(bool validUtf8, uint32_t seed) {
  std::mt19937 rng(seed);
  TextBuffer buf;
  CHECK(buf.allocate(3000));
  Editor ed(buf);
  const Font* fonts[] = {&kFont_regular_20, &kFont_regular_28, &kFont_regular_39};
  int width = 452;
  int rows = 8;
  ed.setLayout(fonts[1], width, rows);
  ed.reset();
  std::string model;
  std::vector<uint8_t> fb(Canvas::kBufferBytes);
  Canvas canvas(fb.data());

  static const char* pieces[] = {"a", "b", " ", " ", " ", "\n", "word", "the ", "é", "—", "“", "\t", "W", "i", ".", "\r"};
  for (int step = 0; step < 6000; ++step) {
    const size_t before = ed.cursor();
    const int op = static_cast<int>(rng() % 24);
    if (op < 9) {
      std::string ins;
      const int n = 1 + static_cast<int>(rng() % 6);
      for (int k = 0; k < n; ++k) {
        if (!validUtf8 && rng() % 5 == 0) {
          ins.push_back(static_cast<char>(rng() % 256 ? rng() % 256 : 0x80));
          if (ins.back() == '\0') ins.back() = '\xFF';
          // Control characters cannot be typed, and some are formatting codes.
          if (static_cast<unsigned char>(ins.back()) < 0x20) ins.back() = '~';
        } else {
          ins += pieces[rng() % (sizeof(pieces) / sizeof(pieces[0]))];
        }
      }
      const bool fits = model.size() + ins.size() <= 3000;
      CHECK(ed.insert(ins.data(), ins.size()) == fits);
      if (fits) {
        model.insert(before, ins);
        CHECK(ed.cursor() == before + ins.size());
      }
    } else if (op == 9 || op == 10) {
      const bool changed = ed.backspace();
      CHECK(changed == (before > 0));
      CHECK(ed.cursor() <= before);
      model.erase(ed.cursor(), before - ed.cursor());
      if (validUtf8 && changed) CHECK(before - ed.cursor() <= 3);
    } else if (op == 11) {
      const size_t sizeBefore = buf.size();
      const bool changed = ed.del();
      CHECK(changed == (before < sizeBefore));
      CHECK(ed.cursor() == before);
      model.erase(before, sizeBefore - buf.size());
    } else if (op == 12) {
      ed.deleteWordBack();
      CHECK(ed.cursor() <= before);
      model.erase(ed.cursor(), before - ed.cursor());
    } else if (op == 13) {
      ed.left();
    } else if (op == 14) {
      ed.right();
    } else if (op == 15) {
      ed.up();
    } else if (op == 16) {
      ed.down();
    } else if (op == 17) {
      rng() % 2 ? ed.wordLeft() : ed.wordRight();
    } else if (op == 18) {
      rng() % 2 ? ed.lineStart() : ed.lineEnd();
    } else if (op == 19) {
      rng() % 2 ? ed.pageUp() : ed.pageDown();
    } else if (op == 20) {
      if (rng() % 8 == 0) (rng() % 2 ? ed.docStart() : ed.docEnd());
    } else if (op == 21) {
      // Font-size / orientation change mid-edit.
      width = (rng() % 2) ? 452 : 772;
      rows = 3 + static_cast<int>(rng() % 12);
      ed.setLayout(fonts[rng() % 3], width, rows);
    } else {
      canvas.setOrientation(static_cast<Orientation>(rng() % 4));
      ed.draw(canvas, 14, 40);
    }

    CHECK(buf.size() == model.size());
    CHECK(ed.cursor() <= buf.size());
    if (validUtf8) CHECK(isBoundary(model, ed.cursor()));

    if (step % 37 == 0) {
      CHECK(contents(buf) == model);
      checkLineModel(ed, buf, width);
      // After a draw the cursor's line must be on screen and top must be a real line start.
      ed.draw(canvas, 14, 40);
      CHECK(ed.lineContaining(ed.top()).start == ed.top());
      const size_t cursorLine = ed.lineContaining(ed.cursor()).start;
      Line line = ed.lineAt(ed.top());
      bool visible = false;
      for (int r = 0; r < rows; ++r) {
        if (line.start == cursorLine) {
          visible = true;
          break;
        }
        if (!ed.nextLine(line)) break;
      }
      CHECK(visible);
    }
  }
  CHECK(contents(buf) == model);
}

// ---------------------------------------------------------------------------

// --- Rendered editing ----------------------------------------------------------------

static const char* const kSymbolPieces[] = {"*",  "**", "_",  "__",  "`",    "```",  "~~", "[",    "]",    "(",   ")",  "\\",
                                        "#",  "## ", ">", "-",   "- ",   "1. ",  "\n", "\n",   " ",    " ",   "word", "a",
                                        "é",  "—",  "\t", "---", "[x] ", "[ ] ", "\r", "~~~",  "  ",   "+ ",  "# ", "the "};
static const size_t kSymbolPieceCount = sizeof(kSymbolPieces) / sizeof(kSymbolPieces[0]);

// The parser's two forms of a line. Revealed must return every byte in order;
// hidden must return a subset of the same characters in the same styles.
static int diffBits(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  int n = 0;
  for (size_t i = 0; i < a.size(); ++i) n += __builtin_popcount(static_cast<unsigned>(a[i] ^ b[i]));
  return n;
}

// Draws the editor and checks what any state must satisfy: the view is settled
// (a second draw neither scrolls nor changes a pixel) and the cursor is on
// screen, exactly once.
static void checkEditorDraw(Editor& ed, Canvas& canvas, std::vector<uint8_t>& fb) {
  canvas.clear();
  ed.draw(canvas, 14, 40);
  const std::vector<uint8_t> first = fb;
  canvas.clear();
  CHECK(!ed.draw(canvas, 14, 40));
  CHECK(fb == first);
  canvas.clear();
  ed.draw(canvas, 14, 40, false);
  const int bits = diffBits(first, fb);
  if (bits == 0 && std::getenv("XTYPE_TEST_DEBUG")) {
    std::printf("no cursor: live=%d cursor=%zu top=%zu canvas=%dx%d\n", ed.live(), ed.cursor(), ed.top(), canvas.width(),
                canvas.height());
    FILE* f = std::fopen("/tmp/xtype_nocursor.pbm", "wb");
    if (f) {
      std::fprintf(f, "P4\n%d %d\n", Canvas::kPanelW, Canvas::kPanelH);
      std::fwrite(first.data(), 1, first.size(), f);
      std::fclose(f);
    }
  }
  CHECK(bits > 0);          // the cursor was drawn
  CHECK(bits <= 2 * 120);   // and is one bar, not two
}

static void testLiveEditorFuzz(bool validUtf8, uint32_t seed) {
  std::mt19937 rng(seed);
  TextBuffer buf;
  CHECK(buf.allocate(3000));
  Editor ed(buf);
  const Font* fonts[] = {&kFont_regular_20, &kFont_regular_28, &kFont_regular_39};
  ed.setLiveLayout(2, 452, 700);
  ed.reset();
  std::string model;
  std::vector<uint8_t> fb(Canvas::kBufferBytes);
  Canvas canvas(fb.data());
  canvas.setOrientation(Orientation::Portrait);

  for (int step = 0; step < 5000; ++step) {
    const size_t before = ed.cursor();
    const int op = static_cast<int>(rng() % 24);
    if (op < 9) {
      std::string ins;
      const int n = 1 + static_cast<int>(rng() % 6);
      for (int k = 0; k < n; ++k) {
        if (!validUtf8 && rng() % 5 == 0) {
          ins.push_back(static_cast<char>(rng() % 256 ? rng() % 256 : 0x80));
          if (ins.back() == '\0') ins.back() = '\xFF';
          // Control characters cannot be typed, and some are formatting codes.
          if (static_cast<unsigned char>(ins.back()) < 0x20) ins.back() = '~';
        } else {
          ins += kSymbolPieces[rng() % kSymbolPieceCount];
        }
      }
      const bool fits = model.size() + ins.size() <= 3000;
      CHECK(ed.insert(ins.data(), ins.size()) == fits);
      if (fits) {
        model.insert(before, ins);
        CHECK(ed.cursor() == before + ins.size());
      }
    } else if (op == 9 || op == 10) {
      const bool changed = ed.backspace();
      CHECK(changed == (before > 0));
      CHECK(ed.cursor() <= before);
      model.erase(ed.cursor(), before - ed.cursor());
    } else if (op == 11) {
      const size_t sizeBefore = buf.size();
      const bool changed = ed.del();
      CHECK(changed == (before < sizeBefore));
      CHECK(ed.cursor() == before);
      model.erase(before, sizeBefore - buf.size());
    } else if (op == 12) {
      ed.deleteWordBack();
      CHECK(ed.cursor() <= before);
      model.erase(ed.cursor(), before - ed.cursor());
    } else if (op == 13) {
      ed.left();
    } else if (op == 14) {
      ed.right();
    } else if (op == 15) {
      ed.up();
      CHECK(ed.cursor() <= before);
    } else if (op == 16) {
      ed.down();
      CHECK(ed.cursor() >= before);
    } else if (op == 17) {
      rng() % 2 ? ed.wordLeft() : ed.wordRight();
    } else if (op == 18) {
      if (rng() % 2) {
        ed.lineStart();
        CHECK(ed.cursor() <= before);
      } else {
        ed.lineEnd();
        CHECK(ed.cursor() >= before);
      }
    } else if (op == 19) {
      rng() % 2 ? ed.pageUp() : ed.pageDown();
    } else if (op == 20) {
      if (rng() % 8 == 0) (rng() % 2 ? ed.docStart() : ed.docEnd());
    } else if (op == 21) {
      // A new size, orientation or layout mid-edit. The text area stays on the
      // canvas, so that the cursor can be looked for.
      const bool portrait = rng() % 2;
      canvas.setOrientation(portrait ? Orientation::Portrait : Orientation::Landscape);
      const int width = portrait ? 452 : 772;
      if (rng() % 4 == 0) {
        ed.setLayout(fonts[rng() % 3], width, 3 + static_cast<int>(rng() % (portrait ? 10 : 5)));
      } else {
        ed.setLiveLayout(static_cast<int>(rng() % 5), width, 150 + static_cast<int>(rng() % (portrait ? 550 : 270)));
      }
    } else {
      canvas.clear();
      ed.draw(canvas, 14, 40);
    }

    CHECK(buf.size() == model.size());
    CHECK(ed.cursor() <= buf.size());
    if (validUtf8) CHECK(isBoundary(model, ed.cursor()));

    if (step % 23 == 0) {
      CHECK(contents(buf) == model);
      checkEditorDraw(ed, canvas, fb);
      // The view sits a whole number of half pages below the start of the note.
      CHECK(ed.halfPage() >= 0);
      if (!ed.live()) {
        long topIndex = 0;
        for (Line line = ed.lineAt(0); line.start != ed.top(); ++topIndex) {
          if (!ed.nextLine(line)) {
            topIndex = -1;
            break;
          }
        }
        const long half = ed.rows() / 2 > 0 ? ed.rows() / 2 : 1;
        CHECK(topIndex == ed.halfPage() * half);
      } else if (ed.top() == 0) {
        CHECK(ed.halfPage() == 0);
      }
    }
    if (step % 997 == 0 && ed.live()) {
      // From the top, Down must reach the last line in steps that only go
      // forward, and Up must come all the way back.
      const size_t keep = ed.cursor();
      ed.docStart();
      for (size_t n = 0; n <= model.size() + 2; ++n) {
        const size_t at = ed.cursor();
        ed.down();
        if (ed.cursor() == at) break;
        CHECK(ed.cursor() > at);
      }
      const size_t lastLine = model.rfind('\n') == std::string::npos ? 0 : model.rfind('\n') + 1;
      CHECK(ed.cursor() >= lastLine);
      for (size_t n = 0; n <= model.size() + 2; ++n) {
        const size_t at = ed.cursor();
        ed.up();
        if (ed.cursor() == at) break;
        CHECK(ed.cursor() < at);
      }
      const size_t firstEnd = model.find('\n') == std::string::npos ? model.size() : model.find('\n');
      CHECK(ed.cursor() <= firstEnd);
      ed.docStart();
      while (ed.cursor() < keep) ed.right();
    }
  }
  CHECK(contents(buf) == model);
}

// ---------------------------------------------------------------------------

static void testCanvasAndUi() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes + 64, 0xAA);  // guard bytes after the buffer
  Canvas c(fb.data());
  CHECK(c.orientation() == Orientation::Landscape && c.width() == 800 && c.height() == 480);
  for (int o = 0; o < kOrientationCount; ++o) {
    c.setOrientation(static_cast<Orientation>(o));
    c.clear();
    CHECK(c.width() * c.height() == 800 * 480);
    // Out-of-bounds drawing must be clipped, not written.
    c.fillRect(-50, -50, 2000, 2000);
    c.invertRect(-10, -10, 3000, 3000);
    c.pixel(-1, 0);
    c.pixel(c.width(), 0);
    c.pixel(0, c.height());
    c.drawText(kFont_bold_54, c.width() - 20, c.height() + 10, "Wgy");
    c.drawText(kFont_bold_54, -30, 5, "Wgy");
    c.drawRect(-5, -5, 0, 0);
    // Each corner maps to a distinct in-range bit.
    c.clear();
    c.pixel(0, 0);
    c.pixel(c.width() - 1, c.height() - 1);
    int black = 0;
    for (size_t i = 0; i < Canvas::kBufferBytes; ++i) black += __builtin_popcount(static_cast<uint8_t>(~fb[i]));
    CHECK(black == 2);

    ui::Menu menu;
    menu.title = "Notes";
    for (int i = 0; i < 40; ++i) menu.add("A fairly long note name number " + std::to_string(i), i % 3 ? "" : "12 KB");
    for (int i = 0; i < 45; ++i) {
      menu.draw(c);
      menu.moveDown();
    }
    CHECK(menu.selected == 5);
    menu.moveUp();
    CHECK(menu.selected == 4);
    // Rows with a second line are taller; paging must still show every row once.
    ui::Menu tall;
    tall.title = "Mixed";
    for (int i = 0; i < 23; ++i) {
      tall.add("Row " + std::to_string(i), i % 2 ? "v" : "", i % 3 == 0,
               i % 4 ? "312 words \xC2\xB7 saved 8:14 PM \xC2\xB7 not synced and more text than fits" : "");
    }
    for (int i = 0; i < 25; ++i) {
      tall.draw(c);
      tall.moveDown();
    }
    // A detail too long for one line breaks at its separators, nowhere else.
    {
      const Font& df = ui::smallFont();
      const std::string a = "8888 words", b = "saved 12/28/26 12:58 PM", d = "synced 12/28/26 12:58 PM";
      const std::string sep = " \xC2\xB7 ";
      const std::string all = a + sep + b + sep + d;
      const int wAll = df.textWidth(all.c_str());
      const int wAB = df.textWidth((a + sep + b).c_str());
      CHECK(ui::wrapDetail(df, all, wAll) == std::vector<std::string>{all});
      CHECK((ui::wrapDetail(df, all, wAll - 1) == std::vector<std::string>{a + sep + b, d}));
      CHECK((ui::wrapDetail(df, all, wAB) == std::vector<std::string>{a + sep + b, d}));
      CHECK((ui::wrapDetail(df, all, wAB - 1) == std::vector<std::string>{a, b, d}) ||
            (ui::wrapDetail(df, all, wAB - 1) == std::vector<std::string>{a, b + sep + d}));
      CHECK((ui::wrapDetail(df, all, 1) == std::vector<std::string>{a, b, d}));  // too narrow: one part a line
      CHECK((ui::wrapDetail(df, all, 0) == std::vector<std::string>{a, b, d}));
      CHECK(ui::wrapDetail(df, "", 100).empty());
      CHECK(ui::wrapDetail(df, "plain", 1) == std::vector<std::string>{"plain"});
      CHECK((ui::wrapDetail(df, "x" + sep, 1) == std::vector<std::string>{"x"}));  // trailing separator
      CHECK((ui::wrapDetail(df, sep + "x", 1) == std::vector<std::string>{"", "x"}));
      // Every width gives back the same parts in order, and no line overflows
      // unless it is a single part.
      for (int w = 0; w <= wAll + 4; w += 3) {
        const std::vector<std::string> lines = ui::wrapDetail(df, all, w);
        std::string joined;
        for (size_t i = 0; i < lines.size(); ++i) {
          joined += (i ? sep : "") + lines[i];
          CHECK(df.textWidth(lines[i].c_str()) <= w || lines[i].find(sep) == std::string::npos);
        }
        CHECK(joined == all);
      }
      ui::Menu wrapped;
      wrapped.title = "Wrapped";
      for (int i = 0; i < 30; ++i) wrapped.add("Note " + std::to_string(i), "", true, i % 2 ? all : a);
      for (int i = 0; i < 32; ++i) {
        wrapped.draw(c);
        wrapped.moveDown();
      }
    }
    ui::Menu emptyMenu;
    emptyMenu.moveDown();
    emptyMenu.moveUp();
    emptyMenu.draw(c);

    ui::TextField field;
    field.maxLen = 8;
    for (char ch : std::string("abcdefghij")) field.insert(ch);
    CHECK(field.text == "abcdefgh");
    CHECK(!field.insert('\n'));
    field.masked = true;
    ui::drawTextEntry(c, "Wi-Fi password", "Network: Some Very Long Network Name That Wraps", field, "Wrong password");
    field.maxLen = 200;
    field.masked = false;
    for (int i = 0; i < 150; ++i) field.insert('W');
    ui::drawTextEntry(c, "Name", "", field, nullptr);
    while (field.backspace()) {
    }
    CHECK(!field.backspace());
    ui::drawStatusBar(c, "A very long note title that cannot possibly fit in the bar at all, really", "1234 words  BT  100%");
    // The sleep screen: white on black, in any orientation, with or without a warning.
    for (const char* warning : {static_cast<const char*>(nullptr), "", "The last changes could not be saved.",
                                "a warning far too long for the screen, longer than the whole width of the display"}) {
      c.clear();
      ui::drawSleepScreen(c, warning);
      int blackPixels = 0;
      for (size_t i = 0; i < Canvas::kBufferBytes; ++i) blackPixels += __builtin_popcount(static_cast<uint8_t>(~fb[i]));
      const int total = Canvas::kPanelW * Canvas::kPanelH;
      CHECK(blackPixels > total * 80 / 100 && blackPixels < total * 97 / 100);
    }
    // The view marks and notices sit left of the battery level and never run into
    // the title, however little room is left; the two marks differ.
    {
      for (const char* notices : {static_cast<const char*>(nullptr), "", "CAPS", "NOT SAVED   CAPS   No keyboard",
                                  "a notice far too long for the bar, longer than the whole width of the screen"}) {
        ui::drawStatusBar(c, "A very long note title that cannot possibly fit in the bar at all, really", "100%",
                          notices);
        ui::drawStatusBar(c, "A very long note title that cannot possibly fit in the bar at all, really", "100%",
                          notices, "1234 of 5678");
        ui::drawStatusBar(c, "", "", notices, "");
        ui::drawStatusBar(c, nullptr, nullptr, notices, "2 of 7");
      }
    }
    ui::drawHintBar(c, "Up/Down: move   OK: select   Back: cancel   and a lot more hint text than fits");
    {
      c.clear();
      const ui::ButtonIcon icons[4] = {ui::ButtonIcon::Back, ui::ButtonIcon::Confirm, ui::ButtonIcon::Up,
                                       ui::ButtonIcon::Down};
      ui::drawButtonBar(c, icons);
      std::vector<uint8_t> bar = fb;
      c.clear();
      const ui::ButtonIcon none[4] = {ui::ButtonIcon::None, ui::ButtonIcon::None, ui::ButtonIcon::None,
                                      ui::ButtonIcon::None};
      ui::drawButtonBar(c, none);
      CHECK(bar != fb);
      const ui::TextArea ca = ui::controlArea(c);
      CHECK(ca.x >= ui::kMargin && ca.y >= ui::statusBarHeight());
      CHECK(ca.width > 200 && ca.height > 200);
    }
    ui::drawMessage(c, "Title", "Body line one.\n\nSupercalifragilisticexpialidociousSupercalifragilisticexpialidocious end");
    ui::drawQr(c, "Sign in", "Scan and enter the code", "ABCD-EFGH", 33,
               [](void*, int x, int y) { return ((x * 7 + y * 13) % 3) == 0; }, nullptr);
  }
  for (size_t i = Canvas::kBufferBytes; i < fb.size(); ++i) CHECK(fb[i] == 0xAA);
}

static void testDrawGlyphEquivalence() {
  auto refDrawGlyph = [](Canvas& c, const Font& font, int x, int baseline, uint32_t cp, bool black) {
    const Glyph& g = font.glyph(cp);
    const int gx = x + g.left;
    const int gy = baseline - g.top;
    if (gx < c.width() && gy < c.height() && gx + g.width > 0 && gy + g.height > 0) {
      const int rowBytes = (g.width + 7) / 8;
      const uint8_t* rows = font.bitmap + g.offset;
      for (int ry = 0; ry < g.height; ++ry) {
        const uint8_t* row = rows + ry * rowBytes;
        for (int rx = 0; rx < g.width; ++rx) {
          if (row[rx >> 3] & (0x80u >> (rx & 7))) c.pixel(gx + rx, gy + ry, black);
        }
      }
    }
    return x + g.advance;
  };
  const Font* fonts[] = {&kFont_regular_24, &kFont_bold_39};
  const uint32_t cps[] = {'A', 'W', 'g', 'j', '.', 'M', 0x2014u};
  std::vector<uint8_t> fbFast(Canvas::kBufferBytes + 32, 0xA5);
  std::vector<uint8_t> fbRef(Canvas::kBufferBytes + 32, 0xA5);
  Canvas cFast(fbFast.data());
  Canvas cRef(fbRef.data());
  for (int o = 0; o < kOrientationCount; ++o) {
    const Orientation ori = static_cast<Orientation>(o);
    cFast.setOrientation(ori);
    cRef.setOrientation(ori);
    const int w = cFast.width();
    const int h = cFast.height();
    for (const Font* fp : fonts) {
      const Font& f = *fp;
      for (uint32_t cp : cps) {
        const Glyph& g = f.glyph(cp);
        const int xs[] = {
            -12, -g.left - 1, -g.left,
            40, 41, 42, 43, 44, 45, 46, 47,
            w - g.width - g.left, w - g.width - g.left + 1, w - 1, w + 4,
        };
        const int ys[] = {
            -4, g.top - 2, g.top, g.top + 1, 120,
            h - g.height + g.top, h - g.height + g.top + 2, h + g.top - 1, h + g.top + 5,
        };
        for (bool black : {true, false}) {
          for (int bx : xs) {
            for (int by : ys) {
              const uint8_t fill = black ? 0xF0 : 0x0F;
              std::fill(fbFast.begin(), fbFast.begin() + Canvas::kBufferBytes, fill);
              std::fill(fbRef.begin(), fbRef.begin() + Canvas::kBufferBytes, fill);
              const int advFast = cFast.drawGlyph(f, bx, by, cp, black);
              const int advRef = refDrawGlyph(cRef, f, bx, by, cp, black);
              CHECK(advFast == advRef);
              CHECK(std::memcmp(fbFast.data(), fbRef.data(), fbFast.size()) == 0);
            }
          }
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------

static void report(HidKeyboard& kb, uint32_t now, uint8_t mods, std::initializer_list<uint8_t> keys) {
  uint8_t r[8] = {mods, 0, 0, 0, 0, 0, 0, 0};
  int i = 2;
  for (uint8_t k : keys) r[i++] = k;
  kb.feed(r, sizeof(r), now);
}

static std::string drain(HidKeyboard& kb) {
  std::string out;
  KeyEvent ev;
  while (kb.pop(ev)) {
    switch (ev.key) {
      case Key::Char:
        if (ev.ctrl) out += '^';
        out += ev.ch;
        break;
      case Key::Backspace:
        out += "<BS>";
        break;
      case Key::Enter:
        out += "<CR>";
        break;
      case Key::Left:
        out += "<L>";
        break;
      default:
        out += "<?>";
        break;
    }
  }
  return out;
}

static void testHidKeyboard() {
  const uint8_t A = 0x04, H = 0x0B, S = 0x16, T = 0x17, N1 = 0x1E, BS = 0x2A, CAPS = 0x39, LEFT = 0x50;
  const uint8_t LSHIFT = 0x02, LCTRL = 0x01, RALT = 0x40, LGUI = 0x08;

  // A ghost key reported along with an arrow while a modifier is held (as one
  // keyboard does: Ctrl+Left arrives as L and Left, Ctrl+Right as Page Up and
  // Right) is not taken as a press; the arrow is.
  {
    const uint8_t L = 0x0F, PGUP = 0x4B, RIGHT = 0x4F;
    HidKeyboard kb;
    report(kb, 0, LCTRL, {});
    report(kb, 10, LCTRL, {L, LEFT});
    CHECK(drain(kb) == "<L>" && kb.repeatingUsage() == LEFT);
    report(kb, 20, LCTRL, {});
    CHECK(drain(kb).empty());
    report(kb, 30, LCTRL, {PGUP, RIGHT});
    KeyEvent ev;
    CHECK(kb.pop(ev) && ev.key == Key::Right && ev.ctrl);
    CHECK(!kb.pop(ev));
    CHECK(kb.repeatingUsage() == RIGHT);
    kb.tick(30 + HidKeyboard::kRepeatDelayMs);
    CHECK(kb.pop(ev) && ev.key == Key::Right && ev.ctrl && ev.repeat);
    CHECK(!kb.pop(ev));
    report(kb, 2000, 0, {});
    // A key that was already down when the arrow arrives was really pressed.
    report(kb, 2010, LCTRL, {L});
    CHECK(drain(kb) == "^l");
    report(kb, 2020, LCTRL, {L, LEFT});
    CHECK(drain(kb) == "<L>");
    report(kb, 2030, 0, {});
    // Without a modifier, two keys in one report are two presses.
    report(kb, 2040, 0, {A, LEFT});
    CHECK(drain(kb) == "a<L>");
  }

  // A repeatable key whose release never arrives. Held off, it emits nothing,
  // owes nothing for the time held off, and picks up again when allowed.
  {
    HidKeyboard stuck;
    report(stuck, 1000, 0, {BS});
    CHECK(drain(stuck) == "<BS>" && stuck.repeatingUsage() == BS);
    stuck.tick(1000 + HidKeyboard::kRepeatDelayMs);
    stuck.tick(1000 + HidKeyboard::kRepeatDelayMs + HidKeyboard::kRepeatIntervalMs);
    CHECK(drain(stuck) == "<BS>");  // never stacks repeats behind an unconsumed queue
    stuck.tick(1000 + HidKeyboard::kRepeatDelayMs + 2 * HidKeyboard::kRepeatIntervalMs);
    CHECK(drain(stuck) == "<BS>");
    for (uint32_t t = 1700; t < 4000; t += 7) stuck.holdRepeat(t);  // the keyboard has gone quiet
    CHECK(drain(stuck).empty() && stuck.repeatingUsage() == BS);
    stuck.tick(4000);  // heard from again, key still down: no burst for the silence
    CHECK(drain(stuck).empty());
    stuck.tick(4000 + HidKeyboard::kRepeatIntervalMs);
    CHECK(drain(stuck) == "<BS>");
    // Held off before the first repeat: the delay is not cut short.
    HidKeyboard early;
    report(early, 0, 0, {BS});
    drain(early);
    early.holdRepeat(10);
    early.tick(HidKeyboard::kRepeatDelayMs - 1);
    CHECK(drain(early).empty());
    early.tick(HidKeyboard::kRepeatDelayMs);
    CHECK(drain(early) == "<BS>");
    // Nothing repeating: holding off is a no-op.
    HidKeyboard idle;
    idle.holdRepeat(5);
    idle.tick(100000);
    CHECK(drain(idle).empty() && idle.repeatingUsage() == 0);

    // What a report shows as down, in each shape feed() takes.
    const uint8_t r8[8] = {0, 0, S, T, 0, 0, 0, 0};
    const uint8_t r9[9] = {1, 0, 0, S, 0, 0, 0, 0, 0};
    const uint8_t r7[7] = {0, T, S, 0, 0, 0, 0};
    const uint8_t up[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(HidKeyboard::reportHasKey(r8, 8, S) && HidKeyboard::reportHasKey(r8, 8, T) && !HidKeyboard::reportHasKey(r8, 8, A));
    CHECK(HidKeyboard::reportHasKey(r9, 9, S) && !HidKeyboard::reportHasKey(r9, 9, 1));
    CHECK(HidKeyboard::reportHasKey(r7, 7, S) && HidKeyboard::reportHasKey(r7, 7, T));
    CHECK(!HidKeyboard::reportHasKey(up, 8, S) && !HidKeyboard::reportHasKey(up, 8, 0));
    CHECK(!HidKeyboard::reportHasKey(r8, 3, S) && !HidKeyboard::reportHasKey(nullptr, 8, S));
    CHECK(HidKeyboard::reportHasAnyKey(r8, 8) && HidKeyboard::reportHasAnyKey(r9, 9) &&
          HidKeyboard::reportHasAnyKey(r7, 7) && !HidKeyboard::reportHasAnyKey(up, 8));
    // The keyboard's own word that the key is up, fed as a report, ends the repeat.
    HidKeyboard told;
    report(told, 0, 0, {BS});
    drain(told);
    told.feed(up, sizeof(up), 600);
    told.tick(5000);
    CHECK(drain(told).empty() && told.repeatingUsage() == 0);

    // Printable characters never auto-repeat, while fast double-letters ("Mississippi") work.
    HidKeyboard letters;
    report(letters, 0, 0, {S});
    letters.tick(2000);
    CHECK(letters.repeatingUsage() == 0);
    CHECK(drain(letters) == "s");
    report(letters, 2010, 0, {});
    const uint8_t M = 0x10, I = 0x0C, P = 0x13;
    report(letters, 2020, LSHIFT, {M});
    report(letters, 2030, 0, {I});
    report(letters, 2040, 0, {S});
    report(letters, 2050, 0, {});
    report(letters, 2060, 0, {S});
    report(letters, 2070, 0, {I});
    report(letters, 2080, 0, {S});
    report(letters, 2090, 0, {});
    report(letters, 2100, 0, {S});
    report(letters, 2110, 0, {I});
    report(letters, 2120, 0, {P});
    report(letters, 2130, 0, {});
    report(letters, 2140, 0, {P});
    report(letters, 2150, 0, {I});
    report(letters, 2160, 0, {});
    CHECK(drain(letters) == "Mississippi");
  }

  HidKeyboard kb;
  // Slow rollover: 't' held 300 ms, then 'h' pressed while 't' is still down.
  // The stock decoder emitted "tth" here.
  report(kb, 0, 0, {T});
  kb.tick(300);
  report(kb, 300, 0, {T, H});
  report(kb, 350, 0, {H});
  report(kb, 400, 0, {});
  kb.tick(400);
  CHECK(drain(kb) == "th");
  CHECK(!kb.anyKeyHeld());

  // Keys may move between slots without being re-emitted.
  report(kb, 500, 0, {A, S});
  report(kb, 510, 0, {S, A});
  report(kb, 520, 0, {S});
  report(kb, 530, 0, {});
  CHECK(drain(kb) == "as");

  // Shift, digits and symbols.
  report(kb, 600, LSHIFT, {A});
  report(kb, 610, LSHIFT, {});
  report(kb, 620, LSHIFT, {N1});
  report(kb, 630, 0, {});
  CHECK(drain(kb) == "A!");

  // Modifier-only reports produce nothing (the stock decoder's generic path
  // could turn them into characters).
  for (uint8_t m : {LSHIFT, LCTRL, RALT, LGUI, uint8_t{0x04}, uint8_t{0x20}}) {
    report(kb, 700, m, {});
    report(kb, 710, 0, {});
  }
  CHECK(drain(kb).empty());

  // Caps Lock toggles letters only; Shift inverts it.
  report(kb, 800, 0, {CAPS});
  report(kb, 810, 0, {});
  CHECK(kb.capsLock());
  report(kb, 820, 0, {A});
  report(kb, 830, 0, {});
  report(kb, 840, LSHIFT, {A});
  report(kb, 850, 0, {});
  report(kb, 860, 0, {N1});
  report(kb, 870, 0, {});
  CHECK(drain(kb) == "Aa1");
  // Ctrl shortcuts report the unshifted key even with Caps Lock on, and Command works as Ctrl.
  report(kb, 880, LCTRL, {S});
  report(kb, 890, 0, {});
  report(kb, 900, LGUI, {S});
  report(kb, 910, 0, {});
  CHECK(drain(kb) == "^s^s");
  report(kb, 920, 0, {CAPS});
  report(kb, 930, 0, {});
  CHECK(!kb.capsLock());

  // Auto-repeat: starts after the delay, runs at most 1 per tick, stops on release.
  report(kb, 1000, 0, {BS});
  kb.tick(1000 + HidKeyboard::kRepeatDelayMs - 1);
  CHECK(drain(kb) == "<BS>");
  kb.tick(1000 + HidKeyboard::kRepeatDelayMs);
  CHECK(drain(kb) == "<BS>");
  kb.tick(1000 + HidKeyboard::kRepeatDelayMs + HidKeyboard::kRepeatIntervalMs);
  CHECK(drain(kb) == "<BS>");
  kb.tick(1000 + HidKeyboard::kRepeatDelayMs + 2 * HidKeyboard::kRepeatIntervalMs);
  CHECK(drain(kb) == "<BS>");
  report(kb, 1700, 0, {});
  kb.tick(5000);
  CHECK(drain(kb).empty());

  // A release that is already queued when the loop wakes from a long stall must
  // win: feed first, then tick, and nothing repeats.
  report(kb, 6000, 0, {BS});
  CHECK(drain(kb) == "<BS>");
  report(kb, 6100, 0, {});  // released during the stall
  kb.tick(7000);
  CHECK(drain(kb).empty());

  // A long stall while the key really is held yields a single repeat (no burst or backlog).
  report(kb, 8000, 0, {LEFT});
  CHECK(drain(kb) == "<L>");
  kb.tick(8000 + 2000);
  CHECK(drain(kb) == "<L>");
  kb.tick(8000 + 2010);
  CHECK(drain(kb).empty());  // no catch-up owed
  // Any report change purges queued repeat events while preserving real presses.
  kb.tick(8000 + 2010 + HidKeyboard::kRepeatIntervalMs);
  report(kb, 8000 + 2020 + HidKeyboard::kRepeatIntervalMs, 0, {LEFT, A});
  CHECK(drain(kb) == "a");
  kb.cancelRepeat();
  kb.tick(8000 + 3000);
  CHECK(drain(kb).empty());
  // ...and the guard stops repeating altogether after kRepeatMaxMs.
  kb.tick(8000 + HidKeyboard::kRepeatMaxMs + 1);
  kb.tick(8000 + HidKeyboard::kRepeatMaxMs + 500);
  CHECK(drain(kb).empty());
  report(kb, 50000, 0, {});

  // Shortcuts never repeat, including when Ctrl goes down mid-hold.
  report(kb, 60000, LCTRL, {S});
  kb.tick(62000);
  CHECK(drain(kb) == "^s");
  report(kb, 62010, 0, {});
  report(kb, 63000, 0, {S});
  report(kb, 63100, LCTRL, {S});
  kb.tick(64000);
  CHECK(drain(kb) == "s");
  report(kb, 64010, 0, {});

  // reset() (link loss) cancels a held key.
  report(kb, 70000, 0, {BS});
  CHECK(drain(kb) == "<BS>");
  kb.reset();
  kb.tick(75000);
  CHECK(drain(kb).empty());
  CHECK(!kb.anyKeyHeld());

  // Rollover-error reports leave the state untouched.
  report(kb, 80000, 0, {A});
  report(kb, 80010, 0, {1, 1, 1, 1, 1, 1});
  report(kb, 80020, 0, {A, H});
  report(kb, 80030, 0, {});
  CHECK(drain(kb) == "ah");

  // Other report shapes: 9 bytes with a report id, 7 bytes without the reserved byte.
  const uint8_t r9[9] = {1, LSHIFT, 0, T, 0, 0, 0, 0, 0};
  const uint8_t r9up[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0};
  kb.feed(r9, 9, 90000);
  kb.feed(r9up, 9, 90010);
  const uint8_t r7[7] = {0, H, 0, 0, 0, 0, 0};
  const uint8_t r7up[7] = {0, 0, 0, 0, 0, 0, 0};
  kb.feed(r7, 7, 90020);
  kb.feed(r7up, 7, 90030);
  CHECK(drain(kb) == "Th");
  // Media-key and mouse-sized reports are ignored, as are null/empty inputs.
  const uint8_t media[2] = {0x04, 0x00};
  kb.feed(media, 2, 90040);
  kb.feed(media, 0, 90050);
  kb.feed(nullptr, 8, 90060);
  CHECK(drain(kb).empty());

  // Queue overflow drops events without corrupting state.
  for (int i = 0; i < 200; ++i) {
    report(kb, 100000 + static_cast<uint32_t>(i) * 10, 0, {A});
    report(kb, 100005 + static_cast<uint32_t>(i) * 10, 0, {});
  }
  const std::string many = drain(kb);
  CHECK(!many.empty() && many.size() < 200);
  for (char ch : many) CHECK(ch == 'a');

  // Random reports: must never crash or emit anything unprintable.
  std::mt19937 rng(7);
  for (int i = 0; i < 200000; ++i) {
    uint8_t r[9];
    for (auto& b : r) b = static_cast<uint8_t>(rng() % 3 == 0 ? rng() : 0);
    kb.feed(r, 1 + rng() % 9, static_cast<uint32_t>(i) * 7);
    kb.tick(static_cast<uint32_t>(i) * 7 + 3);
    KeyEvent ev;
    while (kb.pop(ev)) {
      CHECK(ev.key != Key::None);
      if (ev.key == Key::Char) CHECK(ev.ch >= 0x20 && ev.ch <= 0x7E);
    }
  }

  // Every shortcut works identically with Left/Right Ctrl or Left/Right Command (GUI),
  // both with Caps Lock off and Caps Lock on.
  {
    const uint8_t RCTRL = 0x10, RGUI = 0x80;
    struct ModCase {
      uint8_t extraMod;
      uint8_t usage;
      Key key;
      char ch;
      bool shift;
    };
    const ModCase cases[] = {
        {0, 0x04, Key::Char, 'a', false},       {0, 0x05, Key::Char, 'b', false},
        {0, 0x0C, Key::Char, 'i', false},       {0, 0x18, Key::Char, 'u', false},
        {0, 0x09, Key::Char, 'f', false},       {0, 0x0B, Key::Char, 'h', false},
        {0, 0x06, Key::Char, 'c', false},       {0, 0x1B, Key::Char, 'x', false},
        {0, 0x19, Key::Char, 'v', false},       {0, 0x1D, Key::Char, 'z', false},
        {LSHIFT, 0x1D, Key::Char, 'z', true},   {0, 0x16, Key::Char, 's', false},
        {0, 0x0F, Key::Char, 'l', false},       {0, 0x36, Key::Char, ',', false},
        {0, 0x2E, Key::Char, '=', false},       {0, 0x2D, Key::Char, '-', false},
        {LSHIFT, 0x1E, Key::Char, '1', true},   {LSHIFT, 0x1F, Key::Char, '2', true},
        {LSHIFT, 0x20, Key::Char, '3', true},   {LSHIFT, 0x24, Key::Char, '7', true},
        {LSHIFT, 0x25, Key::Char, '8', true},   {0, 0x50, Key::Left, 0, false},
        {0, 0x4F, Key::Right, 0, false},        {0, 0x4A, Key::Home, 0, false},
        {0, 0x4D, Key::End, 0, false},          {0, 0x2A, Key::Backspace, 0, false},
    };
    uint32_t ts = 100;
    for (bool withCaps : {false, true}) {
      HidKeyboard modKb;
      if (withCaps) {
        report(modKb, ts, 0, {CAPS});
        ts += 10;
        report(modKb, ts, 0, {});
        ts += 10;
        CHECK(modKb.capsLock());
      }
      for (uint8_t mod : {LCTRL, RCTRL, LGUI, RGUI}) {
        for (const ModCase& mc : cases) {
          report(modKb, ts, static_cast<uint8_t>(mod | mc.extraMod), {mc.usage});
          ts += 10;
          report(modKb, ts, 0, {});
          ts += 10;
          KeyEvent kev;
          CHECK(modKb.pop(kev));
          CHECK(kev.ctrl);
          CHECK(!kev.alt);
          CHECK(kev.key == mc.key);
          CHECK(kev.ch == mc.ch);
          CHECK(kev.shift == mc.shift);
          CHECK(!modKb.pop(kev));
        }
      }
    }

    // Modifier usages 0xE0..0xE7 sent inside key slots (both 7-byte and 8-byte reports).
    {
      HidKeyboard slotKb;
      const uint8_t r8GuiA[8] = {0, 0, 0xE3, 0x04, 0, 0, 0, 0};  // Left GUI (0xE3) + 'a'
      slotKb.feed(r8GuiA, sizeof(r8GuiA), 10);
      KeyEvent kev;
      CHECK(slotKb.pop(kev));
      CHECK(kev.ctrl && !kev.alt && !kev.shift && kev.key == Key::Char && kev.ch == 'a');
      CHECK(!slotKb.pop(kev));
      const uint8_t r8Up[8] = {0, 0, 0, 0, 0, 0, 0, 0};
      slotKb.feed(r8Up, sizeof(r8Up), 20);
      CHECK(!slotKb.pop(kev));

      const uint8_t r7AltB[7] = {0, 0xE2, 0x05, 0, 0, 0, 0};  // Left Alt (0xE2) + 'b'
      slotKb.feed(r7AltB, sizeof(r7AltB), 30);
      CHECK(slotKb.pop(kev));
      CHECK(!kev.ctrl && kev.alt && !kev.shift && kev.key == Key::Char && kev.ch == 'b');
      CHECK(!slotKb.pop(kev));
      slotKb.tick(1000);
      CHECK(!slotKb.pop(kev));  // Alt+letter shortcut must not auto-repeat
      const uint8_t r7Up[7] = {0, 0, 0, 0, 0, 0, 0};
      slotKb.feed(r7Up, sizeof(r7Up), 1010);

      // Modifier usage 0xE3 + Left arrow must not be treated as multiple simultaneous keys.
      const uint8_t r8GuiLeft[8] = {0, 0, 0xE3, 0x50, 0, 0, 0, 0};
      slotKb.feed(r8GuiLeft, sizeof(r8GuiLeft), 1020);
      CHECK(slotKb.pop(kev));
      CHECK(kev.ctrl && kev.key == Key::Left);
      CHECK(!slotKb.pop(kev));
    }
  }
}

// What a keyboard typed, as UTF-8; shortcuts as ^x (Ctrl) and @x (Alt).
static std::string typed(HidKeyboard& kb) {
  std::string out;
  KeyEvent ev;
  while (kb.pop(ev)) {
    switch (ev.key) {
      case Key::Char: {
        if (ev.ctrl) out += '^';
        if (ev.alt) out += '@';
        char utf8[4];
        const size_t n = keyEventUtf8(ev, utf8);
        CHECK(n > 0);
        // ch is the character when it is ASCII, and 0 when it is not.
        CHECK(ev.cp != 0 && ev.ch == (ev.cp < 0x80 ? static_cast<char>(ev.cp) : 0));
        out.append(utf8, n);
        break;
      }
      case Key::Backspace:
        out += "<BS>";
        break;
      case Key::Enter:
        out += "<CR>";
        break;
      case Key::Left:
        out += ev.alt ? "<@L>" : "<L>";
        break;
      default:
        out += "<?>";
        break;
    }
  }
  return out;
}

// Presses and lets go of one key after another, each with the same modifiers.
static std::string tap(HidKeyboard& kb, uint8_t mods, std::initializer_list<uint8_t> usages) {
  static uint32_t now = 100000;
  for (const uint8_t u : usages) {
    report(kb, now += 10, mods, {u});
    report(kb, now += 10, mods, {});
  }
  report(kb, now += 10, 0, {});
  return typed(kb);
}

static HidKeyboard layoutKb(const char* id) {
  HidKeyboard kb;
  const int index = keyLayoutIndex(id);
  CHECK(index >= 0);
  kb.setLayout(index);
  CHECK(kb.layout() == index);
  return kb;
}

static void testKeyLayouts() {
  const uint8_t SHIFT = 0x02, CTRL = 0x01, LALT = 0x04, ALTGR = 0x40, GUI = 0x08;
  // Keys by their place on a US keyboard.
  const uint8_t kA = 0x04, kC = 0x06, kE = 0x08, kI = 0x0C, kM = 0x10, kN = 0x11, kO = 0x12, kQ = 0x14, kS = 0x16,
                kT = 0x17, kU = 0x18, kW = 0x1A, kY = 0x1C, kZ = 0x1D;
  const uint8_t k1 = 0x1E, k2 = 0x1F, k3 = 0x20, k4 = 0x21, k5 = 0x22, k7 = 0x24, k0 = 0x27;
  const uint8_t kEnter = 0x28, kBksp = 0x2A, kSpace = 0x2C, kMinus = 0x2D, kEqual = 0x2E, kLBracket = 0x2F,
                kRBracket = 0x30, kBackslash = 0x31, kHash = 0x32, kSemi = 0x33, kQuote = 0x34, kGrave = 0x35,
                kComma = 0x36, kSlash = 0x38, kCaps = 0x39, kLeft = 0x50, kIso = 0x64;

  // US English is layout 0, and types exactly what the tables XType had before
  // layouts did: nothing changes for a keyboard that worked.
  {
    static const char kBase[] = {
        'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't',
        'u', 'v', 'w', 'x', 'y', 'z', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0,   0,
        0,   0,   ' ', '-', '=', '[', ']', '\\', 0,  ';', '\'', '`', ',', '.', '/'};
    static const char kShift[] = {
        'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T',
        'U', 'V', 'W', 'X', 'Y', 'Z', '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', 0,   0,
        0,   0,   ' ', '_', '+', '{', '}', '|', 0,   ':', '"', '~', '<', '>', '?'};
    CHECK(std::strcmp(keyLayout(0).id, "us") == 0 && !keyLayout(0).altGr);
    CHECK(&keyLayout(-1) == &keyLayout(0) && &keyLayout(keyLayoutCount()) == &keyLayout(0));
    CHECK(HidKeyboard().layout() == 0);
    for (uint8_t usage = 0x04; usage <= 0x38; ++usage) {
      if (usage == kHash) continue;  // the ISO "#" key: typed nothing before, now what the key in its place types
      const int i = usage - 0x04;
      const bool letter = usage <= 0x1D;
      const uint16_t* cells = keyLayout(0).keys[layoutKeyIndex(usage)];
      CHECK(cells[kLevelBase] == static_cast<uint8_t>(kBase[i]));
      CHECK(cells[kLevelShift] == static_cast<uint8_t>(kShift[i]));
      CHECK(cells[kLevelCaps] == static_cast<uint8_t>(letter ? kShift[i] : kBase[i]));
      CHECK(cells[kLevelCapsShift] == static_cast<uint8_t>(letter ? kBase[i] : kShift[i]));
      CHECK(cells[kLevelAltGr] == 0 && cells[kLevelAltGrShift] == 0);
    }
    CHECK(layoutKeyIndex(0x03) == -1 && layoutKeyIndex(0x39) == -1 && layoutKeyIndex(kIso) == 53 &&
          layoutKeyIndex(0x87) == 54 && kLayoutKeyCount == 55);
    HidKeyboard us;
    // Right Alt is an Alt key on a US keyboard, as it was.
    CHECK(tap(us, ALTGR, {kE}) == "@e" && tap(us, LALT, {kE}) == "@e" && tap(us, CTRL | LALT, {kE}) == "^@e");
    CHECK(!us.deadKeyPending());
  }

  // Every layout: an id of its own, and nothing a typeface cannot show.
  {
    const Font* faces[] = {&kFont_regular_20, &kFont_bold_20, &kFont_italic_20, &kFont_bolditalic_20,
                           &kFont_sans_regular_20, &kFont_sans_bold_20, &kFont_sans_italic_20,
                           &kFont_sans_bolditalic_20, &kFont_ui_20, &kFont_sans_ui_20, &kFont_mono_20};
    auto shown = [&](uint16_t cp) {
      for (const Font* f : faces) {
        if (f->glyph(cp).codepoint != cp) return false;
      }
      return true;
    };
    CHECK(keyLayoutCount() >= 20);
    for (int a = 0; a < keyLayoutCount(); ++a) {
      const KeyLayout& lay = keyLayout(a);
      CHECK(lay.id && *lay.id && lay.name && *lay.name && keyLayoutIndex(lay.id) == a);
      CHECK(std::strlen(lay.id) <= 12 && std::strlen(lay.name) <= 24);
      bool anyAltGr = false;
      for (int row = 0; row < kLayoutKeyCount; ++row) {
        for (int level = 0; level < kKeyLevels; ++level) {
          const uint16_t cell = lay.keys[row][level];
          if (cell == 0) continue;
          if (level >= kLevelAltGr) anyAltGr = true;
          if (isDeadKey(cell)) {
            const uint16_t alone = deadKeySpacing(cell);
            CHECK(alone == 0 || shown(alone));
            // Each dead key puts its accent on at least one letter.
            bool combines = false;
            for (uint16_t base = 0x20; base < 0x180 && !combines; ++base) combines = deadKeyCompose(cell, base) != 0;
            CHECK(combines);
          } else {
            CHECK(cell >= 0x20 && shown(cell));
          }
        }
      }
      CHECK(anyAltGr == lay.altGr);
      // The letters a to z are all there, somewhere, unshifted.
      for (char letter = 'a'; letter <= 'z'; ++letter) {
        bool found = false;
        for (int row = 0; row < kLayoutKeyCount && !found; ++row) found = lay.keys[row][kLevelBase] == letter;
        CHECK(found);
      }
    }
    for (uint16_t dead = kDeadKeyFirst; isDeadKey(dead); ++dead) {
      for (uint16_t base = 0x20; base < 0x250; ++base) {
        const uint16_t made = deadKeyCompose(dead, base);
        CHECK(made == 0 || shown(made));
      }
    }
    CHECK(keyLayoutIndex("xx") == -1 && keyLayoutIndex("") == -1 && keyLayoutIndex(nullptr) == -1);
    CHECK(deadKeyCompose('^', 'e') == 0 && deadKeySpacing('^') == 0 && !isDeadKey('^') && !isDeadKey(0));
  }

  // French (AZERTY): A and Q, Z and W change places; M moves; the digits need
  // Shift; AltGr gives the signs; ^ and ¨ are dead keys.
  {
    HidKeyboard fr = layoutKb("fr");
    CHECK(tap(fr, 0, {kQ, kW, kE, 0x15, kT, kY}) == "azerty");
    CHECK(tap(fr, 0, {kA, kZ, kSemi, kM, kComma}) == "qwm,;");
    CHECK(tap(fr, 0, {k1, k2, k3, k4, k5, 0x23, k7, 0x25, 0x26, k0}) == "&\xC3\xA9\"'(-\xC3\xA8_\xC3\xA7\xC3\xA0");
    CHECK(tap(fr, SHIFT, {k1, k2, k3, k4, k5, 0x23, k7, 0x25, 0x26, k0}) == "1234567890");
    CHECK(tap(fr, ALTGR, {k0, kE, k3, k4}) == "@\xE2\x82\xAC#{");
    CHECK(tap(fr, CTRL | LALT, {k0}) == "@");  // Ctrl and Alt together are AltGr
    CHECK(tap(fr, 0, {kLBracket, kE}) == "\xC3\xAA");                   // ^ e: ê
    CHECK(tap(fr, 0, {kLBracket}) == "" && fr.deadKeyPending());
    CHECK(tap(fr, SHIFT, {kE}) == "\xC3\x8A" && !fr.deadKeyPending());  // ^ E: Ê
    CHECK(tap(fr, SHIFT, {kLBracket}) + tap(fr, 0, {kU}) == "\xC3\xBC");  // ¨ u: ü
    CHECK(tap(fr, 0, {kLBracket, kSpace}) == "^");                      // the accent on its own
    CHECK(tap(fr, 0, {kLBracket, kT}) == "^t");                         // a letter that takes no accent
    CHECK(tap(fr, 0, {kLBracket, kLBracket}) == "^^" && !fr.deadKeyPending());
    CHECK(tap(fr, 0, {kLBracket, kBksp, kE}) == "e");                   // Backspace takes back the accent only
    CHECK(tap(fr, 0, {kLBracket, kEnter, kE}) == "<CR>e");              // another key: the accent is forgotten
    CHECK(tap(fr, 0, {kLBracket, kLeft, kE}) == "<L>e");
    CHECK(tap(fr, 0, {kLBracket}) == "" && fr.repeatingUsage() == 0);
    fr.tick(10000000);
    CHECK(typed(fr) == "" && fr.deadKeyPending());  // a dead key never repeats, and waits
    fr.reset();
    CHECK(!fr.deadKeyPending() && tap(fr, 0, {kE}) == "e");
    CHECK(tap(fr, 0, {kLBracket}) == "");
    fr.setLayout(fr.layout());
    CHECK(!fr.deadKeyPending());
    // Caps Lock on a French keyboard gives the digits as well as capitals.
    CHECK(tap(fr, 0, {kCaps}) == "" && fr.capsLock());
    CHECK(tap(fr, 0, {kQ, k1, k2}) == "A12");
    CHECK(tap(fr, 0, {kCaps}) == "" && !fr.capsLock());
    // Shortcuts go by what is printed on the key: Ctrl+A, Ctrl+Z, Ctrl+M.
    CHECK(tap(fr, CTRL, {kQ, kW, kSemi, kM}) == "^a^z^m^,");
    CHECK(tap(fr, GUI, {kQ}) == "^a");
    // The digit keys are their digits in a shortcut, with Shift or without.
    CHECK(tap(fr, CTRL, {k1, k7}) == "^1^7" && tap(fr, CTRL | SHIFT, {k1, k7}) == "^1^7");
    // A key that types an accented letter counts as the US key in its place.
    CHECK(tap(fr, CTRL, {kQuote}) == "^'");
    // AltGr on a key with no third character never fires a Ctrl/Alt shortcut;
    // Left Alt still works as a shortcut modifier.
    CHECK(tap(fr, ALTGR, {kQ}) == "" && tap(fr, CTRL | LALT, {kQ}) == "" && tap(fr, CTRL | ALTGR, {kQ}) == "");
    CHECK(tap(fr, LALT, {k0}) == "@0" && tap(fr, ALTGR, {kLeft}) == "<L>" && tap(fr, LALT, {kLeft}) == "<@L>");
    CHECK(tap(fr, ALTGR | GUI, {k0}) == "^0");
  }

  // German (QWERTZ): Y and Z change places; umlauts and ß; the ISO key.
  {
    HidKeyboard de = layoutKb("de");
    CHECK(tap(de, 0, {kY, kZ}) == "zy");
    CHECK(tap(de, 0, {kSemi, kQuote, kLBracket, kMinus}) == "\xC3\xB6\xC3\xA4\xC3\xBC\xC3\x9F");  // ö ä ü ß
    CHECK(tap(de, SHIFT, {kSemi, kQuote, kLBracket, kMinus}) == "\xC3\x96\xC3\x84\xC3\x9C?");
    CHECK(tap(de, ALTGR, {kQ, kE, k7, k0, kMinus}) == "@\xE2\x82\xAC{}\\");
    CHECK(tap(de, 0, {kIso}) == "<" && tap(de, SHIFT, {kIso}) == ">" && tap(de, ALTGR, {kIso}) == "|");
    CHECK(tap(de, 0, {kHash}) == "#" && tap(de, 0, {kBackslash}) == "#" && tap(de, SHIFT, {kHash}) == "'");
    CHECK(tap(de, 0, {kEqual, kE}) == "\xC3\xA9");                       // ´ e: é
    CHECK(tap(de, SHIFT, {kEqual}) + tap(de, 0, {kA}) == "\xC3\xA0");    // ` a: à
    CHECK(tap(de, 0, {kGrave, kO}) == "\xC3\xB4");                       // ^ o: ô
    // Caps Lock on a German keyboard holds Shift for every key, as Windows has it.
    CHECK(tap(de, 0, {kCaps}) == "" && tap(de, 0, {kSemi, kA, k1}) == "\xC3\x96" "A!");
    CHECK(tap(de, 0, {kCaps}) == "");
    CHECK(tap(de, CTRL, {kY, kZ}) == "^z^y");               // Ctrl+Z is the key marked Z
    CHECK(tap(de, CTRL, {kRBracket, kSlash}) == "^=^-");    // Ctrl with + and with -: larger, smaller
    CHECK(tap(de, CTRL, {kEqual}) == "^=");                 // a dead key: the US key in its place
  }

  // Spanish: ñ and ç; ´ and ¨ are dead keys.
  {
    HidKeyboard es = layoutKb("es");
    CHECK(tap(es, 0, {kSemi, kBackslash}) == "\xC3\xB1\xC3\xA7" && tap(es, SHIFT, {kSemi}) == "\xC3\x91");
    CHECK(tap(es, 0, {kQuote, kA}) == "\xC3\xA1" && tap(es, 0, {kQuote, kN}) == "\xC2\xB4n");
    CHECK(tap(es, SHIFT, {kQuote}) + tap(es, 0, {kU}) == "\xC3\xBC");
    CHECK(tap(es, ALTGR, {k2, kE}) == "@\xE2\x82\xAC" && tap(es, SHIFT, {k1}) == "!" && tap(es, 0, {kEqual}) == "\xC2\xA1");
    // Issue #6: AltGr+, types em-dash, AltGr+Z/X type guillemets, unmapped AltGr keys
    // never trigger Ctrl shortcuts, while Ctrl+, and Ctrl+Z remain shortcuts.
    CHECK(tap(es, ALTGR, {kZ, 0x1B, kComma}) == "\xC2\xAB\xC2\xBB\xE2\x80\x94");
    CHECK(tap(es, CTRL | ALTGR, {kZ, kComma}) == "\xC2\xAB\xE2\x80\x94");
    CHECK(tap(es, ALTGR, {0x16, kA}) == "");  // AltGr+S / AltGr+A: unmapped, never Ctrl+S / Ctrl+A
    CHECK(tap(es, CTRL, {kZ, kComma}) == "^z^,");
    HidKeyboard latam = layoutKb("latam");
    CHECK(tap(latam, 0, {kSemi}) == "\xC3\xB1" && tap(latam, 0, {kLBracket, kE}) == "\xC3\xA9");
    CHECK(tap(latam, ALTGR, {kQ, kZ, 0x1B, kComma}) == "@\xC2\xAB\xC2\xBB\xE2\x80\x94");
  }

  // Turkish (Q): ğ ü ş ö ç on the keys right of P, L and M; two letters i, one
  // with its dot and one without, and each keeps or lacks it as a capital.
  {
    HidKeyboard tr = layoutKb("tr");
    const uint8_t kDotless = 0x0C;  // the key marked I on a US keyboard: ı
    const uint8_t kDotted = 0x34;   // the key right of ş: i
    CHECK(tap(tr, 0, {kLBracket, kRBracket, kSemi, kComma, 0x37}) == "\xC4\x9F\xC3\xBC\xC5\x9F\xC3\xB6\xC3\xA7");  // ğ ü ş ö ç
    CHECK(tap(tr, SHIFT, {kLBracket, kRBracket, kSemi, kComma, 0x37}) == "\xC4\x9E\xC3\x9C\xC5\x9E\xC3\x96\xC3\x87");  // Ğ Ü Ş Ö Ç
    CHECK(tap(tr, 0, {kDotless, kDotted}) == "\xC4\xB1i");      // ı i
    CHECK(tap(tr, SHIFT, {kDotless, kDotted}) == "I\xC4\xB0");  // I İ
    CHECK(tap(tr, 0, {kCaps}) == "" && tap(tr, 0, {kDotless, kDotted, kSemi}) == "I\xC4\xB0\xC5\x9E");
    CHECK(tap(tr, 0, {kCaps}) == "");
    CHECK(tap(tr, 0, {kSlash, kBackslash}) == ".," && tap(tr, SHIFT, {kSlash, kBackslash}) == ":;");
    CHECK(tap(tr, ALTGR, {kQ, kE}) == "@\xE2\x82\xAC");
    // Both keys marked with an i are Cmd/Ctrl+I; AltGr with no third sign types nothing.
    CHECK(tap(tr, CTRL, {kDotless, kDotted, kZ}) == "^i^i^z" && tap(tr, ALTGR, {kZ}) == "");
    // The capital with its dot is drawn in every typeface, the sans-serif included.
    for (int family = 0; family < fontFamilyCount(); ++family) {
      setFontFamily(family);
      for (int size = 0; size < kNumBodySizes; ++size) {
        for (Face f : {Face::Regular, Face::Bold, Face::Italic, Face::BoldItalic}) {
          const Font& font = face(f, size);
          CHECK(font.textWidth("\xC4\xB0") > 0);
          CHECK(&font.glyph(0x130) != &font.glyph(0xFFFD));  // its own shape, not the empty box
          CHECK(font.glyph(0x130).advance == font.glyph('I').advance);
        }
      }
    }
    setFontFamily(0);
  }

  // Portuguese: ç; ~ and ´ are dead keys (ã, õ, é).
  {
    HidKeyboard pt = layoutKb("pt");
    CHECK(tap(pt, 0, {kSemi}) == "\xC3\xA7");
    CHECK(tap(pt, 0, {kBackslash, kA}) == "\xC3\xA3" && tap(pt, 0, {kBackslash, kO}) == "\xC3\xB5");
    CHECK(tap(pt, 0, {kRBracket, kE}) == "\xC3\xA9" && tap(pt, SHIFT, {kRBracket}) + tap(pt, 0, {kA}) == "\xC3\xA0");
    HidKeyboard br = layoutKb("br");
    CHECK(tap(br, 0, {kSemi}) == "\xC3\xA7" && tap(br, 0, {kQuote, kA}) == "\xC3\xA3");
    CHECK(tap(br, 0, {0x87}) == "/" && tap(br, SHIFT, {0x87}) == "?");  // the extra key of Brazilian keyboards
  }

  // Romanian (Standard): ă î â ș ț on the keys right of P and L, as asked for
  // in the GitHub issue; and the Programmers layout, with them behind AltGr.
  {
    HidKeyboard ro = layoutKb("ro");
    CHECK(tap(ro, 0, {kLBracket, kRBracket, kBackslash, kSemi, kQuote}) ==
          "\xC4\x83\xC3\xAE\xC3\xA2\xC8\x99\xC8\x9B");  // ă î â ș ț
    CHECK(tap(ro, SHIFT, {kLBracket, kRBracket, kBackslash, kSemi, kQuote}) ==
          "\xC4\x82\xC3\x8E\xC3\x82\xC8\x98\xC8\x9A");  // Ă Î Â Ș Ț
    CHECK(tap(ro, 0, {kGrave}) == "\xE2\x80\x9E" && tap(ro, SHIFT, {kGrave}) == "\xE2\x80\x9D");  // „ ”
    CHECK(tap(ro, 0, {kY, kZ, kQ}) == "yzq");
    CHECK(tap(ro, 0, {kCaps}) == "" && tap(ro, 0, {kSemi, kQuote}) == "\xC8\x98\xC8\x9A" && tap(ro, 0, {kCaps}) == "");
    HidKeyboard prog = layoutKb("ro-prog");
    CHECK(tap(prog, 0, {kLBracket, kSemi, kQuote, kGrave}) == "[;'`");
    CHECK(tap(prog, ALTGR, {kA, kQ, kI, kS, kT}) == "\xC4\x83\xC3\xA2\xC3\xAE\xC8\x99\xC8\x9B");
    CHECK(tap(prog, ALTGR | SHIFT, {kA, kS}) == "\xC4\x82\xC8\x98");
  }

  // US International: ' " ` ~ ^ are dead keys; AltGr types accented letters.
  {
    HidKeyboard intl = layoutKb("us-intl");
    CHECK(tap(intl, 0, {kQuote, kE}) == "\xC3\xA9" && tap(intl, 0, {kQuote, kC}) == "\xC3\xA7");
    CHECK(tap(intl, 0, {kQuote, kSpace}) == "'" && tap(intl, 0, {kQuote, kT}) == "'t");
    CHECK(tap(intl, SHIFT, {kQuote}) + tap(intl, 0, {kU}) == "\xC3\xBC");
    CHECK(tap(intl, SHIFT, {kGrave}) + tap(intl, 0, {kN}) == "\xC3\xB1");
    CHECK(tap(intl, 0, {kGrave, kA}) == "\xC3\xA0");
    CHECK(tap(intl, ALTGR, {kE, kN, k5}) == "\xC3\xA9\xC3\xB1\xE2\x82\xAC");
    CHECK(tap(intl, 0, {kA, kS}) == "as");
  }

  // UK English: " and @ change places, £, and the two ISO keys.
  {
    HidKeyboard uk = layoutKb("uk");
    CHECK(tap(uk, SHIFT, {k2, k3, kQuote}) == "\"\xC2\xA3@");
    CHECK(tap(uk, 0, {kHash, kIso}) == "#\\" && tap(uk, SHIFT, {kHash, kIso}) == "~|");
    CHECK(tap(uk, ALTGR, {k4}) == "\xE2\x82\xAC");
  }

  // Polish (Programmers), Czech, Hungarian, Swedish, Danish, Italian: a letter of each.
  {
    HidKeyboard pl = layoutKb("pl");
    CHECK(tap(pl, ALTGR, {kA, kE, 0x0F, kZ}) == "\xC4\x85\xC4\x99\xC5\x82\xC5\xBC");  // ą ę ł ż
    HidKeyboard cz = layoutKb("cz");
    CHECK(tap(cz, 0, {k2, k3, k4, kY}) == "\xC4\x9B\xC5\xA1\xC4\x8D" "z");  // ě š č, and QWERTZ
    CHECK(tap(cz, SHIFT, {k2}) == "2" && tap(cz, CTRL, {k2}) == "^2");
    HidKeyboard hu = layoutKb("hu");
    CHECK(tap(hu, 0, {kLBracket, kSemi}) == "\xC5\x91\xC3\xA9");  // ő é
    HidKeyboard se = layoutKb("se");
    CHECK(tap(se, 0, {kLBracket, kSemi, kQuote}) == "\xC3\xA5\xC3\xB6\xC3\xA4");  // å ö ä
    HidKeyboard dk = layoutKb("dk");
    CHECK(tap(dk, 0, {kLBracket, kSemi, kQuote}) == "\xC3\xA5\xC3\xA6\xC3\xB8");  // å æ ø
    HidKeyboard it = layoutKb("it");
    CHECK(tap(it, 0, {kLBracket, kSemi, kQuote}) == "\xC3\xA8\xC3\xB2\xC3\xA0");  // è ò à
    HidKeyboard dvorak = layoutKb("us-dvorak");
    CHECK(tap(dvorak, 0, {kS, kA, kE}) == "oa.");
  }

  // The plain letters of accented ones, for the names of notes.
  {
    auto fold = [](uint32_t cp) {
      char out[2];
      return std::string(out, asciiFold(cp, out));
    };
    CHECK(fold('a') == "a" && fold('~') == "~" && fold(0xE9) == "e" && fold(0xC9) == "E" && fold(0xF1) == "n");
    CHECK(fold(0xDF) == "ss" && fold(0xC6) == "AE" && fold(0xE6) == "ae" && fold(0xFE) == "th" && fold(0xFF) == "y");
    CHECK(fold(0xD7) == "" && fold(0xF7) == "" && fold(0xA9) == "" && fold(0x20AC) == "" && fold(0x201E) == "");
    CHECK(fold(0x103) == "a" && fold(0x102) == "A" && fold(0x219) == "s" && fold(0x218) == "S" && fold(0x21B) == "t");
    CHECK(fold(0x142) == "l" && fold(0x141) == "L" && fold(0x17C) == "z" && fold(0x159) == "r" && fold(0x151) == "o");
    CHECK(fold(0x152) == "OE" && fold(0x153) == "oe" && fold(0x17F) == "s" && fold(0x100) == "A" && fold(0x17E) == "z");
    // Every letter a layout can type has a plain form, or is a sign.
    for (uint32_t cp = 0xC0; cp < 0x180; ++cp) {
      char out[2];
      const size_t n = asciiFold(cp, out);
      CHECK(n <= 2);
      for (size_t k = 0; k < n; ++k) CHECK(std::isalpha(static_cast<unsigned char>(out[k])));
      if (cp != 0xD7 && cp != 0xF7) CHECK(n >= 1);
    }
  }

  // Code points written as UTF-8 read back the same.
  for (uint32_t cp : {0x24u, 0xE9u, 0x219u, 0x20ACu, 0x1F600u}) {
    char buf[4];
    const size_t n = utf8Put(cp, buf);
    size_t i = 0;
    CHECK(utf8Next(buf, n, i) == cp && i == n);
  }

  // An accented letter typed is one keystroke to the editor: it joins the
  // word being typed, and one undo takes the word back.
  {
    TextBuffer buf;
    CHECK(buf.allocate(4096));
    Editor ed(buf);
    ed.setLayout(&kFont_regular_28, 300, 5);
    ed.reset();
    HidKeyboard fr = layoutKb("fr");
    const uint8_t word[] = {kC /*c*/, kQ /*a*/, 0x09 /*f*/, k2 /*é*/};
    for (const uint8_t u : word) {
      report(fr, 10, 0, {u});
      report(fr, 20, 0, {});
      KeyEvent ev;
      CHECK(fr.pop(ev));
      char utf8[4];
      const size_t n = keyEventUtf8(ev, utf8);
      CHECK(ed.type(utf8, n));
    }
    CHECK(contents(buf) == "caf\xC3\xA9" && ed.cursor() == 5);
    CHECK(ed.undo());
    CHECK(contents(buf).empty());
    CHECK(ed.redo() && contents(buf) == "caf\xC3\xA9");
    CHECK(ed.backspace() && contents(buf) == "caf");
  }
}

static void testUtil() {
  CHECK(sanitizeNoteName("Chapter 7") == "Chapter 7");
  CHECK(sanitizeNoteName("  hello   world  ") == "hello world");
  CHECK(sanitizeNoteName("../../etc/passwd") == "etcpasswd");
  CHECK(sanitizeNoteName("a/b\\c:d*e?f\"g<h>i|j") == "abcdefghij");
  CHECK(sanitizeNoteName("...") == "");
  CHECK(sanitizeNoteName("") == "");
  CHECK(sanitizeNoteName(" . ") == "");
  CHECK(sanitizeNoteName("notes.") == "notes");
  CHECK(sanitizeNoteName(".hidden") == "hidden");
  CHECK(sanitizeNoteName("caf\xC3\xA9") == "caf");
  CHECK(sanitizeNoteName(std::string(500, 'x')).size() == kMaxNoteNameLen);
  CHECK(sanitizeNoteName(std::string("a\0b\nc", 5)) == "abc");

  CHECK(crc32Update(0, "123456789", 9) == 0xCBF43926u);  // standard check value
  CHECK(crc32Update(crc32Update(0, "1234", 4), "56789", 5) == 0xCBF43926u);
  CHECK(crc32Update(0, "", 0) == 0);

  CHECK(urlEncode("abc-_.~XYZ019") == "abc-_.~XYZ019");
  CHECK(urlEncode("a b&c=d/e+f") == "a%20b%26c%3Dd%2Fe%2Bf");
  CHECK(urlEncode("\xC3\xA9") == "%C3%A9");

  CHECK(nameLess("apple", "Banana"));
  CHECK(nameLess("Apple", "banana"));
  CHECK(!nameLess("banana", "Apple"));
  CHECK(nameLess("note", "note 2"));
  CHECK(!nameLess("same", "same"));
  CHECK(nameLess("Same", "same") != nameLess("same", "Same"));  // total order
}

static void testTouchKeyboard() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());

  auto bitAtPanel = [&](int px, int py) {
    const uint8_t byte = fb[py * Canvas::kPanelStride + (px >> 3)];
    return (byte & static_cast<uint8_t>(0x80u >> (px & 7))) == 0;
  };

  for (int o = 0; o < kOrientationCount; ++o) {
    const auto ori = static_cast<Orientation>(o);
    c.setOrientation(ori);

    // mapTouch(nx, ny) must round-trip with Canvas::pixel(x, y) across all 4 orientations.
    const float probes[][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {0.25f, 0.75f}, {0.82f, 0.14f}};
    for (const auto& p : probes) {
      c.clear();
      int lx = -1, ly = -1;
      c.mapTouch(p[0], p[1], lx, ly);
      CHECK(lx >= 0 && lx < c.width() && ly >= 0 && ly < c.height());
      c.pixel(lx, ly, true);
      const int expectedPx = static_cast<int>(p[0] * static_cast<float>(Canvas::kPanelW - 1) + 0.5f);
      const int expectedPy = static_cast<int>(p[1] * static_cast<float>(Canvas::kPanelH - 1) + 0.5f);
      CHECK(bitAtPanel(expectedPx, expectedPy));
    }

    CHECK(ui::hitTestKeyboardToggle(c, c.width() - 20, 10));
    CHECK(!ui::hitTestKeyboardToggle(c, 20, 10));
    CHECK(!ui::hitTestKeyboardToggle(c, c.width() - 20, c.height() / 2));

    ui::TouchKeyboard kb;
    CHECK(kb.height(c) > 180 && kb.height(c) < c.height() / 2 + 80);
    CHECK(kb.top(c) + kb.height(c) == c.height());

    // Draws cleanly with kb toggle in status bar and across all 3 layers.
    c.clear();
    ui::drawStatusBar(c, "Note", "90%", nullptr, "Page 1", true, true);
    kb.draw(c);

    // Out-of-bounds tap above keyboard returns None.
    CHECK(kb.hitTest(c, c.width() / 2, kb.top(c) - 10).action == ui::OskAction::None);

    // Verify all 95 printable ASCII characters (0x20..0x7E) plus all special actions are reachable.
    bool seenAscii[128] = {};
    bool seenBs = false, seenEnter = false, seenTab = false, seenLeft = false, seenRight = false;
    const ui::TouchKeyboard::Layer layers[] = {
        ui::TouchKeyboard::Layer::Letters,
        ui::TouchKeyboard::Layer::Numbers,
        ui::TouchKeyboard::Layer::Symbols,
    };
    for (ui::TouchKeyboard::Layer layer : layers) {
      const int shiftModes = (layer == ui::TouchKeyboard::Layer::Letters) ? 2 : 1;
      for (int s = 0; s < shiftModes; ++s) {
        const auto sh = s ? ui::TouchKeyboard::Shift::Caps : ui::TouchKeyboard::Shift::Off;
        for (int row = 0; row < 4; ++row) {
          const int ry = kb.top(c) + 12 + row * (c.isPortrait() ? 69 : 55);
          for (int rx = 12; rx < c.width(); rx += 16) {
            ui::TouchKeyboard probe;
            probe.setLayer(layer);
            probe.setShift(sh);
            const ui::OskResult res = probe.hitTest(c, rx, ry);
            if (res.action == ui::OskAction::Char) {
              const unsigned char uch = static_cast<unsigned char>(res.ch);
              if (uch < 128) seenAscii[uch] = true;
            } else if (res.action == ui::OskAction::Backspace) {
              seenBs = true;
            } else if (res.action == ui::OskAction::Enter) {
              seenEnter = true;
            } else if (res.action == ui::OskAction::Tab) {
              seenTab = true;
            } else if (res.action == ui::OskAction::Left) {
              seenLeft = true;
            } else if (res.action == ui::OskAction::Right) {
              seenRight = true;
            }
          }
        }
      }
    }
    for (int ch = 0x20; ch <= 0x7E; ++ch) {
      if (!seenAscii[ch]) std::printf("Missing ASCII 0x%02X (%c) in orientation %d\n", ch, ch, o);
      CHECK(seenAscii[ch]);
    }
    CHECK(seenBs && seenEnter && seenTab && seenLeft && seenRight);
  }

  // Interactive Shift & Caps state machine + layer toggle in Portrait.
  c.setOrientation(Orientation::Portrait);
  ui::TouchKeyboard kb;
  const int row2Y = kb.top(c) + 1 + 6 + 2 * (63 + 6) + 30;
  const int row0Y = kb.top(c) + 1 + 6 + 30;
  const int row3Y = kb.top(c) + 1 + 6 + 3 * (63 + 6) + 30;
  // Unshifted 'q'
  CHECK(kb.hitTest(c, 24, row0Y).ch == 'q');
  // Tap Shift -> Once
  CHECK(kb.hitTest(c, 24, row2Y).action == ui::OskAction::StateChanged);
  CHECK(kb.shift() == ui::TouchKeyboard::Shift::Once);
  CHECK(kb.hitTest(c, 24, row0Y).ch == 'Q');
  CHECK(kb.shift() == ui::TouchKeyboard::Shift::Off);
  CHECK(kb.hitTest(c, 24, row0Y).ch == 'q');
  // Tap Shift twice -> Caps
  CHECK(kb.hitTest(c, 24, row2Y).action == ui::OskAction::StateChanged);
  CHECK(kb.hitTest(c, 24, row2Y).action == ui::OskAction::StateChanged);
  CHECK(kb.shift() == ui::TouchKeyboard::Shift::Caps);
  CHECK(kb.hitTest(c, 24, row0Y).ch == 'Q');
  CHECK(kb.shift() == ui::TouchKeyboard::Shift::Caps);
  // Tap Shift again -> Off
  CHECK(kb.hitTest(c, 24, row2Y).action == ui::OskAction::StateChanged);
  CHECK(kb.shift() == ui::TouchKeyboard::Shift::Off);
  // Tap 123 -> Numbers -> #+= -> Symbols -> ABC -> Letters
  CHECK(kb.hitTest(c, 30, row3Y).action == ui::OskAction::StateChanged);
  CHECK(kb.layer() == ui::TouchKeyboard::Layer::Numbers);
  CHECK(kb.hitTest(c, 24, row0Y).ch == '1');
  CHECK(kb.hitTest(c, 24, row2Y).action == ui::OskAction::StateChanged);
  CHECK(kb.layer() == ui::TouchKeyboard::Layer::Symbols);
  CHECK(kb.hitTest(c, 24, row0Y).ch == '[');
  CHECK(kb.hitTest(c, 30, row3Y).action == ui::OskAction::StateChanged);
  CHECK(kb.layer() == ui::TouchKeyboard::Layer::Letters);
  // No key hides the keyboard (the top bar's button does): the bottom-right key is Enter.
  CHECK(kb.hitTest(c, c.width() - 24, row3Y).action == ui::OskAction::Enter);

  // Touch menu row hit-testing and paging across all 4 orientations.
  ui::Menu menu;
  menu.title = "Settings";
  for (int i = 0; i < 16; ++i) menu.add("Item " + std::to_string(i));
  for (int o = 0; o < kOrientationCount; ++o) {
    c.setOrientation(static_cast<Orientation>(o));
    menu.selected = 0;
    c.clear();
    const ui::MenuLayout page0 = menu.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
    CHECK(!page0.rows.empty());
    CHECK(page0.rows[0].h >= 60);
    c.clear();
    const ui::MenuLayout nonTouch = menu.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/false);
    CHECK(!nonTouch.rows.empty());
    CHECK(page0.rows[0].h > nonTouch.rows[0].h);
    CHECK(page0.pages > 1);
    CHECK(page0.page == 0);
    CHECK(page0.nextPageIndex == static_cast<int>(page0.rows.size()));
    CHECK(page0.prevPageIndex >= page0.nextPageIndex);
    CHECK(page0.hitTestRow(page0.area.x + 20, page0.titleY + 5) == -1);
    for (const ui::MenuRowHit& r : page0.rows) {
      CHECK(page0.hitTestRow(page0.area.x + 20, r.y + r.h / 2) == r.index);
    }
    menu.selected = page0.nextPageIndex;
    const ui::MenuLayout page1 = menu.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
    CHECK(page1.page == 1);
    CHECK(page1.prevPageIndex == 0);
  }

  // Verify filled triangle pixels render for submenu right arrow and header back arrow.
  c.setOrientation(Orientation::Landscape);
  ui::Menu subMenu;
  subMenu.title = "Settings";
  subMenu.add("Sub", {}, false, {}, true);
  c.clear();
  const ui::MenuLayout subLay = subMenu.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
  bool backArrowLit = false;
  for (int y = subLay.titleY; y < subLay.titleY + subLay.titleH; ++y) {
    for (int x = subLay.area.x; x < subLay.area.x + 8; ++x) {
      if (bitAtPanel(x, y)) backArrowLit = true;
    }
  }
  CHECK(backArrowLit);
  bool subArrowLit = false;
  for (int y = subLay.rows[0].y; y < subLay.rows[0].y + subLay.rows[0].h; ++y) {
    for (int x = subLay.area.x + subLay.area.width - 10; x < subLay.area.x + subLay.area.width; ++x) {
      if (bitAtPanel(x, y)) subArrowLit = true;
    }
  }
  CHECK(subArrowLit);

  // Plain (X4) inner menus support focusable Back button without overlapping single- or multi-page titles.
  {
    ui::setPlainUi(true);
    ui::Menu x4Menu;
    CHECK(x4Menu.allowBack);
    x4Menu.title = "Note settings";
    x4Menu.add("Save / Sync");
    x4Menu.add("Go home", {}, false, {}, false, true);
    c.clear();
    const ui::MenuLayout plain1 = x4Menu.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
    CHECK(plain1.backW > 0);
    CHECK(plain1.backH > 0);
    CHECK(!bitAtPanel(plain1.backX + 2, plain1.backY + 2));  // hollow box when unfocused
    bool gapClear = true;
    for (int y = plain1.backY; y < plain1.backY + plain1.backH; ++y) {
      for (int x = plain1.backX + plain1.backW + 2; x < plain1.backX + plain1.backW + 10; ++x) {
        if (bitAtPanel(x, y)) gapClear = false;
      }
    }
    CHECK(gapClear);
    bool titleLit = false;
    for (int y = plain1.backY; y < plain1.backY + plain1.backH; ++y) {
      for (int x = plain1.backX + plain1.backW + 12; x < plain1.backX + 160; ++x) {
        if (bitAtPanel(x, y)) titleLit = true;
      }
    }
    CHECK(titleLit);

    x4Menu.backFocused = true;
    c.clear();
    const ui::MenuLayout plainFocused = x4Menu.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
    CHECK(bitAtPanel(plainFocused.backX + 2, plainFocused.backY + 2));  // solid black box when focused

    ui::Menu x4Paged;
    x4Paged.title = "Time zone";
    for (int i = 0; i < 20; ++i) x4Paged.add("Zone " + std::to_string(i));
    c.clear();
    const ui::MenuLayout plain2 = x4Paged.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
    CHECK(plain2.pages > 1);
    bool pagedGapClear = true;
    for (int y = plain2.backY; y < plain2.backY + plain2.backH; ++y) {
      for (int x = plain2.backX + plain2.backW + 2; x < plain2.backX + plain2.backW + 10; ++x) {
        if (bitAtPanel(x, y)) pagedGapClear = false;
      }
    }
    CHECK(pagedGapClear);
    ui::setPlainUi(false);
  }

  // Editor::tap in plain and rendered modes.
  TextBuffer ebuf;
  CHECK(ebuf.allocate(512));
  const char sample[] = "hello world\nsecond **bold** line\n";
  CHECK(ebuf.insert(0, sample, sizeof(sample) - 1));
  Editor ed(ebuf);
  const Font& body = ui::uiFont();
  ed.setLayout(&body, 400, 20);
  ed.reset(0);
  const int step = ed.lineAdvance();
  // Tap at start of second line ("second...") -> offset 12
  CHECK(ed.tap(0, step + 4));
  CHECK(ed.cursor() == 12);
  // Tap middle of first line ("hello world") -> inside (0, 12)
  CHECK(ed.tap(body.textWidth("hello "), 4));
  CHECK(ed.cursor() == 6);
  // Tap below last line -> end of buffer
  CHECK(ed.tap(0, step * 10));
  CHECK(ed.cursor() == ebuf.size());

  // Rendered mode: tap back onto line 1 ("second **bold** line") and below end
  ed.setLiveLayout(1, 400, 600);
  ed.reset(0);
  CHECK(ed.tap(0, step + 4));
  CHECK(ed.cursor() == 12);
  CHECK(ed.tap(0, step * 10));
  CHECK(ed.cursor() == ebuf.size());
  ebuf.release();

  // MenuItem home icon + wrapped prose detail increases row height and draws icon pixels.
  ui::Menu homeMenu;
  homeMenu.title = "Note";
  homeMenu.add("Plain");
  homeMenu.add("Home screen", {}, false,
               "When you're viewing a note, a short press of the bottom button opens the note settings, "
               "a long press brings you to the home menu.",
               true, true);
  c.setOrientation(Orientation::Portrait);
  c.clear();
  const ui::MenuLayout hl = homeMenu.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
  CHECK(hl.rows.size() == 2);
  CHECK(hl.rows[1].h > hl.rows[0].h + 20);

  // Infographic MenuStat card sits above clickable rows, isn't hit-tested, and keeps 5 touch rows on 1 page.
  ui::Menu noteCardMenu;
  noteCardMenu.title = "Hello from X4 Pro";
  noteCardMenu.addStat("Last saved", "17 words", "Nov 29, 1:42 PM");
  noteCardMenu.addStat("Last synced", "17 words", "Nov 29, 1:31 PM");
  noteCardMenu.add("Save / Sync");
  noteCardMenu.add("Rename", {}, false, {}, true);
  noteCardMenu.add("On-screen keyboard", "Shown");
  noteCardMenu.add("Markdown ReadMe", {}, false, {}, true);
  noteCardMenu.add("Home screen", {}, false,
                   "When you're viewing a note, a short press of the bottom button opens the note settings, "
                   "a long press brings you to the home menu.",
                   true, true);
  c.clear();
  const ui::MenuLayout ncl = noteCardMenu.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
  CHECK(ncl.pages == 1);
  CHECK(ncl.rows.size() == 5);
  CHECK(ncl.rows[0].y > ncl.titleY + ncl.titleH + 70);
  CHECK(ncl.hitTestRow(ncl.area.x + 20, ncl.rows[0].y - 10) == -1);
}

static size_t countBlack(const std::vector<uint8_t>& fb) {
  size_t black = 0;
  for (uint8_t b : fb) {
    uint8_t inv = static_cast<uint8_t>(~b);
    while (inv) {
      inv &= static_cast<uint8_t>(inv - 1);
      ++black;
    }
  }
  return black;
}

static void testEditorSelection() {
  for (bool live : {false, true}) {
    TextBuffer b;
    CHECK(b.allocate(4096));
    const char* sample = "Hello **world** today\nSecond paragraph line one and line two";
    CHECK(b.insert(0, sample, std::strlen(sample)));

    Editor ed(b);
    const Font& f = face(Face::Regular, 2);
    if (live) {
      ed.setLiveLayout(2, 432, 600);
    } else {
      ed.setLayout(&f, 432, 20);
    }
    ed.reset(0);
    CHECK(!ed.hasSelection());

    // Double-tap selects whole word ("today" is at the end of paragraph 1).
    const int xToday = live ? (f.textWidth("Hello ") + face(Face::Bold, 2).textWidth("world") + f.textWidth(" tod"))
                            : f.textWidth("Hello **world** tod");
    CHECK(ed.selectWordAt(xToday, 4));
    CHECK(ed.hasSelection());
    const std::string picked = contents(b).substr(ed.selStart(), ed.selEnd() - ed.selStart());
    CHECK(picked == "today");

    // Highlighted canvas has significantly more inverted black pixels than unhighlighted.
    std::vector<uint8_t> fbSel(Canvas::kBufferBytes, 0xFF);
    std::vector<uint8_t> fbPlain(Canvas::kBufferBytes, 0xFF);
    Canvas cSel(fbSel.data());
    Canvas cPlain(fbPlain.data());
    cSel.setOrientation(Orientation::Portrait);
    cPlain.setOrientation(Orientation::Portrait);
    cSel.clear();
    ed.draw(cSel, 24, 40);
    CHECK(ed.tap(2, 4));  // single tap clears highlight and puts cursor at start
    CHECK(!ed.hasSelection());
    CHECK(ed.cursor() == 0);
    cPlain.clear();
    ed.draw(cPlain, 24, 40);
    CHECK(countBlack(fbSel) > countBlack(fbPlain) + 100);

    // Triple-tap highlights the whole paragraph.
    CHECK(ed.selectParagraphAt(20, 4));
    CHECK(contents(b).substr(ed.selStart(), ed.selEnd() - ed.selStart()) == "Hello **world** today");
    // Left collapses to start, Right collapses to end.
    ed.left();
    CHECK(!ed.hasSelection());
    CHECK(ed.cursor() == 0);
    CHECK(ed.selectParagraphAt(20, 4));
    ed.right();
    CHECK(!ed.hasSelection());
    CHECK(ed.cursor() == std::strlen("Hello **world** today"));

    // Hold-select + forward and backward drag (note: in live mode, cursor moves down first so paragraph 1 is unrevealed).
    if (live) ed.down();
    const int xHoldToday = live ? (f.textWidth("Hello ") + face(Face::Bold, 2).textWidth("world") + f.textWidth(" tod"))
                                : f.textWidth("Hello **world** tod");
    CHECK(ed.beginHoldSelect(xHoldToday, 4));
    CHECK(contents(b).substr(ed.selStart(), ed.selEnd() - ed.selStart()) == "today");
    const int line2Y = ed.lineAdvance() + 4;
    CHECK(ed.updateHoldSelect(f.textWidth("Second"), line2Y));
    CHECK(contents(b).substr(ed.selStart(), ed.selEnd() - ed.selStart()) == "today\nSecond");
    CHECK(ed.updateHoldSelect(f.textWidth(live ? "Hel" : "Hello **wor"), 4));
    CHECK(ed.selStart() < ed.selEnd());

    // Quadruple-tap / selectAll highlights entire note and preserves view on multi-page doc.
    CHECK(ed.selectAll());
    CHECK(ed.selStart() == 0);
    CHECK(ed.selEnd() == b.size());

    // Double-tap-and-drag flow: tap -> beginHoldSelect highlights word -> updateHoldSelect extends forward & back;
    // chaining tap -> beginHoldSelect -> selectParagraphAt -> selectAll (1x -> 2x touch-down -> 3x -> 4x).
    ed.tap(xHoldToday, 4);
    CHECK(!ed.hasSelection());
    CHECK(ed.beginHoldSelect(xToday, 4));
    CHECK(contents(b).substr(ed.selStart(), ed.selEnd() - ed.selStart()) == "today");
    CHECK(ed.updateHoldSelect(f.textWidth("Second par"), line2Y));
    CHECK(ed.selStart() < ed.selEnd());
    CHECK(ed.updateHoldSelect(f.textWidth(live ? "Hel" : "Hello **wor"), 4));
    CHECK(ed.selStart() < ed.selEnd());
    ed.tap(xToday, 4);
    CHECK(!ed.hasSelection());
    CHECK(ed.beginHoldSelect(xToday, 4));
    CHECK(ed.selectParagraphAt(xToday, 4));
    CHECK(contents(b).substr(ed.selStart(), ed.selEnd() - ed.selStart()) == "Hello **world** today");
    CHECK(ed.selectAll());
    CHECK(ed.selStart() == 0);
    CHECK(ed.selEnd() == b.size());

    // Editing replaces/deletes active selection.
    CHECK(ed.insert("Fresh", 5));
    CHECK(!ed.hasSelection());
    CHECK(contents(b) == "Fresh");
    CHECK(ed.selectWordAt(10, 4));
    CHECK(ed.backspace());
    CHECK(contents(b).empty());
    CHECK(!ed.hasSelection());
  }

  // Multi-page selectAll keeps top() anchored cleanly.
  TextBuffer longBuf;
  CHECK(longBuf.allocate(8192));
  for (int i = 0; i < 40; ++i) {
    CHECK(longBuf.insert(longBuf.size(), "Line of text\n", 13));
  }
  Editor longEd(longBuf);
  const Font& f = face(Face::Regular, 2);
  longEd.setLayout(&f, 400, 10);
  longEd.reset(0);
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  longEd.draw(c, 0, 0);
  const size_t topBefore = longEd.top();
  CHECK(longEd.selectAll());
  longEd.draw(c, 0, 0);
  CHECK(longEd.top() == topBefore);
}

static void testBacklightPanel() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  for (Orientation o : {Orientation::Portrait, Orientation::Landscape}) {
    c.setOrientation(o);
    c.clear();
    const ui::BacklightLayout bl = ui::drawBacklightPanel(c, true, 60, 40, true);
    CHECK(bl.panelW > 200);
    CHECK(bl.panelY + bl.panelH < c.height());
    CHECK(bl.hitTest(bl.toggleX + bl.toggleW / 2, bl.toggleY + bl.toggleH / 2).action == ui::BacklightAction::Toggle);
    const ui::BacklightHit bm = bl.hitTest(bl.briMinusX + bl.btnW / 2, bl.briRowY + bl.briRowH / 2);
    CHECK(bm.action == ui::BacklightAction::BrightnessDelta && bm.value == -10);
    const ui::BacklightHit bp = bl.hitTest(bl.briPlusX + bl.btnW / 2, bl.briRowY + bl.briRowH / 2);
    CHECK(bp.action == ui::BacklightAction::BrightnessDelta && bp.value == 10);
    const ui::BacklightHit bs = bl.hitTest(bl.briBarX + bl.briBarW / 2, bl.briRowY + bl.briRowH / 2);
    CHECK(bs.action == ui::BacklightAction::BrightnessSet && bs.value == 50);
    const ui::BacklightHit wm = bl.hitTest(bl.warmMinusX + bl.btnW / 2, bl.warmRowY + bl.warmRowH / 2);
    CHECK(wm.action == ui::BacklightAction::WarmthDelta && wm.value == -10);
    const ui::BacklightHit wp = bl.hitTest(bl.warmPlusX + bl.btnW / 2, bl.warmRowY + bl.warmRowH / 2);
    CHECK(wp.action == ui::BacklightAction::WarmthDelta && wp.value == 10);
    const ui::BacklightHit ws = bl.hitTest(bl.warmBarX + bl.warmBarW, bl.warmRowY + bl.warmRowH / 2);
    CHECK(ws.action == ui::BacklightAction::WarmthSet && ws.value == 100);
    CHECK(bl.hitTest(bl.panelX + 20, bl.panelY + bl.panelH + 20).action == ui::BacklightAction::Close);
    CHECK(bl.sliderAt(bl.briBarX + bl.briBarW / 2, bl.briRowY + bl.briRowH / 2) == ui::BacklightAction::BrightnessSet);
    CHECK(bl.sliderAt(bl.warmBarX + bl.warmBarW / 2, bl.warmRowY + bl.warmRowH / 2) == ui::BacklightAction::WarmthSet);
    CHECK(bl.sliderAt(bl.briMinusX + bl.btnW / 2, bl.briRowY + bl.briRowH / 2) == ui::BacklightAction::None);
    CHECK(bl.sliderAt(bl.briPlusX + bl.btnW / 2, bl.briRowY + bl.briRowH / 2) == ui::BacklightAction::None);
    CHECK(bl.sliderAt(bl.toggleX + bl.toggleW / 2, bl.toggleY + bl.toggleH / 2) == ui::BacklightAction::None);
    CHECK(bl.sliderAt(bl.panelX + 20, bl.panelY + bl.panelH + 20) == ui::BacklightAction::None);
    CHECK(bl.sliderValue(ui::BacklightAction::BrightnessSet, bl.briBarX, 1) == 0);
    CHECK(bl.sliderValue(ui::BacklightAction::BrightnessSet, bl.briBarX - 20, 1) == 0);
    CHECK(bl.sliderValue(ui::BacklightAction::BrightnessSet, bl.briBarX + bl.briBarW, 1) == 100);
    CHECK(bl.sliderValue(ui::BacklightAction::BrightnessSet, bl.briBarX + bl.briBarW + 20, 1) == 100);
    CHECK(bl.sliderValue(ui::BacklightAction::BrightnessSet, bl.briBarX + bl.briBarW / 2, 1) == 50);
    const int fineX = bl.briBarX + (bl.briBarW * 37) / 100;
    const int fineVal = bl.sliderValue(ui::BacklightAction::BrightnessSet, fineX, 1);
    CHECK(fineVal >= 36 && fineVal <= 38);
    CHECK(bl.sliderValue(ui::BacklightAction::BrightnessSet, fineX, 5) % 5 == 0);
    CHECK(bl.sliderValue(ui::BacklightAction::WarmthSet, bl.warmBarX + bl.warmBarW / 4, 1) >= 24);
  }
  c.setOrientation(Orientation::Landscape);
  c.clear();
  const ui::BacklightLayout offBl = ui::drawBacklightPanel(c, false, 0, 95, true);
  auto isWhite = [&](int x, int y) {
    return (fb[static_cast<size_t>(y) * Canvas::kPanelStride + x / 8] & (0x80 >> (x & 7))) != 0;
  };
  CHECK(isWhite(offBl.toggleX, offBl.toggleY));
  CHECK(isWhite(offBl.toggleX + 2, offBl.toggleY + 2));
  CHECK(isWhite(offBl.toggleX + offBl.toggleW - 1, offBl.toggleY));
  CHECK(isWhite(offBl.toggleX + offBl.toggleW - 3, offBl.toggleY + 2));
  CHECK(isWhite(offBl.toggleX, offBl.toggleY + offBl.toggleH - 1));
  CHECK(isWhite(offBl.toggleX + 2, offBl.toggleY + offBl.toggleH - 3));
  CHECK(isWhite(offBl.toggleX + offBl.toggleW - 1, offBl.toggleY + offBl.toggleH - 1));
  CHECK(isWhite(offBl.toggleX + offBl.toggleW - 3, offBl.toggleY + offBl.toggleH - 3));
  CHECK(!isWhite(offBl.toggleX + offBl.toggleW / 2, offBl.toggleY));
  CHECK(isWhite(offBl.toggleX + offBl.toggleW - 10, offBl.toggleY + offBl.toggleH / 2));
}

static void testHomeScreen() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  ui::HomeState st;
  st.recent = {
      {"Morning Pages", "312 words \xC2\xB7 saved 11/29/26 8:14 AM \xC2\xB7 synced 11/29/26 8:15 AM"},
      {"Ideas", "42 words \xC2\xB7 saved 11/28/26 6:00 PM \xC2\xB7 not synced"},
      {"Shopping List", "18 words \xC2\xB7 not synced"},
  };
  st.showOtherApp = true;
  for (Orientation o : {Orientation::Landscape, Orientation::Portrait}) {
    c.setOrientation(o);
    for (bool hasBl : {true, false}) {
      st.hasBacklight = hasBl;
      const bool reserveBar = !hasBl;
      for (int cs = 0; cs < 3; ++cs) {
        st.keyboard = static_cast<ui::ConnState>(cs);
        st.wifi = cs == 2 ? ui::ConnState::Connected : ui::ConnState::Disconnected;
        st.backlightOn = cs == 2;
        st.selected = cs;
        st.showFocus = !reserveBar && cs == 1;
        c.clear();
        const ui::HomeLayout hl = ui::drawHomeScreen(c, st, reserveBar);
        const size_t expectedBtns = hasBl ? 7u : 6u;
        CHECK(hl.targets.size() >= expectedBtns + 2);
        bool sawBacklight = false;
        bool sawOtherApp = false;
        int recentCount = 0;
        for (size_t i = 0; i < hl.targets.size(); ++i) {
          const ui::HomeTarget& t = hl.targets[i];
          CHECK(t.w > 0 && t.h > 0);
          CHECK(t.x >= 0 && t.y >= 0 && t.x + t.w <= c.width() && t.y + t.h <= c.height());
          CHECK(hl.hitTest(t.x + t.w / 2, t.y + t.h / 2) == static_cast<int>(i));
          if (t.action == ui::HomeAction::Backlight) sawBacklight = true;
          if (t.action == ui::HomeAction::OtherApp) sawOtherApp = true;
          if (t.action == ui::HomeAction::RecentNote) {
            ++recentCount;
            if (o == Orientation::Portrait) {
              const int px = t.y;
              const int py = Canvas::kPanelH - 1 - t.x;
              const size_t idx = static_cast<size_t>(py) * Canvas::kPanelStride + static_cast<size_t>(px) / 8;
              const uint8_t mask = static_cast<uint8_t>(0x80u >> (px & 7));
              CHECK((fb[idx] & mask) != 0);  // rounded card corner stays white
            }
          }
        }
        CHECK(recentCount >= 2);
        if (o == Orientation::Portrait) CHECK(recentCount == 3);
        CHECK(sawBacklight == hasBl);
        CHECK(sawOtherApp);
        // Toolbar buttons must not overlap each other.
        for (size_t a = 0; a < expectedBtns; ++a) {
          for (size_t b = a + 1; b < expectedBtns; ++b) {
            const ui::HomeTarget& ta = hl.targets[a];
            const ui::HomeTarget& tb = hl.targets[b];
            const bool overlap = ta.x < tb.x + tb.w && ta.x + ta.w > tb.x && ta.y < tb.y + tb.h && ta.y + ta.h > tb.y;
            CHECK(!overlap);
          }
        }
      }
    }
  }
}

static void testNoteSettingsScreen() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  ui::NoteSettingsState st;
  st.title = "Morning Pages";
  st.savedWords = "312 words";
  st.savedWhen = "Nov 29, 6:26 PM";
  st.syncedWords = "312 words";
  st.syncedWhen = "Nov 29, 6:25 PM";
  st.note = "When you're viewing a note, a short press opens note settings.";
  for (Orientation o : {Orientation::Landscape, Orientation::Portrait}) {
    c.setOrientation(o);
    for (bool reserveBar : {false, true}) {
      for (bool hasBl : {false, true}) {
        st.hasBacklight = hasBl;
        st.backlightOn = hasBl;
        const size_t expected = hasBl ? 5u : 4u;
        const int maxSel = hasBl ? 5 : 4;
        for (int sel = 0; sel < maxSel; ++sel) {
          st.selected = sel;
          st.showFocus = reserveBar || sel == 1;
          c.clear();
          const ui::NoteSettingsLayout nl = ui::drawNoteSettingsScreen(c, st, reserveBar);
          CHECK(nl.targets.size() == expected);
          for (size_t i = 0; i < nl.targets.size(); ++i) {
            const ui::NoteSettingsTarget& t = nl.targets[i];
            CHECK(t.w > 0 && t.h > 0);
            CHECK(t.x >= 0 && t.y >= 0 && t.x + t.w <= c.width() && t.y + t.h <= c.height());
            CHECK(nl.hitTest(t.x + t.w / 2, t.y + t.h / 2) == static_cast<int>(i));
          }
          CHECK(nl.targets[0].action == ui::NoteSettingsAction::Sync);
          CHECK(nl.targets[1].action == ui::NoteSettingsAction::Rename);
          CHECK(nl.targets[2].action == ui::NoteSettingsAction::Home);
          CHECK(nl.targets[3].action == ui::NoteSettingsAction::Back);
          CHECK(nl.targets[0].y == nl.targets[3].y);
          CHECK(nl.targets[0].x > nl.targets[3].x);
          if (hasBl) {
            CHECK(nl.targets[4].action == ui::NoteSettingsAction::Backlight);
            CHECK(nl.targets[4].y == nl.targets[3].y);
            CHECK(nl.targets[4].x > nl.targets[3].x);
            CHECK(nl.targets[4].x + nl.targets[4].w < nl.targets[0].x);
          }
          for (size_t a = 0; a < nl.targets.size(); ++a) {
            for (size_t b = a + 1; b < nl.targets.size(); ++b) {
              const ui::NoteSettingsTarget& ta = nl.targets[a];
              const ui::NoteSettingsTarget& tb = nl.targets[b];
              const bool overlap =
                  ta.x < tb.x + tb.w && ta.x + ta.w > tb.x && ta.y < tb.y + tb.h && ta.y + ta.h > tb.y;
              CHECK(!overlap);
            }
          }
        }
      }
    }
  }
}

static void testSettingsScreen() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  ui::SettingsState st;
  st.fontFamily = 1;
  st.fontSize = 5;  // XXL
  st.orientation = 1;
  st.timezoneShort = "Pacific";
  for (Orientation o : {Orientation::Landscape, Orientation::Portrait}) {
    c.setOrientation(o);
    for (bool reserveBar : {false, true}) {
      for (int row = 0; row < 5; ++row) {
        st.focusedRow = row;
        st.showFocus = reserveBar || row == 2;
        c.clear();
        const ui::SettingsLayout sl = ui::drawSettingsScreen(c, st, reserveBar);
        // Back (1) + Font (2) + Size (6) + Orientation (4) + Timezone (1) = 14 targets
        CHECK(sl.targets.size() == 14u);
        for (size_t i = 0; i < sl.targets.size(); ++i) {
          const ui::SettingsTarget& t = sl.targets[i];
          CHECK(t.w > 0 && t.h == 44);
          CHECK(t.x >= 0 && t.y >= 0 && t.x + t.w <= c.width() && t.y + t.h <= c.height());
          CHECK(sl.hitTest(t.x + t.w / 2, t.y + t.h / 2) == static_cast<int>(i));
        }
        CHECK(sl.targets[0].action == ui::SettingsAction::Back);
        auto findFirst = [&](ui::SettingsAction a) -> ui::SettingsTarget {
          for (const auto& t : sl.targets) {
            if (t.action == a) return t;
          }
          return {};
        };
        auto findLast = [&](ui::SettingsAction a) -> ui::SettingsTarget {
          ui::SettingsTarget res;
          for (const auto& t : sl.targets) {
            if (t.action == a) res = t;
          }
          return res;
        };
        const auto fontT = findFirst(ui::SettingsAction::FontFamily);
        const auto sizeT = findFirst(ui::SettingsAction::FontSize);
        const auto orientFirst = findFirst(ui::SettingsAction::Orientation);
        const auto orientLast = findLast(ui::SettingsAction::Orientation);
        const auto tzT = findFirst(ui::SettingsAction::Timezone);
        CHECK(tzT.x == fontT.x);
        CHECK(tzT.x == orientFirst.x);
        CHECK(tzT.x + tzT.w == orientLast.x + orientLast.w);
        CHECK(sizeT.y - fontT.y == orientFirst.y - sizeT.y);
        CHECK(tzT.y - orientFirst.y == sizeT.y - fontT.y);
        for (size_t a = 0; a < sl.targets.size(); ++a) {
          for (size_t b = a + 1; b < sl.targets.size(); ++b) {
            const ui::SettingsTarget& ta = sl.targets[a];
            const ui::SettingsTarget& tb = sl.targets[b];
            const bool overlap = ta.x < tb.x + tb.w && ta.x + ta.w > tb.x && ta.y < tb.y + tb.h && ta.y + ta.h > tb.y;
            CHECK(!overlap);
          }
        }
      }
    }
  }
}

// Rows in a rectangle, and rows with a mark before their label (the Keyboard
// and Wi-Fi pages).
static void testMenuBoxesAndIcons() {
  const bool wasPlain = ui::plainUi();
  ui::setPlainUi(true);  // the look every device has
  auto build = [](bool boxes, bool icons) {
    ui::Menu m;
    m.title = "Keyboard";
    m.add("Switch to Cardputer BLE");
    if (icons) m.items.back().icon = ui::RowIcon::Switch;
    m.add("Pair a new keyboard", {}, false, {}, true);
    m.items.back().boxed = boxes;
    m.add("Keyboard layout", "US English", false, {}, true);
    m.items.back().boxed = boxes;
    m.add("Forget Keychron K3");
    if (icons) m.items.back().icon = ui::RowIcon::Trash;
    m.selected = 3;
    return m;
  };
  for (const Orientation o : {Orientation::Landscape, Orientation::Portrait}) {
    std::vector<uint8_t> fbPlain(Canvas::kBufferBytes, 0xFF), fbBoxed(Canvas::kBufferBytes, 0xFF),
        fbIcons(Canvas::kBufferBytes, 0xFF);
    Canvas cPlain(fbPlain.data()), cBoxed(fbBoxed.data()), cIcons(fbIcons.data());
    for (Canvas* c : {&cPlain, &cBoxed, &cIcons}) {
      c->setOrientation(o);
      c->clear();
    }
    const ui::MenuLayout plain = build(false, false).draw(cPlain, true, true);
    const ui::MenuLayout boxed = build(true, false).draw(cBoxed, true, true);
    const ui::MenuLayout icons = build(true, true).draw(cIcons, true, true);
    CHECK(plain.rows.size() == 4 && boxed.rows.size() == 4 && icons.rows.size() == 4);

    // A rectangle makes its row a little taller, and leaves the others as they were.
    CHECK(boxed.rows[0].h == plain.rows[0].h && boxed.rows[3].h == plain.rows[3].h);
    CHECK(boxed.rows[1].h == plain.rows[1].h + 8 && boxed.rows[2].h == plain.rows[2].h + 8);
    CHECK(boxed.rows[2].y == boxed.rows[1].y + boxed.rows[1].h);
    CHECK(boxed.rows[3].y == plain.rows[3].y + 16);
    // Two rectangles, each nearly the width of the list: four long lines and four short ones.
    const size_t lines = countBlack(fbBoxed) - countBlack(fbPlain);
    const size_t around = 2 * (2 * static_cast<size_t>(boxed.area.width - 12) + 2 * static_cast<size_t>(plain.rows[1].h));
    CHECK(countBlack(fbBoxed) > countBlack(fbPlain));
    CHECK(lines > around - around / 5 && lines < around + around / 5);

    // The marks are small, and take no room from the rows.
    CHECK(icons.rows[0].h == boxed.rows[0].h && icons.rows[3].y == boxed.rows[3].y);
    const size_t marks = countBlack(fbIcons) - countBlack(fbBoxed);
    CHECK(countBlack(fbIcons) > countBlack(fbBoxed));
    CHECK(marks > 80 && marks < 400);
    // Every row can still be chosen by touch, where it is drawn.
    for (int i = 0; i < 4; ++i) {
      CHECK(icons.hitTestRow(icons.area.x + 40, icons.rows[static_cast<size_t>(i)].y + 10) == i);
    }
  }
  ui::setPlainUi(wasPlain);
}

// Sync / Save: Sync now and Sync settings share the same card style, followed
// by the two sharing cards. Every card is reachable and drawn cleanly in either
// typeface, with button boxes or (by touch) without, for either provider.
static void testSyncPageFitsOnePage() {
  const bool wasPlain = ui::plainUi();
  const int wasFamily = fontFamily();
  ui::setPlainUi(true);
  for (int family = 0; family < fontFamilyCount(); ++family) {
    setFontFamily(family);
    for (const Orientation o : {Orientation::Landscape, Orientation::LandscapeFlipped, Orientation::Portrait}) {
      for (const bool touch : {false, true}) {
        for (const bool nextcloud : {false, true}) {
          std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
          Canvas c(fb.data());
          c.setOrientation(o);
          c.clear();
          ui::Menu sync;
          sync.title = "Sync / Save";
          sync.add("Sync now", {}, false,
                   nextcloud ? "Nextcloud: last synced 12/03/26 10:02 PM\nWi-Fi: HomeNet"
                             : "Last synced: 12/03/26 10:02 PM\nWi-Fi: HomeNet");
          sync.items.back().syncCard = true;
          sync.items.back().cardIcon = nextcloud ? ui::CardIcon::Nextcloud : ui::CardIcon::Drive;
          sync.add("Sync settings", {}, false,
                   nextcloud ? "Service: Nextcloud Notes\nChoose service or disconnect"
                             : "Service: Google Drive\nChoose service or disconnect");
          sync.items.back().syncCard = true;
          sync.items.back().cardIcon = nextcloud ? ui::CardIcon::Nextcloud : ui::CardIcon::Drive;
          sync.add("Share by hotspot", {}, false, "Wi-Fi: XType-2D90\nYour computer joins it");
          sync.items.back().syncCard = true;
          sync.items.back().cardIcon = ui::CardIcon::Hotspot;
          sync.add("Share over Wi-Fi", {}, false, "Wi-Fi: Google-Guest-Legacy\nThe device joins it");
          sync.items.back().syncCard = true;
          sync.items.back().cardIcon = ui::CardIcon::HomeWifi;
          const size_t count = sync.items.size();
          for (int selected = 0; selected < static_cast<int>(count); ++selected) {
            sync.selected = selected;
            c.clear();
            const ui::MenuLayout l = sync.draw(c, !touch, true);
            bool selectedShown = false;
            // Every card on this page is inside the list's space, one under the
            // other, tall enough for its mark and text, and can be hit by touch.
            for (size_t k = 0; k < l.rows.size(); ++k) {
              const auto& row = l.rows[k];
              CHECK(row.y >= l.area.y && row.y + row.h <= l.area.y + l.area.height);
              if (k > 0) CHECK(row.y >= l.rows[k - 1].y + l.rows[k - 1].h);
              CHECK(row.h >= 56 && row.h <= 96);
              CHECK(l.hitTestRow(l.area.x + 60, row.y + row.h / 2) == row.index);
              if (row.index == selected) selectedShown = true;
            }
            CHECK(selectedShown);
          }
        }
      }
    }
  }
  setFontFamily(wasFamily);
  ui::setPlainUi(wasPlain);
}

static void testSelectionMenu() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  ui::TouchKeyboard osk;
  for (Orientation o : {Orientation::Portrait, Orientation::Landscape, Orientation::PortraitFlipped,
                        Orientation::LandscapeFlipped}) {
    c.setOrientation(o);
    for (int bottomY : {c.height(), osk.top(c)}) {
      // 1. Touch screen, selection active, empty clipboard -> 9 buttons ending with Copy, Cut, Delete.
      ui::SelectionMenuState st;
      st.hasSelection = true;
      st.hasClipboard = false;
      st.bold = true;
      st.headingLevel = 2;
      c.clear();
      const ui::SelectionMenuLayout cutLay = ui::drawSelectionMenu(c, st, bottomY);
      CHECK(cutLay.targets.size() == 9u);
      CHECK(cutLay.targets[0].action == ui::SelectionAction::Bold);
      CHECK(cutLay.targets[1].action == ui::SelectionAction::Italic);
      CHECK(cutLay.targets[2].action == ui::SelectionAction::Underline);
      CHECK(cutLay.targets[3].action == ui::SelectionAction::Heading1);
      CHECK(cutLay.targets[4].action == ui::SelectionAction::Heading2);
      CHECK(cutLay.targets[5].action == ui::SelectionAction::Heading3);
      CHECK(cutLay.targets[6].action == ui::SelectionAction::Copy);
      CHECK(cutLay.targets[7].action == ui::SelectionAction::Cut);
      CHECK(cutLay.targets[8].action == ui::SelectionAction::Delete);
      CHECK(cutLay.barH == ui::selectionBarHeight(c, false) && cutLay.barY == bottomY - cutLay.barH);
      CHECK(cutLay.contains(cutLay.barX + cutLay.barW / 2, cutLay.barY + cutLay.barH / 2));
      CHECK(!cutLay.contains(cutLay.barX + cutLay.barW / 2, cutLay.barY - 2));
      for (size_t i = 0; i < cutLay.targets.size(); ++i) {
        const auto& t = cutLay.targets[i];
        CHECK(t.x >= 0 && t.y >= cutLay.barY && t.x + t.w <= c.width() && t.y + t.h <= bottomY);
        CHECK(cutLay.hitTest(t.x + t.w / 2, t.y + t.h / 2) == t.action);
        for (size_t j = i + 1; j < cutLay.targets.size(); ++j) {
          const auto& u = cutLay.targets[j];
          CHECK(!(t.x < u.x + u.w && t.x + t.w > u.x && t.y < u.y + u.h && t.y + t.h > u.y));
        }
      }

      // 2. Selection active, non-empty clipboard -> Paste takes Delete's place; Copy and Cut stay.
      st.hasClipboard = true;
      const ui::SelectionMenuLayout pasteSelLay = ui::drawSelectionMenu(c, st, bottomY);
      CHECK(pasteSelLay.targets.size() == 9u);
      CHECK(pasteSelLay.targets[6].action == ui::SelectionAction::Copy);
      CHECK(pasteSelLay.targets[7].action == ui::SelectionAction::Cut);
      CHECK(pasteSelLay.targets[8].action == ui::SelectionAction::Paste);

      // 3. No touch screen: the key commands as text, nothing to tap, and room left above for the note.
      ui::SelectionMenuState helpSt;
      helpSt.hasSelection = true;
      helpSt.helpOnly = true;
      c.clear();
      const ui::SelectionMenuLayout helpLay = ui::drawSelectionMenu(c, helpSt, c.height());
      CHECK(helpLay.targets.empty());
      CHECK(helpLay.barH == ui::selectionBarHeight(c, true));
      CHECK(helpLay.barH >= 40 && helpLay.barH < c.height() / 3);
      CHECK(helpLay.barY == c.height() - helpLay.barH && helpLay.barW == c.width());

      // 4. No selection, clipboard present -> 2-part pill (Paste | DismissClipboard).
      ui::SelectionMenuState floatSt;
      floatSt.hasSelection = false;
      floatSt.hasClipboard = true;
      const ui::SelectionMenuLayout floatLay = ui::drawSelectionMenu(c, floatSt, bottomY);
      CHECK(floatLay.targets.size() == 2u);
      CHECK(floatLay.targets[0].action == ui::SelectionAction::Paste);
      CHECK(floatLay.targets[1].action == ui::SelectionAction::DismissClipboard);
      CHECK(floatLay.targets[0].y == floatLay.targets[1].y);
      CHECK(floatLay.targets[0].x + floatLay.targets[0].w == floatLay.targets[1].x);
      CHECK(floatLay.targets[0].h == 44 && floatLay.targets[1].h == 44);
      CHECK(floatLay.barX >= 0 && floatLay.barX + floatLay.barW <= c.width() && floatLay.barY >= 0 &&
            floatLay.barY + floatLay.barH <= bottomY);
      for (const auto& t : floatLay.targets) {
        CHECK(floatLay.hitTest(t.x + t.w / 2, t.y + t.h / 2) == t.action);
      }

      // 5. Empty state -> hidden.
      const ui::SelectionMenuLayout emptyLay = ui::drawSelectionMenu(c, ui::SelectionMenuState{}, bottomY);
      CHECK(emptyLay.targets.empty());
      CHECK(!emptyLay.contains(10, bottomY - 10));
    }
  }
}

static void testTextEntryActions() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  ui::TextField field;
  field.text = "Untitled 1";
  for (Orientation o : {Orientation::Portrait, Orientation::Landscape}) {
    c.setOrientation(o);
    for (bool kbActive : {false, true}) {
      c.clear();
      const ui::TextEntryLayout tel =
          ui::drawTextEntry(c, nullptr, "Type a name and press Enter.", field, nullptr, /*reserveButtonBar=*/false);
      const ui::TextEntryActionsLayout al =
          ui::drawTextEntryActions(c, tel.actionsY + 4, "Create", kbActive, /*reserveButtonBar=*/false);
      CHECK(al.targets.size() == 3u);
      CHECK(al.targets[0].action == ui::TextEntryAction::Cancel);
      CHECK(al.targets[1].action == ui::TextEntryAction::Confirm);
      CHECK(al.targets[2].action == ui::TextEntryAction::Keyboard);
      CHECK(al.targets[0].x == tel.boxX);
      CHECK(al.targets[2].x + al.targets[2].w + 4 == tel.boxX + tel.boxW);
      CHECK(al.targets[2].w == al.targets[2].h);
      for (size_t i = 0; i < al.targets.size(); ++i) {
        const auto& t = al.targets[i];
        CHECK(al.hitTest(t.x + t.w / 2, t.y + t.h / 2) == t.action);
        for (size_t j = i + 1; j < al.targets.size(); ++j) {
          const auto& u = al.targets[j];
          CHECK(!(t.x < u.x + u.w && t.x + t.w > u.x && t.y < u.y + u.h && t.y + t.h > u.y));
        }
      }
    }
  }
}

static void testNoteTopBarAndPageNav() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());

  for (int o = 0; o < kOrientationCount; ++o) {
    c.setOrientation(static_cast<Orientation>(o));
    CHECK(ui::noteTextArea(c, true).y > ui::noteTextArea(c, false).y);

    for (bool kb : {false, true}) {
      {
        c.clear();
        const ui::NoteBarLayout bar = ui::drawNoteTopBar(c, "My long sample note title", "1.5", kb);
        CHECK(bar.targets.size() == 3u);
        // Right-to-left order: PageDown (>), PageUp (<), Keyboard.
        CHECK(bar.targets[0].action == ui::NoteBarAction::PageDown);
        CHECK(bar.targets[1].action == ui::NoteBarAction::PageUp);
        CHECK(bar.targets[2].action == ui::NoteBarAction::Keyboard);
        CHECK(bar.targets[0].x > bar.targets[1].x);
        CHECK(bar.targets[1].x > bar.targets[2].x);
        for (size_t i = 0; i < bar.targets.size(); ++i) {
          const auto& t = bar.targets[i];
          CHECK(bar.hitTest(t.x + t.w / 2, t.y + t.h / 2) == t.action);
          for (size_t j = i + 1; j < bar.targets.size(); ++j) {
            const auto& u = bar.targets[j];
            CHECK(!(t.x < u.x + u.w && t.x + t.w > u.x && t.y < u.y + u.h && t.y + t.h > u.y));
          }
        }
      }
    }

    // No keyboard connected: a pill that leads to the keyboard page, clear of the other buttons.
    c.clear();
    const ui::NoteBarLayout nokb =
        ui::drawNoteTopBar(c, "My long sample note title", "12.5", false, "CAPS", true);
    CHECK(nokb.targets.size() == 4u);
    CHECK(nokb.targets[3].action == ui::NoteBarAction::KeyboardSetup);
    for (size_t i = 0; i < nokb.targets.size(); ++i) {
      const auto& t = nokb.targets[i];
      CHECK(t.x >= 0 && t.x + t.w <= c.width());
      CHECK(nokb.hitTest(t.x + t.w / 2, t.y + t.h / 2) == t.action);
      for (size_t j = i + 1; j < nokb.targets.size(); ++j) {
        const auto& u = nokb.targets[j];
        CHECK(!(t.x < u.x + u.w && t.x + t.w > u.x && t.y < u.y + u.h && t.y + t.h > u.y));
      }
    }

    c.clear();
    const ui::PageNavLayout nav = ui::drawPageNav(c, c.width() - ui::kMargin, 40, 0, 5);
    CHECK(nav.prevW > 0 && nav.nextW > 0);
    CHECK(nav.nextX > nav.prevX + nav.prevW);
    CHECK(nav.hitTest(nav.prevX + nav.prevW / 2, nav.prevY + nav.prevH / 2) == -1);
    CHECK(nav.hitTest(nav.nextX + nav.nextW / 2, nav.nextY + nav.nextH / 2) == 1);
    CHECK(nav.hitTest(nav.prevX + nav.prevW + 10, nav.prevY + nav.prevH / 2) == 0);
  }

  // Multi-page Menu populates pageNav in touch mode.
  c.setOrientation(Orientation::Portrait);
  ui::Menu menu;
  menu.title = "Time zone";
  for (int i = 0; i < 20; ++i) menu.add("Zone " + std::to_string(i));
  c.clear();
  const ui::MenuLayout ml = menu.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
  CHECK(ml.pages > 1);
  CHECK(ml.pageNav.hitTest(ml.pageNav.nextX + ml.pageNav.nextW / 2, ml.pageNav.nextY + ml.pageNav.nextH / 2) == 1);
  CHECK(ml.pageNav.hitTest(ml.pageNav.prevX + ml.pageNav.prevW / 2, ml.pageNav.prevY + ml.pageNav.prevH / 2) == -1);

  // The Back button is on the first page only. On a later page there is none to
  // tap, the page holds the same rows as it would with one, and when Back has the
  // focus (reached by Down from the last row) the first page is the one shown.
  CHECK(ml.page == 0);
  CHECK(ml.backW > 0);
  for (bool touchUi : {true, false}) {
    ui::Menu paged = menu;
    c.clear();
    const ui::MenuLayout p0 = paged.draw(c, /*reserveButtonBar=*/!touchUi, /*showBackChevron=*/true);
    CHECK(p0.pages > 1);
    CHECK(p0.backW > 0);
    paged.selected = p0.nextPageIndex;
    c.clear();
    const ui::MenuLayout p1 = paged.draw(c, /*reserveButtonBar=*/!touchUi, /*showBackChevron=*/true);
    CHECK(p1.page == 1);
    CHECK(p1.pages == p0.pages);
    CHECK(p1.backW == 0);
    CHECK(p1.titleH == p0.titleH);
    CHECK(!p1.rows.empty() && p1.rows.front().index == p0.nextPageIndex);
    CHECK(p1.rows.front().y == p0.rows.front().y);
    paged.selected = static_cast<int>(paged.items.size()) - 1;
    paged.backFocused = true;
    c.clear();
    const ui::MenuLayout pb = paged.draw(c, /*reserveButtonBar=*/!touchUi, /*showBackChevron=*/true);
    CHECK(pb.page == 0);
    CHECK(pb.backW > 0);
    CHECK(!pb.rows.empty() && pb.rows.front().index == 0);
  }

  // On the first page of a note there is nothing to page back to: no PageUp.
  {
    c.clear();
    const ui::NoteBarLayout firstPage =
        ui::drawNoteTopBar(c, "Note", "1", false, nullptr, false, 0, /*canPageUp=*/false);
    CHECK(firstPage.targets.size() == 2u);
    CHECK(firstPage.targets[0].action == ui::NoteBarAction::PageDown);
    CHECK(firstPage.targets[1].action == ui::NoteBarAction::Keyboard);
    for (const auto& t : firstPage.targets) CHECK(t.action != ui::NoteBarAction::PageUp);
    c.clear();
    const ui::NoteBarLayout laterPage = ui::drawNoteTopBar(c, "Note", "1.5", false, nullptr, false, 0, true);
    CHECK(laterPage.targets.size() == 3u);
    CHECK(laterPage.targets[1].action == ui::NoteBarAction::PageUp);
    // The keyboard button closes up into the room PageUp leaves.
    CHECK(firstPage.targets[1].x > laterPage.targets[2].x);
  }

  auto isWhitePortrait = [&](int lx, int ly) {
    const int px = ly;
    const int py = Canvas::kPanelH - 1 - lx;
    const size_t idx = static_cast<size_t>(py) * Canvas::kPanelStride + static_cast<size_t>(px) / 8;
    const uint8_t mask = static_cast<uint8_t>(0x80u >> (px & 7));
    return (fb[idx] & mask) != 0;
  };

  // Backlight panel outer corner is rounded (panelX, panelY remains white / 1).
  c.clear();
  const ui::BacklightLayout bl = ui::drawBacklightPanel(c, true, 60, 40, true);
  CHECK(bl.panelW > 200);
  CHECK(isWhitePortrait(bl.panelX, bl.panelY));

  // All notes page renders rounded note cards with metadata, paginates, and hit-tests cleanly.
  ui::Menu allNotes;
  allNotes.title = "All notes";
  for (int i = 0; i < 12; ++i) {
    allNotes.add("Note " + std::to_string(i), {}, true,
                 "42 words \xC2\xB7 saved 11/29/26 8:14 PM \xC2\xB7 not synced");
  }
  c.setOrientation(Orientation::Portrait);
  c.clear();
  const ui::MenuLayout anLay = allNotes.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
  CHECK(anLay.pages > 1);
  CHECK(anLay.rows.size() >= 4u);
  CHECK(anLay.pageNav.hitTest(anLay.pageNav.nextX + anLay.pageNav.nextW / 2,
                              anLay.pageNav.nextY + anLay.pageNav.nextH / 2) == 1);
  for (const ui::MenuRowHit& r : anLay.rows) {
    CHECK(r.h >= 56);
    CHECK(anLay.hitTestRow(anLay.area.x + 40, r.y + r.h / 2) == r.index);
    CHECK(isWhitePortrait(anLay.area.x, r.y));  // rounded card corner remains white
  }

  // Top-bar B/I/U active style badges render across both X4 Pro and X3/X4 status bars
  // without breaking layout or touch targets.
  for (Orientation orient : {Orientation::Portrait, Orientation::Landscape}) {
    std::vector<uint8_t> fbPlain(Canvas::kBufferBytes, 0xFF);
    std::vector<uint8_t> fbBadges(Canvas::kBufferBytes, 0xFF);
    Canvas cPlain(fbPlain.data());
    Canvas cBadges(fbBadges.data());
    cPlain.setOrientation(orient);
    cBadges.setOrientation(orient);
    cPlain.clear();
    cBadges.clear();

    const ui::NoteBarLayout plainBar = ui::drawNoteTopBar(cPlain, "Note", "1", false, nullptr, true, 0);
    for (uint8_t mask : {uint8_t{rt::kBold}, uint8_t{rt::kItalic}, uint8_t{rt::kUnderline},
                         static_cast<uint8_t>(rt::kBold | rt::kItalic | rt::kUnderline)}) {
      cBadges.clear();
      const ui::NoteBarLayout badgeBar = ui::drawNoteTopBar(cBadges, "Note", "1", false, nullptr, true, mask);
      CHECK(fbBadges != fbPlain);
      CHECK(badgeBar.targets.size() == plainBar.targets.size());
      for (size_t i = 0; i < badgeBar.targets.size(); ++i) {
        const auto& t = badgeBar.targets[i];
        CHECK(badgeBar.hitTest(t.x + t.w / 2, t.y + t.h / 2) == t.action);
        for (size_t j = i + 1; j < badgeBar.targets.size(); ++j) {
          const auto& u = badgeBar.targets[j];
          CHECK(!(t.x < u.x + u.w && t.x + t.w > u.x && t.y < u.y + u.h && t.y + t.h > u.y));
        }
      }
    }

    cPlain.clear();
    ui::drawStatusBar(cPlain, "Note", "88%", nullptr, "Page 1", false, false, false, 0);
    for (uint8_t mask : {uint8_t{rt::kBold}, uint8_t{rt::kItalic}, uint8_t{rt::kUnderline},
                         static_cast<uint8_t>(rt::kBold | rt::kItalic | rt::kUnderline)}) {
      cBadges.clear();
      ui::drawStatusBar(cBadges, "Note", "88%", nullptr, "Page 1", false, false, false, mask);
      CHECK(fbBadges != fbPlain);
    }
  }

  // Editor::draw(..., showCursor=false) hides the caret pixels while still rendering selections.
  {
    TextBuffer edBuf;
    CHECK(edBuf.allocate(256));
    CHECK(edBuf.insert(0, "hi", 2));
    Editor ed(edBuf);
    ed.setLiveLayout(2, 420, 300);
    ed.reset(0);

    std::vector<uint8_t> fbShown(Canvas::kBufferBytes, 0xFF);
    std::vector<uint8_t> fbHidden0(Canvas::kBufferBytes, 0xFF);
    std::vector<uint8_t> fbHidden2(Canvas::kBufferBytes, 0xFF);
    std::vector<uint8_t> fbSel(Canvas::kBufferBytes, 0xFF);
    Canvas cShown(fbShown.data()), cH0(fbHidden0.data()), cH2(fbHidden2.data()), cSel(fbSel.data());
    cShown.clear();
    cH0.clear();
    cH2.clear();
    cSel.clear();

    ed.draw(cShown, 20, 60, true);
    ed.draw(cH0, 20, 60, false);
    CHECK(fbShown != fbHidden0);

    ed.right();
    ed.right();
    ed.draw(cH2, 20, 60, false);
    CHECK(fbHidden0 == fbHidden2);

    CHECK(ed.selectAll());
    ed.draw(cSel, 20, 60, false);
    CHECK(fbSel != fbHidden0);
  }
}

// ---------------------------------------------------------------------------
// Formatting: the codes of RichText.h, applied by the editor's commands.

static std::string S(uint8_t bits) { return std::string(1, rt::styleCode(bits)); }
static std::string K(rt::Kind k) { return std::string(1, rt::kindCode(k)); }
static const uint8_t kB = rt::kBold, kI = rt::kItalic, kU = rt::kUnderline, kC = rt::kCode;

static std::string visible(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (!rt::isCode(c)) out.push_back(c);
  }
  return out;
}

// The caret rests right after a character, ahead of any codes, or after the
// codes a paragraph starts with; and a kind code is only ever a paragraph's first byte.
static void checkFormatInvariants(const Editor& ed, const TextBuffer& b) {
  const std::string s = contents(b);
  const size_t pos = ed.cursor();
  CHECK(pos <= s.size());
  if (!ed.hasSelection()) {
    size_t back = pos;
    while (back > 0 && rt::isCode(s[back - 1])) --back;
    const bool atParaStart = back == 0 || s[back - 1] == '\n';
    if (back < pos) CHECK(atParaStart);                            // codes behind it only at a paragraph's start
    if (atParaStart && pos < s.size()) CHECK(!rt::isCode(s[pos]));  // and then none ahead of it
  }
  for (size_t i = 0; i < s.size(); ++i) {
    if (rt::isKindCode(s[i])) CHECK(i == 0 || s[i - 1] == '\n');
  }
}

static void setText(TextBuffer& b, Editor& ed, const std::string& s, size_t cursor) {
  b.clear();
  CHECK(b.insert(0, s.data(), s.size()));
  ed.reset(cursor);
}

static void testFormatting() {
  TextBuffer b;
  CHECK(b.allocate(1024));
  Editor ed(b);
  ed.setLiveLayout(2, 420, 300);
  ed.reset(0);
  auto typeStr = [&](const char* s) {
    for (const char* p = s; *p; ++p) CHECK(ed.type(p, 1));
  };
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas canvas(fb.data());

  // Live Markdown heading triggers (# , ## , ### ) on Space, and non-triggers.
  {
    typeStr("# Title\n## Sub\n### Small\n#### Literal\n#hashtag ");
    CHECK(contents(b) == K(rt::Kind::Heading1) + "Title\n" + K(rt::Kind::Heading2) + "Sub\n" +
                             K(rt::Kind::Heading3) + "Small\n#### Literal\n#hashtag ");
    checkFormatInvariants(ed, b);
    {
      rt::Parser p(b);
      CHECK(p.parseBlock(0).kind == rt::Kind::Heading1);
    }

    // Adding "# " in front of existing text turns that paragraph into H1, and undo restores "#".
    setText(b, ed, "Existing", 0);
    typeStr("# ");
    CHECK(contents(b) == K(rt::Kind::Heading1) + "Existing");
    checkFormatInvariants(ed, b);
    CHECK(ed.undo());
    CHECK(contents(b) == "#Existing");
    checkFormatInvariants(ed, b);
    CHECK(ed.redo());
    CHECK(contents(b) == K(rt::Kind::Heading1) + "Existing");
    checkFormatInvariants(ed, b);
  }

  // Live Markdown inline triggers: *italic*, _italic_, **bold**, ***both***, __underline__, <u>underline</u>.
  {
    setText(b, ed, "", 0);
    typeStr("*it* _it2_ **bd** ***bi*** __un__ <u>tag</u>");
    CHECK(contents(b) == S(kI) + "it" + S(0) + " " + S(kI) + "it2" + S(0) + " " + S(kB) + "bd" + S(0) + " " +
                             S(kB | kI) + "bi" + S(0) + " " + S(kU) + "un" + S(0) + " " + S(kU) + "tag");
    CHECK(!ed.typingFormat().bold && !ed.typingFormat().italic && !ed.typingFormat().underline);
    checkFormatInvariants(ed, b);
    typeStr(" plain");
    CHECK(contents(b) == S(kI) + "it" + S(0) + " " + S(kI) + "it2" + S(0) + " " + S(kB) + "bd" + S(0) + " " +
                             S(kB | kI) + "bi" + S(0) + " " + S(kU) + "un" + S(0) + " " + S(kU) + "tag" + S(0) +
                             " plain");
    checkFormatInvariants(ed, b);

    // Nested inline formatting (*a **b** c*) and outer style preservation across *italic* while bold is on.
    setText(b, ed, "", 0);
    typeStr("*a **b** c*");
    CHECK(contents(b) == S(kI) + "a " + S(kB | kI) + "b" + S(kI) + " c");
    CHECK(!ed.typingFormat().bold && !ed.typingFormat().italic);
    checkFormatInvariants(ed, b);
    CHECK(ed.undo());
    CHECK(contents(b) == "*a " + S(kB) + "b" + S(0) + " c");
    CHECK(ed.redo());
    CHECK(contents(b) == S(kI) + "a " + S(kB | kI) + "b" + S(kI) + " c");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    CHECK(ed.toggleStyle(kB));
    typeStr("*hi* there");
    CHECK(contents(b) == S(kB | kI) + "hi" + S(kB) + " there");
    checkFormatInvariants(ed, b);

    // Non-triggers stay literal text.
    setText(b, ed, "", 0);
    typeStr("2 * 3 * 4 foo_bar_baz \\*lit\\* <u></u>");
    CHECK(contents(b) == "2 * 3 * 4 foo_bar_baz \\*lit\\* <u></u>");
    CHECK(!ed.typingFormat().bold && !ed.typingFormat().italic && !ed.typingFormat().underline);
    checkFormatInvariants(ed, b);
  }

  // Live Markdown blockquote (> ) and inline code (`code here`) triggers, continuation, undo, and rendering.
  {
    setText(b, ed, "", 0);
    typeStr("> Quote line\nSecond\n\nPlain");
    CHECK(contents(b) == K(rt::Kind::Quote) + "Quote line\n" + K(rt::Kind::Quote) + "Second\nPlain");
    checkFormatInvariants(ed, b);

    setText(b, ed, "Existing", 0);
    typeStr("> ");
    CHECK(contents(b) == K(rt::Kind::Quote) + "Existing");
    CHECK(ed.undo());
    CHECK(contents(b) == ">Existing");
    CHECK(ed.redo());
    CHECK(contents(b) == K(rt::Kind::Quote) + "Existing");
    CHECK(ed.backspace());
    CHECK(contents(b) == "Existing");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    typeStr(">> literal \nword > quote");
    CHECK(contents(b) == ">> literal \nword > quote");
    checkFormatInvariants(ed, b);

    // Multi-line wrapped Quote renders a continuous 3 px vertical bar at x0 + 4.
    setText(b, ed, "", 0);
    typeStr("> First wrapped quote line that crosses onto a second visual line cleanly");
    canvas.setOrientation(Orientation::Landscape);
    canvas.clear();
    ed.draw(canvas, 20, 40, false);
    auto isInk = [&](int x, int y) {
      const uint8_t byte = fb[static_cast<size_t>(y) * Canvas::kPanelStride + (x >> 3)];
      return (byte & static_cast<uint8_t>(0x80u >> (x & 7))) == 0;
    };
    int barRows = 0;
    const int adv = ed.lineAdvance();
    for (int y = 45; y < 40 + adv + 10; ++y) {
      if (isInk(24, y) && isInk(25, y) && isInk(26, y)) ++barRows;
      CHECK(!isInk(21, y));
    }
    CHECK(barRows >= adv);

    // Inline code (`code here`) uses monospace + kCode, protects inner * / <u>, and round-trips undo/redo.
    setText(b, ed, "", 0);
    typeStr("`code here` next");
    CHECK(contents(b) == S(kC) + "code here" + S(0) + " next");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    typeStr("`code here`");
    CHECK(contents(b) == S(kC) + "code here");
    CHECK(ed.undo());
    CHECK(contents(b) == "`code here");
    CHECK(ed.redo());
    CHECK(contents(b) == S(kC) + "code here");
    checkFormatInvariants(ed, b);

    // Inline code renders stipple pill background dots (including across spaces).
    setText(b, ed, "", 0);
    typeStr("`   `");
    CHECK(contents(b) == S(kC) + "   ");
    canvas.clear();
    ed.draw(canvas, 20, 40, false);
    int stippleDots = 0;
    for (int y = 44; y < 44 + 14; ++y) {
      for (int x = 22; x < 34; ++x) {
        if (isInk(x, y)) ++stippleDots;
      }
    }
    CHECK(stippleDots > 8);

    // Inner * and <u> stay literal inside code backticks; empty `` and escaped \` stay literal.
    setText(b, ed, "", 0);
    typeStr("`a *b* <u>c</u>` `` \\`lit\\`");
    CHECK(contents(b) == S(kC) + "a *b* <u>c</u>" + S(0) + " `` \\`lit\\`");
    checkFormatInvariants(ed, b);
  }

  // Live Markdown unordered lists (- , * , + ), ordered lists (1. , 2) ), and horizontal rule (---).
  {
    setText(b, ed, "", 0);
    typeStr("- First\nSecond\n\nPlain");
    CHECK(contents(b) == K(rt::Kind::Bullet) + "First\n" + K(rt::Kind::Bullet) + "Second\nPlain");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    typeStr("* Star");
    CHECK(contents(b) == K(rt::Kind::Bullet) + "Star");
    setText(b, ed, "", 0);
    typeStr("+ Plus");
    CHECK(contents(b) == K(rt::Kind::Bullet) + "Plus");

    setText(b, ed, "Existing", 0);
    typeStr("- ");
    CHECK(contents(b) == K(rt::Kind::Bullet) + "Existing");
    CHECK(ed.undo());
    CHECK(contents(b) == "-Existing");
    CHECK(ed.redo());
    CHECK(contents(b) == K(rt::Kind::Bullet) + "Existing");
    CHECK(ed.backspace());
    CHECK(contents(b) == "Existing");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    typeStr("*italic*");
    CHECK(contents(b) == S(kI) + "italic");
    checkFormatInvariants(ed, b);

    // Ordered lists: 1. , 2) , multi-digit, continuation, undo, and non-triggers.
    setText(b, ed, "", 0);
    typeStr("1. First\nSecond\nThird\n\nPlain");
    CHECK(contents(b) == K(rt::Kind::Numbered) + "First\n" + K(rt::Kind::Numbered) + "Second\n" +
                             K(rt::Kind::Numbered) + "Third\nPlain");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    typeStr("2) Paren");
    CHECK(contents(b) == K(rt::Kind::Numbered) + "Paren");
    setText(b, ed, "", 0);
    typeStr("10. Ten");
    CHECK(contents(b) == K(rt::Kind::Numbered) + "Ten");
    checkFormatInvariants(ed, b);

    setText(b, ed, "Existing", 0);
    typeStr("1. ");
    CHECK(contents(b) == K(rt::Kind::Numbered) + "Existing");
    CHECK(ed.undo());
    CHECK(contents(b) == "1.Existing");
    CHECK(ed.redo());
    CHECK(contents(b) == K(rt::Kind::Numbered) + "Existing");
    CHECK(ed.backspace());
    CHECK(contents(b) == "Existing");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    typeStr(". dot\n) paren\n1.a word\n1234567890. big\nfoo 1. bar\nfoo - bar");
    CHECK(contents(b) == ". dot\n) paren\n1.a word\n1234567890. big\nfoo 1. bar\nfoo - bar");
    checkFormatInvariants(ed, b);

    // Horizontal rule (---): instant conversion, undo/redo, editing on rule line, non-triggers, and rendering.
    setText(b, ed, "", 0);
    typeStr("---");
    CHECK(contents(b) == K(rt::Kind::Rule) + "\n");
    CHECK(ed.cursor() == 2);
    CHECK(ed.wordCount() == 0);
    checkFormatInvariants(ed, b);
    CHECK(ed.undo());
    CHECK(contents(b) == "--");
    CHECK(ed.redo());
    CHECK(contents(b) == K(rt::Kind::Rule) + "\n");
    typeStr("After");
    CHECK(contents(b) == K(rt::Kind::Rule) + "\nAfter");
    checkFormatInvariants(ed, b);

    // Navigating up onto a horizontal rule and pressing Backspace removes it.
    setText(b, ed, "", 0);
    typeStr("---");
    ed.up();
    CHECK(ed.backspace());
    CHECK(contents(b) == "\n");
    checkFormatInvariants(ed, b);

    // Typing text while cursor sits on a horizontal rule replaces the rule; Enter inserts a plain line below.
    setText(b, ed, "", 0);
    typeStr("---After");
    ed.up();
    typeStr("Text");
    CHECK(contents(b) == "Text\nAfter");
    CHECK(ed.undo());
    CHECK(contents(b) == "T\nAfter");
    CHECK(ed.undo());
    CHECK(contents(b) == K(rt::Kind::Rule) + "\nAfter");
    CHECK(ed.type("\n", 1));
    CHECK(contents(b) == K(rt::Kind::Rule) + "\n\nAfter");
    checkFormatInvariants(ed, b);

    setText(b, ed, "", 0);
    typeStr("hello ---\n-- ");
    CHECK(contents(b) == "hello ---\n-- ");
    setText(b, ed, "--tail", 2);
    CHECK(ed.type("-", 1));
    CHECK(contents(b) == "---tail");
    checkFormatInvariants(ed, b);

    // Horizontal rule renders a crisp 2 px full-width black line at top + bf.lineHeight / 2.
    setText(b, ed, K(rt::Kind::Rule) + "\n", 2);
    canvas.setOrientation(Orientation::Landscape);
    canvas.clear();
    ed.draw(canvas, 20, 40, false);
    auto isInk = [&](int x, int y) {
      const uint8_t byte = fb[static_cast<size_t>(y) * Canvas::kPanelStride + (x >> 3)];
      return (byte & static_cast<uint8_t>(0x80u >> (x & 7))) == 0;
    };
    int ruleRows = 0;
    const int adv = ed.lineAdvance();
    for (int y = 40; y < 40 + adv; ++y) {
      bool full = true;
      for (int x = 20; x < 20 + 420; ++x) {
        if (!isInk(x, y)) {
          full = false;
          break;
        }
      }
      if (full) ++ruleRows;
      CHECK(!isInk(19, y));
      CHECK(!isInk(440, y));
    }
    CHECK(ruleRows == 2);
  }

  // XXL body size (index 5 = 46 px): H1 (64 px), H2 (54 px), body (46 px), and inline code (monoFace(5)).
  {
    Editor xxlEd(b);
    xxlEd.setLiveLayout(5, 420, 360);
    setText(b, xxlEd, K(rt::Kind::Heading1) + "H1\n" + K(rt::Kind::Heading2) + "H2\nBody " + S(kC) + "code", 0);
    rt::Parser p(b);
    p.setSize(5);
    const rt::Block b0 = p.parseBlock(0);
    const size_t h2Start = b0.lineEnd + 1;
    const rt::Block b1 = p.parseBlock(h2Start);
    const rt::Block b2 = p.parseBlock(b1.lineEnd + 1);
    CHECK(b0.sizeIdx == 7 && p.fontFor(b0, 0).px == 64);
    CHECK(b1.sizeIdx == 6 && p.fontFor(b1, 0).px == 54);
    CHECK(b2.sizeIdx == 5 && p.fontFor(b2, 0).px == 46);
    CHECK(&p.fontFor(b2, kC) == &monoFace(5) && monoFace(5).px > monoFace(4).px);
    canvas.setOrientation(Orientation::Landscape);
    canvas.clear();
    xxlEd.draw(canvas, 20, 40, false);
    CHECK(xxlEd.font()->px == 46);
    checkFormatInvariants(xxlEd, b);
  }

  // Live @today ("MMM DD, YYYY") and @time ("HH:MM AM/PM") expansion and timezone formatting.
  {
    struct ClockState {
      bool valid = true;
      time_t epoch = 1796533860;  // 2026-12-06 05:11:00 UTC -> PST: Dec 05, 2026 / 09:11 PM
    } cs;
    auto provider = [](bool wantTime, void* ctx) -> std::string {
      const auto* st = static_cast<const ClockState*>(ctx);
      if (!st->valid) return {};
      struct tm tm {};
      localtime_r(&st->epoch, &tm);
      static const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
      char buf[32];
      if (wantTime) {
        const int hour12 = tm.tm_hour % 12 == 0 ? 12 : tm.tm_hour % 12;
        snprintf(buf, sizeof(buf), "%02d:%02d %s", hour12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
      } else {
        snprintf(buf, sizeof(buf), "%s %02d, %04d", kMonths[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
      }
      return buf;
    };

    const char* oldTzEnv = std::getenv("TZ");
    std::string savedTz = oldTzEnv ? oldTzEnv : "";
    const bool hadTz = oldTzEnv != nullptr;
    setenv("TZ", "PST8PDT,M3.2.0,M11.1.0", 1);
    tzset();

    Editor clkEd(b);
    clkEd.setLiveLayout(2, 420, 300);
    clkEd.setClockProvider(provider, &cs);
    auto typeClk = [&](const char* s) {
      for (const char* p = s; *p; ++p) CHECK(clkEd.type(p, 1));
    };

    // Basic PST expansion, case-insensitive, punctuation, headings, lists, and Undo/Redo.
    setText(b, clkEd, "", 0);
    typeClk("@today at @time");
    CHECK(contents(b) == "Dec 05, 2026 at 09:11 PM");
    checkFormatInvariants(clkEd, b);
    CHECK(clkEd.undo());
    CHECK(contents(b) == "Dec 05, 2026 at @tim");
    CHECK(clkEd.redo());
    CHECK(contents(b) == "Dec 05, 2026 at 09:11 PM");

    setText(b, clkEd, "", 0);
    typeClk("@Today (@TIME) @today:");
    CHECK(contents(b) == "Dec 05, 2026 (09:11 PM) Dec 05, 2026:");

    setText(b, clkEd, "", 0);
    typeClk("# @today\n- @time");
    CHECK(contents(b) == K(rt::Kind::Heading1) + "Dec 05, 2026\n" + K(rt::Kind::Bullet) + "09:11 PM");
    checkFormatInvariants(clkEd, b);

    // Works with active Cmd+B style and inside **@today** inline Markdown.
    setText(b, clkEd, "", 0);
    CHECK(clkEd.toggleStyle(kB));
    typeClk("@today");
    CHECK(contents(b) == S(kB) + "Dec 05, 2026");
    CHECK(clkEd.typingFormat().bold);
    checkFormatInvariants(clkEd, b);

    setText(b, clkEd, "", 0);
    typeClk("**@today**");
    CHECK(contents(b) == S(kB) + "Dec 05, 2026");
    CHECK(!clkEd.typingFormat().bold);
    checkFormatInvariants(clkEd, b);

    // Mid-line replacement preserves trailing style.
    setText(b, clkEd, "Date: @to" + S(kB) + "da here", 12);
    CHECK(clkEd.type("y", 1));
    CHECK(contents(b) == "Date: Dec 05, 2026" + S(kB) + " here");
    checkFormatInvariants(clkEd, b);

    // Non-triggers stay literal: emails, underscores, escaped \@, inline code backticks, @@today.
    setText(b, clkEd, "", 0);
    typeClk("alice@today.com foo_bar@time \\@today `@today` `@time` @@today");
    CHECK(contents(b) == "alice@today.com foo_bar@time \\@today " + S(kC) + "@today" + S(0) + " " + S(kC) + "@time" +
                             S(0) + " @@today");
    checkFormatInvariants(clkEd, b);

    // Unset clock leaves @today and @time literal.
    cs.valid = false;
    setText(b, clkEd, "", 0);
    typeClk("@today @time");
    CHECK(contents(b) == "@today @time");

    // Switching timezone updates the output for the exact same UTC epoch.
    cs.valid = true;
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();
    setText(b, clkEd, "", 0);
    typeClk("@today @time");
    CHECK(contents(b) == "Dec 06, 2026 12:11 AM");

    setenv("TZ", "UTC0", 1);
    tzset();
    setText(b, clkEd, "", 0);
    typeClk("@today @time");
    CHECK(contents(b) == "Dec 06, 2026 05:11 AM");

    // Near-full buffer capacity refuses expansion rather than truncating.
    {
      TextBuffer tight;
      CHECK(tight.allocate(8));
      Editor tightEd(tight);
      tightEd.setLiveLayout(2, 420, 300);
      tightEd.setClockProvider(provider, &cs);
      setText(tight, tightEd, "@toda", 5);
      CHECK(tightEd.type("y", 1));
      CHECK(contents(tight) == "@today");
    }

    if (hadTz) {
      setenv("TZ", savedTz.c_str(), 1);
    } else {
      unsetenv("TZ");
    }
    tzset();
  }

  // A style chosen before typing writes nothing until a character is typed.
  setText(b, ed, "", 0);
  typeStr("a ");
  CHECK(ed.toggleStyle(kB));
  CHECK(ed.toggleStyle(kU));
  CHECK(!ed.toggleStyle(16));
  CHECK(contents(b) == "a ");
  CHECK(ed.typingFormat().bold && ed.typingFormat().underline && !ed.typingFormat().italic);
  typeStr("next w");
  CHECK(contents(b) == "a " + S(kB | kU) + "next w");
  CHECK(ed.typingFormat().bold && ed.typingFormat().underline);
  // Turning bold off: underline carries on.
  CHECK(ed.toggleStyle(kB));
  CHECK(!ed.typingFormat().bold && ed.typingFormat().underline);
  typeStr("x");
  CHECK(contents(b) == "a " + S(kB | kU) + "next w" + S(kU) + "x");
  CHECK(ed.toggleStyle(kU));
  typeStr("!");
  CHECK(contents(b) == "a " + S(kB | kU) + "next w" + S(kU) + "x" + S(0) + "!");
  // Asked for and taken back: nothing is written.
  CHECK(ed.toggleStyle(kI));
  CHECK(ed.typingFormat().italic);
  CHECK(ed.toggleStyle(kI));
  CHECK(!ed.typingFormat().italic);
  typeStr("z");
  CHECK(contents(b) == "a " + S(kB | kU) + "next w" + S(kU) + "x" + S(0) + "!z");
  CHECK(ed.wordCount() == 3);  // "a", "next", "wx!z"
  checkFormatInvariants(ed, b);

  // Left and right step over one character that shows at a time, whatever codes lie between.
  {
    const size_t shown = visible(contents(b)).size();
    size_t steps = 0;
    while (ed.cursor() > 0) {
      const size_t at = ed.cursor();
      ed.left();
      checkFormatInvariants(ed, b);
      if (ed.cursor() == at) break;
      ++steps;
    }
    CHECK(steps == shown);
    steps = 0;
    for (;;) {
      const size_t at = ed.cursor();
      ed.right();
      checkFormatInvariants(ed, b);
      if (ed.cursor() == at) break;
      ++steps;
    }
    CHECK(steps == shown);
    // Typing in the middle of styled text takes that style.
    ed.left();
    ed.left();
    ed.left();
    ed.left();  // after "next w", which is bold and underlined
    CHECK(ed.typingFormat().bold && ed.typingFormat().underline);
  }

  // Bold on a selection, and off again.
  setText(b, ed, "hello world", 6);
  for (int k = 0; k < 5; ++k) ed.right(true);
  CHECK(!ed.selectionFormat().bold);
  CHECK(ed.toggleStyle(kB));
  CHECK(contents(b) == "hello " + S(kB) + "world");
  CHECK(ed.hasSelection() && ed.selectionFormat().bold);
  CHECK(ed.selectedText() == S(kB) + "world");
  const std::string copied = ed.selectedText();
  CHECK(ed.toggleStyle(kB));
  CHECK(contents(b) == "hello world");
  CHECK(ed.hasSelection() && visible(ed.selectedText()) == "world");
  // Partly bold already: the whole selection becomes bold; then all of it plain.
  CHECK(ed.toggleStyle(kB));
  ed.reset(3);
  for (int k = 0; k < 6; ++k) ed.right(true);  // "lo wor"
  CHECK(visible(ed.selectedText()) == "lo wor");
  CHECK(!ed.selectionFormat().bold);
  CHECK(ed.toggleStyle(kB));
  CHECK(contents(b) == "hel" + S(kB) + "lo world");
  CHECK(ed.selectionFormat().bold);
  CHECK(ed.toggleStyle(kB));
  CHECK(contents(b) == "hello wor" + S(kB) + "ld");
  // Italic over text that is partly bold keeps the bold.
  CHECK(ed.toggleStyle(kI));
  ed.selectAll();
  CHECK(ed.toggleStyle(kI));  // not all italic yet: all of it becomes italic
  CHECK(contents(b) == S(kI) + "hello wor" + S(kB | kI) + "ld");
  CHECK(ed.selectionFormat().italic && !ed.selectionFormat().bold);

  // Pasting what was copied brings its style, and what follows keeps its own.
  setText(b, ed, "x", 0);
  CHECK(ed.paste(copied.data(), copied.size()));
  CHECK(contents(b) == S(kB) + "world" + S(0) + "x");
  checkFormatInvariants(ed, b);
  // Deleting styled text leaves no codes behind.
  ed.reset(0);
  for (int k = 0; k < 5; ++k) ed.right(true);
  CHECK(ed.backspace());
  CHECK(contents(b) == "x");

  // Headings and lists are the kind of a paragraph.
  setText(b, ed, "one\ntwo\nthree", 5);
  CHECK(!ed.toggleHeading(0) && !ed.toggleHeading(4));
  CHECK(ed.toggleHeading(2));
  CHECK(contents(b) == "one\n" + K(rt::Kind::Heading2) + "two\nthree");
  checkFormatInvariants(ed, b);
  CHECK(ed.toggleHeading(1));
  CHECK(contents(b) == "one\n" + K(rt::Kind::Heading1) + "two\nthree");
  CHECK(ed.toggleHeading(1));
  CHECK(contents(b) == "one\ntwo\nthree");
  ed.reset(5);
  ed.down(true);  // into "three"
  CHECK(ed.toggleList(false));
  CHECK(contents(b) == "one\n" + K(rt::Kind::Bullet) + "two\n" + K(rt::Kind::Bullet) + "three");
  CHECK(ed.toggleList(true));
  CHECK(contents(b) == "one\n" + K(rt::Kind::Numbered) + "two\n" + K(rt::Kind::Numbered) + "three");
  {
    rt::Parser p(b);
    CHECK(p.parseBlock(0).number == 0);
    CHECK(p.parseBlock(4).number == 1);
    CHECK(p.parseBlock(9).number == 2);
    CHECK(p.parseBlock(9).indent > 0);
  }
  CHECK(ed.toggleList(true));
  CHECK(contents(b) == "one\ntwo\nthree");

  // Enter in a list starts the next item; on an empty item it ends the list.
  setText(b, ed, K(rt::Kind::Bullet) + "item", 5);
  typeStr("\n");
  CHECK(contents(b) == K(rt::Kind::Bullet) + "item\n" + K(rt::Kind::Bullet));
  checkFormatInvariants(ed, b);
  typeStr("\n");
  CHECK(contents(b) == K(rt::Kind::Bullet) + "item\n");
  typeStr("x");
  CHECK(contents(b) == K(rt::Kind::Bullet) + "item\nx");
  // Enter in the middle of bold text: both halves stay bold.
  setText(b, ed, "a" + S(kB) + "bcd", 3);
  typeStr("\n");
  CHECK(contents(b) == "a" + S(kB) + "b\n" + S(kB) + "cd");
  // Enter at the end of bold text: the new paragraph carries on bold.
  setText(b, ed, S(kB) + "ab", 3);
  typeStr("\n");
  CHECK(ed.typingFormat().bold);
  typeStr("c");
  CHECK(contents(b) == S(kB) + "ab\n" + S(kB) + "c");
  // Enter at the end of a heading: a plain paragraph follows.
  setText(b, ed, K(rt::Kind::Heading1) + "Title", 6);
  typeStr("\n");
  typeStr("t");
  CHECK(contents(b) == K(rt::Kind::Heading1) + "Title\nt");

  // Backspace at the start of a heading or list item makes it a plain paragraph;
  // at the start of a plain one it joins the paragraph above, each part keeping its style.
  setText(b, ed, K(rt::Kind::Heading1) + "Title", 0);
  CHECK(ed.cursor() == 1);
  CHECK(ed.backspace());
  CHECK(contents(b) == "Title");
  CHECK(!ed.backspace());
  setText(b, ed, "a" + S(kB) + "b\ncd", 4);
  CHECK(ed.backspace());
  CHECK(contents(b) == "a" + S(kB) + "b" + S(0) + "cd");
  setText(b, ed, "ab\n" + S(kB) + "cd", 3);
  CHECK(ed.cursor() == 4);
  CHECK(ed.backspace());
  CHECK(contents(b) == "ab" + S(kB) + "cd");
  // Delete at the end of a paragraph joins the next one, whose kind goes.
  setText(b, ed, "ab\n" + K(rt::Kind::Bullet) + "cd", 2);
  CHECK(ed.del());
  CHECK(contents(b) == "abcd");
  CHECK(ed.cursor() == 2);
  // Deleting a selection across styles leaves the text after it as it was.
  setText(b, ed, "a" + S(kB) + "bc" + S(kI) + "de", 1);
  ed.right(true);
  ed.right(true);
  ed.right(true);  // "bcd"
  CHECK(ed.del());
  CHECK(contents(b) == "a" + S(kI) + "e");

  // Laid out and drawn in every kind, at every caret position.
  setText(b, ed,
          K(rt::Kind::Heading1) + "Big " + S(kI) + "title\n" + K(rt::Kind::Heading2) + "Sub\n" + K(rt::Kind::Heading3) +
              "Third\n" + K(rt::Kind::Bullet) + "a bullet that is long enough to wrap onto the next line of the page\n" +
              K(rt::Kind::Numbered) + "first " + S(kB | kU) + "bold\n" + K(rt::Kind::Numbered) + "\n\nplain",
          0);
  for (;;) {
    canvas.clear();
    ed.draw(canvas, 14, 40);
    checkFormatInvariants(ed, b);
    const size_t at = ed.cursor();
    ed.right();
    if (ed.cursor() == at) break;
  }
  for (int k = 0; k < 12; ++k) {
    ed.up(k % 2 == 0);
    canvas.clear();
    ed.draw(canvas, 14, 40);
    checkFormatInvariants(ed, b);
  }
}

// Random formatting and editing: the invariants hold, the commands that only
// format never change the text that shows, and nothing trips the sanitizers.
// Moving by a word must always get somewhere, formatting or not, and stop once
// at each word.
static void testWordMoves() {
  const char* texts[] = {
      "one two three four",
      "one \x11two\x10 three \x12" "four\x10 five",
      "\x01Title here\nplain \x11" "bold\x10\n\x04item one\n\x04item two\n\nlast \x14" "word\x10",
      "one \x11two three\x10 four",
      "half\x11" "bold\x10 next",
      "\x11" "all bold text\x10",
  };
  for (const char* t : texts) {
    TextBuffer b;
    CHECK(b.allocate(4096));
    CHECK(b.insert(0, t, std::strlen(t)));
    const std::string plain = visible(t);
    size_t words = 0;
    for (size_t i = 0; i < plain.size(); ++i) {
      const bool w = std::isalnum(static_cast<unsigned char>(plain[i])) != 0;
      const bool prev = i > 0 && std::isalnum(static_cast<unsigned char>(plain[i - 1])) != 0;
      if (w && !prev) ++words;
    }
    Editor ed(b);
    ed.setLiveLayout(2, 420, 600);
    ed.docEnd();
    const size_t end = ed.cursor();  // where the cursor rests at the end (before any closing code)
    ed.reset(0);
    // Forward: one stop at the start of each word after the first, then the end.
    size_t stops = 0;
    for (size_t guard = 0; guard < 100; ++guard) {
      const size_t before = ed.cursor();
      ed.wordRight();
      if (ed.cursor() == before) break;
      CHECK(ed.cursor() > before);
      ++stops;
    }
    CHECK(ed.cursor() == end);
    CHECK(stops == words);
    // And back: one stop at the start of each word.
    stops = 0;
    for (size_t guard = 0; guard < 100; ++guard) {
      const size_t before = ed.cursor();
      ed.wordLeft();
      if (ed.cursor() == before) break;
      CHECK(ed.cursor() < before);
      ++stops;
    }
    CHECK(stops == words);
    // Selecting by words reaches the end too.
    for (size_t guard = 0; guard < 100; ++guard) ed.wordRight(true);
    CHECK(ed.selEnd() == end);
  }
}

static void testUndo() {
  TextBuffer b;
  CHECK(b.allocate(4096));
  Editor ed(b);
  ed.setLiveLayout(2, 420, 300);
  ed.reset(0);
  auto typeStr = [&](const char* s) {
    for (const char* p = s; *p; ++p) CHECK(ed.type(p, 1));
  };
  CHECK(!ed.undo());
  CHECK(!ed.redo());

  // Typing is undone a word (and the spaces after it) at a time.
  typeStr("one two  three");
  CHECK(ed.undo());
  CHECK(contents(b) == "one two  ");
  CHECK(ed.cursor() == 9);
  CHECK(ed.undo());
  CHECK(contents(b) == "one ");
  CHECK(ed.undo());
  CHECK(contents(b) == "");
  CHECK(!ed.undo());
  CHECK(ed.redo());
  CHECK(ed.redo());
  CHECK(contents(b) == "one two  ");
  CHECK(ed.cursor() == 9);
  CHECK(ed.redo());
  CHECK(contents(b) == "one two  three");
  CHECK(!ed.redo());

  // A new edit after an undo drops the redo.
  CHECK(ed.undo());
  typeStr("four");
  CHECK(contents(b) == "one two  four");
  CHECK(!ed.redo());

  // A run of Backspace is one step, and comes back whole.
  for (int i = 0; i < 6; ++i) CHECK(ed.backspace());
  CHECK(contents(b) == "one two");
  CHECK(ed.undo());
  CHECK(contents(b) == "one two  four");
  CHECK(ed.cursor() == 13);

  // Moving the cursor ends a run of typing.
  typeStr("x");
  ed.left();
  ed.right();
  typeStr("y");
  CHECK(ed.undo());
  CHECK(contents(b) == "one two  fourx");
  CHECK(ed.undo());
  CHECK(contents(b) == "one two  four");

  // Formatting, a heading and typing over a selection each undo in one step.
  const std::string plain = contents(b);
  ed.docStart();
  for (int i = 0; i < 3; ++i) ed.right(true);
  CHECK(ed.toggleStyle(rt::kBold));
  CHECK(contents(b) != plain);
  const std::string bold = contents(b);
  CHECK(ed.undo());
  CHECK(contents(b) == plain);
  CHECK(ed.redo());
  CHECK(contents(b) == bold);
  CHECK(ed.undo());
  CHECK(ed.toggleHeading(1));
  CHECK(ed.undo());
  CHECK(contents(b) == plain);
  ed.selectAll();
  typeStr("Z");
  CHECK(visible(contents(b)) == "Z");
  CHECK(ed.undo());
  CHECK(contents(b) == plain);

  // Enter, a list continuing, and paste.
  ed.docEnd();
  CHECK(ed.toggleList(false));
  const std::string list = contents(b);
  CHECK(ed.type("\n", 1));
  typeStr("item");
  CHECK(ed.undo());
  CHECK(ed.undo());
  CHECK(contents(b) == list);
  CHECK(ed.paste("pasted text", 11));
  CHECK(ed.undo());
  CHECK(contents(b) == list);

  // Undoing everything gives back the empty note; redoing everything, the text.
  typeStr(" end");  // a new edit, so nothing undone earlier is still waiting to be redone
  const std::string full = contents(b);
  int steps = 0;
  while (ed.undo()) ++steps;
  CHECK(contents(b) == "");
  CHECK(steps > 0);
  while (ed.redo()) --steps;
  CHECK(steps == 0);
  CHECK(contents(b) == full);

  // The history is bounded: old steps go, and an edit too large to keep clears it.
  ed.reset(0);
  CHECK(!ed.canUndo());
  ed.setUndoLimit(400);
  ed.selectAll();
  ed.del();
  ed.clearUndo();
  for (int i = 0; i < 40; ++i) {
    typeStr("word");
    CHECK(ed.type("\n", 1));
  }
  int kept = 0;
  while (ed.undo()) ++kept;
  CHECK(kept > 0 && kept < 80);
  CHECK(!contents(b).empty());  // the oldest steps were dropped, so not everything came back out
  while (ed.redo()) {
  }
  ed.setUndoLimit(100);
  ed.selectAll();
  CHECK(ed.del());  // more than the limit can hold
  CHECK(!ed.canUndo());
  CHECK(contents(b).empty());
}

// Random edits, then undo all the way and redo all the way: the text must come
// back exactly both times.
static void testUndoFuzz(uint32_t seed) {
  TextBuffer b;
  CHECK(b.allocate(8192));
  Editor ed(b);
  ed.setLiveLayout(1, 300, 200);
  ed.reset(0);
  ed.setUndoLimit(1 << 20);
  uint32_t rng = seed * 2654435761u + 1;
  auto next = [&]() {
    rng = rng * 1664525u + 1013904223u;
    return rng >> 8;
  };
  std::vector<std::string> states;
  states.push_back(contents(b));
  for (int i = 0; i < 400; ++i) {
    const std::string before = contents(b);
    const uint32_t op = next() % 20;
    const bool sel = next() % 5 == 0;
    switch (op) {
      case 0: ed.backspace(); break;
      case 1: ed.del(); break;
      case 2: ed.deleteWordBack(); break;
      case 3: ed.toggleStyle(static_cast<uint8_t>(1u << (next() % 3))); break;
      case 4: ed.toggleHeading(1 + static_cast<int>(next() % 3)); break;
      case 5: ed.toggleList(next() % 2 == 0); break;
      case 6: ed.type("\n", 1); break;
      case 7: {
        const std::string clip = "a \x11pasted\x10 bit\nmore";
        ed.paste(clip.data(), clip.size());
        break;
      }
      case 8: ed.left(sel); break;
      case 9: ed.right(sel); break;
      case 10: ed.wordLeft(sel); break;
      case 11: ed.up(sel); break;
      case 12: ed.down(sel); break;
      default: {
        const char ch = "abc de fg "[next() % 10];
        ed.type(&ch, 1);
        break;
      }
    }
    // Every change to the text must be recorded: undo straight after gives it back.
    if (contents(b) != before && next() % 4 == 0) {
      const std::string after = contents(b);
      CHECK(ed.undo());
      CHECK(ed.redo());
      CHECK(contents(b) == after);
    }
  }
  const std::string full = contents(b);
  int steps = 0;
  while (ed.undo()) ++steps;
  CHECK(contents(b).empty());
  while (ed.redo()) --steps;
  CHECK(steps == 0);
  CHECK(contents(b) == full);
}

static void testFormattingFuzz(uint32_t seed) {
  std::mt19937 rng(seed);
  TextBuffer b;
  CHECK(b.allocate(2000));
  Editor ed(b);
  ed.setLiveLayout(1 + static_cast<int>(seed % 3), 452, 500);
  ed.reset(0);
  std::vector<uint8_t> fb(Canvas::kBufferBytes);
  Canvas canvas(fb.data());
  std::string clip;
  static const char* pieces[] = {"a", "b", " ", " ", "\n", "word", "the ", "\xC3\xA9", "*", "#", "W", ".", "-", ">", "`", "1"};
  for (int step = 0; step < 4000; ++step) {
    const int op = static_cast<int>(rng() % 26);
    const std::string before = visible(contents(b));
    bool formatOnly = false;
    if (op < 8) {
      const char* p = pieces[rng() % (sizeof(pieces) / sizeof(pieces[0]))];
      if (b.size() + 8 < 2000) ed.type(p, strlen(p));
    } else if (op < 10) {
      ed.backspace();
    } else if (op == 10) {
      ed.del();
    } else if (op == 11) {
      ed.deleteWordBack();
    } else if (op < 16) {
      const bool sel = rng() % 3 == 0;
      switch (rng() % 8) {
        case 0: ed.left(sel); break;
        case 1: ed.right(sel); break;
        case 2: ed.up(sel); break;
        case 3: ed.down(sel); break;
        case 4: ed.wordLeft(sel); break;
        case 5: ed.wordRight(sel); break;
        case 6: ed.lineStart(sel); break;
        default: ed.lineEnd(sel); break;
      }
    } else if (op < 19) {
      formatOnly = ed.hasSelection();  // without a selection it only sets what is typed next
      ed.toggleStyle(static_cast<uint8_t>(1u << (rng() % 3)));
      if (!formatOnly) CHECK(visible(contents(b)) == before);
    } else if (op == 19) {
      formatOnly = true;
      if (b.size() + 64 < 2000) ed.toggleHeading(1 + static_cast<int>(rng() % 3));
    } else if (op == 20) {
      formatOnly = true;
      if (b.size() + 64 < 2000) ed.toggleList(rng() % 2);
    } else if (op == 21) {
      if (ed.hasSelection()) clip = ed.selectedText();
    } else if (op == 22) {
      if (!clip.empty() && b.size() + clip.size() + 8 < 2000) ed.paste(clip.data(), clip.size());
    } else if (op == 23) {
      if (rng() % 4 == 0) ed.selectAll();
    } else if (op == 24) {
      ed.tap(static_cast<int>(rng() % 452), static_cast<int>(rng() % 500));
    } else {
      canvas.setOrientation(static_cast<Orientation>(rng() % 4));
      ed.draw(canvas, 14, 40);
    }
    if (formatOnly) CHECK(visible(contents(b)) == before);
    checkFormatInvariants(ed, b);
    if (step % 41 == 0) ed.draw(canvas, 14, 40);
  }
}

// ---------------------------------------------------------------------------
// Rich Text files.

static void appendSink(void* ctx, const char* data, size_t len) { static_cast<std::string*>(ctx)->append(data, len); }

static std::string toRtf(const std::string& text) {
  TextBuffer b;
  CHECK(b.allocate(text.size() + 16));
  if (!text.empty()) CHECK(b.insert(0, text.data(), text.size()));
  std::string out;
  rtf::write(b, appendSink, &out);
  return out;
}

static std::string fromRtf(const std::string& doc, size_t chunk = 0, bool* sawRtf = nullptr) {
  std::string out;
  rtf::Reader r(appendSink, &out);
  if (chunk == 0) {
    r.feed(doc.data(), doc.size());
  } else {
    for (size_t i = 0; i < doc.size(); i += chunk) r.feed(doc.data() + i, std::min(chunk, doc.size() - i));
  }
  r.finish();
  if (sawRtf) *sawRtf = r.sawRtf();
  return out;
}

static void testRtf() {
  // A note with everything in it comes back exactly.
  const std::string note = K(rt::Kind::Heading1) + "Title with " + S(kI) + "italic\n" + K(rt::Kind::Heading2) + "Sub\n" +
                           K(rt::Kind::Heading3) + "Third\n" + K(rt::Kind::Quote) + "quoted " + S(kC) + "code" + S(0) +
                           " end\n" + K(rt::Kind::Rule) + "\n" + "plain " + S(kB) + "bold" + S(kB | kI | kU) + " all" +
                           S(0) + " none \\ { } \t tab\n" + "\n" + K(rt::Kind::Bullet) + "one\n" + K(rt::Kind::Bullet) +
                           S(kU) + "two\n" + K(rt::Kind::Bullet) + "\n" + K(rt::Kind::Numbered) + "first\n" +
                           K(rt::Kind::Numbered) + "second\n" + "caf\xC3\xA9 \xE2\x80\x94 \xF0\x9F\x98\x80 1. not a list\n" +
                           K(rt::Kind::Numbered) + "again";
  const std::string doc = toRtf(note);
  CHECK(doc.rfind("{\\rtf1", 0) == 0);
  CHECK(doc.find("\\pard\\s1") != std::string::npos);
  CHECK(doc.find("\\pard\\s6") != std::string::npos);
  CHECK(doc.find("\\pard\\s7") != std::string::npos);
  CHECK(doc.find("\\f1 code\\f0 ") != std::string::npos);
  CHECK(doc.find("{\\bullet\\tab one}") != std::string::npos);
  CHECK(doc.find("{1.\\tab first}") != std::string::npos);
  CHECK(doc.find("{2.\\tab second}") != std::string::npos);
  CHECK(doc.find("{1.\\tab again}") != std::string::npos);  // a new list starts at 1
  CHECK(doc.find("\\b bold") != std::string::npos);
  CHECK(doc.find("\\u233?") != std::string::npos);
  CHECK(doc.find("\\u8212?") != std::string::npos);
  CHECK(doc.find("\\\\ \\{ \\} \\tab ") != std::string::npos);
  for (char c : doc) CHECK(static_cast<unsigned char>(c) < 0x80);  // plain ASCII, as RTF is
  bool saw = false;
  CHECK(fromRtf(doc, 0, &saw) == note);
  CHECK(saw);
  CHECK(fromRtf(doc, 1) == note);
  CHECK(fromRtf(doc, 7) == note);

  // Edge cases: empty, a single line break, a trailing empty list item.
  for (const std::string& s : {std::string(), std::string("\n"), std::string("a\n"), K(rt::Kind::Bullet),
                               "x\n" + K(rt::Kind::Numbered), K(rt::Kind::Rule), std::string("\n\n\n"), S(kB) + "b"}) {
    CHECK(fromRtf(toRtf(s)) == s);
    CHECK(fromRtf(toRtf(s), 3) == s);
  }

  // Rich Text from another program keeps its text and styles.
  const std::string foreign =
      "{\\rtf1\\ansi\\ansicpg1252{\\fonttbl{\\f0\\froman Times;}}{\\colortbl;\\red0\\green0\\blue0;}{\\*\\generator Other 1.0;}"
      "\\f0\\fs24 Hello {\\b bold} and {\\i it}\\par\r\n\\pard\\s4 Second \\'e9 \\u8212- {\\ul under\\ulnone  not}\\line last \\{x\\}}";
  CHECK(fromRtf(foreign) == "Hello " + S(kB) + "bold" + S(0) + " and " + S(kI) + "it\nSecond \xC3\xA9 \xE2\x80\x94 " + S(kU) +
                                "under" + S(0) + " not\nlast {x}");
  CHECK(fromRtf(foreign, 5) == fromRtf(foreign));
  bool sawPlain = true;
  fromRtf("just some text, not a document", 0, &sawPlain);
  CHECK(!sawPlain);

  // Random notes round-trip.
  std::mt19937 rng(7);
  static const char* words[] = {"a", "word", " ", " ", "caf\xC3\xA9", "\\", "{", "}", "\t", "1.", "\xE2\x80\x9C", "x y"};
  for (int doc_i = 0; doc_i < 300; ++doc_i) {
    std::string s;
    const int paras = 1 + static_cast<int>(rng() % 6);
    for (int p = 0; p < paras; ++p) {
      if (p) s += '\n';
      const int kind = rng() % 3 == 0 ? 1 + static_cast<int>(rng() % 7) : 0;
      if (kind) s += static_cast<char>(kind);
      uint8_t style = 0;
      const int runs = static_cast<int>(rng() % 5);
      for (int r = 0; r < runs; ++r) {
        uint8_t next = static_cast<uint8_t>(rng() % 16);
        if (kind >= 1 && kind <= 3) next = static_cast<uint8_t>(next & ~kB);  // a heading is bold as a whole
        if (next != style) {
          s += rt::styleCode(next);
          style = next;
        }
        s += words[rng() % (sizeof(words) / sizeof(words[0]))];
      }
    }
    const std::string rt1 = fromRtf(toRtf(s), 1 + rng() % 9);
    if (rt1 != s) {
      CHECK(rt1 == s);
      break;
    }
  }
}

static void testImportMarkdown() {
  const std::string md =
      "# Title\n## **Sub** *it*\r\n### Third\n#### Four\n> quote *em*\n---\n- item **b**\n* star item\n1. first\n2) second\n"
      "plain *it* and **bold** and <u>under</u> and ***both***\n<u>**next w**x</u>!\n2 * 3 * 4 and a_b_c\n"
      "\\*literal\\* and `code` and [link](url)\n  indented stays\n\x01\x11 stray controls\n";
  const std::string want = K(rt::Kind::Heading1) + "Title\n" + K(rt::Kind::Heading2) + "Sub " + S(kI) + "it\n" + K(rt::Kind::Heading3) +
                           "Third\n#### Four\n" + K(rt::Kind::Quote) + "quote " + S(kI) + "em\n" + K(rt::Kind::Rule) +
                           "\n" + K(rt::Kind::Bullet) + "item " + S(kB) + "b\n" + K(rt::Kind::Bullet) + "star item\n" +
                           K(rt::Kind::Numbered) + "first\n" + K(rt::Kind::Numbered) + "second\n" + "plain " + S(kI) + "it" +
                           S(0) + " and " + S(kB) + "bold" + S(0) + " and " + S(kU) + "under" + S(0) + " and " + S(kB | kI) +
                           "both\n" + S(kB | kU) + "next w" + S(kU) + "x" + S(0) + "!\n" + "2 * 3 * 4 and a_b_c\n*literal* and " +
                           S(kC) + "code" + S(0) + " and [link](url)\n  indented stays\n stray controls\n";
  TextBuffer b;
  CHECK(b.allocate(md.size()));
  CHECK(b.insert(0, md.data(), md.size()));
  importMarkdown(b);
  CHECK(contents(b) == want);
  CHECK(b.size() <= md.size());
  // What it gives is a note the Rich Text writer and reader agree on.
  CHECK(fromRtf(toRtf(want)) == want);
  // Plain text passes through untouched, whatever its size.
  b.clear();
  importMarkdown(b);
  CHECK(b.empty());
  const std::string plain = "no marks here\n\njust lines";
  CHECK(b.insert(0, plain.data(), plain.size()));
  importMarkdown(b);
  CHECK(contents(b) == plain);

  // writeMarkdown / exportMarkdown: round-trips rich-text formatting back to
  // standard Markdown, and passes plain/raw Markdown text through verbatim.
  const std::string canonical =
      "# Title\n## Sub *it*\n### Third\n> quote *em*\n---\n- item **b**\n1. first\n2. second\n"
      "plain *it* and **bold** and <u>under</u> and ***both*** and `code`\n";
  TextBuffer rtBuf;
  CHECK(rtBuf.allocate(canonical.size() + 128));
  CHECK(rtBuf.insert(0, canonical.data(), canonical.size()));
  importMarkdown(rtBuf);
  const std::string internal = contents(rtBuf);
  CHECK(exportMarkdown(rtBuf));
  CHECK(contents(rtBuf) == canonical);
  // Importing again yields the exact same internal rich-text representation.
  importMarkdown(rtBuf);
  CHECK(contents(rtBuf) == internal);
  // Raw Markdown / source code with underscores, asterisks, dashes passes through writeMarkdown verbatim.
  const std::string rawCode = "int a_b_c = 2 * 3 - 1;\n# not converted\n- raw bullet\n";
  rtBuf.clear();
  CHECK(rtBuf.insert(0, rawCode.data(), rawCode.size()));
  std::string written;
  writeMarkdown(
      rtBuf,
      [](void* p, const char* data, size_t len) { static_cast<std::string*>(p)->append(data, len); },
      &written);
  CHECK(written == rawCode);
}

static void testSyncCardMenu() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());

  auto isBlackLogical = [&](int x, int y) {
    const int px = c.isPortrait() ? y : x;
    const int py = c.isPortrait() ? (Canvas::kPanelH - 1 - x) : y;
    const uint8_t byte = fb[static_cast<size_t>(py) * Canvas::kPanelStride + (px >> 3)];
    return (byte & static_cast<uint8_t>(0x80u >> (px & 7))) == 0;
  };

  ui::setPlainUi(true);
  ui::Menu twoRow;
  twoRow.title = "Sync / Save";
  twoRow.add("Sync now", {}, false, "Last synced: 12/03/26 10:02 PM");
  twoRow.items.back().syncCard = true;
  c.setOrientation(Orientation::Landscape);
  c.clear();
  const ui::MenuLayout twoRowLay = twoRow.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
  CHECK(twoRowLay.rows.size() == 1u);
  const int twoRowH = twoRowLay.rows[0].h;

  for (Orientation ori : {Orientation::Landscape, Orientation::Portrait}) {
    c.setOrientation(ori);
    ui::Menu menu;
    menu.title = "Sync / Save";
    menu.badge = "Google Drive";
    menu.badgeCheck = true;
    menu.add("Sync now", {}, false, "Last synced: 12/03/26 10:02 PM\nWi-Fi: HomeNet");
    menu.items.back().syncCard = true;
    menu.add("Disconnect Google Drive");
    menu.items.back().ruleAbove = true;
    menu.items.back().stippleSelect = true;

    menu.selected = 0;
    c.clear();
    const ui::MenuLayout ml0 = menu.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
    CHECK(ml0.rows.size() == 2u);
    CHECK(ml0.rows[0].h >= 56);  // taller than its 48-pixel mark
    CHECK(ml0.rows[0].h > twoRowH);
    CHECK(ml0.hitTestRow(ml0.area.x + 60, ml0.rows[0].y + ml0.rows[0].h / 2) == 0);
    CHECK(ml0.hitTestRow(ml0.area.x + 60, ml0.rows[1].y + ml0.rows[1].h / 2) == 1);

    const int boxX = ml0.area.x + 14;
    const int cardY = ml0.rows[0].y;
    for (int y = cardY + 6; y <= cardY + 14; ++y) {
      for (int x = boxX + 6; x <= boxX + 14; ++x) {
        CHECK(isBlackLogical(x, y) == (((x & 1) == 0) && ((y & 1) == 0)));
      }
    }
    for (int y = ml0.rows[1].y + 8; y <= ml0.rows[1].y + 16; ++y) {
      for (int x = boxX + 4; x <= boxX + 12; ++x) {
        CHECK(!isBlackLogical(x, y));
      }
    }

    menu.selected = 1;
    c.clear();
    const ui::MenuLayout ml1 = menu.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
    CHECK(ml1.rows.size() == 2u);
    for (int y = cardY + 6; y <= cardY + 14; ++y) {
      for (int x = boxX + 6; x <= boxX + 14; ++x) {
        CHECK(!isBlackLogical(x, y));
      }
    }
    for (int y = ml1.rows[1].y + 8; y <= ml1.rows[1].y + 16; ++y) {
      for (int x = boxX + 4; x <= boxX + 12; ++x) {
        CHECK(isBlackLogical(x, y) == (((x & 1) == 0) && ((y & 1) == 0)));
      }
    }
    const int logoX = boxX + 18;
    const int logoY = ml1.rows[0].y + (ml1.rows[0].h - 48) / 2;
    int logoInk = 0;
    for (int y = logoY; y < logoY + 48; ++y) {
      for (int x = logoX; x < logoX + 48; ++x) {
        if (isBlackLogical(x, y)) ++logoInk;
      }
    }
    CHECK(logoInk > 300);

    // The Nextcloud card draws a cloud in the same box, not the Drive mark.
    ui::Menu ncMenu;
    ncMenu.title = "Sync / Save";
    ncMenu.add("Sync now", {}, false, "Nextcloud: last synced 12/03/26 10:02 PM\nWi-Fi: HomeNet");
    ncMenu.items.back().syncCard = true;
    ncMenu.items.back().cardIcon = ui::CardIcon::Nextcloud;
    c.clear();
    const ui::MenuLayout ncLay = ncMenu.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
    CHECK(ncLay.rows.size() == 1u && ncLay.rows[0].h == ml0.rows[0].h);
    int cloudInk = 0;
    for (int y = logoY; y < logoY + 48; ++y) {
      for (int x = logoX; x < logoX + 48; ++x) {
        if (isBlackLogical(x, y)) ++cloudInk;
      }
    }
    CHECK(cloudInk > 350 && cloudInk < 1800 && cloudInk != logoInk);

    // Row 3 ("Wi-Fi: HomeNet") renders in the lower text band inside the white card.
    const int textX = boxX + 18 + 48 + 16;
    const int cardBottom = ml1.rows[0].y + ml1.rows[0].h;
    int row3Ink = 0;
    for (int y = cardBottom - 36; y <= cardBottom - 14; ++y) {
      for (int x = textX; x < ml1.area.x + ml1.area.width - 60; ++x) {
        if (isBlackLogical(x, y)) ++row3Ink;
      }
    }
    CHECK(row3Ink > 20);

    // Long SSID and middle-dot separator must stay strictly on row 3 (elided, not wrapped).
    ui::Menu longMenu;
    longMenu.title = "Sync / Save";
    longMenu.add("Sync now", {}, false,
                 "Last synced: 12/03/26 10:02 PM\nWi-Fi: Very Long Coffee Shop \xC2\xB7 Guest Wi-Fi Network Name");
    longMenu.items.back().syncCard = true;
    c.clear();
    const ui::MenuLayout longLay = longMenu.draw(c, /*reserveButtonBar=*/true, /*showBackChevron=*/true);
    CHECK(longLay.rows.size() == 1u);
    CHECK(longLay.rows[0].h == ml0.rows[0].h);
  }
  ui::setPlainUi(false);
}

static void testMenuBodyConfirm() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());

  const bool wasPlain = ui::plainUi();
  const int prevFamily = xcore::fontFamily();
  ui::setPlainUi(true);

  const Orientation orientations[] = {
      Orientation::Portrait,
      Orientation::Landscape,
      Orientation::PortraitFlipped,
      Orientation::LandscapeFlipped,
  };

  for (int fam = 0; fam < xcore::fontFamilyCount(); ++fam) {
    xcore::setFontFamily(fam);
    for (Orientation ori : orientations) {
      c.setOrientation(ori);
      for (int mode = 0; mode < 2; ++mode) {
        const bool reserveBar = (mode == 0);
        const bool showBack = (mode == 1);
        ui::Menu confirm;
        confirm.title = "Are you sure?";
        confirm.body =
            "Delete \"A very long note name up to forty chars\"?\n\n"
            "If you've already synced / saved the note to Google Drive, deleting it here only deletes it from "
            "the device, not in Google Drive.";
        confirm.add("Cancel");
        confirm.add("Yes, delete it");

        c.clear();
        const ui::MenuLayout ml = confirm.draw(c, reserveBar, showBack);
        CHECK(ml.pages == 1);
        CHECK(ml.rows.size() == 2u);
        if (ml.rows.size() == 2u) {
          CHECK(ml.rows[0].y >= ml.titleY + ml.titleH);
          CHECK(ml.rows[0].y + ml.rows[0].h <= ml.rows[1].y);
          CHECK(ml.rows[1].y + ml.rows[1].h <= ml.area.y + ml.area.height);
          CHECK(ml.hitTestRow(ml.area.x + ml.area.width / 2, ml.rows[0].y + ml.rows[0].h / 2) == 0);
          CHECK(ml.hitTestRow(ml.area.x + ml.area.width / 2, ml.rows[1].y + ml.rows[1].h / 2) == 1);
        }

        confirm.clear();
        CHECK(confirm.body.empty());
      }
    }
  }

  xcore::setFontFamily(prevFamily);
  ui::setPlainUi(wasPlain);
}


// --- Per-pixel drive budgets (DrivePlan) ---------------------------------------------

namespace {

// A panel and its controller, as the planner assumes them: two image memories,
// and a refresh that drives a pixel of the window towards its value in the new
// image for as long as the old image differs from it there. `level` is where a
// pixel's pigment is: 0 white, `full` black.
struct SimPanel {
  int stride = 0, rows = 0, full = 12;
  std::vector<uint8_t> target, planes, rowState;
  std::vector<uint8_t> oldRam, newRam;
  std::vector<int> level;
  std::vector<int> wasted;  // frames a pixel was driven while already at the end
  DrivePlanner plan;
  int scans = 0;
  int sentNew = 0;
  std::vector<int> scanFrames;

  SimPanel(int strideBytes, int rowCount, int fullFrames) : stride(strideBytes), rows(rowCount), full(fullFrames) {
    const size_t bytes = static_cast<size_t>(stride) * rows;
    target.assign(bytes, 0xFF);
    planes.assign(DrivePlanner::planeBytes(stride, rows), 0xAA);  // begin() must clear these
    rowState.assign(DrivePlanner::rowStateBytes(rows), 0xAA);
    oldRam.assign(bytes, 0xFF);
    newRam.assign(bytes, 0xFF);
    level.assign(bytes * 8, 0);
    wasted.assign(bytes * 8, 0);
    plan.begin(target.data(), planes.data(), rowState.data(), stride, rows);
  }

  static bool bit(const std::vector<uint8_t>& v, int stride, int x, int y) {
    return (v[static_cast<size_t>(y) * stride + x / 8] >> (7 - x % 8)) & 1;
  }

  // Runs one scan the way the driver does. False when nothing is left.
  bool scan(const DriveConfig& cfg) {
    DriveScan s;
    if (!plan.plan(cfg, &s)) return false;
    CHECK(s.frames >= 1 && s.frames <= cfg.maxFrames && s.frames <= DrivePlanner::kMaxFrames);
    CHECK(s.r0 >= 0 && s.r1 < rows && s.c0 >= 0 && s.c1 < stride && s.r0 <= s.r1 && s.c0 <= s.c1);
    std::vector<uint8_t> row(static_cast<size_t>(s.cols()));
    uint32_t driven = 0;
    for (int r = s.r0; r <= s.r1; ++r) {
      const size_t off = static_cast<size_t>(r) * stride + s.c0;
      if (s.sendNew) memcpy(&newRam[off], &target[off], row.size());
      plan.oldRow(r, s.c0, s.cols(), row.data());
      memcpy(&oldRam[off], row.data(), row.size());
    }
    if (s.sendNew) ++sentNew;
    for (int r = s.r0; r <= s.r1; ++r) {
      for (int x = s.c0 * 8; x < (s.c1 + 1) * 8; ++x) {
        const bool was = bit(oldRam, stride, x, r);
        const bool now = bit(newRam, stride, x, r);
        const int left = plan.framesLeft(x, r);
        // Exactly the pixels with budget left are driven, towards the target.
        CHECK((was != now) == (left > 0));
        if (was == now) continue;
        CHECK(now == bit(target, stride, x, r));
        ++driven;
        int& l = level[static_cast<size_t>(r) * stride * 8 + x];
        const int room = now ? l : full - l;  // bit 1 = white = level 0
        const int moved = s.frames < room ? s.frames : room;
        l += now ? -moved : moved;
        wasted[static_cast<size_t>(r) * stride * 8 + x] += s.frames - moved;
      }
    }
    CHECK(driven == s.pixels);
    plan.complete(s);
    ++scans;
    scanFrames.push_back(s.frames);
    return true;
  }

  // A scan that refreshes the whole panel (the driver's hold scans): the old
  // image has to be right everywhere, not only in the scan's window.
  bool scanWhole(const DriveConfig& cfg) {
    DriveScan s;
    if (!plan.plan(cfg, &s, true)) return false;
    int r0 = s.r0, r1 = s.r1, c0 = s.c0, c1 = s.c1;
    int sr0, sr1, sc0, sc1;
    if (plan.oldStale(&sr0, &sr1, &sc0, &sc1)) {
      r0 = std::min(r0, sr0);
      r1 = std::max(r1, sr1);
      c0 = std::min(c0, sc0);
      c1 = std::max(c1, sc1);
    }
    std::vector<uint8_t> row(static_cast<size_t>(c1 - c0 + 1));
    for (int r = r0; r <= r1; ++r) {
      plan.oldRow(r, c0, c1 - c0 + 1, row.data());
      memcpy(&oldRam[static_cast<size_t>(r) * stride + c0], row.data(), row.size());
    }
    plan.oldSynced();
    if (s.sendNew) {
      for (int r = s.r0; r <= s.r1; ++r) {
        const size_t off = static_cast<size_t>(r) * stride + s.c0;
        memcpy(&newRam[off], &target[off], static_cast<size_t>(s.cols()));
      }
    }
    uint32_t driven = 0;
    for (int r = 0; r < rows; ++r) {
      for (int x = 0; x < stride * 8; ++x) {
        const bool was = bit(oldRam, stride, x, r);
        const bool now = bit(newRam, stride, x, r);
        CHECK((was != now) == (plan.framesLeft(x, r) > 0));
        if (was == now) continue;
        CHECK(now == bit(target, stride, x, r));
        ++driven;
        int& l = level[static_cast<size_t>(r) * stride * 8 + x];
        const int room = now ? l : full - l;
        const int moved = s.frames < room ? s.frames : room;
        l += now ? -moved : moved;
      }
    }
    CHECK(driven == s.pixels && driven == plan.pendingPixels());
    plan.complete(s);
    ++scans;
    return true;
  }

  // A page turn by the panel's own waveform, taking over whatever is on its
  // way: it drives in full every pixel whose old and new images differ, and
  // leaves the rest alone, so those had better be where the page wants them.
  void pageTurn(const std::vector<uint8_t>& page) {
    int r0, r1, c0, c1;
    if (plan.oldStale(&r0, &r1, &c0, &c1)) {
      std::vector<uint8_t> row(static_cast<size_t>(c1 - c0 + 1));
      for (int r = r0; r <= r1; ++r) {
        plan.takeoverOldRow(r, c0, c1 - c0 + 1, page.data(), row.data());
        memcpy(&oldRam[static_cast<size_t>(r) * stride + c0], row.data(), row.size());
      }
    }
    newRam = page;
    int stranded = 0;
    for (int y = 0; y < rows; ++y) {
      for (int x = 0; x < stride * 8; ++x) {
        const int want = bit(page, stride, x, y) ? 0 : full;
        int& l = level[static_cast<size_t>(y) * stride * 8 + x];
        if (bit(oldRam, stride, x, y) != bit(newRam, stride, x, y)) {
          l = want;
        } else if (l != want) {
          ++stranded;
        }
      }
    }
    CHECK(stranded == 0);
    oldRam = page;
    plan.reset(page.data());
  }

  // What the driver does once nothing is pending.
  void syncOld() {
    int r0, r1, c0, c1;
    if (!plan.oldStale(&r0, &r1, &c0, &c1)) return;
    for (int r = r0; r <= r1; ++r) {
      const size_t off = static_cast<size_t>(r) * stride + c0;
      memcpy(&oldRam[off], &target[off], static_cast<size_t>(c1 - c0 + 1));
    }
    plan.oldSynced();
  }

  int drain(const DriveConfig& cfg) {
    int n = 0;
    while (scan(cfg)) {
      ++n;
      if (n > 10000) break;
    }
    CHECK(n <= 10000);
    syncOld();
    return n;
  }

  // Everything has arrived: both memories hold the frame, and so does the pigment.
  void checkSettled(const std::vector<uint8_t>& fb) {
    CHECK(!plan.pending());
    CHECK(target == fb);
    CHECK(oldRam == fb);
    CHECK(newRam == fb);
    int wrong = 0;
    for (int y = 0; y < rows; ++y) {
      for (int x = 0; x < stride * 8; ++x) {
        const int want = bit(fb, stride, x, y) ? 0 : full;
        if (level[static_cast<size_t>(y) * stride * 8 + x] != want) ++wrong;
      }
    }
    CHECK(wrong == 0);
  }
};

void setPixel(std::vector<uint8_t>& fb, int stride, int x, int y, bool black) {
  uint8_t& b = fb[static_cast<size_t>(y) * stride + x / 8];
  const uint8_t m = static_cast<uint8_t>(0x80u >> (x % 8));
  b = black ? static_cast<uint8_t>(b & ~m) : static_cast<uint8_t>(b | m);
}

void fillRectFb(std::vector<uint8_t>& fb, int stride, int x, int y, int w, int h, bool black) {
  for (int yy = y; yy < y + h; ++yy) {
    for (int xx = x; xx < x + w; ++xx) setPixel(fb, stride, xx, yy, black);
  }
}

}  // namespace

static void testDrivePlanner() {
  const int stride = Canvas::kPanelStride;
  const int rows = Canvas::kPanelH;
  DriveConfig cfg;  // 12 frames, first scan 4
  // A keystroke on an idle panel: a short first scan, then one that finishes.
  {
    SimPanel sim(stride, rows, cfg.frames);
    std::vector<uint8_t> fb(sim.target.size(), 0xFF);
    CHECK(!sim.plan.pending());
    DriveScan none;
    CHECK(!sim.plan.plan(cfg, &none));
    fillRectFb(fb, stride, 101, 200, 14, 22, true);
    CHECK(sim.plan.merge(fb.data(), cfg, 0, rows - 1) == 14u * 22u);
    CHECK(sim.plan.pendingPixels() == 14u * 22u);
    DriveScan s;
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.frames == 4 && s.sendNew && s.bands == 1 && s.pixels == 14u * 22u);
    CHECK(s.r0 == 200 && s.r1 == 221 && s.c0 == 12 && s.c1 == 14);
    CHECK(sim.scan(cfg));
    CHECK(sim.plan.framesLeft(101, 200) == 8 && sim.plan.framesLeft(100, 200) == 0);
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.frames == 8 && !s.sendNew);  // the new image is already in the controller
    CHECK(sim.drain(cfg) == 1);
    CHECK(sim.scans == 2 && sim.sentNew == 1);
    sim.checkSettled(fb);
    // Nothing was driven past its budget, and nothing else was driven at all.
    CHECK(std::all_of(sim.wasted.begin(), sim.wasted.end(), [](int w) { return w == 0; }));
    // The same frame again changes nothing.
    CHECK(sim.plan.merge(fb.data(), cfg, 0, rows - 1) == 0);
    CHECK(!sim.plan.pending());
  }
  // A second key while the first is on its way joins the next scan, which stays
  // short; the scan after that finishes both, the first key a little overdriven.
  {
    SimPanel sim(stride, rows, cfg.frames);
    std::vector<uint8_t> fb(sim.target.size(), 0xFF);
    fillRectFb(fb, stride, 96, 100, 10, 20, true);
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    CHECK(sim.scan(cfg));  // 4 frames: 8 left
    fillRectFb(fb, stride, 110, 100, 10, 20, true);
    sim.plan.merge(fb.data(), cfg, 100, 119);
    DriveScan s;
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.frames == 4 && s.sendNew && s.pixels == 400u);
    CHECK(sim.scan(cfg));  // first key 4 left, second 8 left
    CHECK(sim.plan.framesLeft(96, 100) == 4 && sim.plan.framesLeft(110, 100) == 8);
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.frames == 8 && !s.sendNew);  // 4 + overdrive 4
    CHECK(sim.drain(cfg) == 1);
    sim.checkSettled(fb);
    const int worst = *std::max_element(sim.wasted.begin(), sim.wasted.end());
    CHECK(worst == 4);
    // With no overdrive allowed the same takes one more scan and wastes nothing.
    SimPanel strict(stride, rows, cfg.frames);
    DriveConfig tight = cfg;
    tight.overdrive = 0;
    std::vector<uint8_t> fb2(strict.target.size(), 0xFF);
    fillRectFb(fb2, stride, 96, 100, 10, 20, true);
    strict.plan.merge(fb2.data(), tight, 0, rows - 1);
    CHECK(strict.scan(tight));
    fillRectFb(fb2, stride, 110, 100, 10, 20, true);
    strict.plan.merge(fb2.data(), tight, 0, rows - 1);
    CHECK(strict.drain(tight) == 3);
    strict.checkSettled(fb2);
    CHECK(*std::max_element(strict.wasted.begin(), strict.wasted.end()) == 0);
  }
  // firstFrames 0: one scan per change, as the single-shot update did.
  {
    DriveConfig one = cfg;
    one.firstFrames = 0;
    SimPanel sim(stride, rows, one.frames);
    std::vector<uint8_t> fb(sim.target.size(), 0xFF);
    fillRectFb(fb, stride, 300, 40, 9, 9, true);
    sim.plan.merge(fb.data(), one, 0, rows - 1);
    CHECK(sim.drain(one) == 1);
    CHECK(sim.scanFrames[0] == 12);
    sim.checkSettled(fb);
  }
  // A pixel turned back on its way is driven back as far as it had come, and a
  // margin: the caret that moves on before it was fully drawn.
  {
    SimPanel sim(stride, rows, cfg.frames);
    std::vector<uint8_t> fb(sim.target.size(), 0xFF);
    fillRectFb(fb, stride, 400, 300, 2, 20, true);
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    CHECK(sim.scan(cfg));  // 4 of 12 frames towards black
    fillRectFb(fb, stride, 400, 300, 2, 20, false);
    CHECK(sim.plan.merge(fb.data(), cfg, 0, rows - 1) == 40);
    CHECK(sim.plan.framesLeft(400, 300) == 4 + cfg.reverseMargin);
    DriveScan s;
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.sendNew && s.frames == 4);
    sim.drain(cfg);
    sim.checkSettled(fb);
    CHECK(*std::max_element(sim.wasted.begin(), sim.wasted.end()) == cfg.reverseMargin);
    // Turned back before any scan: it never moved, and is given only the margin.
    fillRectFb(fb, stride, 8, 8, 8, 8, true);
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    fillRectFb(fb, stride, 8, 8, 8, 8, false);
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    CHECK(sim.plan.framesLeft(8, 8) == cfg.reverseMargin);
    sim.drain(cfg);
    sim.checkSettled(fb);
  }
  // Two changes far apart: one window if the box around both is small, else a
  // band at a time, each finished in a single scan.
  {
    SimPanel sim(stride, rows, cfg.frames);
    std::vector<uint8_t> fb(sim.target.size(), 0xFF);
    fillRectFb(fb, stride, 16, 10, 8, 10, true);
    fillRectFb(fb, stride, 48, 60, 8, 10, true);  // box: 5 bytes x 60 rows
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    DriveScan s;
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.bands == 2 && s.r0 == 10 && s.r1 == 69 && s.c0 == 2 && s.c1 == 6 && s.frames == 4);
    CHECK(sim.drain(cfg) == 2);
    sim.checkSettled(fb);

    fillRectFb(fb, stride, 0, 0, 800, 6, true);       // a bar across the top
    fillRectFb(fb, stride, 0, 470, 800, 6, true);     // and one across the bottom
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.bands == 2 && s.r0 == 0 && s.r1 == 5 && s.frames == 12 && s.sendNew);
    CHECK(sim.scan(cfg));
    CHECK(sim.plan.plan(cfg, &s));
    CHECK(s.bands == 1 && s.r0 == 470 && s.r1 == 475 && s.frames == 12 && s.sendNew);
    CHECK(sim.drain(cfg) == 1);
    sim.checkSettled(fb);

    // Asked for as a whole (a refresh of the full panel), the same two bars go
    // out together.
    fillRectFb(fb, stride, 0, 0, 800, 6, false);
    fillRectFb(fb, stride, 0, 470, 800, 6, false);
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    CHECK(sim.plan.plan(cfg, &s, true));
    CHECK(s.bands == 2 && s.r0 == 0 && s.r1 == 475 && s.c0 == 0 && s.c1 == stride - 1 && s.frames == 4);
    CHECK(s.pixels == 2u * 800u * 6u);
    sim.drain(cfg);
    sim.checkSettled(fb);
  }
  // A refresh that takes over mid-flight: pixels on their way read as the
  // opposite of the new frame, everything else as shown.
  {
    SimPanel sim(stride, rows, cfg.frames);
    std::vector<uint8_t> fb(sim.target.size(), 0xFF);
    fillRectFb(fb, stride, 80, 50, 16, 4, true);
    sim.plan.merge(fb.data(), cfg, 0, rows - 1);
    CHECK(sim.scan(cfg));
    int r0, r1, c0, c1;
    CHECK(sim.plan.oldStale(&r0, &r1, &c0, &c1));
    CHECK(r0 == 50 && r1 == 53 && c0 == 10 && c1 == 11);
    std::vector<uint8_t> page(sim.target.size(), 0xFF);
    fillRectFb(page, stride, 88, 50, 16, 4, true);  // half of them stay black, half go white
    uint8_t out[4];
    sim.plan.takeoverOldRow(50, 9, 4, page.data(), out);
    CHECK(out[0] == 0xFF);  // untouched paper
    CHECK(out[1] == 0x00);  // on its way to black, white in the page: reads black
    CHECK(out[2] == 0xFF);  // on its way to black, black in the page: reads white
    CHECK(out[3] == 0xFF);  // black in the page but never driven: still shows white
    sim.plan.reset(page.data());
    CHECK(!sim.plan.pending() && !sim.plan.oldStale(&r0, &r1, &c0, &c1));
    CHECK(sim.target == page);
    CHECK(sim.plan.framesLeft(80, 50) == 0);
    DriveScan s;
    CHECK(!sim.plan.plan(cfg, &s));
  }
  // Random frames, merged between scans, on panels whose rows are not a whole
  // number of words; whatever happens, the pigment ends where the frame says
  // and no pixel is driven much past its budget.
  for (uint32_t seed = 1; seed <= 24; ++seed) {
    std::mt19937 rng(seed);
    const int st = 3 + static_cast<int>(rng() % 15);
    const int rw = 20 + static_cast<int>(rng() % 60);
    DriveConfig fc;
    fc.frames = static_cast<uint8_t>(1 + rng() % 15);
    fc.firstFrames = static_cast<uint8_t>(rng() % 6);
    fc.maxFrames = static_cast<uint8_t>(1 + rng() % 15);
    fc.overdrive = static_cast<uint8_t>(rng() % 6);
    fc.reverseMargin = static_cast<uint8_t>(rng() % 4);
    fc.bandGapRows = static_cast<uint16_t>(rng() % 12);
    fc.unionBytes = 16 + rng() % 400;
    SimPanel sim(st, rw, fc.frames);
    std::vector<uint8_t> fb(sim.target.size(), 0xFF);
    for (int step = 0; step < 300; ++step) {
      const int kind = static_cast<int>(rng() % 10);
      if (kind < 4) {
        const int w = 1 + static_cast<int>(rng() % 24);
        const int h = 1 + static_cast<int>(rng() % 12);
        const int x = static_cast<int>(rng() % (st * 8 - w + 1 > 0 ? st * 8 - w + 1 : 1));
        const int y = static_cast<int>(rng() % (rw - h + 1));
        fillRectFb(fb, st, x, y, w < st * 8 - x ? w : st * 8 - x, h, rng() % 2 == 0);
        sim.plan.merge(fb.data(), fc, 0, rw - 1);
      } else if (kind < 8) {
        sim.scan(fc);
      } else if (kind < 9) {
        if (rng() % 3 == 0) {
          // The page turns under whatever is on its way (a change in between
          // that was merged but never scanned is taken over too).
          if (rng() % 2 == 0) fillRectFb(fb, st, 0, static_cast<int>(rng() % rw), st * 8, 1, rng() % 2 == 0);
          sim.pageTurn(fb);
          sim.checkSettled(fb);
        } else {
          sim.scanWhole(fc);
        }
      } else {
        sim.drain(fc);
        sim.checkSettled(fb);
      }
    }
    sim.drain(fc);
    sim.checkSettled(fb);
    CHECK(sim.plan.pendingPixels() == 0);
  }
}

// --- Sharing files with a browser (FileShare) --------------------------------------

static void testFileShare() {
  using namespace xcore::share;
  std::string out;
  // Paths come out absolute and plain.
  CHECK(cleanPath("/", &out) && out == "/");
  CHECK(cleanPath("///", &out) && out == "/");
  CHECK(cleanPath("/Books", &out) && out == "/Books");
  CHECK(cleanPath("/Books/", &out) && out == "/Books");
  CHECK(cleanPath("//Books//Sci Fi/Dune.epub", &out) && out == "/Books/Sci Fi/Dune.epub");
  CHECK(cleanPath("/XType/notes/My note.rtf", &out) && out == "/XType/notes/My note.rtf");
  CHECK(cleanPath("/B\xC3\xBC" "cher/R\xC3\xA9sum\xC3\xA9.epub", &out));  // UTF-8 names pass
  // Everything that could reach some other file is refused.
  for (const char* bad : {"", "Books", "../x", "/..", "/Books/..", "/Books/../XType/config.json", "/./x", "/a/./b",
                          "/a\\b", "/a/b\\..\\c", "/name.", "/name ", "/ name", "/a/trailing./b", "/a\nb", "/a\tb",
                          "/a\x7f", "/a:b", "/a*b", "/a?b", "/a\"b", "/a<b", "/a>b", "/a|b",
                          "/XTYPE~1/config.json", "/XType/CONFIG~1.JSO", "/CROSSP~1", "/Books/DUNE~1.EPU"}) {
    CHECK(!cleanPath(bad, &out));
  }
  CHECK(!cleanPath(std::string("/") + std::string(600, 'a'), &out));
  CHECK(!cleanPath("/" + std::string(256, 'a'), &out));
  CHECK(cleanPath("/" + std::string(255, 'a'), &out));
  // A long name with a tilde and a digit is not an alias, and is a name like any other.
  CHECK(cleanPath("/Books/A Long Title~2.epub", &out));

  // Where a path points.
  CHECK(areaOf("/") == Area::Card);
  CHECK(areaOf("/Books") == Area::Card);
  CHECK(areaOf("/Books/Dune.epub") == Area::Card);
  CHECK(areaOf("/a/b/c/d/e/f.epub") == Area::Card);
  CHECK(areaOf("/XType/notes") == Area::Notes);
  CHECK(areaOf("/XType/notes/My note.rtf") == Area::Notes);
  CHECK(areaOf("/xtype/NOTES/My note.rtf") == Area::Notes);  // the card does not tell A from a
  // Nothing else of XType's, however it is spelled.
  for (const char* no : {"/XType", "/xtype", "/XType/config.json", "/XTYPE/CONFIG.JSON", "/XType/settings.json",
                         "/XType/sync.json", "/XType/index.json", "/XType/notes/sub/x.rtf", "/XType/other/x",
                         "/XType/notes/My note.rtf.tmp", "/XType/notes/My note.rtf.bak", "/XType/notes/.hidden"}) {
    CHECK(areaOf(no) == Area::Denied);
  }
  // Nor CrossPoint's own folder, dot-files, litter, or a file still arriving.
  for (const char* no : {"/.crosspoint", "/.crosspoint/wifi.json", "/.CrossPoint/opds.json", "/.Trashes", "/._Dune.epub",
                         "/Books/._Dune.epub", "/Books/.DS_Store", "/System Volume Information",
                         "/system volume information/x", "/Books/Dune.epub.part", "/a/b/c/d/e/.secret",
                         "/a/b/c/d/e/f/g.part", "Books", ""}) {
    CHECK(areaOf(no) == Area::Denied);
  }

  CHECK(hiddenName(".crosspoint") && hiddenName("._x") && hiddenName(".DS_Store") && hiddenName("x.PART"));
  CHECK(hiddenName("Thumbs.db") && hiddenName("$RECYCLE.BIN") && hiddenName("note.rtf.tmp") && hiddenName(""));
  CHECK(!hiddenName("Dune.epub") && !hiddenName("My note.rtf") && !hiddenName("part") && !hiddenName("tmp.txt"));

  // The name an upload is stored under.
  CHECK(uploadName("Dune.epub") == "Dune.epub");
  CHECK(uploadName("C:\\Users\\me\\Dune.epub") == "Dune.epub");
  CHECK(uploadName("/home/me/Dune.epub") == "Dune.epub");
  CHECK(uploadName("../../XType/config.json") == "config.json");  // a name only: where it goes is the folder's say
  CHECK(uploadName("..").empty() && uploadName("").empty() && uploadName("a/").empty());
  CHECK(uploadName(".htaccess").empty() && uploadName("x.part").empty() && uploadName("bad:name.epub").empty());
  CHECK(uploadName(std::string(201, 'a')).empty());

  // Notes: Rich Text as it is, Markdown and plain text as .md for the app to convert.
  CHECK(noteUploadName("My note.rtf") == "My note.rtf");
  CHECK(noteUploadName("My note.RTF") == "My note.rtf");
  CHECK(noteUploadName("ideas.md") == "ideas.md");
  CHECK(noteUploadName("ideas.txt") == "ideas.md");
  CHECK(noteUploadName("Caf\xC3\xA9 notes.txt") == "Caf notes.md");  // only what the device can show and type
  CHECK(noteUploadName("a/b.rtf").empty() && noteUploadName("photo.jpg").empty() && noteUploadName("noext").empty());
  CHECK(noteUploadName(".rtf").empty() && noteUploadName("\xE2\x9C\x93.rtf").empty() && noteUploadName("").empty());
  CHECK(noteUploadName(std::string(100, 'x') + ".rtf") == std::string(kMaxNoteNameLen, 'x') + ".rtf");
  CHECK(noteBaseName("My note.rtf") == "My note" && noteBaseName("a.b.md") == "a.b" && noteBaseName("plain") == "plain");

  // Renaming a note: the name asked for, as a note may be named, in the file it is in now.
  CHECK(noteRenameName("Old.rtf", "New name") == "New name.rtf");
  CHECK(noteRenameName("Old.rtf", "New name.rtf") == "New name.rtf");
  CHECK(noteRenameName("Old.RTF", "New name.RTF") == "New name.rtf");
  CHECK(noteRenameName("Old.md", "New") == "New.md");
  CHECK(noteRenameName("Old.rtf", "New.md") == "New.md.rtf");  // it stays a Rich Text note
  CHECK(noteRenameName("Old.rtf", "a/b:c*d") == "abcd.rtf");
  CHECK(noteRenameName("Old.rtf", "../../config.json") == "config.json.rtf");
  CHECK(noteRenameName("Old.rtf", "").empty() && noteRenameName("Old.rtf", "///").empty());
  CHECK(noteRenameName("Old.rtf", ".rtf").empty() && noteRenameName("photo.jpg", "New").empty());

  // Note text from the page's editor: only what a note may hold gets through.
  {
    auto filtered = [](const std::string& in, size_t piece = 1000) {
      NoteTextFilter f;
      std::string out;
      for (size_t i = 0; i < in.size(); i += piece) {
        std::string part = in.substr(i, piece);
        part.resize(f.feed(part.data(), part.size(), part.data()));  // in place
        out += part;
      }
      return out;
    };
    const std::string good = std::string("\x01Title\n\x04item \x11" "bold\x10 plain\n\x06quote\n\x07\n\tTabbed, caf\xC3\xA9\n");
    CHECK(filtered(good) == good);
    CHECK(filtered(good, 1) == good);  // however it is cut into pieces
    CHECK(filtered(good, 3) == good);
    CHECK(filtered(std::string("a\r\nb\0c", 7)) == "a\nbc");
    CHECK(filtered("mid\x01" "dle") == "middle");               // a kind code only starts a paragraph
    CHECK(filtered("\x01\x02two") == "\x01two");              // and only one of them
    CHECK(filtered("\x11\x04" "after style") == "\x11" "after style");
    CHECK(filtered("x\n\x05item") == "x\n\x05item");
    CHECK(filtered("a\x08\x0B\x0C\x0E\x0F\x7F" "b") == "ab");  // other control characters go
    CHECK(filtered("\x1Fz\x10") == "\x1Fz\x10");             // every style code stays
    CHECK(filtered("").empty());
  }

  // A folder is not moved into itself.
  CHECK(isOrUnder("/Books", "/Books") && isOrUnder("/Books/Sci Fi", "/Books") && isOrUnder("/books/x/y", "/Books"));
  CHECK(!isOrUnder("/Books2", "/Books") && !isOrUnder("/Book", "/Books") && !isOrUnder("/Other/Books", "/Books"));
  CHECK(isOrUnder("/anything", "/") && isOrUnder("/", "/"));

  CHECK(join("/", "a") == "/a" && join("/a", "b") == "/a/b" && join("", "a") == "/a");
  CHECK(parentOf("/a/b") == "/a" && parentOf("/a") == "/" && parentOf("/") == "/");
  CHECK(nameOf("/a/b.epub") == "b.epub" && nameOf("/a") == "a");

  // Replies.
  CHECK(jsonString("plain") == "\"plain\"");
  CHECK(jsonString("a\"b\\c") == "\"a\\\"b\\\\c\"");
  CHECK(jsonString(std::string("a\nb\x01", 4)) == "\"a\\u000ab\\u0001\"");
  CHECK(jsonString("R\xC3\xA9sum\xC3\xA9") == "\"R\xC3\xA9sum\xC3\xA9\"");
  CHECK(jsonEntry("Dune.epub", false, 1234567) == "{\"n\":\"Dune.epub\",\"d\":0,\"s\":1234567}");
  CHECK(jsonEntry("Sci \"Fi\"", true, 0) == "{\"n\":\"Sci \\\"Fi\\\"\",\"d\":1,\"s\":0}");
  CHECK(jsonEntry("big", false, 5000000000ull) == "{\"n\":\"big\",\"d\":0,\"s\":5000000000}");
  CHECK(std::string(contentType("a.RTF")) == "application/rtf");
  CHECK(std::string(contentType("a.epub")) == "application/epub+zip");
  CHECK(std::string(contentType("a.html")) == "text/plain; charset=utf-8");  // never run as a page of this site
  CHECK(std::string(contentType("a.bin")) == "application/octet-stream");
  CHECK(contentDisposition("My note.rtf") == "attachment; filename=\"My note.rtf\"; filename*=UTF-8''My%20note.rtf");
  CHECK(contentDisposition("a\"b.txt") == "attachment; filename=\"a_b.txt\"; filename*=UTF-8''a%22b.txt");
  CHECK(contentDisposition("R\xC3\xA9.epub") == "attachment; filename=\"R__.epub\"; filename*=UTF-8''R%C3%A9.epub");

  // The page: one document that talks only to the device it came from, and
  // puts names on the page as text.
  const std::string page(kPage);
  CHECK(page.size() > 2000 && page.size() < 24000);
  CHECK(page.rfind("<!doctype html>", 0) == 0 && page.find("</html>") != std::string::npos);
  CHECK(page.find("http://") == std::string::npos && page.find("https://") == std::string::npos);
  CHECK(page.find("innerHTML") == std::string::npos && page.find("document.write") == std::string::npos);
  for (const char* api : {"/api/list?dir=", "/api/get?path=", "/api/upload?dir=", "/api/delete?path=", "/api/mkdir?path=",
                          "/api/move?from=", "/api/note?path=", "/api/ping"}) {
    CHECK(page.find(api) != std::string::npos);
  }
  // Every action is a drawing on a small button, with its name for whoever cannot see the drawing.
  for (const char* icon : {"id=\"i-dl\"", "id=\"i-rn\"", "id=\"i-mv\"", "id=\"i-rm\""}) {
    CHECK(page.find(icon) != std::string::npos);
  }
  for (const char* label : {"aria-label=\"Upload files\"", "aria-label=\"New folder\"", "'Download'", "'Rename'",
                            "'Move to another folder'", "'Delete'"}) {
    CHECK(page.find(label) != std::string::npos);
  }
  // Uploading and making a folder come before the list, not after it.
  CHECK(page.find("id=\"up\"") < page.find("id=\"list\"") && page.find("id=\"mk\"") < page.find("id=\"list\""));
  CHECK(page.find(std::string("'") + kNotesDir + "'") != std::string::npos);
}

// Sync / Save's three cards: Google Drive, the device's hotspot, the Wi-Fi network.
static void testShareCards() {
  std::vector<uint8_t> fb(Canvas::kBufferBytes, 0xFF);
  Canvas c(fb.data());
  ui::setPlainUi(true);
  auto isBlackLogical = [&](int x, int y) {
    const int px = c.isPortrait() ? y : x;
    const int py = c.isPortrait() ? (Canvas::kPanelH - 1 - x) : y;
    const uint8_t byte = fb[static_cast<size_t>(py) * Canvas::kPanelStride + (px >> 3)];
    return (byte & static_cast<uint8_t>(0x80u >> (px & 7))) == 0;
  };
  auto build = [](int selected) {
    ui::Menu menu;
    menu.title = "Sync / Save";
    menu.add("Sync now", {}, false, "Last synced: 12/03/26 10:02 PM\nWi-Fi: HomeNet");
    menu.items.back().syncCard = true;
    menu.add("Share by hotspot", {}, false, "Wi-Fi: XType-2D90\nYour computer joins it");
    menu.items.back().syncCard = true;
    menu.items.back().cardIcon = ui::CardIcon::Hotspot;
    menu.add("Share over Wi-Fi", {}, false, "Wi-Fi: HomeNet\nThe device joins it");
    menu.items.back().syncCard = true;
    menu.items.back().cardIcon = ui::CardIcon::HomeWifi;
    menu.selected = selected;
    return menu;
  };
  // Tall screen: all three on one page, each a card of the same height, in order.
  c.setOrientation(Orientation::Portrait);
  c.clear();
  ui::Menu menu = build(0);
  const ui::MenuLayout lay = menu.draw(c, /*reserveButtonBar=*/false, /*showBackChevron=*/true);
  CHECK(lay.rows.size() == 3u);
  if (lay.rows.size() == 3u) {
    CHECK(lay.rows[0].h == lay.rows[1].h && lay.rows[1].h == lay.rows[2].h && lay.rows[0].h >= 56);
    CHECK(lay.rows[0].y < lay.rows[1].y && lay.rows[1].y + lay.rows[1].h <= lay.rows[2].y);
    // Each card's mark sits in the same place and is a different drawing; the
    // two sharing cards carry the same glyph at the right, the sync card its own.
    auto markAt = [&](int row) {
      std::vector<bool> px;
      int black = 0;
      const int y0 = lay.rows[static_cast<size_t>(row)].y + (lay.rows[static_cast<size_t>(row)].h - 48) / 2;
      for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 48; ++x) {
          const bool b = isBlackLogical(46 + x, y0 + y);
          px.push_back(b);
          black += b ? 1 : 0;
        }
      }
      CHECK(black > 350 && black < 1800);  // a mark, not an empty box or a filled one
      return px;
    };
    const std::vector<bool> drive = markAt(0), hotspot = markAt(1), home = markAt(2);
    CHECK(drive != hotspot && hotspot != home && drive != home);
    auto glyphAt = [&](int row) {
      std::vector<bool> px;
      const int cy = lay.rows[static_cast<size_t>(row)].y + lay.rows[static_cast<size_t>(row)].h / 2;
      for (int y = -14; y <= 14; ++y) {
        for (int x = c.width() - 14 - 34 - 16; x <= c.width() - 14 - 34 + 16; ++x) px.push_back(isBlackLogical(x, cy + y));
      }
      return px;
    };
    const std::vector<bool> syncGlyph = glyphAt(0), shareGlyph = glyphAt(1);
    CHECK(shareGlyph == glyphAt(2));
    CHECK(syncGlyph != shareGlyph);
    CHECK(std::count(shareGlyph.begin(), shareGlyph.end(), true) > 40);
  }
  // Selecting a card changes only how it is shown, not where anything is.
  c.clear();
  ui::Menu second = build(1);
  const ui::MenuLayout lay2 = second.draw(c, false, true);
  CHECK(lay2.rows.size() == lay.rows.size());
  for (size_t i = 0; i < lay.rows.size() && i < lay2.rows.size(); ++i) {
    CHECK(lay.rows[i].y == lay2.rows[i].y && lay.rows[i].h == lay2.rows[i].h);
  }
  // Wide screen: fewer fit, the rest are a page on; every card is still reachable.
  c.setOrientation(Orientation::Landscape);
  int seen = 0;
  for (int sel = 0; sel < 3; ++sel) {
    c.clear();
    ui::Menu m = build(sel);
    const ui::MenuLayout l = m.draw(c, false, true);
    bool has = false;
    for (const auto& r : l.rows) has = has || r.index == sel;
    CHECK(has);
    seen += has ? 1 : 0;
    CHECK(!l.rows.empty() && l.rows.size() <= 3u);
  }
  CHECK(seen == 3);

  // The sharing screen draws with and without a code, in both shapes, and says how to stop.
  ui::ShareScreen share;
  share.hotspot = true;
  share.network = "XType-2D90";
  share.password = "k7fm29qx";
  share.ip = "192.168.4.1";
  CHECK(ui::shareQrText(share) == "WIFI:T:WPA;S:XType-2D90;P:k7fm29qx;;");
  share.network = "My;Net:1";
  CHECK(ui::shareQrText(share) == "WIFI:T:WPA;S:My\\;Net\\:1;P:k7fm29qx;;");
  share.hotspot = false;
  share.ip = "192.168.1.23";
  CHECK(ui::shareQrText(share) == "http://192.168.1.23/");
  for (Orientation ori : {Orientation::Landscape, Orientation::Portrait}) {
    c.setOrientation(ori);
    for (const int size : {0, 41}) {
      c.clear();
      ui::drawShareScreen(c, share, size, [](void*, int x, int y) { return ((x + y) % 2) == 0; }, nullptr);
      int black = 0;
      for (int y = 0; y < c.height(); y += 2) {
        for (int x = 0; x < c.width(); x += 2) black += isBlackLogical(x, y) ? 1 : 0;
      }
      CHECK(black > (size ? 3000 : 600));
    }
  }
}

// Why a pairing failed, as the pairing screen says it.
static void testPairingFailureReason() {
  auto why = [](int err, bool codeShown) {
    char buf[48];
    freeink::pairingFailureReason(err, codeShown, buf, sizeof(buf));
    return std::string(buf);
  };
  // A wrong code, whichever side noticed: ours (0x400 +) or the keyboard's (0x500 +).
  CHECK(why(0x504, true) == "the code typed did not match");
  CHECK(why(0x404, true) == "the code typed did not match");
  CHECK(why(0x401, true) == "the code typed did not match");
  CHECK(why(0x40B, true) == "the code typed did not match");
  // The same errors with no code shown are not blamed on a code.
  CHECK(why(0x504, false) == "the keyboard refused to pair (1284)");
  CHECK(why(0x404, false) == "pairing failed (1028)");
  // Thirty seconds went by.
  CHECK(why(13, true) == "the code was not typed in time");
  CHECK(why(13, false) == "pairing timed out");
  // The keyboard said no: it takes no pairing now, or not the kind offered.
  CHECK(why(0x505, false) == "the keyboard refused to pair (1285)");
  CHECK(why(0x503, true) == "the keyboard refused to pair (1283)");
  // The link went: the host's \"not connected\", or a controller's reason.
  CHECK(why(7, false) == "the keyboard disconnected (7)");
  CHECK(why(0x213, true) == "the keyboard disconnected (531)");
  CHECK(why(0, false) == "pairing failed (0)");
  // Every answer fits the 48 bytes kept for it, and a small buffer is not overrun.
  for (int err = 0; err < 0x700; ++err) {
    CHECK(why(err, true).size() < 48 && why(err, false).size() < 48);
  }
  char tiny[8];
  freeink::pairingFailureReason(0x505, false, tiny, sizeof(tiny));
  CHECK(std::strlen(tiny) == 7);
  freeink::pairingFailureReason(13, true, nullptr, 0);
}

static void testNextcloud() {
  using namespace xcore::nc;
  std::string out;
  CHECK(normalizeServer("  https://cloud.example.com/  ", &out) && out == "https://cloud.example.com");
  CHECK(normalizeServer("HTTPS://Host/nextcloud///", &out) && out == "https://Host/nextcloud");
  CHECK(normalizeServer("https://192.168.1.20:8443", &out) && out == "https://192.168.1.20:8443");
  CHECK(!normalizeServer("http://cloud.example.com", &out));
  CHECK(!normalizeServer("cloud.example.com", &out));
  CHECK(!normalizeServer("https://", &out));
  CHECK(!normalizeServer("https:///path", &out));
  CHECK(!normalizeServer("https://user@host", &out));
  CHECK(!normalizeServer("https://host/?a=1", &out));
  CHECK(!normalizeServer("https://host/a b", &out));
  CHECK(!normalizeServer("https://host/" + std::string(200, 'a'), &out));

  CHECK(cleanUser(" alice ", &out) && out == "alice");
  CHECK(cleanUser("first last", &out) && out == "first last");
  CHECK(!cleanUser("", &out));
  CHECK(!cleanUser("   ", &out));
  CHECK(!cleanUser("a:b", &out));
  CHECK(!cleanUser("a\nb", &out));
  CHECK(!cleanUser(std::string(129, 'a'), &out));

  CHECK(cleanCategory("", &out) && out == "XType");
  CHECK(cleanCategory("   ", &out) && out == "XType");
  CHECK(cleanCategory(" My Notes ", &out) && out == "My Notes");
  CHECK(!cleanCategory("a/b", &out));
  CHECK(!cleanCategory("a\\b", &out));
  CHECK(!cleanCategory("..", &out));
  CHECK(!cleanCategory(std::string(65, 'a'), &out));

  CHECK(cleanPassword(" abcd-efgh \n", &out) && out == "abcd-efgh");
  CHECK(cleanPassword("with space", &out) && out == "with space");
  CHECK(!cleanPassword("   ", &out));
  CHECK(!cleanPassword("ab\ncd", &out));
  CHECK(!cleanPassword(std::string(257, 'a'), &out));

  CHECK(apiBase("https://cloud.example.com") == "https://cloud.example.com/index.php/apps/notes/api/v1");
  CHECK(basicAuth("alice", "secret") == "Basic YWxpY2U6c2VjcmV0");
  CHECK(basicAuth("u", "p") == "Basic dTpw");
  CHECK(basicAuth("a", "") == "Basic YTo=");

  CHECK(jsonQuote("plain") == "\"plain\"");
  CHECK(jsonQuote("a\"b\\c\n\t\x01\xC3\xA9") == "\"a\\\"b\\\\c\\n\\t\\u0001\xC3\xA9\"");
  std::string escaped;
  appendJsonEscaped(escaped, "one/two", 7);
  CHECK(escaped == "one/two");
  CHECK(jsonQuote(std::string("\0", 1)) == "\"\\u0000\"");
}

int main() {
  testUtf8();
  testFonts();
  testTextBuffer();
  testEditorBasics();
  testEditorSelection();
  testFormatting();
  for (uint32_t seed = 1; seed <= 6; ++seed) testFormattingFuzz(seed);
  testWordMoves();
  testUndo();
  for (uint32_t seed = 1; seed <= 8; ++seed) testUndoFuzz(seed);
  testRtf();
  testImportMarkdown();
  testPairingFailureReason();
  testBacklightPanel();
  testHomeScreen();
  testNoteSettingsScreen();
  testSettingsScreen();
  testMenuBoxesAndIcons();
  testSyncPageFitsOnePage();
  testSelectionMenu();
  testTextEntryActions();
  testNoteTopBarAndPageNav();
  for (uint32_t seed = 1; seed <= 6; ++seed) testEditorFuzz(true, seed);
  for (uint32_t seed = 101; seed <= 106; ++seed) testEditorFuzz(false, seed);
  for (uint32_t seed = 1; seed <= 4; ++seed) testLiveEditorFuzz(true, seed);
  for (uint32_t seed = 101; seed <= 104; ++seed) testLiveEditorFuzz(false, seed);
  testCanvasAndUi();
  testSyncCardMenu();
  testMenuBodyConfirm();
  testDrawGlyphEquivalence();
  testTouchKeyboard();
  testHidKeyboard();
  testKeyLayouts();
  testUtil();
  testDrivePlanner();
  testFileShare();
  testShareCards();
  testNextcloud();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
