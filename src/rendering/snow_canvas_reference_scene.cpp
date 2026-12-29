#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_canvas_reference_scene.h"

#include "snow_canvas_pen_mask_atlas.h"
#include "snow_canvas_filter_tile_cache.h"

#include <QtMath>

#include <cmath>
#include <limits>

namespace {
// A filter needs its sampling halo only for pixels inside its output. Keep
// distant parts of a long dirty strip out of the temporary sampling surface.
// Limit fragmentation since the renderer checks pairs of sampling surfaces
// for overlap after expanding each filter layer.
QRegion effectBounds(const snow_canvas_renderer::SceneExecutionPlan& plan, const QRegion& damage) {
    constexpr int maxRects = 8;
    QRegion bounds;
    QRect enclosing;
    const auto include = [&](const auto& effects) {
        for (const auto& effect : effects) {
            const auto rect = effect.logicalBounds.toAlignedRect();
            if (effect.effective && damage.intersects(rect)) {
                enclosing |= rect;
                if (bounds.rectCount() <= maxRects)
                    bounds |= rect;
            }
        }
    };
    include(plan.filters);
    include(plan.restorations);
    return bounds.rectCount() <= maxRects ? bounds : QRegion(enclosing);
}
} // namespace

SnowCanvasReferenceScene::~SnowCanvasReferenceScene() {
    snow_canvas_filter_tile_cache::invalidateNamespace(this);
}

std::uint64_t SnowCanvasReferenceScene::viewportId() const {
    std::uint64_t id = 0;
    m_viewport.id(&id);
    return id;
}

QRegion SnowCanvasReferenceScene::invalidateCanvasRegion(const QRectF& bounds,
                                                         const QTransform& canvasToView) {
    if (m_image.isNull() || bounds.isEmpty())
        return {};
    const QRegion source(sourceTransform().mapRect(bounds).adjusted(-2, -2, 2, 2).toAlignedRect());
    const auto damage = snow_canvas_damage::backdropDamage(m_displayCache, 1.0, source);
    m_pendingDamage += damage.intersected(m_image.rect());
    snow_canvas_filter_tile_cache::invalidateRegion(this, damage, 1.0);
    return mapSourceDamage(damage, canvasToView);
}

void SnowCanvasReferenceScene::clearRenderState() {
    m_image = {};
    m_pendingDamage = {};
    m_backgroundRenderer = nullptr;
    m_displayCache.clearRenderState();
    m_penMasks.clear();
    snow_canvas_filter_tile_cache::invalidateNamespace(this);
}

void SnowCanvasReferenceScene::reset() {
    if (!m_viewport.isValid() && m_image.isNull()) {
        return;
    }
    clearRenderState();
    m_viewport.reset();
    m_displayCache.reset({255, 255, 255, 255});
    m_reference = {};
    m_pixelSize = {};
}

SnowCanvasReferenceScene::SyncResult
SnowCanvasReferenceScene::sync(SnowRuntime runtime,
                               const SnowCanvasFilterRenderReference& reference,
                               const QTransform& canvasToView) {
    const QRectF bounds = reference.canvasRect;
    const qreal scale = reference.pixelsPerCanvasUnit;
    const double width = std::ceil(bounds.width() * scale);
    const double height = std::ceil(bounds.height() * scale);
    if (runtime == nullptr || !bounds.isValid() || !std::isfinite(bounds.x()) ||
        !std::isfinite(bounds.y()) || !std::isfinite(scale) || scale <= 0 ||
        !std::isfinite(width) || !std::isfinite(height) || width < 1 || height < 1 ||
        width >= std::numeric_limits<int>::max() || height >= std::numeric_limits<int>::max()) {
        reset();
        return {};
    }
    const QSize pixelSize(static_cast<int>(width), static_cast<int>(height));
    if (!m_viewport.isValid() || m_viewport.runtime() != runtime ||
        m_reference.canvasRect != bounds || m_reference.pixelsPerCanvasUnit != scale) {
        reset();
        auto config = snow_canvas_viewport::defaultEngineConfig();
        config.min_zoom = qMin(config.min_zoom, scale);
        config.max_zoom = qMax(config.max_zoom, scale);
        if (!m_viewport.create(runtime, config) ||
            snow_viewport_set_surface_size(
                runtime, m_viewport.get(), static_cast<std::uint32_t>(pixelSize.width()),
                static_cast<std::uint32_t>(pixelSize.height())) != SNOW_OK ||
            snow_viewport_set_camera(runtime, m_viewport.get(), bounds.x() + width / (2 * scale),
                                     bounds.y() + height / (2 * scale), scale) != SNOW_OK) {
            reset();
            return {};
        }
        m_reference = reference;
        m_pixelSize = pixelSize;
    }
    const auto previousRevision = m_displayCache.patchCursor().scene_revision;
    const bool hadFilters = !m_displayCache.filterIndices().empty();
    if (!m_displayCache.sync(runtime, m_viewport.get())) {
        return {};
    }
    const bool active = !m_displayCache.filterIndices().empty();
    if (!hadFilters && !active)
        return {};

    const QRect sourceRect(QPoint(), m_pixelSize);
    QRegion damage;
    if (hadFilters != active) {
        // Switching between direct and resampled painting can change every source pixel,
        // including the host backdrop and annotations far away from the edited filter.
        damage = sourceRect;
    } else if (previousRevision != m_displayCache.patchCursor().scene_revision) {
        // The scene patch already accounts for filter order on both sides of the edit.
        damage = m_displayCache.sceneDirtyRectCount() == 0
                     ? QRegion(sourceRect)
                     : snow_canvas_display::dirtyRectsToRegion(m_displayCache.sceneDirtyRects(),
                                                               m_displayCache.sceneDirtyRectCount(),
                                                               sourceRect);
    }
    if (active) {
        // Consume each patch before another sync replaces its dirty rectangles and mask deltas.
        m_penMasks.beginFrame(this, m_displayCache.sceneInfo(), 1.0, &m_displayCache);
        if (!m_image.isNull())
            m_pendingDamage += damage;
        damage += snow_canvas_damage::backdropDamage(m_displayCache, 1.0,
                                                     m_displayCache.spotlightDamage());
    } else {
        clearRenderState();
    }
    return {active, mapSourceDamage(damage, canvasToView)};
}

QTransform SnowCanvasReferenceScene::sourceTransform() const {
    const auto scale = m_reference.pixelsPerCanvasUnit;
    return QTransform(scale, 0, 0, scale, -m_reference.canvasRect.x() * scale,
                      -m_reference.canvasRect.y() * scale);
}

QRegion SnowCanvasReferenceScene::mapViewDamage(const QRegion& damage,
                                                const QTransform& canvasToView) const {
    QRegion result;
    const auto viewToCanvas = canvasToView.inverted();
    const auto transform = sourceTransform();
    for (const QRect& rect : damage)
        result += transform.mapRect(viewToCanvas.mapRect(QRectF(rect))).toAlignedRect();
    return result;
}

QRegion SnowCanvasReferenceScene::mapSourceDamage(const QRegion& damage,
                                                  const QTransform& canvasToView) const {
    QRegion result;
    if (damage.isEmpty())
        return result;
    const auto sourceToCanvas = sourceTransform().inverted();
    for (const QRect& rect : damage.intersected(QRect(QPoint(), m_pixelSize))) {
        // Presentation can sample a neighboring source pixel during linear resampling.
        result += canvasToView.mapRect(sourceToCanvas.mapRect(QRectF(rect).adjusted(-1, -1, 1, 1)))
                      .toAlignedRect();
    }
    return result;
}

QRegion SnowCanvasReferenceScene::backdropDamage(
    const QRegion& viewDamage, const QTransform& canvasToView,
    const snow_canvas_damage::ImageFootprints& originals) const {
    // An offscreen change may feed an in-bounds lens or filter. Clip after propagation.
    const auto damage = snow_canvas_damage::backdropDamage(
        m_displayCache, 1.0, mapViewDamage(viewDamage, canvasToView), originals);
    return viewDamage + mapSourceDamage(damage, canvasToView);
}

SnowCanvasReferenceScene::RenderResult SnowCanvasReferenceScene::render(
    SnowRuntime runtime, const SnowCanvasFilterRenderReference& reference,
    const snow_canvas_renderer::SceneRenderRequest& request, const QTransform& canvasToView) {
    if (request.painter == nullptr || !sync(runtime, reference, canvasToView).active)
        return RenderResult::NotUsed;

    const auto backgroundRevision =
        request.backgroundRenderer != nullptr ? request.backgroundRenderer->contentRevision() : 0;
    const auto originalBackgroundRevision =
        request.backgroundRenderer != nullptr
            ? request.backgroundRenderer->originalBackgroundRevision()
            : 0;
    const bool originalBackgroundChanged =
        m_backgroundRenderer != request.backgroundRenderer ||
        m_originalBackgroundRevision != originalBackgroundRevision;
    if (originalBackgroundChanged)
        snow_canvas_filter_tile_cache::invalidateNamespace(this);
    const auto purpose = request.backgroundContext != nullptr
                             ? request.backgroundContext->purpose
                             : SnowCanvasRenderContext::Purpose::Widget;
    auto sourceRequest = request;
    sourceRequest.spotlightCutouts = m_displayCache.spotlightCutouts();
    sourceRequest.spotlightCutoutCount = m_displayCache.spotlightCutoutCount();
    const auto spotlightKey = snow_canvas_renderer::spotlightFingerprint(sourceRequest);
    const bool fullRebuild =
        m_image.isNull() || m_spotlightFingerprint != spotlightKey || originalBackgroundChanged ||
        m_backgroundRevision != backgroundRevision || m_renderPurpose != purpose ||
        m_clearBackgroundEnabled != request.clearBackgroundEnabled ||
        m_font != request.painter->font() || m_renderHints != request.painter->renderHints();
    const QRegion damage = fullRebuild ? QRegion(QRect(QPoint(), m_pixelSize)) : m_pendingDamage;
    const bool rebuild = !damage.isEmpty();
    if (rebuild) {
        if (m_image.isNull()) {
            m_image = snowCanvasAllocateImage(m_pixelSize, QImage::Format_ARGB32_Premultiplied);
            if (m_image.isNull())
                return RenderResult::NotUsed;
        }
        const QColor clearColor =
            request.clearBackgroundEnabled
                ? snow_canvas_renderer::toQColor(m_displayCache.sceneInfo().clear_color)
                : QColor(Qt::transparent);
        const auto& plan = m_displayCache.executionPlan(1.0);
        sourceRequest.replaceTargetPixels = clearColor.alpha() == 0;
        QRegion filtered;
        // Keep scratch local to effects even on the first frame after a resize.
        // With a nontransparent clear the two passes could round differently.
        if (sourceRequest.replaceTargetPixels && !sourceRequest.forceBackgroundRaster)
            filtered = damage.intersected(effectBounds(plan, damage));
        const bool split = !filtered.isEmpty() && filtered != damage;
        SnowCanvasRenderContext context{m_image.rect(), damage, sourceTransform(), 1.0, purpose};
        QPainter painter(&m_image);
        snow_canvas_renderer::copyPainterFontAndHints(painter, *request.painter);
        painter.setClipRegion(damage);
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        // The host replaces every exposed pixel, including transparent ones.
        // This also applies to a moving strip on an existing reference.
        const bool copyBackground =
            split && reference.replacesReferenceBackground && request.backgroundRenderer &&
            !request.backgroundImage && plan.restorationIndices.empty() &&
            context.canvasToViewTransform.mapRect(reference.canvasRect) == QRectF(m_image.rect());
        if (copyBackground) {
            // Never seed filtered output with its raw source. A failed filter
            // must leave the same clear pixels as a regular reference rebuild.
            painter.setClipRegion(filtered);
            painter.fillRect(m_image.rect(), clearColor);
            context.exposedRegion = damage - filtered;
            painter.setClipRegion(context.exposedRegion);
            request.backgroundRenderer->renderBeforeCanvas(painter, context);
        } else {
            painter.fillRect(m_image.rect(), clearColor);
        }
        painter.restore();
        sourceRequest.painter = &painter;
        sourceRequest.displayInfo = &m_displayCache.sceneInfo();
        sourceRequest.sceneItems = m_displayCache.sceneItems();
        sourceRequest.sceneItemCount = m_displayCache.sceneItemCount();
        sourceRequest.candidateIndices = nullptr;
        sourceRequest.candidateCount = 0;
        sourceRequest.backgroundContext = &context;
        sourceRequest.displayCache = &m_displayCache;
        sourceRequest.penMaskAtlas = &m_penMasks;
        sourceRequest.enableFilterTileCache = false;
        sourceRequest.enableOriginalBackgroundCache = true;
        sourceRequest.cacheNamespace = this;
        sourceRequest.executionPlan = &plan;
        sourceRequest.diagnostics = nullptr;
        const auto render = [&](const QRegion& region) {
            painter.setClipRegion(region);
            context.exposedRegion = region;
            sourceRequest.exposedRegion = region;
            return snow_canvas_renderer::renderSceneItems(sourceRequest);
        };
        bool complete;
        if (split) {
            painter.save();
            if (copyBackground)
                sourceRequest.backgroundRenderer = nullptr;
            complete = render(damage - filtered);
            painter.restore();
            // The renderer expands the input independently of this output clip.
            sourceRequest.backgroundRenderer = request.backgroundRenderer;
            complete = render(filtered) && complete;
        } else {
            complete = render(damage);
        }
        painter.end();
        // Keep the entire update pending until both passes succeed, even
        // when the next paint has the same scene and backdrop revisions.
        m_pendingDamage = complete ? QRegion{} : damage;
        if (complete) {
            m_spotlightFingerprint = spotlightKey;
            m_backgroundRevision = backgroundRevision;
            m_originalBackgroundRevision = originalBackgroundRevision;
            m_renderPurpose = purpose;
            m_backgroundRenderer = request.backgroundRenderer;
            m_clearBackgroundEnabled = request.clearBackgroundEnabled;
            m_font = request.painter->font();
            m_renderHints = request.painter->renderHints();
        }
    }

    const QRectF rasterBounds(m_reference.canvasRect.topLeft(),
                              QSizeF(m_pixelSize) / m_reference.pixelsPerCanvasUnit);
    const QRectF target = canvasToView.mapRect(rasterBounds);
    QPainter& painter = *request.painter;
    painter.save();
    painter.setClipRegion(request.exposedRegion, Qt::IntersectClip);
    const QRectF deviceTarget = painter.deviceTransform().mapRect(target);
    const QSize deviceSize(qRound(deviceTarget.width()), qRound(deviceTarget.height()));
    painter.setRenderHint(QPainter::SmoothPixmapTransform,
                          deviceSize != m_pixelSize &&
                              !snowCanvasUsesNearestNeighborForUpscaling(
                                  reference.upscalingMode, m_pixelSize, deviceTarget.size()));
    if (reference.presentation == SnowCanvasFilterRenderReference::Presentation::Composite) {
        // The host has already painted its background. Clearing it would turn transparent
        // and antialiased edge pixels black on an opaque backing store. The reference
        // includes its entire backdrop, so composite it exactly once, including Spotlight.
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    } else {
        // The reference owns pixels only inside its canvas rectangle. Spotlight also
        // covers the surrounding viewport; Source presentation replaces the interior
        // (including transparent pixels) so the backdrop is never composited twice.
        const QRect coveredInterior(qCeil(target.left()), qCeil(target.top()),
                                    qFloor(target.right()) - qCeil(target.left()),
                                    qFloor(target.bottom()) - qCeil(target.top()));
        const QRegion outside = request.exposedRegion.subtracted(QRegion(coveredInterior));
        if (!outside.isEmpty()) {
            if (request.backgroundContext != nullptr) {
                painter.save();
                painter.setClipRegion(outside, Qt::IntersectClip);
                painter.setCompositionMode(QPainter::CompositionMode_Source);
                painter.fillRect(
                    request.backgroundContext->viewportRect,
                    request.clearBackgroundEnabled
                        ? snow_canvas_renderer::toQColor(m_displayCache.sceneInfo().clear_color)
                        : Qt::transparent);
                painter.restore();
            }
            painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
            snow_canvas_renderer::renderSpotlightBackdrop(painter, request, outside);
        }
        painter.setCompositionMode(QPainter::CompositionMode_Source);
    }
    painter.drawImage(target, m_image);
    painter.restore();
    std::size_t updatedPixels = 0;
    for (const auto& rect : damage)
        updatedPixels +=
            static_cast<std::size_t>(rect.width()) * static_cast<std::size_t>(rect.height());
    snow_canvas_renderer::recordReferenceScenePresentation(
        rebuild, static_cast<std::size_t>(m_image.sizeInBytes()), updatedPixels);
    if (request.diagnostics != nullptr) {
        *request.diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    }
    return m_pendingDamage.isEmpty() ? RenderResult::Complete : RenderResult::Incomplete;
}
