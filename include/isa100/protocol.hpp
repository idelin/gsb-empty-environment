#pragma once

#include <cstdint>

namespace isa100 {

// ISA100.11a / IEC 62734 security is applied at two layers.
enum class Layer : std::uint8_t {
    DataLink = 0, // DLL: 40-bit Absolute Slot Number drives the nonce
    Transport = 1, // TL: 32-bit transport time counter drives the nonce
};

// Coarse frame service class used by the key-role policy. The numeric value
// is also encoded in the reference wire envelope's meta byte.
enum class FrameClass : std::uint8_t {
    JoinRequest = 0,     // device -> join/security manager
    JoinResponse = 1,     // join/security manager -> device
    KeyManagement = 2,    // master-key protected key distribution / update
    SessionData = 3,      // ordinary session data
    ControlCommand = 4,   // valve / actuator control (highest blast radius)
    GenericData = 5,
};

const char* layer_name(Layer layer);
const char* frame_class_name(FrameClass frame_class);

} // namespace isa100
