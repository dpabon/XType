// What every cloud sync provider reports back to the app: progress and a
// summary of the run. (The sign-in callback is Google's alone; see Drive.h.)
#pragma once
#include <string>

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
  int unchanged = 0;
  int failed = 0;
  FailureKind failureKind = FailureKind::None;
  std::string title;    // short screen title on failure (empty uses default)
  std::string message;  // what to tell the user (always set)
};

}  // namespace sync
