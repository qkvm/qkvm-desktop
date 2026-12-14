#include "screen_shrink.h"

#include <cstddef>
#include <span>

#include <QImage>

#include <qkvm/base/still_shape.h>
#include <qkvm/core/kvmd_answers.h>
#include <qkvm/core/screen_watch.h>

namespace qkvm::ui {

std::optional<QByteArray> shrunkScreen(const QByteArray& jpeg)
{
    // A JPEG is compared, by what it says of its size before a pixel of it is decoded, and only one of the shape a KVM
    // sends, before Qt's decoder sees a byte of it (base/still_shape.h, as the engine holds its stills: the second
    // security review of 0.3.0, 9-C1). Qt's decoder cannot be stopped once it decodes either, and does whatever work a
    // picture asks of it; while one decodes, no screen watch's round ends, and no KVM's alert is told.
    const std::optional<QSize> size = core::kvmd::pictureSize(jpeg);
    if (!jpeg.startsWith("\xff\xd8") || !size || qint64{size->width()} * size->height() <= 0 ||
        qint64{size->width()} * size->height() > core::ScreenWatch::mostPixels) {
        return std::nullopt;
    }
    if (!base::jpegShape(std::as_bytes(std::span(jpeg.constData(), static_cast<std::size_t>(jpeg.size()))))
             .refused.empty()) {
        return std::nullopt;
    }
    const QImage picture = QImage::fromData(jpeg, "JPEG");
    if (picture.isNull() || picture.size() != *size) {
        return std::nullopt;
    }
    const QImage rgb = picture.convertToFormat(QImage::Format_RGB888);
    return core::ScreenWatch::fingerprint(rgb.constBits(), rgb.width(), rgb.height(), rgb.bytesPerLine());
}

} // namespace qkvm::ui
