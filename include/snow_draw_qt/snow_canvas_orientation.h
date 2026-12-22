// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QTransform>
#include <cmath>
#include <optional>

// The eight lossless orientations. Like CanvasAxes in the engine, reflect the
// local X axis first and then turn clockwise in screen coordinates.
class SnowCanvasOrientation final {
  public:
    constexpr SnowCanvasOrientation() = default;
    constexpr explicit SnowCanvasOrientation(int quarterTurns, bool mirrored = false)
        : m_turns(static_cast<quint8>(quarterTurns & 3)), m_mirrored(mirrored) {}

    constexpr quint8 turns() const {
        return m_turns;
    }
    constexpr bool mirrored() const {
        return m_mirrored;
    }
    constexpr bool isIdentity() const {
        return !m_mirrored && m_turns == 0;
    }
    constexpr bool swapsAxes() const {
        return (m_turns & 1) != 0;
    }
    constexpr bool operator==(SnowCanvasOrientation other) const {
        return m_turns == other.m_turns && m_mirrored == other.m_mirrored;
    }

    constexpr SnowCanvasOrientation then(SnowCanvasOrientation next) const {
        return SnowCanvasOrientation(next.m_turns + (next.m_mirrored ? -m_turns : m_turns),
                                     m_mirrored != next.m_mirrored);
    }
    constexpr SnowCanvasOrientation inverted() const {
        return m_mirrored ? *this : SnowCanvasOrientation(-m_turns);
    }

    template <class Size> Size mapSize(Size size) const {
        return swapsAxes() ? size.transposed() : size;
    }

    QTransform matrix() const {
        return QTransform::fromScale(m_mirrored ? -1 : 1, 1) * QTransform().rotate(90 * m_turns);
    }
    QTransform anchored(const QRectF& bounds) const {
        const auto axes = matrix();
        const auto offset = bounds.topLeft() - axes.mapRect(bounds).topLeft();
        return axes * QTransform::fromTranslate(offset.x(), offset.y());
    }

    // Import only an exact signed permutation. The caller owns the translation.
    static std::optional<SnowCanvasOrientation> fromTransform(const QTransform& transform) {
        if (transform.m13() != 0 || transform.m23() != 0 || transform.m33() != 1 ||
            !std::isfinite(transform.dx()) || !std::isfinite(transform.dy()))
            return std::nullopt;
        const bool mirror = transform.determinant() < 0;
        const qreal x = mirror ? -transform.m11() : transform.m11();
        const qreal y = mirror ? -transform.m12() : transform.m12();
        const SnowCanvasOrientation result(x == 1 ? 0 : y == 1 ? 1 : x == -1 ? 2 : 3, mirror);
        const auto axes = result.matrix();
        if (axes.m11() != transform.m11() || axes.m12() != transform.m12() ||
            axes.m21() != transform.m21() || axes.m22() != transform.m22())
            return std::nullopt;
        return result;
    }

  private:
    quint8 m_turns = 0;
    bool m_mirrored = false;
};
