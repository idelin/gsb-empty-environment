#ifndef TOAST_ROW_CODEC_H
#define TOAST_ROW_CODEC_H

#include "toast/engine.h"

namespace toast {

// Serialize an EncodedRow into the tuple image the embedding row engine would
// place on a heap page. Format (all integers little-endian):
//
//   magic[8] = "TOASTROW"
//   version  u16 = 1
//   count    u16
//   per column:
//     strategy u8, kind u8, inlineAlgo u8, rawSize u32
//     if kind == External: 18-byte ToastPointer wire image
//     else: payloadLength u32 + inlineBytes
//
// Pointer payloads reference chunks in the attached ToastChunkTable; the image
// itself only carries the compact 18-byte pointers.
Bytes serializeEncodedRow(const EncodedRow& row);

// Parse a tuple image produced by serializeEncodedRow. Throws
// ToastError(CorruptData) on bad magic, truncation or invalid tags.
EncodedRow deserializeEncodedRow(ByteView image);

}  // namespace toast

#endif  // TOAST_ROW_CODEC_H
