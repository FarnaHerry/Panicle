module;

#if defined(__linux__) && !defined(__ANDROID__)
#include <cassert>
#include <time.h>

// Workaround for upstream HuxerUI/Lib-DeviceIO (third_party/libusb/config.h)
// omitting HAVE_CLOCK_GETTIME on non-Android Linux, which leaves these two
// libusb time helpers undefined when linking against Lib-DeviceIO.
extern "C" void usbi_get_monotonic_time(struct timespec* tp) {
    const int rc = ::clock_gettime(CLOCK_MONOTONIC, tp);
    assert(rc == 0);
    (void)rc;
}

extern "C" void usbi_get_real_time(struct timespec* tp) {
    const int rc = ::clock_gettime(CLOCK_REALTIME, tp);
    assert(rc == 0);
    (void)rc;
}
#endif

module paniterm.transport;
