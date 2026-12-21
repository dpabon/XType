// Nextcloud Notes sync: two-way (with uploads, downloads, deletions, and
// conflict reporting) inside one Notes category, authenticated with a
// Nextcloud app password (HTTP Basic over HTTPS). Runs only when the user
// starts a sync or resolves a conflict; nothing here connects on its own.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "Sync.h"

namespace nextcloud {

// True when a server address, user name, category and app password are all set
// and valid. Does not touch the network.
bool configured();

// Runs a full two-way sync. Wi-Fi must be connected and the clock set. The
// caller turns the radio off afterwards.
syncapi::Result sync(syncapi::Ui& ui, const char* wifiSsid = nullptr);

// Records a local rename/delete so the next sync can follow the note and carry
// the change to Nextcloud.
void noteRenamed(const std::string& from, const std::string& to);
void noteDeleted(const std::string& name);

// Notes stopped by a conflict (changed on both sides, deleted on one side and
// edited on the other, or a title clash). They are left untouched by syncs
// until resolved.
struct ConflictInfo {
  std::string name;
  std::string reason;
  bool localExists = false;
};
std::vector<ConflictInfo> conflicts();
// Short human-readable reason for a conflict record.
const char* conflictReasonLabel(const std::string& reason);

enum class ConflictAction : uint8_t {
  UseXType,      // keep the local version (upload it, or delete the Nextcloud note)
  UseNextcloud,  // keep the Nextcloud version (download it, or delete the local note)
  KeepBoth,      // save the Nextcloud version as a second local note, upload the local one
};
// Resolves one conflict with a one-shot network call. Wi-Fi must be connected
// and the clock set; the caller turns the radio off afterwards.
syncapi::Result resolveConflict(syncapi::Ui& ui, const std::string& name, ConflictAction action,
                                const char* wifiSsid = nullptr);

// Forgets which server notes the card's notes went to and drops pending
// deletions and conflicts. The next sync uploads every note again; notes
// already in Nextcloud are left where they are.
void signOut();

uint32_t lastSyncedAt();

}  // namespace nextcloud
