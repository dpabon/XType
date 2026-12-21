// What every cloud sync provider reports back to the app: progress and a
// summary of the run. (The sign-in callback is Google's alone; see Drive.h.)
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace syncapi {

// Callbacks from a sync run into the UI.
struct Ui {
  virtual ~Ui() = default;
  // One-line progress ("Uploading 3 of 12: Chapter one").
  virtual void status(const char* line) = 0;
  // Polled during waits; true aborts the sync.
  virtual bool cancelled() = 0;
};

enum class FailureKind { None, Cancelled, Network, Wifi, Auth, Config, Storage, Server };

struct Result {
  bool ok = false;
  int uploaded = 0;
  int downloaded = 0;
  int deleted = 0;
  int unchanged = 0;
  int conflicts = 0;
  int failed = 0;
  FailureKind failureKind = FailureKind::None;
  std::string title;    // screen title (empty uses the default for the outcome)
  std::string message;  // what to tell the user (always set)
  // Local note changes made by the run, so the app can follow the note that
  // was open and the recent list.
  std::vector<std::pair<std::string, std::string>> renamed;  // old name -> new name
  std::vector<std::string> removed;                            // local notes deleted
};

}  // namespace sync
