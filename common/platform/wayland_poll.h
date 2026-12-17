#pragma once

#include <wayland-client.h>
#include <poll.h>
#include <cerrno>

namespace liquiddock {

inline bool prepareWaylandRead(wl_display *display) {
    while (wl_display_prepare_read(display) != 0) {
        if (wl_display_dispatch_pending(display) < 0) return false;
    }
    if (wl_display_flush(display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(display);
        return false;
    }
    return true;
}

inline bool dispatchWaylandRead(wl_display *display, short events) {
    if (events & (POLLERR | POLLHUP | POLLNVAL)) {
        wl_display_cancel_read(display);
        return false;
    }
    if (!(events & POLLIN)) {
        wl_display_cancel_read(display);
        return true;
    }
    return wl_display_read_events(display) >= 0 && wl_display_dispatch_pending(display) >= 0;
}

} // namespace liquiddock
