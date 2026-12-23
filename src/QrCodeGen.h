#pragma once

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QString>
#include <QVector>

namespace QrCodeGen {

namespace detail {

struct VersionInfo {
    int version;
    int totalCodewords;
    int ecPerBlock;
    int block1Data;
    int block2Count;
    int block2Data;
    int alignPos; // -1 if none (V1), else second coord (6 and alignPos)
};

// ISO/IEC 18004 ECC Level L for Versions 1..6 (Byte mode capacity: 17, 32, 53, 78, 106, 134)
inline const VersionInfo *pickVersion(int byteLen)
{
    static const VersionInfo kTable[] = {
        {1, 26,  7,  19, 0, 0, -1},
        {2, 44,  10, 34, 0, 0, 18},
        {3, 70,  15, 55, 0, 0, 22},
        {4, 100, 20, 80, 0, 0, 26},
        {5, 134, 26, 108, 0, 0, 30},
        {6, 172, 18, 68, 1, 68, 34}, // 2 blocks of 68 data + 18 EC
    };
    for (int i = 0; i < 6; ++i) {
        const int cap = (kTable[i].block2Count > 0)
                            ? (kTable[i].block1Data + kTable[i].block2Count * kTable[i].block2Data)
                            : kTable[i].block1Data;
        if (byteLen + 2 <= cap)
            return &kTable[i];
    }
    return nullptr;
}

inline uchar gfMul(uchar a, uchar b)
{
    uchar r = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1)
            r ^= a;
        const bool hi = (a & 0x80) != 0;
        a <<= 1;
        if (hi)
            a ^= 0x1D;
        b >>= 1;
    }
    return r;
}

inline QVector<uchar> rsGenerator(int degree)
{
    QVector<uchar> poly(degree + 1, 0);
    poly[degree] = 1;
    uchar root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            poly[j] = gfMul(poly[j], root) ^ poly[j + 1];
        }
        poly[degree] = gfMul(poly[degree], root);
        root = gfMul(root, 0x02);
    }
    return poly;
}

inline QVector<uchar> rsRemainder(const QVector<uchar> &data, int ecLen)
{
    const QVector<uchar> gen = rsGenerator(ecLen);
    QVector<uchar> rem(ecLen, 0);
    for (int i = 0; i < data.size(); ++i) {
        const uchar factor = data.at(i) ^ rem.at(0);
        for (int j = 0; j < ecLen - 1; ++j)
            rem[j] = rem.at(j + 1);
        rem[ecLen - 1] = 0;
        for (int j = 0; j < ecLen; ++j)
            rem[j] ^= gfMul(gen.at(j + 1), factor);
    }
    return rem;
}

inline void setModule(QVector<int> &grid, int size, int r, int c, bool dark, bool func = true)
{
    if (r < 0 || r >= size || c < 0 || c >= size)
        return;
    grid[r * size + c] = (dark ? 1 : 0) | (func ? 2 : 0);
}

inline void drawFinder(QVector<int> &grid, int size, int top, int left)
{
    for (int r = -1; r <= 7; ++r) {
        for (int c = -1; c <= 7; ++c) {
            const int rr = top + r;
            const int cc = left + c;
            if (rr < 0 || rr >= size || cc < 0 || cc >= size)
                continue;
            const bool inBox = (r >= 0 && r <= 6 && c >= 0 && c <= 6);
            const bool border = (r == 0 || r == 6 || c == 0 || c == 6);
            const bool core = (r >= 2 && r <= 4 && c >= 2 && c <= 4);
            setModule(grid, size, rr, cc, inBox && (border || core), true);
        }
    }
}

inline void drawAlignment(QVector<int> &grid, int size, int cr, int cc)
{
    for (int r = -2; r <= 2; ++r) {
        for (int c = -2; c <= 2; ++c) {
            const int d = qMax(qAbs(r), qAbs(c));
            setModule(grid, size, cr + r, cc + c, d == 2 || d == 0, true);
        }
    }
}

inline void drawFormatBits(QVector<int> &grid, int size)
{
    // ECC L = 01, Mask 0 = 000 -> 5-bit data = 01000 = 0x08
    int rem = 0x08 << 10;
    for (int i = 4; i >= 0; --i) {
        if (rem & (1 << (i + 10)))
            rem ^= (0x537 << i);
    }
    const int bits = ((0x08 << 10) | rem) ^ 0x5412;

    // First copy around top-left finder: bit 14 -> (8,0) .. bit 0 -> (0,8)
    for (int i = 0; i <= 5; ++i)
        setModule(grid, size, 8, i, ((bits >> (14 - i)) & 1) != 0, true);
    setModule(grid, size, 8, 7, ((bits >> 8) & 1) != 0, true);
    setModule(grid, size, 8, 8, ((bits >> 7) & 1) != 0, true);
    setModule(grid, size, 7, 8, ((bits >> 6) & 1) != 0, true);
    for (int i = 0; i <= 5; ++i)
        setModule(grid, size, 5 - i, 8, ((bits >> (5 - i)) & 1) != 0, true);

    // Second copy: bit 14..8 -> (size-1..size-7, 8), bit 7..0 -> (8, size-8..size-1)
    for (int i = 0; i < 7; ++i)
        setModule(grid, size, size - 1 - i, 8, ((bits >> (14 - i)) & 1) != 0, true);
    for (int i = 0; i < 8; ++i)
        setModule(grid, size, 8, size - 8 + i, ((bits >> (7 - i)) & 1) != 0, true);
}

} // namespace detail

inline QImage encodeToImage(const QString &text, int scale = 6, int quietModules = 4)
{
    const QByteArray utf8 = text.toUtf8();
    const detail::VersionInfo *info = detail::pickVersion(utf8.size());
    if (!info)
        return QImage();

    const int dataCap = info->block1Data + info->block2Count * info->block2Data;

    // Bit buffer: Mode 0100 (Byte), 8-bit char count (V1..V6), payload, terminator, pad bytes
    QVector<uchar> codewords;
    codewords.reserve(dataCap);

    int bitBuf = 0;
    int bitLen = 0;
    auto pushBits = [&](int val, int n) {
        bitBuf = (bitBuf << n) | (val & ((1 << n) - 1));
        bitLen += n;
        while (bitLen >= 8) {
            bitLen -= 8;
            codewords.append(static_cast<uchar>((bitBuf >> bitLen) & 0xFF));
        }
    };

    pushBits(0x4, 4);
    pushBits(utf8.size(), 8);
    for (int i = 0; i < utf8.size(); ++i)
        pushBits(static_cast<uchar>(utf8.at(i)), 8);

    const int maxBits = dataCap * 8;
    const int remBits = maxBits - (codewords.size() * 8 + bitLen);
    pushBits(0, qMin(4, qMax(0, remBits)));
    if (bitLen > 0)
        pushBits(0, 8 - bitLen);

    const uchar padBytes[2] = {0xEC, 0x11};
    int padIdx = 0;
    while (codewords.size() < dataCap)
        codewords.append(padBytes[(padIdx++) & 1]);

    // Split into blocks & compute Reed-Solomon EC
    QVector<QVector<uchar>> dataBlocks;
    QVector<QVector<uchar>> ecBlocks;
    int offset = 0;
    const int totalBlocks = 1 + info->block2Count;
    for (int b = 0; b < totalBlocks; ++b) {
        const int bLen = (b == 0) ? info->block1Data : info->block2Data;
        QVector<uchar> blk;
        blk.reserve(bLen);
        for (int j = 0; j < bLen; ++j)
            blk.append(codewords.at(offset++));
        dataBlocks.append(blk);
        ecBlocks.append(detail::rsRemainder(blk, info->ecPerBlock));
    }

    // Interleave data + EC codewords
    QVector<uchar> allBytes;
    allBytes.reserve(info->totalCodewords);
    const int maxDataLen = qMax(info->block1Data, info->block2Data);
    for (int i = 0; i < maxDataLen; ++i) {
        for (int b = 0; b < totalBlocks; ++b) {
            if (i < dataBlocks.at(b).size())
                allBytes.append(dataBlocks.at(b).at(i));
        }
    }
    for (int i = 0; i < info->ecPerBlock; ++i) {
        for (int b = 0; b < totalBlocks; ++b)
            allBytes.append(ecBlocks.at(b).at(i));
    }

    // Build matrix
    const int size = 17 + info->version * 4;
    QVector<int> grid(size * size, 0); // bit 0: dark, bit 1: reserved/function

    detail::drawFinder(grid, size, 0, 0);
    detail::drawFinder(grid, size, 0, size - 7);
    detail::drawFinder(grid, size, size - 7, 0);

    if (info->alignPos > 0)
        detail::drawAlignment(grid, size, info->alignPos, info->alignPos);

    for (int i = 8; i < size - 8; ++i) {
        detail::setModule(grid, size, 6, i, (i & 1) == 0, true);
        detail::setModule(grid, size, i, 6, (i & 1) == 0, true);
    }
    detail::setModule(grid, size, size - 8, 8, true, true);

    // Reserve format bits before placing data
    for (int i = 0; i <= 8; ++i) {
        if ((grid.at(8 * size + i) & 2) == 0)
            detail::setModule(grid, size, 8, i, false, true);
        if ((grid.at(i * size + 8) & 2) == 0)
            detail::setModule(grid, size, i, 8, false, true);
    }
    for (int i = 0; i < 8; ++i) {
        if ((grid.at(8 * size + (size - 1 - i)) & 2) == 0)
            detail::setModule(grid, size, 8, size - 1 - i, false, true);
        if ((grid.at((size - 1 - i) * size + 8) & 2) == 0)
            detail::setModule(grid, size, size - 1 - i, 8, false, true);
    }

    // Place data bits in zig-zag, applying Mask 0 ((r + c) % 2 == 0)
    int bitIndex = 0;
    const int totalBits = allBytes.size() * 8;
    bool upward = true;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6)
            right = 5;
        for (int step = 0; step < size; ++step) {
            const int r = upward ? (size - 1 - step) : step;
            for (int dx = 0; dx < 2; ++dx) {
                const int c = right - dx;
                if ((grid.at(r * size + c) & 2) != 0)
                    continue;
                bool dark = false;
                if (bitIndex < totalBits) {
                    const uchar byteVal = allBytes.at(bitIndex >> 3);
                    dark = ((byteVal >> (7 - (bitIndex & 7))) & 1) != 0;
                    ++bitIndex;
                }
                if (((r + c) & 1) == 0)
                    dark = !dark;
                detail::setModule(grid, size, r, c, dark, false);
            }
        }
        upward = !upward;
    }

    detail::drawFormatBits(grid, size);

    const int imgModules = size + quietModules * 2;
    const int imgPx = imgModules * scale;
    QImage img(imgPx, imgPx, QImage::Format_RGB32);
    img.fill(Qt::white);

    const QRgb black = qRgb(11, 16, 23);
    for (int r = 0; r < size; ++r) {
        for (int c = 0; c < size; ++c) {
            if ((grid.at(r * size + c) & 1) == 0)
                continue;
            const int y0 = (r + quietModules) * scale;
            const int x0 = (c + quietModules) * scale;
            for (int dy = 0; dy < scale; ++dy) {
                QRgb *row = reinterpret_cast<QRgb *>(img.scanLine(y0 + dy));
                for (int dx = 0; dx < scale; ++dx)
                    row[x0 + dx] = black;
            }
        }
    }
    return img;
}

} // namespace QrCodeGen
