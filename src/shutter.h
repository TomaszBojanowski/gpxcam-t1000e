// The shutter: one photo per request, over the connection the link has open. The first request of a connection finds
// the camera's shutter (camera_link::ShutterPlace: in the older dialect docs/PROTOCOL.md, "Shutter"); then the card
// enables its answers, enters (01, 02, each answered 00), holds the shutter down (04), lets it up (05) and leaves (03)
// some time later. Locations go on, also while it is down and before it leaves. Without it: "shutter: not supported by this camera".
//
// One GATT request at a time (camera_link.h): poll() uses the connection only while it says so (Status::Busy),
// and the link sends no location then. No state outlives the connection (connectionEnded()). Loop task only.
#pragma once

#include <stdint.h>

#include "camera_link.h"

namespace shutter {

enum class Outcome : uint8_t {
    None,
    Taken,   // the camera took the shutter press (not that it took a photo: it says nothing about it)
    Refused, // not possible or refused; the log says why
};

enum class Status : uint8_t {
    Free,    // does not use the connection
    Busy,    // a request of it is under way: no location until it is done
    NoAnswer, // the camera does not answer any more: the connection is unusable
};

// The link has the camera, which has its shutter (if any) there: nothing is known yet about it.
void connectionStarted(camera_link::ShutterPlace place);
// The connection ended, or the link gave it up: whatever ran is over (a request under way: Refused).
void connectionEnded();

// One photo, please: starts now, or after the location being written. Before the card has left the camera it presses
// at once. While the shutter is down it is ignored, and before that at most one more waits, with a line in the log.
void request();
// The request cannot run (no connection): Refused, with why for the log.
void refuse(const char *why);

// Advances the photo; call once per loop while the link is connected, when no location write is under way.
Status poll(uint32_t now);

// What the photo waits for the camera's answer to, as the log names it: a command (01, 02, 04, 05, 03) or the search.
const char *waitingFor();

// True when the event was the shutter's; the others go on to the link.
bool handle(const camera_link::Event &event);

// The outcome of the last request, once; None without one.
Outcome takeOutcome();

} // namespace shutter
