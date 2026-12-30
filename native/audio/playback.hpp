#pragma once

namespace playback {
// Called on the display event loop. Takes ownership of a session's sound descriptor.
void attach(int fd);
void detach();
}
