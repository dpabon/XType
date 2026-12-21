// Screen-level drawing: status bar, menus, text entry, messages, QR codes.
// Pure rendering from plain data, so every screen can be drawn on a host build.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "xcore/Canvas.h"
#include "xcore/Editor.h"

namespace xcore::ui {

inline constexpr int kMargin = 14;  // left/right text margin, px
inline constexpr int kBackBtnD = 44;  // diameter of submenu circle Back button

void drawBackButton(Canvas& c, int x, int y, bool selected = false);

// The plain, text-only look of the X4 (buttons, no touch screen): regular-weight
// menu text and list menus with a bold title. Off by default (the X4 Pro look).
void setPlainUi(bool on);
bool plainUi();

const Font& uiFont();      // menus and dialogs
const Font& uiBoldFont();  // titles and the selected row
const Font& smallFont();   // status and hint bars

int statusBarHeight();
int hintBarHeight();

// Top bar: `left` is elided if needed, `right` is right-aligned. A rule separates
// it from the content below.
// `right` is drawn at the right edge (the battery level); to its left, in this
// order, `page` ("2 of 7") and `notices` (either may be null); `left`
// gets the rest. When `kbButton` is true, an on-screen keyboard toggle icon is
// drawn at the far right edge and `right` shifts left of it.
void drawStatusBar(Canvas& c, const char* left, const char* right, const char* notices = nullptr,
                   const char* page = nullptr, bool kbButton = false, bool kbActive = false,
                   bool backArrow = false, uint8_t styleMask = 0);
bool hitTestKeyboardToggle(const Canvas& c, int x, int y);

inline constexpr int kNoteBarH = 46;

enum class NoteBarAction : uint8_t {
  None,
  Keyboard,
  PageUp,
  PageDown,
  KeyboardSetup,  // the "Keyboard not connected" pill
};

struct NoteBarTarget {
  NoteBarAction action = NoteBarAction::None;
  int x = 0, y = 0, w = 0, h = 0;
};

struct NoteBarLayout {
  int barH = kNoteBarH;
  std::vector<NoteBarTarget> targets;
  NoteBarAction hitTest(int x, int y) const;
};

// Touch-mode neo-brutalist top bar on the note screen: title on far left;
// upper right from right to left: PageDown (>), page number, PageUp (<) and
// the Keyboard circle toggle. With `kbMissing`, a "Keyboard not connected"
// pill ("No keyboard" where that would not fit) sits to the left of those;
// tapping it is NoteBarAction::KeyboardSetup. `canPageUp` is false on the first
// page: PageUp is then left out.
NoteBarLayout drawNoteTopBar(Canvas& c, const char* title, const char* page, bool kbActive,
                             const char* notices = nullptr, bool kbMissing = false, uint8_t styleMask = 0,
                             bool canPageUp = true);

// Bottom bar with a one-line key hint.
void drawHintBar(Canvas& c, const char* text);

enum class ButtonIcon : uint8_t { None, Back, Confirm, Up, Down };

// Icon boxes next to the X4's four front buttons (in their physical order:
// Back, OK, Left/Up, Right/Down), rotated to match the screen orientation so
// every orientation shows button indicators along its button edge.
void drawButtonBar(Canvas& c, const ButtonIcon icons[4]);

// Draws text wrapped to `width`, honouring '\n'. Returns the y below the last line.
int drawWrapped(Canvas& c, const Font& font, int x, int y, int width, const char* text);

// Text area of the editor / rendered view for the canvas's orientation.
struct TextArea {
  int x, y, width, height;
};
TextArea textArea(const Canvas& c);
TextArea noteTextArea(const Canvas& c, bool useNoteBar);
// Area between status bar and control button bar (or full width/height when
// `reserveButtonBar` is false on touch-only devices).
TextArea controlArea(const Canvas& c, bool reserveButtonBar = true);
// Number of text lines of `font` that fit in the text area.
int editorRows(const Canvas& c, const Font& font);

// The mark a card carries (MenuItem::syncCard), with the glyph at its right
// edge: what the card does, at a glance.
enum class CardIcon : uint8_t {
  Drive,     // the Google Drive mark, and the two arrows of a sync
  Hotspot,   // the device with waves coming off it: it is the Wi-Fi network
  HomeWifi,  // a house with a Wi-Fi fan in it: the network already there
  Nextcloud, // a cloud, for the Nextcloud Notes sync
};

// A small mark before a row's label that says what the row does.
enum class RowIcon : uint8_t {
  None,
  Switch,  // two arrows passing each other: change over to this one
  Trash,   // a bin: forget or remove this one
};

struct MenuItem {
  std::string label;
  std::string value;  // optional, right-aligned
  bool note = false;  // draw a note icon before the label
  // Optional text under the label in the small font; makes the row taller. Parts
  // joined by " \xC2\xB7 " move to a further line when they do not fit on one.
  std::string detail;
  bool submenu = false;  // draw right triangle indicator for submenu / subpage
  bool home = false;     // draw a home icon before the label
  bool plus = false;     // draw a + before the label (plain menus)
  bool check = false;    // draw a checkmark before the label
  bool ruleAbove = false;  // a hairline between this row and the one above
  // A full rectangle round the row (plain menus): sets apart the rows that
  // open something (Pair a new keyboard, Find a network) from the lists
  // of saved things around them.
  bool boxed = false;
  RowIcon icon = RowIcon::None;  // a mark before the label
  bool syncCard = false;       // a card: mark, bold label, lines of detail, glyph; stipple highlight
  CardIcon cardIcon = CardIcon::Drive;  // the card's mark
  bool stippleSelect = false;  // fill selected row with CrossPoint 25% LightGray stipple
};

// The lines a detail text takes in maxWidth: broken only at " \xC2\xB7 " separators,
// as few lines as possible. A part wider than maxWidth stays whole on its own
// line (the caller elides it).
std::vector<std::string> wrapDetail(const Font& font, const std::string& detail, int maxWidth);

struct PageNavLayout {
  int prevX = 0, prevY = 0, prevW = 0, prevH = 0;
  int nextX = 0, nextY = 0, nextW = 0, nextH = 0;

  // Returns -1 for previous page, +1 for next page, 0 otherwise.
  int hitTest(int x, int y) const;
};

// Draws neo-brutalist circular `<` and `>` pagination buttons around `page/pages`,
// right-aligned to `rightX` and vertically centered on `centerY`.
PageNavLayout drawPageNav(Canvas& c, int rightX, int centerY, int page, int pages);

struct MenuRowHit {
  int index = -1;
  int y = 0;
  int h = 0;
};

struct MenuLayout {
  TextArea area{};
  int titleY = 0;
  int titleH = 0;
  int backX = 0;
  int backY = 0;
  int backW = 0;
  int backH = 0;
  int page = 0;
  int pages = 1;
  int prevPageIndex = 0;
  int nextPageIndex = 0;
  PageNavLayout pageNav;
  std::vector<MenuRowHit> rows;

  int hitTestRow(int x, int y) const;
};

struct MenuStat {
  std::string label;
  std::string value;
  std::string subvalue;
};

class Menu {
 public:
  std::string title;
  std::string body;         // optional multi-line paragraph rendered above the items
  std::string badge;        // optional right-aligned status in the title row
  bool badgeCheck = false;  // draw a checkmark before `badge`
  std::vector<MenuStat> stats;
  std::vector<MenuItem> items;
  int selected = 0;
  // The Back button (drawn with showBackChevron) has the focus instead of a row.
  bool backFocused = false;
  // False on home menus that have nowhere higher to go.
  bool allowBack = true;

  void clear() {
    body.clear();
    badge.clear();
    badgeCheck = false;
    stats.clear();
    items.clear();
    selected = 0;
  }
  void addStat(std::string label, std::string value, std::string subvalue = {}) {
    stats.push_back({std::move(label), std::move(value), std::move(subvalue)});
  }
  void add(std::string label, std::string value = {}, bool note = false, std::string detail = {},
           bool submenu = false, bool home = false) {
    items.push_back({std::move(label), std::move(value), note, std::move(detail), submenu, home});
  }
  void moveUp();    // wraps around
  void moveDown();  // wraps around
  // Draws title and items, returning the drawn row bounds for touch hit-testing.
  MenuLayout draw(Canvas& c, bool reserveButtonBar = true, bool showBackChevron = false) const;
};

// Single-line text input (note names, Wi-Fi passwords). ASCII only.
class TextField {
 public:
  std::string text;
  size_t maxLen = 64;
  bool masked = false;  // show all but the last character as bullets

  bool insert(char ch);  // false if full or not printable
  bool backspace();
};

struct TextEntryLayout {
  int boxX = 0;
  int boxY = 0;
  int boxW = 0;
  int boxH = 0;
  int actionsY = 0;
};

// "Title / prompt / [field]" screen. Returns geometry for touch controls.
TextEntryLayout drawTextEntry(Canvas& c, const char* title, const char* prompt, const TextField& field,
                              const char* error, bool reserveButtonBar = true);

enum class TextEntryAction : uint8_t {
  None,
  Cancel,
  Confirm,
  Keyboard,
};

struct TextEntryTarget {
  TextEntryAction action = TextEntryAction::None;
  int x = 0, y = 0, w = 0, h = 0;
};

struct TextEntryActionsLayout {
  std::vector<TextEntryTarget> targets;
  TextEntryAction hitTest(int x, int y) const;
};

TextEntryActionsLayout drawTextEntryActions(Canvas& c, int y, const char* okLabel, bool kbActive,
                                            bool reserveButtonBar = true);

// List-like option rows drawn directly beneath a text-entry box (used by New note:
// row 0 = "Create", row 1 = "File format" with its current value).
struct TextEntryListLayout {
  std::vector<MenuRowHit> rows;
  int hitTestRow(int x, int y) const;
};
TextEntryListLayout drawTextEntryList(Canvas& c, int y, int selected, const char* okLabel,
                                      const char* formatLabel, const char* formatValue,
                                      bool reserveButtonBar = true);

// Centered title with a wrapped body below it.
void drawMessage(Canvas& c, const char* title, const char* body);

// What the screen shows while the device is asleep: the XType mark in white on
// black, and how to wake it. `warning` (may be null) is a line the user must
// not miss, shown above that.
void drawSleepScreen(Canvas& c, const char* warning = nullptr);

// QR code with wrapped instructions. module(ctx, x, y) reports dark modules of a
// size x size code. `code` is an optional short string shown large (a user code).
using QrModuleFn = bool (*)(void* ctx, int x, int y);
void drawQr(Canvas& c, const char* title, const char* body, const char* code, int size, QrModuleFn module,
            void* ctx);

// The screen shown while the card's files are shared with a browser over
// Wi-Fi: how to reach the device, and what has gone to and fro so far.
struct ShareScreen {
  bool hotspot = false;   // the device's own Wi-Fi network, or one it has joined
  std::string network;    // its name
  std::string password;   // the hotspot's
  std::string ip;         // "192.168.4.1"
  std::string host;       // "xtype.local", or "" if the name is not announced
  uint32_t received = 0;  // files so far
  uint32_t sent = 0;
  uint32_t removed = 0;
  bool touch = false;     // a tap stops it, rather than a button
};
// What the screen's QR code holds: for the hotspot the Wi-Fi code a phone's
// camera joins a network from, otherwise the address.
std::string shareQrText(const ShareScreen& s);
// module(ctx, x, y) reports the dark modules of a size x size code of
// shareQrText(); size 0 draws the screen without a code.
void drawShareScreen(Canvas& c, const ShareScreen& s, int size, QrModuleFn module, void* ctx);

enum class BacklightAction : uint8_t {
  None,
  Close,
  Toggle,
  BrightnessDelta,
  BrightnessSet,
  WarmthDelta,
  WarmthSet,
};

struct BacklightHit {
  BacklightAction action = BacklightAction::None;
  int value = 0;  // delta (-10/+10) or target percentage (0..100)
};

struct BacklightLayout {
  int panelX = 0, panelY = 0, panelW = 0, panelH = 0;
  int toggleX = 0, toggleY = 0, toggleW = 0, toggleH = 0;
  int briMinusX = 0, briPlusX = 0, briBarX = 0, briBarW = 0, briRowY = 0, briRowH = 0;
  int warmMinusX = 0, warmPlusX = 0, warmBarX = 0, warmBarW = 0, warmRowY = 0, warmRowH = 0;
  int btnW = 0;
  int doneX = 0, doneY = 0, doneW = 0, doneH = 0;
  bool hasWarmth = false;

  BacklightHit hitTest(int x, int y) const;
  BacklightAction sliderAt(int x, int y) const;
  int sliderValue(BacklightAction slider, int x, int step = 1) const;
};

// A Done button runs along the bottom. `focus` marks what the arrow keys act
// on: 0 on/off, 1 brightness, 2 warmth, 3 Done (-1: none).
BacklightLayout drawBacklightPanel(Canvas& c, bool on, int brightness, int warmth, bool hasWarmth, int focus = -1);

enum class ConnState : uint8_t {
  Disconnected,  // X
  Searching,     // three dots (...)
  Connected,     // checkmark
};

enum class HomeAction : uint8_t {
  None,
  NewNote,
  AllNotes,
  Sync,
  Keyboard,
  Wifi,
  Backlight,
  Settings,
  RecentNote,
  Launcher,
  OtherApp,
};

struct HomeNoteItem {
  std::string name;
  std::string detail;
};

struct HomeState {
  std::vector<HomeNoteItem> recent;
  ConnState keyboard = ConnState::Disconnected;
  ConnState wifi = ConnState::Disconnected;
  bool hasBacklight = false;
  bool backlightOn = false;
  bool showLauncher = false;
  bool showOtherApp = false;
  int selected = 0;
  bool showFocus = false;  // true on X4 button nav or after keyboard nav on X4 Pro
};

struct HomeTarget {
  HomeAction action = HomeAction::None;
  int index = 0;  // recent index for RecentNote
  int x = 0, y = 0, w = 0, h = 0;
};

struct HomeLayout {
  std::vector<HomeTarget> targets;
  int hitTest(int x, int y) const;  // index into targets, or -1
};

HomeLayout drawHomeScreen(Canvas& c, const HomeState& state, bool reserveButtonBar = true);

enum class NoteSettingsAction : uint8_t {
  None,
  Back,
  Backlight,
  Sync,
  Rename,
  Home,
};

struct NoteSettingsState {
  std::string title;
  std::string savedWords;
  std::string savedWhen;
  std::string syncedWords;
  std::string syncedWhen;
  std::string note;  // optional footer hint (clock / bottom-button tip)
  bool hasBacklight = false;
  bool backlightOn = false;
  int selected = 0;
  bool showFocus = false;
};

struct NoteSettingsTarget {
  NoteSettingsAction action = NoteSettingsAction::None;
  int x = 0, y = 0, w = 0, h = 0;
};

struct NoteSettingsLayout {
  std::vector<NoteSettingsTarget> targets;  // buttons (0..3), plus optional Back chevron hit
  int hitTest(int x, int y) const;          // index into targets, or -1
};

NoteSettingsLayout drawNoteSettingsScreen(Canvas& c, const NoteSettingsState& state,
                                          bool reserveButtonBar = true);

enum class SettingsAction : uint8_t {
  None,
  Back,
  FontFamily,    // value: 0 = Serif, 1 = Sans
  FontSize,      // value: 0..5 (XS..XXL)
  Orientation,   // value: 0..3 (Portrait, Landscape, PortraitFlipped, LandscapeFlipped)
  Timezone,
};

struct SettingsState {
  int fontFamily = 0;         // 0 = Serif, 1 = Sans
  int fontSize = 2;           // 0..5
  int orientation = 1;        // 0..3 (default: Landscape)
  std::string timezoneShort;  // e.g. "Pacific"
  int focusedRow = 0;         // 0..4 (Font, Size, Orient, TZ, Back)
  bool showFocus = false;
};

struct SettingsTarget {
  SettingsAction action = SettingsAction::None;
  int value = 0;
  int x = 0, y = 0, w = 0, h = 0;
};

struct SettingsLayout {
  std::vector<SettingsTarget> targets;
  int hitTest(int x, int y) const;  // index into targets, or -1
};

SettingsLayout drawSettingsScreen(Canvas& c, const SettingsState& state, bool reserveButtonBar = true);

enum class SelectionAction : uint8_t {
  None,
  Bold,
  Italic,
  Underline,
  Heading1,
  Heading2,
  Heading3,
  Copy,
  Cut,
  Paste,
  Delete,
  DismissClipboard,
};

struct SelectionMenuState {
  bool hasSelection = false;
  bool hasClipboard = false;
  bool helpOnly = false;  // no touch screen: the key commands as text, no buttons
  bool bold = false;
  bool italic = false;
  bool underline = false;
  uint8_t headingLevel = 0;  // 0 = none, 1..3 = H1..H3
};

struct SelectionTarget {
  SelectionAction action = SelectionAction::None;
  int x = 0, y = 0, w = 0, h = 0;
};

struct SelectionMenuLayout {
  int barX = 0, barY = 0, barW = 0, barH = 0;
  std::vector<SelectionTarget> targets;

  bool contains(int x, int y) const;
  SelectionAction hitTest(int x, int y) const;
};

// Height of the selection bar on this canvas; the note's text area ends above
// it while it shows.
int selectionBarHeight(const Canvas& c, bool helpOnly);

// Draws the selection bar at the bottom of the note area (just above `bottomY`,
// which is `c.height()` or `osk.top(c)` when open). On a touch screen: buttons
// for Bold, Italic, Underline, H1, H2, H3, Copy, Cut and Delete (Paste instead
// of Delete once the clipboard holds something). With `helpOnly`: the
// formatting key commands as text.
SelectionMenuLayout drawSelectionMenu(Canvas& c, const SelectionMenuState& state, int bottomY);

}  // namespace xcore::ui
