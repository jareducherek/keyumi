#include "keep_awake.hpp"

#if defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace keyumi::client {

#if defined(__APPLE__)
namespace {

// Foundation from C++, through the Objective-C runtime: each message is a
// call to objc_msgSend cast to the method's own signature.
id send(id receiver, const char* selector) {
    return reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(receiver, sel_registerName(selector));
}

id class_named(const char* name) { return reinterpret_cast<id>(objc_getClass(name)); }

// NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical:
// no napping and no stretched timers, though the machine may still sleep when
// left alone.
constexpr unsigned long long kActivityOptions = (0x00FFFFFFULL & ~(1ULL << 20)) | 0xFF00000000ULL;

}  // namespace

void KeepAwake::hold(bool awake) {
    if (awake == held_) return;
    held_ = awake;
    const id info_class = class_named("NSProcessInfo");
    const id pool_class = class_named("NSAutoreleasePool");
    if (info_class == nullptr || pool_class == nullptr) return;
    // The reason and the token come back autoreleased, so a pool of its own
    // catches them; the token is kept until the activity ends.
    const id pool = send(send(pool_class, "alloc"), "init");
    const id info = send(info_class, "processInfo");
    if (awake && activity_ == nullptr) {
        const id reason = reinterpret_cast<id (*)(id, SEL, const char*)>(objc_msgSend)(
            class_named("NSString"), sel_registerName("stringWithUTF8String:"), "Playing online");
        const id token = reinterpret_cast<id (*)(id, SEL, unsigned long long, id)>(objc_msgSend)(
            info, sel_registerName("beginActivityWithOptions:reason:"), kActivityOptions, reason);
        if (token != nullptr) activity_ = static_cast<void*>(send(token, "retain"));
    } else if (!awake && activity_ != nullptr) {
        const id token = static_cast<id>(activity_);
        reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend)(info, sel_registerName("endActivity:"), token);
        send(token, "release");
        activity_ = nullptr;
    }
    send(pool, "drain");
}
#else
void KeepAwake::hold(bool awake) {
    held_ = awake;
    activity_ = nullptr;
}
#endif

}  // namespace keyumi::client
