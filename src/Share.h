// Sharing the card's files with a browser over Wi-Fi, for getting writing off
// the device (and books on to it) without a cloud account, plus the form that
// saves the Nextcloud Notes connection details (without connecting).
//
// Two ways to reach it:
//   - the device's own hotspot: the computer joins the device's Wi-Fi network;
//   - a Wi-Fi network both are on: the device joins it like any other device.
// Either way the browser opens the device's address and is given one plain
// page (xcore/FileShare.h): the notes, and the rest of the card.
//
// It runs only while the app's sharing screen is showing: the app calls poll()
// from that screen's loop and stop() on the way out. Nothing asks the browser
// who it is. The hotspot is protected by its Wi-Fi password; on a shared
// network, whoever is on that network can open the page while it is up.
#pragma once
#include <cstdint>
#include <string>

namespace share {

struct Session {
  bool hotspot = false;
  std::string network;   // the hotspot's name, or the network joined
  std::string password;  // the hotspot's; empty on a network
  std::string ip;        // "192.168.4.1"
  std::string host;      // "xtype.local", or "" if the name could not be announced
};

struct Activity {
  uint32_t requests = 0;
  uint32_t received = 0;  // files uploaded
  uint32_t sent = 0;      // files downloaded
  uint32_t removed = 0;
  uint32_t moved = 0;     // renamed, or moved to another folder
  uint32_t lastMs = 0;    // millis() of the latest request (of the start, before any)
  bool markdownAdded = false;  // a .md or .txt note arrived: the app converts it
};

// The longest note the page's editor may save, and the check to make before
// each further block of memory is taken for one (as for a note opened on the
// device). Call before starting.
void setNoteLimit(size_t capacity, bool (*growGuard)());

// Starts the device's own Wi-Fi network and the server on it.
bool startHotspot(Session& out);
// Starts the server on the network the device has just joined (net::connect).
bool startOnNetwork(const std::string& ssid, Session& out);
// Serves whatever is waiting. A file being sent or received is carried through
// before this returns.
void poll();
Activity activity();
// Stops the server and turns the radio off.
void stop();

}  // namespace share
