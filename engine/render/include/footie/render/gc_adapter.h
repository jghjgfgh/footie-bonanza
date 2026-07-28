#pragma once

// The Nintendo GameCube controller adapter, WUP-028 (DESIGN.md 3.6).
//
// Worth the trouble for this game specifically: the GameCube pad is what Super
// Mario Strikers was played on, and its analog triggers and octagonal gate are
// part of why that game feels the way it does.
//
// It needs its own driver because the adapter does not present itself as a
// joystick. It exposes a vendor-specific USB interface, so Linux creates no
// /dev/input device for it, and GLFW — which is where every other pad in this
// engine comes from — never sees it at all. Dolphin and SDL both talk to it
// directly over USB for the same reason, and this is the same approach: claim the
// interface, ask it to start streaming, and decode the packets.
//
// libusb is loaded at runtime rather than linked. The adapter is optional
// hardware; a build that linked libusb would refuse to start on a machine without
// it, and the shipped tarball deliberately has nothing to install. If libusb is
// missing, or no adapter is plugged in, everything here reports zero ports and the
// rest of the game neither knows nor cares.

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace fb {

// One port's worth of controller, decoded. Analog values are already normalised:
// sticks to [-1, 1] with the unit's own centre removed, triggers to [0, 1].
struct GcPadState {
    bool connected = false;
    bool wireless = false;    // a WaveBird reports differently and has no rumble

    float stickX = 0.0f;
    float stickY = 0.0f;      // positive is up, matching every other pad here
    float cStickX = 0.0f;
    float cStickY = 0.0f;
    float triggerL = 0.0f;
    float triggerR = 0.0f;

    bool a = false;
    bool b = false;
    bool x = false;
    bool y = false;
    bool z = false;
    bool l = false;           // the click at the bottom of the trigger
    bool r = false;
    bool start = false;
    bool dpadUp = false;
    bool dpadDown = false;
    bool dpadLeft = false;
    bool dpadRight = false;
};

inline constexpr int kGcPorts = 4;

// The 37-byte payload the adapter streams: a leading 0x21, then nine bytes per
// port. Split out from the USB plumbing and left pure so it can be tested against
// captured packets, which is the only part of this that can be tested at all
// without the hardware in hand.
//
// `origins` holds each port's stick centre. A GameCube stick does not rest at 128
// — every unit is a little off, and the same pad reads differently from one plug-in
// to the next — so the first packet after a controller appears is taken as its
// centre, exactly as the console did on boot. Pass nullptr to skip calibration and
// read raw.
struct GcOrigins {
    struct Port {
        bool captured = false;
        std::uint8_t stickX = 128;
        std::uint8_t stickY = 128;
        std::uint8_t cStickX = 128;
        std::uint8_t cStickY = 128;
        std::uint8_t triggerL = 0;
        std::uint8_t triggerR = 0;
    };
    std::array<Port, kGcPorts> ports{};
};

// Decodes one payload. Returns false for anything that is not a 37-byte packet
// with the expected leading byte, which is what arrives if the interface has been
// claimed by something else.
bool decodeGcPayload(const std::uint8_t* payload, std::size_t length,
                     std::array<GcPadState, kGcPorts>& out, GcOrigins* origins);

class GcAdapter {
public:
    GcAdapter();
    ~GcAdapter();

    GcAdapter(const GcAdapter&) = delete;
    GcAdapter& operator=(const GcAdapter&) = delete;

    // Looks for an adapter and starts it streaming. Safe to call repeatedly: it is
    // how hot-plug works, and it does nothing when already open.
    bool open();
    void close();
    bool isOpen() const;

    // Reads whatever has arrived since the last call. Non-blocking in practice —
    // the transfer is given a one-millisecond timeout — so it is safe in the frame
    // loop. Returns false if the adapter has gone away, which is the signal to
    // close and try open() again later.
    bool poll();

    const std::array<GcPadState, kGcPorts>& pads() const { return pads_; }
    int connectedCount() const;

    // Why there is no adapter: no libusb, no device, or no permission to open it.
    // Shown once in the log rather than every frame, because the common case is a
    // player who simply does not own one.
    const std::string& status() const { return status_; }

private:
    struct Usb;
    std::unique_ptr<Usb> usb_;
    std::array<GcPadState, kGcPorts> pads_{};
    GcOrigins origins_{};
    std::string status_;
};

}  // namespace fb
