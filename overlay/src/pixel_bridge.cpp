// Pixel bridge codec implementation.
#include "pixel_bridge.hpp"

#include <algorithm>
#include <cmath>

namespace hv {

std::uint16_t crc16ccitt(const std::uint8_t* data, std::size_t n) {
    std::uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= static_cast<std::uint16_t>(data[i]) << 8;
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 0x8000) ? static_cast<std::uint16_t>((crc << 1) ^ 0x1021)
                                 : static_cast<std::uint16_t>(crc << 1);
        }
    }
    return crc;
}

std::vector<std::uint8_t> encodePixelFrame(const PixelFrame& f) {
    std::vector<std::uint8_t> b = {0xB6, 0x47, 1, static_cast<std::uint8_t>(f.type), f.seq, f.bot,
                                   f.page, f.pages,
                                   static_cast<std::uint8_t>(std::min<std::size_t>(f.payload.size(), 255))};
    b.insert(b.end(), f.payload.begin(), f.payload.begin() + b[8]);
    const std::uint16_t c = crc16ccitt(b.data(), b.size());
    b.push_back(static_cast<std::uint8_t>(c >> 8));
    b.push_back(static_cast<std::uint8_t>(c & 0xFF));
    return b;
}

bool decodePixelFrame(const std::vector<std::uint8_t>& b, PixelFrame& out) {
    if (b.size() < 11 || b[0] != 0xB6 || b[1] != 0x47 || b[2] != 1) return false;
    const std::size_t len = b[8];
    if (b.size() < 9 + len + 2) return false;
    const std::uint16_t want = static_cast<std::uint16_t>((b[9 + len] << 8) | b[10 + len]);
    if (crc16ccitt(b.data(), 9 + len) != want) return false;
    if (b[3] < 1 || b[3] > 7 || b[7] == 0 || b[6] >= b[7]) return false;
    out.type = static_cast<PixelMsgType>(b[3]);
    out.seq = b[4];
    out.bot = b[5];
    out.page = b[6];
    out.pages = b[7];
    out.payload.assign(b.begin() + 9, b.begin() + 9 + static_cast<std::ptrdiff_t>(len));
    return true;
}

std::vector<std::uint8_t> frameToCells(const std::vector<std::uint8_t>& frame) {
    std::vector<std::uint8_t> cells = {7, 7, 7, 7, 0, 0, 0, 0};
    std::uint32_t acc = 0;
    int bits = 0;
    for (std::uint8_t byte : frame) {
        acc = (acc << 8) | byte;
        bits += 8;
        while (bits >= 3) {
            bits -= 3;
            cells.push_back(static_cast<std::uint8_t>((acc >> bits) & 7));
        }
    }
    if (bits > 0) cells.push_back(static_cast<std::uint8_t>((acc << (3 - bits)) & 7));
    return cells;
}

bool cellsToFrame(const std::vector<std::uint8_t>& cells, std::vector<std::uint8_t>& frame) {
    frame.clear();
    if (cells.size() < 8) return false;
    for (int i = 0; i < 4; ++i) {
        if (cells[i] != 7 || cells[i + 4] != 0) return false;
    }
    std::uint32_t acc = 0;
    int bits = 0;
    std::size_t need = 0;
    for (std::size_t i = 8; i < cells.size(); ++i) {
        acc = (acc << 3) | (cells[i] & 7);
        bits += 3;
        while (bits >= 8) {
            bits -= 8;
            frame.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFF));
            if (frame.size() == 9) need = 9 + frame[8] + 2;
            if (need && frame.size() == need) return true;
        }
    }
    return false;
}

namespace {
int quant(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    return ((r >= 128) << 2) | ((g >= 128) << 1) | (b >= 128);
}
int px(const RgbImage& im, int x, int y) {
    const std::size_t i = (static_cast<std::size_t>(y) * im.w + x) * 3;
    return quant(im.rgb[i], im.rgb[i + 1], im.rgb[i + 2]);
}

bool parseMessage(const PixelFrame& f, PixelMessage& out) {
    out = {};
    out.type = f.type;
    out.seq = f.seq;
    out.bot = f.bot;
    const std::string& p = f.payload;
    auto u16 = [&](std::size_t i) { return (static_cast<int>(static_cast<std::uint8_t>(p[i])) << 8) | static_cast<std::uint8_t>(p[i + 1]); };
    const bool hasRect = f.type == PixelMsgType::Question || f.type == PixelMsgType::PanelOpen || f.type == PixelMsgType::DockOn;
    if (hasRect && p.size() >= 8) {
        const int x = u16(0), y = u16(2), w = u16(4), h = u16(6);
        if (!(x == 0xFFFF || y == 0xFFFF || w == 0xFFFF || h == 0xFFFF) && w > 0 && h > 0 &&
            x <= 10000 && y <= 10000 && w <= 10000 && h <= 10000) {
            out.rect.valid = true;
            out.rect.x = x / 10000.0f;
            out.rect.y = y / 10000.0f;
            out.rect.w = w / 10000.0f;
            out.rect.h = h / 10000.0f;
        }
    }
    if (f.type == PixelMsgType::Question) out.text = p.size() > 8 ? p.substr(8) : std::string();
    if (f.type == PixelMsgType::LiveState) out.text = p;
    if (f.type == PixelMsgType::Nudge && p.size() >= 4) {
        out.nudgeX = static_cast<std::int16_t>(u16(0));
        out.nudgeY = static_cast<std::int16_t>(u16(2));
    }
    return true;
}
}  // namespace

bool decodePixelStrip(const RgbImage& img, PixelFrame& out) {
    if (img.w < 16 || img.h < 2 || img.rgb.size() < static_cast<std::size_t>(img.w) * img.h * 3) return false;
    for (int y = 0; y < std::min(img.h, 6); ++y) {
        int x = 0;
        while (x < img.w && px(img, x, y) != 7) ++x;
        if (x > 3) continue;
        const int whiteStart = x;
        while (x < img.w && px(img, x, y) == 7) ++x;
        const int whiteLen = x - whiteStart;
        const int blackStart = x;
        while (x < img.w && px(img, x, y) == 0) ++x;
        const int blackLen = x - blackStart;
        if (whiteLen < 8 || blackLen < 8) continue;
        if (std::abs(whiteLen - blackLen) > std::max(2, whiteLen / 4)) continue;
        const double pitch = (whiteLen + blackLen) / 8.0;
        if (pitch < 2.0) continue;
        const int cols = static_cast<int>((img.w - whiteStart) / pitch);
        const int rows = static_cast<int>(img.h / pitch);
        if (cols < 9 || rows < 1) continue;
        std::vector<std::uint8_t> cells;
        for (int r = 0; r < rows; ++r) {
            const int cy = static_cast<int>((r + 0.5) * pitch);
            if (cy >= img.h) break;
            for (int c = 0; c < cols; ++c) {
                const int cx = whiteStart + static_cast<int>((c + 0.5) * pitch);
                if (cx >= img.w) break;
                cells.push_back(static_cast<std::uint8_t>(px(img, cx, cy)));
            }
        }
        std::vector<std::uint8_t> frame;
        if (cellsToFrame(cells, frame) && decodePixelFrame(frame, out)) return true;
    }
    return false;
}

bool PixelAssembler::feed(const PixelFrame& f, PixelMessage& out) {
    if (static_cast<int>(f.seq) == lastSeq_) return false;
    PixelFrame full = f;
    if (f.pages > 1) {
        if (f.page == 0 || static_cast<int>(f.seq) != curSeq_) {
            curSeq_ = f.seq;
            pages_ = f.pages;
            parts_.assign(f.pages, std::string());
            got_.assign(f.pages, false);
            first_ = f;
        }
        if (f.pages != pages_ || f.page >= parts_.size()) return false;
        parts_[f.page] = f.payload;
        got_[f.page] = true;
        std::string joined;
        for (std::size_t i = 0; i < parts_.size(); ++i) {
            if (!got_[i]) return false;
            joined += parts_[i];
        }
        full = first_;
        full.payload = joined;
        curSeq_ = -1;
    }
    lastSeq_ = f.seq;
    return parseMessage(full, out);
}

}  // namespace hv
