// The remote shutter: one photo per request, over the connection the link has open, with the remote control
// of the older LUMIX app (docs/PROTOCOL.md, "Remote shutter"; on the S5II next to the newer service): the card
// finds the service of the remote control, enables the camera's answers, enters (01, 02, each answered 00),
// holds the shutter down (04) and lets it up (05), and leaves (03). Positions go on before and after it.
//
// One GATT request at a time (camera_link.h): poll() uses the connection only while it says so (Status::Busy),
// and the link sends no location then. No state outlives the connection (connectionEnded()). Loop task only.
#pragma once

#include <stdint.h>

#include "camera_link.h"

namespace shutter {

enum class Outcome : uint8_t {
    None,
    Taken,   // the camera took the shutter's release (not that it took a photo: it says nothing about it)
    Refused, // not possible or refused; the log says why
};

enum class Status : uint8_t {
    Free,    // does not use the connection
    Busy,    // a request of it is under way: no location until it is done
    NoAnswer, // the camera does not answer any more: the connection is unusable
};

// The link has the camera: nothing is known yet about its remote control.
void connectionStarted();
// The connection ended, or the link gave it up: whatever ran is over (a request under way: Refused).
void connectionEnded();

// One photo, please: starts now, or after the location being written. One that runs is the photo of both.
void request();
// The request cannot run (no connection): Refused, with why for the log.
void refuse(const char *why);

// Advances the remote control; call once per loop while the link is connected, when no location write
// is under way. prepare: find the remote control before the first request, so that a photo comes at once.
Status poll(uint32_t now, bool prepare);

// True when the event was the remote control's; the others go on to the link.
bool handle(const camera_link::Event &event);

// The outcome of the last request, once; None without one.
Outcome takeOutcome();

} // namespace shutter
