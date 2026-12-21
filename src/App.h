// XType application: screens and the flows between them.
//
// Screens are modal functions that run their own event loop and return when the
// user leaves them. Everything runs on the main task; nextEvent() is the single
// place that pumps background work (keyboard, idle timer) while a screen waits.
#pragma once
#include <functional>
#include <string>

#include "Drive.h"
#include "Hw.h"
#include "Nextcloud.h"
#include "Storage.h"
#include "xcore/Editor.h"
#include "xcore/HidKeyboard.h"
#include "xcore/TextBuffer.h"
#include "xcore/TouchKeyboard.h"
#include "xcore/Ui.h"

class App : private drive::Ui {
 public:
  App() : editor_(buf_) {}
  void begin();
  [[noreturn]] void run();

 private:
  // --- Event pump --------------------------------------------------------------
  // Waits up to waitMs for a key or button (or touch event if touchOut is set).
  // Handles the power button and the idle timer itself (both end in sleep()).
  bool nextEvent(xcore::KeyEvent& ev, uint32_t waitMs, hw::TouchEvent* touchOut = nullptr);

  // --- Screens -------------------------------------------------------------------
  void mainMenu();
  void mainMenuText();
  void settingsMenuText();
  bool noteSettingsText();
  void editNote();
  void newNote();
  void openNoteMenu();
  void fontSettingsMenu();
  void timezoneMenu();
  void keyboardLayoutMenu();
  void aboutMenu();
  // Details of the open note, and renaming it. Returns true to exit to Home screen.
  bool noteSettings();
  void renameNote();
  bool deleteNote();
  void bluetoothMenu();
  void bluetoothPair();
  void bluetoothSwitch(const std::string& addr, const std::string& name);
  void wifiMenu();
  void wifiSetup();
  void wifiSwitch(const storage::WifiCredential& cred);
  bool syncNow();
  // Shared Wi-Fi/BLE transaction for Sync now and for resolving one conflict.
  // conflictNote is null for a normal sync.
  bool runSync(const std::string* conflictNote, nextcloud::ConflictAction action);
  void syncMenu();
  void syncSettings();
  void conflictsMenu();
  // The card's notes and books in a browser, over the device's own hotspot or
  // a Wi-Fi network it joins (Share.h). Returns when sharing has stopped.
  void shareFiles(bool hotspot);
  // Saves and powers down. Returns only if there are changes that could not be
  // saved and the device should therefore stay awake: on the idle timer always,
  // on a power-button press unless the user confirms losing them.
  void sleep(bool userRequested);

  // --- Reusable pieces -------------------------------------------------------------
  // Shows a menu; returns the chosen index, or -1 for Back. okLabel names what
  // the OK button does ("Select", "Open"); note is an optional line of
  // instruction shown above the button labels. onIdle, if given, is called about
  // once a second and returns true when it changed the menu.
  int runMenu(xcore::ui::Menu& menu, const char* okLabel, const char* note = nullptr,
              const std::function<bool(xcore::ui::Menu&)>& onIdle = {}, bool* longBackOut = nullptr,
              hw::Refresh initialMode = hw::Refresh::Clean);
  // Text entry; true on Enter/OK, false on Esc/Back.
  bool textEntry(const char* title, const char* prompt, xcore::ui::TextField& field, const char* okLabel);
  // Button icons along the edge nearest the physical front buttons in all four
  // orientations, with an optional line of instruction.
  void drawControls(const char* back, const char* ok, bool upDown, const char* note);
  // Shows a confirmation menu with Cancel default; returns true only if confirmed.
  bool confirmAction(const std::string& title, const char* actionLabel, const char* note,
                     const std::string& body = {});
  // Shows a message and waits for any key.
  void message(const char* title, const char* body);
  // Shows a message without waiting (progress during blocking work). Uses a
  // fast non-flashing page refresh by default so status transitions appear
  // immediately, then parks the panel rails while blocking work runs.
  void progress(const char* title, const char* body, hw::Refresh mode = hw::Refresh::ForcePage);
  void drawStatus(const char* left, const char* page = nullptr, bool kbButton = false, bool kbActive = false,
                  bool backArrow = false, uint8_t styleMask = 0);

  // --- Note handling -------------------------------------------------------------
  bool openNote(const std::string& name, uint32_t cursor);
  void closeNote();
  // Saves if there are unsaved changes. Reports a failure to the user once.
  bool saveNow();
  // Saves and closes the open note. False (note left open) if its changes could
  // not be saved: closing would throw them away.
  bool closeNoteSafely();
  void autosave();
  void rememberPosition();
  // Moves a note to the front of the recently-opened list (in memory only).
  void noteRecent(const std::string& name);
  // viewOnly: only the height in view changed (the selection bar came or
  // went); the view stays where it is if the cursor is still in it.
  void applyLayout(bool viewOnly = false);
  bool rawMarkdownView() const { return noteIsMarkdown_ && settings_.markdownRaw; }
  bool toggleMarkdownView();
  void rotateOrientation();
  // Free the note's memory for radio-heavy work, and bring it back afterwards.
  void suspendNote();
  void resumeNote();
  void backlightOverlay();
  void wakeBacklight();

  // --- drive::Ui -------------------------------------------------------------------
  void status(const char* line) override;
  void showSignIn(const char* url, const char* userCode) override;
  bool cancelled() override;

  storage::Settings settings_;
  xcore::TextBuffer buf_;
  xcore::Editor editor_;
  xcore::ui::TouchKeyboard osk_;
  bool oskVisible_ = false;
  bool selBarVisible_ = false;  // the selection bar is up: the text area ends above it
  bool inBacklight_ = false;
  bool backlightAutoOff_ = false;
  bool inBluetoothMenu_ = false;
  uint32_t bleDisconnectedSinceMs_ = 0;
  std::string clipboard_;

  std::string noteName_;        // empty: no note open
  bool noteIsMarkdown_ = false; // true when the open note is a .md file
  bool wantEditor_ = false;     // run() shows the editor rather than the menu
  uint32_t savedRevision_ = 0;  // buffer revision last written to the card
  uint32_t lastEditMs_ = 0;
  uint32_t dirtySinceMs_ = 0;   // 0 while everything is saved
  bool saveFailed_ = false;
  // Cmd/Ctrl+F: the bar at the top of the note is hidden and the text uses its room.
  bool barHidden_ = false;
  // Cmd/Ctrl+H: hide the text cursor while typing (reappears on arrow movement).
  bool caretHidden_ = false;
  bool caretPeek_ = false;
  xcore::ui::TextArea noteArea() const;
  uint32_t lastSaveAttemptMs_ = 0;
  uint32_t lastInputMs_ = 0;
  uint32_t lastClockCheckpointMs_ = 0;
  // Word count and time of the latest save, written to the note index when the
  // note is left (not on every autosave).
  bool infoPending_ = false;
  uint32_t pendingWords_ = 0;
  uint32_t pendingSavedAt_ = 0;

  std::string suspendedName_;
  uint32_t suspendedCursor_ = 0;
  // Shown in progress screens and as the default failure title while a sync
  // runs: the selected provider's name.
  std::string syncTitle_ = "Google Drive";
};
