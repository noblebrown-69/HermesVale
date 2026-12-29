// Pixel bridge codec: the in-game addon paints a strip of solid colour cells
// along the top edge of the WoW client; the HUD reads those pixels and decodes
// questions and dock control messages. Pure codec here (no window access).
//
// Cell: one solid square. Each channel is 0 or 255, so one cell carries 3 bits
// (R = bit 2, G = bit 1, B = bit 0). The strip starts with a calibration
// preamble of 4 white cells then 4 black cells, which gives the cell pitch.
// Data cells follow, row-major from the top-left, 3 bits each, MSB first.
//
// Frame bytes:
//   B6 47 | ver=1 | type | seq | bot | page | pages | len | payload[len] | crcHi crcLo
// crc16-CCITT (poly 0x1021, init 0xFFFF) over every byte before the crc.
// Types: 1 question, 2 panel open, 3 panel close, 4 dock on, 5 dock off, 6 nudge, 7 live state.
// Question payload: u16 x, y, w, h (0..10000, 0xFFFF = no rect), then UTF-8 text.
// Panel open / dock on payload: u16 x, y, w, h. Nudge payload: i16 dx, i16 dy.
#pragma once

#include "dock.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hv {

enum class PixelMsgType : std::uint8_t {
    Question = 1,
    PanelOpen = 2,
    PanelClose = 3,
    DockOn = 4,
    DockOff = 5,
    Nudge = 6,
    LiveState = 7,
};

struct PixelFrame {
    PixelMsgType type = PixelMsgType::Question;
    std::uint8_t seq = 0;
    std::uint8_t bot = 0;    // 1-based bot index in the addon's bot list; 0 = default
    std::uint8_t page = 0;
    std::uint8_t pages = 1;
    std::string payload;
};

struct PixelMessage {
    PixelMsgType type = PixelMsgType::Question;
    std::uint8_t seq = 0;
    std::uint8_t bot = 0;
    NormalizedRect rect;
    std::string text;   // question text
    int nudgeX = 0;
    int nudgeY = 0;
};

std::uint16_t crc16ccitt(const std::uint8_t* data, std::size_t n);

// Serializes one frame including crc.
std::vector<std::uint8_t> encodePixelFrame(const PixelFrame& f);

// Parses one frame; checks magic, version, length and crc.
bool decodePixelFrame(const std::vector<std::uint8_t>& bytes, PixelFrame& out);

// Frame bytes -> cell values (0..7), preamble included.
std::vector<std::uint8_t> frameToCells(const std::vector<std::uint8_t>& frame);

// Cell values (0..7) -> frame bytes, skipping the preamble. Stops after one full frame.
bool cellsToFrame(const std::vector<std::uint8_t>& cells, std::vector<std::uint8_t>& frame);

// RGB image of the top band of the WoW client, 3 bytes per pixel.
struct RgbImage {
    int w = 0;
    int h = 0;
    std::vector<std::uint8_t> rgb;
};

// Finds the preamble, measures the cell pitch, reads cells and decodes one frame.
bool decodePixelStrip(const RgbImage& img, PixelFrame& out);

// Reassembles multi-page messages. Feed decoded frames; returns true when a
// complete message is ready. Duplicate seq numbers are reported once.
class PixelAssembler {
public:
    bool feed(const PixelFrame& f, PixelMessage& out);

private:
    int lastSeq_ = -1;
    int curSeq_ = -1;
    std::uint8_t pages_ = 0;
    std::vector<std::string> parts_;
    std::vector<bool> got_;
    PixelFrame first_;
};

bool captureWowTopBand(const ScreenRect& client, int bandHeight, RgbImage& out);

}  // namespace hv
