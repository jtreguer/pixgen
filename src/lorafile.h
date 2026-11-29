#pragma once

#include <QByteArray>
#include <QString>

// Changes to LoRA files that make them work in the pinned sd-cli. Pure: it
// works on the bytes it is given; ModelStore does the reading and writing.
//
// A .safetensors file is an 8-byte little-endian header length, a JSON
// header naming each tensor and where its bytes lie, then the tensor bytes.
// Renaming tensors changes only the header, so the bytes after it are copied
// as they are.
namespace LoraFile {

// The header of a .safetensors file: where its JSON starts and ends.
struct Header {
    QByteArray json;      // the header text
    qint64 dataOffset = 0; // where the tensor bytes start: 8 + the header's length
    bool isValid() const { return dataOffset > 0; }
};

// Reads the header from the start of a file (at least its first 8 bytes,
// and the whole header if it is to be valid). Empty when it is not one.
Header readHeader(const QByteArray &start, QString *error = nullptr);

// "rename-flux2-lora": the diffusers-style tensors of a FLUX.2 klein LoRA
// that the pinned sd-cli does not map (feed-forward, single-block and
// modulation layers) renamed to the Black Forest Labs names it does map,
// every other tensor left as it is (docs/models.md section 5). Returns the
// new header with its 8-byte length in front, padded to a multiple of 8
// with spaces as the format allows, and sets *renamed to how many tensors
// changed name. An empty array and *error when `json` is not a header.
QByteArray renameFlux2(const QByteArray &json, int *renamed = nullptr, QString *error = nullptr);

} // namespace LoraFile
