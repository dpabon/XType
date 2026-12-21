// Google Drive backup: OAuth device flow (approve on a phone) and one-way upload
// of new and changed notes into a Drive folder named "XType".
#pragma once
#include <cstdint>
#include <string>

#include "Sync.h"

namespace drive {

// Progress and cancellation come from syncapi::Ui; Google adds the device-flow
// sign-in screen.
struct Ui : syncapi::Ui {
  // Show the sign-in screen: a QR code for `url` and the code to type there.
  virtual void showSignIn(const char* url, const char* userCode) = 0;
};

using FailureKind = syncapi::FailureKind;
using Result = syncapi::Result;

// True if /XType/config.json holds a client id and secret.
bool configured();

// Runs a full sync. Wi-Fi must be connected and the clock set.
Result sync(Ui& ui, const char* wifiSsid = nullptr);

// Call after a note is renamed on the card: keeps its Drive file associated, and
// has the next sync rename that file instead of uploading a second copy.
void noteRenamed(const std::string& from, const std::string& to);

// Call after a note is deleted on the card: drops its local sync manifest entry
// (leaving any file in Google Drive untouched) so a future note with the same
// name will not overwrite that Drive file.
void noteDeleted(const std::string& name);

// Disconnects from Google Drive: forgets the sign-in and which Drive folder and
// files the notes went to. The next sync shows the QR code again, and whichever
// Google account signs in then gets a copy of every note. Files already in the
// old account's Drive are left alone.
void signOut();
bool signedIn();
uint32_t lastSyncedAt();

}  // namespace drive
