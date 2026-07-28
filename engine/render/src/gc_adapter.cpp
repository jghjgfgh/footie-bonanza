#include "footie/render/gc_adapter.h"

#include <algorithm>
#include <cmath>

#include "footie/core/log.h"

#if defined(__linux__) || defined(__APPLE__)
#include <dlfcn.h>
#define FOOTIE_HAS_DLOPEN 1
#endif

namespace fb {
namespace {

// The adapter, as it identifies itself.
constexpr std::uint16_t kVendorId = 0x057E;   // Nintendo
constexpr std::uint16_t kProductId = 0x0337;  // WUP-028
constexpr int kInterface = 0;
constexpr std::uint8_t kEndpointIn = 0x81;
constexpr std::uint8_t kEndpointOut = 0x02;
constexpr std::uint8_t kStartStreaming = 0x13;
constexpr std::size_t kPayloadBytes = 37;
constexpr std::uint8_t kPayloadTag = 0x21;

// How far a GameCube stick actually travels from its centre. The hardware reports
// roughly ±100 rather than the ±128 the byte range suggests, and the corners of the
// octagonal gate reach further than the cardinals — so dividing by 128 leaves a
// stick that can never quite reach full deflection, and dividing by the diagonal
// leaves one that saturates early. This is the figure Dolphin settled on, and the
// dead zone and saturation curve in tuning/input.lua do the rest.
constexpr float kStickRange = 100.0f;
constexpr float kTriggerRange = 150.0f;

float axisFromByte(std::uint8_t value, std::uint8_t origin) {
    const float centred = static_cast<float>(static_cast<int>(value) - static_cast<int>(origin));
    return std::clamp(centred / kStickRange, -1.0f, 1.0f);
}

float triggerFromByte(std::uint8_t value, std::uint8_t origin) {
    const int above = static_cast<int>(value) - static_cast<int>(origin);
    return std::clamp(static_cast<float>(above) / kTriggerRange, 0.0f, 1.0f);
}

}  // namespace

bool decodeGcPayload(const std::uint8_t* payload, std::size_t length,
                     std::array<GcPadState, kGcPorts>& out, GcOrigins* origins) {
    if (payload == nullptr || length < kPayloadBytes || payload[0] != kPayloadTag) return false;

    for (int port = 0; port < kGcPorts; ++port) {
        const std::uint8_t* p = payload + 1 + static_cast<std::size_t>(port) * 9;
        GcPadState pad;

        // High nibble of the status byte: 0 nothing, 1 a wired pad, 2 a WaveBird.
        const std::uint8_t kind = static_cast<std::uint8_t>(p[0] >> 4);
        pad.connected = kind == 1 || kind == 2;
        pad.wireless = kind == 2;

        if (!pad.connected) {
            // Forget the calibration with the controller. Plugging a different pad
            // into the same port must not inherit the last one's centre.
            if (origins != nullptr) origins->ports[static_cast<std::size_t>(port)] = {};
            out[static_cast<std::size_t>(port)] = pad;
            continue;
        }

        pad.a = (p[1] & 0x01) != 0;
        pad.b = (p[1] & 0x02) != 0;
        pad.x = (p[1] & 0x04) != 0;
        pad.y = (p[1] & 0x08) != 0;
        pad.dpadLeft = (p[1] & 0x10) != 0;
        pad.dpadRight = (p[1] & 0x20) != 0;
        pad.dpadDown = (p[1] & 0x40) != 0;
        pad.dpadUp = (p[1] & 0x80) != 0;

        pad.start = (p[2] & 0x01) != 0;
        pad.z = (p[2] & 0x02) != 0;
        pad.r = (p[2] & 0x04) != 0;
        pad.l = (p[2] & 0x08) != 0;

        GcOrigins::Port centre;
        if (origins != nullptr) {
            GcOrigins::Port& stored = origins->ports[static_cast<std::size_t>(port)];
            if (!stored.captured) {
                // The first frame a controller is seen is taken as its resting
                // position, which is what the console did when you switched it on —
                // and why holding the stick over while plugging in has always made
                // a GameCube pad drift.
                stored.captured = true;
                stored.stickX = p[3];
                stored.stickY = p[4];
                stored.cStickX = p[5];
                stored.cStickY = p[6];
                stored.triggerL = p[7];
                stored.triggerR = p[8];
            }
            centre = stored;
        }

        pad.stickX = axisFromByte(p[3], centre.stickX);
        pad.stickY = axisFromByte(p[4], centre.stickY);
        pad.cStickX = axisFromByte(p[5], centre.cStickX);
        pad.cStickY = axisFromByte(p[6], centre.cStickY);
        pad.triggerL = triggerFromByte(p[7], centre.triggerL);
        pad.triggerR = triggerFromByte(p[8], centre.triggerR);

        out[static_cast<std::size_t>(port)] = pad;
    }
    return true;
}

// --- the USB half ------------------------------------------------------------------
//
// libusb is opened by name at runtime and its handful of entry points looked up by
// hand. That keeps the adapter genuinely optional: no build dependency, no library
// to ship, and a machine without libusb runs the game exactly as before rather than
// failing to start over a controller nobody has plugged in.

namespace {

using libusb_context = void;
using libusb_device_handle = void;

using InitFn = int (*)(libusb_context**);
using ExitFn = void (*)(libusb_context*);
using OpenVidPidFn = libusb_device_handle* (*)(libusb_context*, std::uint16_t, std::uint16_t);
using CloseFn = void (*)(libusb_device_handle*);
using KernelDriverActiveFn = int (*)(libusb_device_handle*, int);
using DetachKernelDriverFn = int (*)(libusb_device_handle*, int);
using ClaimInterfaceFn = int (*)(libusb_device_handle*, int);
using ReleaseInterfaceFn = int (*)(libusb_device_handle*, int);
using InterruptTransferFn = int (*)(libusb_device_handle*, std::uint8_t, std::uint8_t*, int, int*,
                                    unsigned int);

}  // namespace

struct GcAdapter::Usb {
    void* library = nullptr;
    libusb_context* context = nullptr;
    libusb_device_handle* handle = nullptr;
    bool detachedKernelDriver = false;

    InitFn init = nullptr;
    ExitFn exit = nullptr;
    OpenVidPidFn openVidPid = nullptr;
    CloseFn closeHandle = nullptr;
    KernelDriverActiveFn kernelDriverActive = nullptr;
    DetachKernelDriverFn detachKernelDriver = nullptr;
    ClaimInterfaceFn claimInterface = nullptr;
    ReleaseInterfaceFn releaseInterface = nullptr;
    InterruptTransferFn interruptTransfer = nullptr;

    bool loadLibrary() {
#ifdef FOOTIE_HAS_DLOPEN
        if (library != nullptr) return true;
        for (const char* name : {"libusb-1.0.so.0", "libusb-1.0.so", "libusb-1.0.dylib"}) {
            library = dlopen(name, RTLD_LAZY);
            if (library != nullptr) break;
        }
        if (library == nullptr) return false;

        const auto load = [this](const char* symbol) { return dlsym(library, symbol); };
        init = reinterpret_cast<InitFn>(load("libusb_init"));
        exit = reinterpret_cast<ExitFn>(load("libusb_exit"));
        openVidPid = reinterpret_cast<OpenVidPidFn>(load("libusb_open_device_with_vid_pid"));
        closeHandle = reinterpret_cast<CloseFn>(load("libusb_close"));
        kernelDriverActive =
            reinterpret_cast<KernelDriverActiveFn>(load("libusb_kernel_driver_active"));
        detachKernelDriver =
            reinterpret_cast<DetachKernelDriverFn>(load("libusb_detach_kernel_driver"));
        claimInterface = reinterpret_cast<ClaimInterfaceFn>(load("libusb_claim_interface"));
        releaseInterface = reinterpret_cast<ReleaseInterfaceFn>(load("libusb_release_interface"));
        interruptTransfer =
            reinterpret_cast<InterruptTransferFn>(load("libusb_interrupt_transfer"));

        return init != nullptr && exit != nullptr && openVidPid != nullptr &&
               closeHandle != nullptr && claimInterface != nullptr &&
               releaseInterface != nullptr && interruptTransfer != nullptr;
#else
        return false;
#endif
    }
};

GcAdapter::GcAdapter() : usb_(std::make_unique<Usb>()) {}

GcAdapter::~GcAdapter() { close(); }

bool GcAdapter::isOpen() const { return usb_->handle != nullptr; }

bool GcAdapter::open() {
    if (isOpen()) return true;

    if (!usb_->loadLibrary()) {
        status_ = "libusb is not available, so the GameCube adapter cannot be used";
        return false;
    }
    if (usb_->context == nullptr && usb_->init(&usb_->context) != 0) {
        status_ = "libusb would not start";
        usb_->context = nullptr;
        return false;
    }

    usb_->handle = usb_->openVidPid(usb_->context, kVendorId, kProductId);
    if (usb_->handle == nullptr) {
        // The overwhelmingly common case is simply that nobody owns one, so this is
        // not an error and is said once.
        status_ = "no GameCube adapter found (or no permission to open it — see the "
                  "udev rule in the README)";
        return false;
    }

    // The kernel will have bound its generic HID driver to the interface, and it
    // has to be let go of before we can claim it. This is the step that needs the
    // udev rule: without write access to the device, the detach fails and the
    // adapter looks broken rather than forbidden.
    if (usb_->kernelDriverActive != nullptr && usb_->detachKernelDriver != nullptr &&
        usb_->kernelDriverActive(usb_->handle, kInterface) == 1) {
        if (usb_->detachKernelDriver(usb_->handle, kInterface) == 0) {
            usb_->detachedKernelDriver = true;
        }
    }

    if (usb_->claimInterface(usb_->handle, kInterface) != 0) {
        status_ = "the GameCube adapter is in use by something else (Dolphin, perhaps) "
                  "or needs the udev rule from the README";
        usb_->closeHandle(usb_->handle);
        usb_->handle = nullptr;
        return false;
    }

    // One byte, and it starts streaming. Without it the adapter sits silent and
    // every read times out, which looks exactly like a broken cable.
    std::uint8_t start = kStartStreaming;
    int written = 0;
    usb_->interruptTransfer(usb_->handle, kEndpointOut, &start, 1, &written, 50);

    origins_ = GcOrigins{};
    pads_ = {};
    status_ = "GameCube adapter connected";
    logInfo("input: GameCube adapter (WUP-028) connected");
    return true;
}

void GcAdapter::close() {
    if (usb_->handle != nullptr) {
        usb_->releaseInterface(usb_->handle, kInterface);
        usb_->closeHandle(usb_->handle);
        usb_->handle = nullptr;
    }
    if (usb_->context != nullptr && usb_->exit != nullptr) {
        usb_->exit(usb_->context);
        usb_->context = nullptr;
    }
    pads_ = {};
    origins_ = GcOrigins{};
}

bool GcAdapter::poll() {
    if (!isOpen()) return false;

    // A one-millisecond timeout, called once a frame. The adapter streams faster
    // than the game draws, so there is always a packet waiting and this returns
    // immediately; the timeout only matters when the adapter has been unplugged,
    // and then it costs a millisecond once before the device is dropped.
    std::uint8_t payload[kPayloadBytes] = {};
    int received = 0;
    const int result = usb_->interruptTransfer(usb_->handle, kEndpointIn, payload,
                                               static_cast<int>(sizeof(payload)), &received, 1);

    constexpr int kTimeout = -7;   // LIBUSB_ERROR_TIMEOUT
    if (result == kTimeout) return true;   // nothing new this frame, which is fine
    if (result != 0) {
        logWarn("input: the GameCube adapter stopped responding");
        close();
        return false;
    }

    decodeGcPayload(payload, static_cast<std::size_t>(received), pads_, &origins_);
    return true;
}

int GcAdapter::connectedCount() const {
    int count = 0;
    for (const GcPadState& pad : pads_) {
        if (pad.connected) ++count;
    }
    return count;
}

}  // namespace fb
