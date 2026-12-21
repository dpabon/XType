// Nextcloud Notes backup: one-way upload of new and changed notes into one
// Notes category, authenticated with a Nextcloud app password (HTTP Basic over
// HTTPS). Runs only when the user starts a sync; nothing here connects on its
// own.
#pragma once
#include <cstdint>
#include <string>

#include "Sync.h"

namespace nextcloud {

// True when a server address, user name, category and app password are all set
// and valid. Does not touch the network.
bool configured();

// Runs a full upload. Wi-Fi must be connected and the clock set. The caller
// turns the radio off afterwards.
syncapi::Result sync(syncapi::Ui& ui, const char* wifiSsid = nullptr);

// Keeps the server note associated with a note renamed on the card, so the
// next sync changes that note's title instead of uploading a second copy.
void noteRenamed(const std::string& from, const std::string& to);

// Drops the sync record of a note deleted on the card. The Nextcloud copy is
// left alone, and a later note with the same name does not overwrite it.
void noteDeleted(const std::string& name);

// Forgets which server notes the card's notes went to. The next sync uploads
// every note again; notes already in Nextcloud are left where they are (a note
// of the same title in the category is adopted rather than duplicated).
void signOut();

uint32_t lastSyncedAt();

}  // namespace nextcloud
