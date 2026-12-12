// SPDX-License-Identifier: GPL-3.0-or-later
#include "snowimageqtcodec.h"
#include "snowimagepngcrc_p.h"
#include "snow_shot/image/screenshotanimationsource.h"

#include <QtEndian>

#include <algorithm>
#include <numeric>
#include <utility>

namespace snow_shot::image_codec {
namespace {
// APNG stores seconds as a pair of unsigned 16-bit integers. Recover fractional
// frame rates from the decoder's truncated nanoseconds, including 1/60 s.
std::pair<quint16, quint16> frameDelay(qint64 ns) {
    constexpr qint64 second = 1'000'000'000;
    constexpr qint64 limit = 65535;
    const auto divisor = std::gcd(ns, second);
    if (ns / divisor <= limit && second / divisor <= limit)
        return {quint16(ns / divisor), quint16(second / divisor)};
    const auto maximum = std::min(limit, limit * second / ns);
    for (qint64 denominator = 1; denominator <= maximum; ++denominator) {
        const auto numerator = (ns * denominator + second - 1) / second;
        if (numerator * second / denominator == ns)
            return {quint16(numerator), quint16(denominator)};
    }
    // A very long WebP delay may not have an exact APNG representation.
    return {quint16((ns * maximum + second / 2) / second), quint16(maximum)};
}

void append32(QByteArray& bytes, quint32 value) {
    const auto bigEndian = qToBigEndian(value);
    bytes.append(reinterpret_cast<const char*>(&bigEndian), 4);
}

void finishChunk(QByteArray& bytes, qsizetype start) {
    qToBigEndian(static_cast<quint32>(bytes.size() - start - 8), bytes.data() + start);
    const auto contents =
        std::span(bytes.constData() + start + 4, std::size_t(bytes.size() - start - 4));
    append32(bytes, pngCrc(std::as_bytes(contents)));
}

void appendChunk(QByteArray& bytes, const char* type, QByteArrayView payload) {
    const auto start = bytes.size();
    append32(bytes, 0);
    bytes.append(type, 4);
    bytes.append(payload);
    finishChunk(bytes, start);
}

// Reuse the ordinary streaming PNG encoder even on builds without libpng APNG
// extensions. Each frame replaces the entire canvas, including transparent pixels.
bool appendFrame(QByteArray& bytes, quint32& sequence, const QByteArray& png,
                 const ScreenshotAnimationSource& source, qsizetype index, qint64 byteLimit) {
    constexpr qsizetype headerSize = 33; // signature and IHDR
    if (png.size() < headerSize || png[24] != 8 || png[25] != 6 ||
        (index && QByteArrayView(png).first(headerSize) != QByteArrayView(bytes).first(headerSize)))
        return false;
    if (!index) {
        bytes.append(png.constData(), headerSize);
        appendChunk(bytes, "sRGB", QByteArrayView("\0", 1));
        QByteArray control;
        append32(control, static_cast<quint32>(source.frameDurationsNs.size()));
        append32(control, static_cast<quint32>(source.totalPlayCount));
        appendChunk(bytes, "acTL", control);
    }
    const auto [numerator, denominator] = frameDelay(source.frameDurationsNs[index]);
    QByteArray frame;
    append32(frame, sequence++);
    frame.append(png.constData() + 16, 8); // IHDR dimensions
    frame.append(8, '\0');                 // origin
    append32(frame, (quint32(numerator) << 16) | denominator);
    frame.append(2, '\0'); // keep, source
    appendChunk(bytes, "fcTL", frame);

    // Coalesce IDAT payloads so chunk metadata stays bounded by the frame count.
    const auto start = bytes.size();
    append32(bytes, 0);
    bytes.append(index ? "fdAT" : "IDAT", 4);
    if (index)
        append32(bytes, sequence++);
    const auto dataStart = bytes.size();
    for (qsizetype pos = headerSize; pos <= png.size() - 12;) {
        const auto length = qFromBigEndian<quint32>(png.constData() + pos);
        if (length > png.size() - pos - 12)
            return false;
        if (QByteArrayView(png).sliced(pos + 4, 4) == "IDAT") {
            if (bytes.size() + length + 16 > byteLimit)
                return false;
            bytes.append(png.constData() + pos + 8, length);
        }
        pos += length + 12;
    }
    if (dataStart == bytes.size())
        return false;
    finishChunk(bytes, start);
    return true;
}
} // namespace

std::shared_ptr<const ScreenshotAnimationSource>
transformAnimationToApng(const std::shared_ptr<const ScreenshotAnimationSource>& source,
                         QSize outputSize, const std::function<QImage(const QImage&)>& transform,
                         qint64 byteLimit, const AnimationAllocationCheck& allocationCheck,
                         const AnimationCancellationCheck& cancelled) {
    if (!source || !source->isAnimated() || outputSize.isEmpty() || !transform || byteLimit <= 0 ||
        source->totalPlayCount > 0x7fffffffU || (cancelled && cancelled()))
        return {};
    const qint64 pixels = qint64(outputSize.width()) * outputSize.height();
    if (pixels > 64'000'000)
        return {};
    snow::image::EncodeOptions options;
    options.compression_level = 3;
    const auto codec = encodeWorkingBytes(outputSize, snow::image::Format::png, options);
    if (!codec)
        return {};
    QByteArray bytes;
    quint32 sequence = 0;
    // Keep only the current decoded frame, the composed frame and the PNG being
    // appended. Include encoder scratch and buffer growth in the decoder admission.
    auto decoder = openAnimationDecoder(
        source, nullptr,
        [&](qint64 required) {
            return !allocationCheck ||
                   allocationCheck(required + *codec + 16 * pixels + 2 * bytes.size() + 128 * 1024);
        },
        cancelled);
    if (!decoder)
        return {};
    for (qsizetype i = 0; i < source->frameDurationsNs.size(); ++i) {
        const auto duration = source->frameDurationsNs[i];
        if (duration <= 0 || duration > 65'535'000'000'000LL ||
            !decoder->advance(nullptr, cancelled))
            return {};
        const auto frame = decoder->snapshot();
        if (frame.isNull() || (cancelled && cancelled()))
            return {};
        const auto image = transform(frame);
        if (image.isNull() || image.size() != outputSize || (cancelled && cancelled()))
            return {};
        auto rows = srgbRowSource(image);
        // Even an opaque frame must use the same RGBA layout as transparent frames.
        rows.isKnownOpaque = false;
        rows.classifyAlpha = {};
        rows.cancellationRequested = cancelled;
        const auto png = encodePng(rows, options.compression_level);
        if (!appendFrame(bytes, sequence, png, *source, i, byteLimit))
            return {};
    }
    decoder.reset();
    appendChunk(bytes, "IEND", {});
    // Admit and validate the exact bytes that will be persisted before replacing anything.
    return decodeAnimationSource(bytes, nullptr, cancelled, allocationCheck);
}
} // namespace snow_shot::image_codec
