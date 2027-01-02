#include "snow_draw_qt/snow_canvas_widget.h"
#include "icons/draw_engine_icons.h"
#include "icon_renderer.h"
#include "theme/theme_manager.h"

#include "snow_canvas_commands.h"
#include "snow_canvas_cursor_controller.h"
#include "snow_canvas_changed_viewports.h"
#include "snow_canvas_renderer.h"
#include "snow_canvas_damage.h"
#include "snow_canvas_display_cache.h"
#include "snow_canvas_input_adapter.h"
#include "snow_canvas_lifecycle.h"
#include "snow_canvas_pen_mask_atlas.h"
#include "snow_canvas_render_geometry.h"
#include "snow_canvas_reference_scene.h"
#include "snow_canvas_state.h"
#include "snow_canvas_text_editor_input.h"
#include "snow_canvas_text_measurement.h"
#include "snow_canvas_text_paint_cache.h"
#include "snow_canvas_filter_tile_cache.h"
#include "snow_canvas_smart_erase.h"
#include "snow_canvas_spotlight_renderer.h"
#include "snow_canvas_type_conversions.h"
#include "snow_canvas_widget_display_state.h"
#include "snow_canvas_widget_input_handler.h"
#include "snow_canvas_widget_pointer_flow.h"
#include "snow_canvas_widget_repaint.h"
#include "snow_canvas_widget_runtime_binding.h"
#include "snow_canvas_widget_selection_hit_testing.h"
#include "snow_canvas_widget_text_interaction.h"
#include "snow_canvas_view_projection.h"
#include "snow_draw_qt/snow_canvas_custom_renderer.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_draw_qt/snow_canvas_wheel_input.h"

#include <QByteArray>
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QContextMenuEvent>
#include <QEnterEvent>
#include <QElapsedTimer>
#include <QEvent>
#include <QFocusEvent>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputMethodEvent>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QTabletEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPainterPath>
#include <QPointer>
#include <QPixmap>
#include <QResizeEvent>
#include <QScreen>
#include <QScopeGuard>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <QNativeGestureEvent>
#include <QWindow>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace {

bool hasExposedRect(const QRegion& exposedRegion, const QRect& widgetRect) {
    return !exposedRegion.boundingRect().intersected(widgetRect).isEmpty();
}

bool hasFilter(const SnowCanvasSceneItem* sceneItems, std::uint32_t sceneItemCount) {
    if (sceneItems == nullptr) {
        return false;
    }
    for (std::uint32_t index = 0; index < sceneItemCount; ++index) {
        if (sceneItems[index].kind == SNOW_SCENE_DISPLAY_ITEM_FILTER) {
            return true;
        }
    }
    return false;
}

std::uint64_t sceneCacheContentKey(const SceneDisplayInfo& sceneInfo,
                                   const SnowCanvasCustomRenderer* customRenderer,
                                   bool clearBackgroundEnabled, double devicePixelRatio,
                                   const QSize& widgetSize,
                                   SnowCanvasRenderContext::Purpose purpose) {
    std::size_t key = 1469598103934665603ull;
    const auto hashCombine = [&key](std::size_t value) {
        key ^= value;
        key *= 1099511628211ull;
    };
    hashCombine(std::hash<double>{}(sceneInfo.surface_width));
    hashCombine(std::hash<double>{}(sceneInfo.surface_height));
    hashCombine(std::hash<double>{}(sceneInfo.camera_center_x));
    hashCombine(std::hash<double>{}(sceneInfo.camera_center_y));
    hashCombine(std::hash<double>{}(sceneInfo.camera_zoom));
    hashCombine(static_cast<std::size_t>(sceneInfo.clear_color.r) |
                (static_cast<std::size_t>(sceneInfo.clear_color.g) << 8) |
                (static_cast<std::size_t>(sceneInfo.clear_color.b) << 16) |
                (static_cast<std::size_t>(sceneInfo.clear_color.a) << 24));
    hashCombine(reinterpret_cast<std::size_t>(customRenderer));
    if (customRenderer != nullptr) {
        hashCombine(std::hash<std::uint64_t>{}(customRenderer->contentRevision()));
    }
    hashCombine(clearBackgroundEnabled ? 1u : 0u);
    hashCombine(std::hash<double>{}(devicePixelRatio));
    hashCombine(static_cast<std::size_t>(widgetSize.width()));
    hashCombine(static_cast<std::size_t>(widgetSize.height()));
    hashCombine(static_cast<std::size_t>(purpose));
    return static_cast<std::uint64_t>(key);
}

bool isPointerInput(const SnowInputEvent& input, SnowPointerEventType eventType) {
    return input.kind == SNOW_INPUT_EVENT_POINTER && input.pointer.event_type == eventType;
}

constexpr int kSerialToolbarButtonSize = 24;
constexpr int kSerialToolbarIconSize = 14;
constexpr int kSerialToolbarWidth = kSerialToolbarButtonSize * 3;
constexpr int kSerialToolbarHeight = kSerialToolbarButtonSize;
constexpr int kSerialToolbarRadius = 10;

bool focusWidgetIsWithin(const QWidget* focusWidget, const QWidget* scope) {
    for (const QWidget* candidate = focusWidget; candidate != nullptr;
         candidate = candidate->parentWidget()) {
        if (candidate == scope) {
            return true;
        }
    }
    return false;
}

class SerialToolbarButton final : public QToolButton {
  public:
    SerialToolbarButton(QWidget* parent, const adqt::icons::IconRef& glyph,
                        const char* toolTipSource)
        : QToolButton(parent), m_glyph(glyph), m_toolTipSource(toolTipSource) {
        setAttribute(Qt::WA_Hover);
        connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged,
                this, &SerialToolbarButton::refreshAppearance);
        refreshAppearance();
        retranslate();
    }

    QColor feedbackFill() const {
        if (isEnabled() && (underMouse() || isDown()))
            return isDown() ? m_pressedFill : m_hoverFill;
        return {};
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        const auto mode = !isEnabled()   ? QIcon::Disabled
                          : underMouse() ? QIcon::Active
                                         : QIcon::Normal;
        const auto size = iconSize();
        icon().paint(&painter,
                     QRect((width() - size.width()) / 2, (height() - size.height()) / 2,
                           size.width(), size.height()),
                     Qt::AlignCenter, mode);
    }

    void changeEvent(QEvent* event) override {
        QToolButton::changeEvent(event);
        if (event->type() == QEvent::PaletteChange) {
            refreshAppearance();
        } else if (event->type() == QEvent::LanguageChange) {
            retranslate();
        }
    }

  private:
    void retranslate() {
        const QString label = QCoreApplication::translate("SerialNumberToolbar", m_toolTipSource);
        setToolTip(label);
        setAccessibleName(label);
    }

    void refreshAppearance() {
        const auto colors = palette();
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
        const auto ink = colors.color(QPalette::Active, QPalette::ButtonText);
        m_hoverFill = theme.colorFillTertiary;
        m_pressedFill = theme.colorFill;
        adqt::icons::IconStatePalette states;
        states.set(QIcon::Normal, QIcon::Off, adqt::icons::IconColors::primary(ink));
        states.set(QIcon::Disabled, QIcon::Off,
                   adqt::icons::IconColors::primary(
                       colors.color(QPalette::Disabled, QPalette::ButtonText)));
        setIcon(adqt::icons::makeIcon(m_glyph, states));
    }

    adqt::icons::IconRef m_glyph;
    const char* m_toolTipSource;
    QColor m_hoverFill;
    QColor m_pressedFill;
};

class SerialNumberToolbar final : public QWidget {
  public:
    explicit SerialNumberToolbar(QWidget* parent) : QWidget(parent) {
        setFixedSize(kSerialToolbarWidth, kSerialToolbarHeight);
        setMouseTracking(true);
        m_shape.addRoundedRect(QRectF(rect()), kSerialToolbarRadius, kSerialToolbarRadius);

        // The integer mask is only for hit testing. Paint the surface and feedback together
        // on this widget so the input row cannot clip the antialiased outer corners.
        auto* row = new QWidget(this);
        row->setGeometry(rect());
        row->setMask(QRegion(m_shape.toFillPolygon().toPolygon()));
        m_layout = new QHBoxLayout(row);
        m_layout->setContentsMargins(0, 0, 0, 0);
        m_layout->setSpacing(0);
    }

    QToolButton* addButton(const QString& objectName, const adqt::icons::IconRef& icon,
                           const char* toolTipSource) {
        auto* button = new SerialToolbarButton(m_layout->parentWidget(), icon, toolTipSource);
        button->setObjectName(objectName);
        button->setText(QString());
        button->setIconSize(QSize(kSerialToolbarIconSize, kSerialToolbarIconSize));
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setToolTipDuration(-1);
        button->setAutoRaise(true);
        button->setCursor(Qt::ArrowCursor);
        button->setFixedSize(kSerialToolbarButtonSize, kSerialToolbarButtonSize);
        button->setFocusPolicy(Qt::NoFocus);
        m_layout->addWidget(button);
        return button;
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillPath(m_shape, palette().button());
        // Keep the alpha coverage of the rounded surface when applying translucent tokens.
        painter.setCompositionMode(QPainter::CompositionMode_SourceAtop);
        for (int i = 0; i < m_layout->count(); ++i) {
            const auto* button = static_cast<SerialToolbarButton*>(m_layout->itemAt(i)->widget());
            const QColor fill = button->feedbackFill();
            if (fill.isValid()) {
                painter.setClipRect(button->geometry());
                painter.fillPath(m_shape, fill);
            }
        }
    }

  private:
    QPainterPath m_shape;
    QHBoxLayout* m_layout;
};

bool displayCacheHasSynced(const SnowCanvasDisplayCache& displayCache) {
    const SnowPatchCursor& cursor = displayCache.patchCursor();
    return cursor.scene_revision != 0 || cursor.decoration_revision != 0 ||
           cursor.overlay_revision != 0;
}

WatermarkDisplayInfo watermarkPreviewInfo(const SnowWatermarkConfig& config) {
    WatermarkDisplayInfo displayInfo;
    displayInfo.watermark_color = config.color;
    static_cast<void>(snow_watermark_resolve_text(
        &config, reinterpret_cast<std::uint8_t*>(displayInfo.watermark_text.data()),
        &displayInfo.watermark_text_len));
    displayInfo.watermark_font_size = config.font_size;
    std::copy_n(config.font_family_utf8, SNOW_WATERMARK_FONT_FAMILY_CAPACITY,
                displayInfo.watermark_font_family.begin());
    displayInfo.watermark_font_family_len = static_cast<std::uint16_t>(config.font_family_utf8_len);
    const bool canvasMirrored = config.canvas_mirrored != 0;
    displayInfo.watermark_angle =
        (canvasMirrored ? -config.angle : config.angle) + 90.0 * (config.canvas_quarter_turns % 4);
    displayInfo.watermark_mirrored = (config.mirrored != 0) != canvasMirrored;
    displayInfo.watermark_gap = config.gap;
    displayInfo.watermark_opacity = config.opacity;
    displayInfo.watermark_bold = config.bold != 0;
    displayInfo.watermark_italic = config.italic != 0;
    displayInfo.watermark_horizontal_align = config.horizontal_align;
    return displayInfo;
}

bool surfaceSizeMatches(const SnowCanvasDisplayCache& displayCache, const QSize& size) {
    if (!displayCacheHasSynced(displayCache)) {
        return false;
    }

    const SceneDisplayInfo& sceneInfo = displayCache.sceneInfo();
    return sceneInfo.surface_width == static_cast<double>(size.width()) &&
           sceneInfo.surface_height == static_cast<double>(size.height());
}

bool cameraMatches(const SnowCanvasDisplayCache& displayCache, double centerX, double centerY,
                   double zoom) {
    if (!displayCacheHasSynced(displayCache)) {
        return false;
    }

    const SceneDisplayInfo& sceneInfo = displayCache.sceneInfo();
    return sceneInfo.camera_center_x == centerX && sceneInfo.camera_center_y == centerY &&
           sceneInfo.camera_zoom == zoom;
}

qreal painterDevicePixelRatio(const QPainter& painter, const QWidget& widget) {
    if (painter.device() != nullptr && painter.device()->devicePixelRatioF() > 0.0) {
        return painter.device()->devicePixelRatioF();
    }
    return widget.devicePixelRatioF() > 0.0 ? widget.devicePixelRatioF() : 1.0;
}

QTransform canvasToSurfaceTransform(const SceneDisplayInfo& sceneInfo) {
    const qreal zoom = sceneInfo.camera_zoom > 0.0 ? sceneInfo.camera_zoom : 1.0;
    return QTransform(zoom, 0.0, 0.0, zoom,
                      sceneInfo.surface_width / 2.0 - sceneInfo.camera_center_x * zoom,
                      sceneInfo.surface_height / 2.0 - sceneInfo.camera_center_y * zoom);
}

bool hitsSelectedText(SnowRuntime runtime, SnowViewport viewport, const QPointF& canvasPoint) {
    SnowElementId id{};
    std::uint8_t hit = 0;
    std::uint8_t selected = 0;
    return snow_viewport_hit_text(runtime, viewport, canvasPoint.x(), canvasPoint.y(), &id, &hit) ==
               SNOW_OK &&
           hit != 0 &&
           snow_viewport_is_element_selected(runtime, viewport, id, &selected) == SNOW_OK &&
           selected != 0;
}

} // namespace

struct SnowCanvasWidget::Impl : public snow_canvas_runtime::Client {
    Impl(SnowCanvasWidget& widget, SnowCanvasRuntime& runtime)
        : widget(widget), runtimeBinding(runtime), cursorController(widget), inputHandler(widget),
          textInteraction(widget, cursorController, [this] { return renderFont(); }) {}

    SnowCanvasViewProjection projection;
    QRect surfaceRect() const {
        return QRect(QPoint(), projection.degrees == 0 ? widget.size() : projection.size);
    }
    void projectViewport(qreal degrees, QSize size, bool emitSignals);
    void updateSurface(const QRegion& region) {
        widget.update(projection.damage(region));
    }

    bool stepFontSize(int direction);
    bool applyStyleEdit(const SnowCanvasStyleEdit& edit, bool rememberDraftEdit);
    bool setSharedCreationColor(const std::optional<QColor>& color);
    bool resolveCreationTargets(SnowCanvasStyleEdit& edit) const;
    bool setTextAndArrowCreationStyles(const SnowCanvasStyleDefaults& defaults);
    void initializeWidget();
    void initializeViewport();
    std::uint64_t runtimeViewportId() const override;
    std::optional<QFont> canvasFont() const override {
        return widget.font();
    }
    QFont renderFont() const {
        const auto* owner = runtimeBinding.runtimeOwner();
        return owner ? owner->renderFont() : widget.font();
    }
    bool observesRuntimeViewport(std::uint64_t id) const override;
    void detachRuntimeForReplacement() override;
    void detachRuntime();
    void attachRuntime(SnowRuntime runtime) override;
    void detachRuntimeOwner(SnowCanvasRuntime* owner) override;
    void clearRenderState() override;
    void resetDocumentRetainedState() override;
    void setBaseImageSources(const QList<SnowCanvasBaseImageSource>& sources,
                             const QRegion& damage = {}, bool partialDamage = false);
    void updateBaseImageContent(const QRegion& damage);
    void updateBackdrop(const QRectF& bounds);
    void smartEraseChanged() override {
        clearRenderState();
        widget.update();
    }
    void clearRetainedDisplayState();
    bool hasViewport() const;
    void syncAfterEngineMutation() override;
    void syncAfterEngineMutation(bool emitSignals);
    quint64 autoFilterGeneration = 0;
    void refreshStateFromEngine(bool emitSignals) override;
    bool syncChangedViewports(SnowChangedViewportList changedViewports);
    bool measurePresentationText();
    bool withPresentationUpdate(const std::function<bool()>& update, bool previewFrame = false);
    bool previewStyleEdit(const SnowCanvasStyleEdit& edit);
    enum class StylePreviewClearResult { Failed, NoCurrentTarget, CurrentTarget };
    StylePreviewClearResult clearStylePreview();
    bool stylePreviewFrame = false;
    std::optional<SnowTextStyle> draftBeforeStylePreview;
    bool applyMutation(const std::function<snow_canvas_commands::MutationResult()>& mutate);
    unsigned presentationUpdateDepth = 0;
    void refreshTextMetrics() override;
    void fontEnvironmentChanged();
    bool setSurfaceSizeAndSync(const QSize& size, bool emitSignals);
    bool setCameraAndSync(double centerX, double centerY, double zoom);
    void shutdown();
    void initializeSerialNumberToolbar();
    void refreshSerialNumberToolbar();

    SnowCanvasTool canvasTool() const;
    bool setCanvasTool(SnowCanvasTool tool);
    void setCursorForLayer(SnowCanvasCursorLayer layer, const QCursor& cursor);
    void clearCursorForLayer(SnowCanvasCursorLayer layer);
    void setCrosshairCursorFactory(SnowCanvasCrosshairCursorFactory factory) {
        cursorController.setCrosshairCursorFactory(std::move(factory));
    }
    SnowCanvasDrawingCursorMode drawingCursorMode() const {
        return cursorController.drawingCursorMode();
    }
    void setDrawingCursorMode(SnowCanvasDrawingCursorMode mode) {
        cursorController.setDrawingCursorMode(mode);
    }
    void refreshToolCursor();
    std::optional<SnowCursorStyle> updateSymbolCursor();
    void refreshSerialNumberCursor();
    QPainterPath symbolCursorPath;
    QPen symbolCursorPen;
    QRect symbolCursorBounds;
    // A passive canvas inherits its cursor until explicitly assigned a tool.
    bool showToolCursorWhilePassive = false;
    bool pointerInsideCanvas = false;
    bool pointerButtonsDown = false;
    bool runtimePointerCaptured = false;
    bool peerTextPreview = false;
    snow_canvas_text_render::PaintCache textPaintCache;
    snow_canvas_text_render::PaintQuality idleTextQuality =
        snow_canvas_text_render::PaintQuality::Exact;
    QTimer textIdleTimer;
    QTimer textRefineTimer;
    std::optional<SnowCanvasTextEdit> textStylePreview;
    std::optional<SnowInputEvent> selectionDragSample;
    bool consumeExportedRelease = false;
    bool prepareForImageExport() override;
    bool hasTextEffectPreview() const override {
        return textStylePreview.has_value() ||
               (textInteraction.isActive() && !peerTextPreview &&
                idleTextQuality == snow_canvas_text_render::PaintQuality::Edit);
    }
    void observeTextEffectPreview(bool active) override {
        if (active) {
            noteTextInput(snow_canvas_text_render::PaintQuality::Edit);
            peerTextPreview = true;
        } else if (std::exchange(peerTextPreview, false)) {
            finishTextPreview();
        }
    }
    void noteTextInput(snow_canvas_text_render::PaintQuality quality);
    void refineText();
    void finishTextPreview();
    void refreshCursorDevicePixelRatio() {
        cursorController.refreshDevicePixelRatio(widget.devicePixelRatioF());
    }
    SnowCanvasStyleToolbarState canvasStyleToolbarState() const;
    bool setCanvasDistanceStyle(const SnowCanvasDistanceStyle& style, quint32 properties);
    bool setCanvasAngleStyle(const SnowCanvasAngleStyle& style, quint32 properties);
    bool setCanvasBracketStyle(const SnowCanvasBracketStyle& style, quint32 properties);
    bool setCanvasMagnifierStyle(const SnowCanvasMagnifierStyle& style, quint32 properties,
                                 bool creationDefaults);
    bool adjustAngleValue(double deltaRadians);
    bool hasMagnifierAdjustmentTarget() const;
    bool adjustMagnifierFromWheel(const QWheelEvent& event);
    snow_canvas_wheel::StepAccumulator angleWheelSteps;
    std::uint64_t angleAdjustmentTarget = 0;
    Qt::KeyboardModifiers angleWheelModifiers = Qt::NoModifier;
    bool setDistanceCreationPixelScale(const QSizeF& scale);
    SnowCanvasWatermarkConfig canvasWatermarkConfig() const;
    bool setCanvasWatermarkConfig(const SnowCanvasWatermarkConfig& config,
                                  bool separateUndoStep = false);
    void previewCanvasWatermarkConfig(const SnowCanvasWatermarkConfig& config);
    void applyPendingWatermarkPreview();
    void discardWatermarkPreview();
    int watermarkPreviewFrameInterval() const;
    WatermarkDisplayInfo presentedWatermark() const;
    SnowCanvasSpotlightConfig canvasSpotlightConfig() const;
    bool setCanvasSpotlightConfig(const SnowCanvasSpotlightConfig& config);
    void previewCanvasSpotlightConfig(const SnowCanvasSpotlightConfig& config);
    void applyPendingSpotlightPreview();
    void discardEffectPreviews();
    bool setCanvasShapeStylePatch(const SnowCanvasShapeStyle& style, quint32 properties,
                                  SnowCanvasShapeKind kind);
    bool setCanvasFilterStyle(const SnowCanvasFilterStyle& style, quint32 properties);
    bool setCanvasFilterCreationStyle(const SnowCanvasFilterStyle& style, quint32 properties,
                                      SnowCanvasTool filterTool);
    bool setCanvasBrushEraserCreationStyle(const SnowCanvasBrushEraserStyle& style,
                                           quint32 properties);
    quint64 readAutoFilterGeneration() const;
    std::optional<SnowCanvasAutoFilterRecord> autoFilterRegions() const;
    bool setAutoFilterRegions(const std::optional<SnowCanvasAutoFilterRecord>& record);
    bool fillAutoFilterCategory(const QString& category);
    bool setCanvasTextStyle(const SnowCanvasTextStyle& style, quint32 properties,
                            bool rememberDraftEdit);
    bool setCanvasSerialNumberStyle(const SnowCanvasSerialNumberStyle& style);
    SnowCanvasHistoryState canvasHistoryState() const;
    bool setCanvasSnapGuideTargets(const SnowCanvasSnapGuideTargets& targets);
    bool interactionEnabled() const;
    void setInteractionEnabled(bool enabled);
    bool confirmPendingMouseDrag();
    void updatePointerHover(const QPointF& viewPosition, Qt::KeyboardModifiers modifiers);
    bool hasQuickSelectionTargetAt(const QPointF& viewPosition, Qt::MouseButton button) const;
    void updateMouseContextMenuOwnership(const QMouseEvent* event, bool handled);
    bool handleContextMenu(QContextMenuEvent* event);
    std::optional<QRectF> contentClip;
    SnowCanvasDecorationRenderAreas decorationAreas;
    bool canvasContentVisible() const;
    void setCanvasContentVisible(bool visible);
    bool clearBackgroundEnabled() const;
    void setClearBackgroundEnabled(bool enabled);
    std::uint64_t viewportId() const;
    bool setViewportCamera(double centerX, double centerY, double zoom);
    void setDecorationRenderAreas(SnowCanvasDecorationRenderAreas areas);
    QRectF decorationViewArea(const std::optional<QRectF>& area) const;
    QRegion watermarkViewRenderRegion() const;
    QRegion spotlightViewRenderRegion() const;
    bool watermarkEffectivelyVisible() const;
    SpotlightDisplayInfo presentedSpotlight() const;
    SnowCanvasReferenceScene::SyncResult syncReferenceScene();
    QRegion
    repaintRegionForBackdropChange(const QRegion& damage,
                                   const snow_canvas_damage::ImageFootprints& originals = {});
    SnowCanvasCustomRenderer* customRenderer() const;
    void setCustomRenderer(SnowCanvasCustomRenderer* renderer);
    QTransform canvasToSurfaceTransform() const;
    QRect surfaceRectForCanvasRect(const QRectF& canvasRect, int paddingPx) const;

    bool undo();
    bool redo();
    bool deleteSelected();
    bool deleteAllElements();
    bool clearDocument();
    bool duplicateSelected(const QPointF& offset);
    QByteArray serializeSelectedDrawTemplate() const;
    bool insertDrawTemplate(const QByteArray& payload, const QPointF& center);
    bool reorderSelected(SnowCanvasSelectionOrder order);
    bool alignSelected(SnowCanvasSelectionAlignment alignment);
    bool setSelectedOpacity(double opacity);
    bool adjustSelectedSerialNumbers(qint64 delta);
    bool createSerialNumberText();
    bool beginArrowText(const QPointF& viewPosition, bool selected);
    bool beginSpeechBubbleText(const QPointF& viewPosition, bool selected);
    bool prepareForEditingReset() override;
    bool resetEditingState(snow_canvas_commands::EditingReset reset);
    bool cancelActiveTextEditing();
    bool hasActiveTextEditing() const;
    std::optional<QRectF> textEditingBounds() const;
    void setTextEditingBounds(const std::optional<QRectF>& bounds);
    SnowCanvasWidgetTextInteraction::CommitResult commitText(bool refocusWidget = true,
                                                             bool restoreExistingSelection = true);
    void applyTextCommitResult(SnowCanvasWidgetTextInteraction::CommitResult& result,
                               bool restoreExistingSelection);
    void applyTextEditorEventResult(SnowCanvasWidgetTextInteraction::EditorEventResult& result);
    bool restoreFinishedExistingTextSelection(
        const SnowCanvasWidgetTextInteraction::FinishedExistingEdit& edit);
    bool beginText(const QPointF& viewPosition, bool allowCreate);
    bool beginSelectedText(const QPointF& viewPosition, bool requireSerialBoundText);

    void paintEvent(QPaintEvent* event);
    bool paint(QPainter& painter, const QRegion& exposedRegion,
               SnowCanvasRenderContext::Purpose purpose = SnowCanvasRenderContext::Purpose::Widget);
    SnowCanvasRenderContext renderContext(QPainter& painter, const QRegion& exposedRegion,
                                          SnowCanvasRenderContext::Purpose purpose) const;
    void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext& context) const;
    void renderAfterCanvas(QPainter& painter, const SnowCanvasRenderContext& context) const;
    bool canBeginPointerInteraction(const QMouseEvent& event) const;
    bool handleMousePress(QMouseEvent* event, const SnowInputEvent* pointerInput = nullptr);
    bool handleMouseDoubleClick(QMouseEvent* event);
    bool handleMouseMove(QMouseEvent* event, const SnowInputEvent* pointerInput = nullptr);
    bool handleMouseRelease(QMouseEvent* event, const SnowInputEvent* pointerInput = nullptr);
    bool handleTablet(QTabletEvent* event);
    bool suppressTabletMouseEvent(QMouseEvent* event);
    void handleTabletCaptureLoss(QEvent::Type type);
    bool handleEnter(QEnterEvent* event);
    bool handleLeave(QEvent* event);
    bool handleWheel(QWheelEvent* event);
    std::optional<bool> handleFontSizeWheel(const QWheelEvent& event);
    enum class FontWheelTarget { Text, SerialNumber };
    FontWheelTarget fontWheelTarget() const;
    bool stepSerialNumberFontSize(bool increase);
    bool stepTextFontSize(bool increase);
    CommandKeyResolver commandKeyResolver;
    bool deleteTextAfterCursor = false;
    bool handleKeyPress(QKeyEvent* event);
    bool handleKeyRelease(QKeyEvent* event);
    bool handleInputMethodEvent(QInputMethodEvent* event);
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const;
    void handleFocusOut();
    void handleResize(const QSize& size);
    void beginTextStylePopupInteraction();
    void endTextStylePopupInteraction(QWidget* focusScope);
    void clearTextStylePopupInteraction();
    void handleApplicationStateChanged(Qt::ApplicationState state);

    std::function<bool(QMouseEvent*)> unhandledMouse;

  private:
    SnowCanvasWidgetInputHandler::Context inputHandlerContext();
    void applyInputProcessResult(const SnowCanvasWidgetInputHandler::ProcessResult& result);
    bool applyActiveTextResizeMeasurementIfNeeded();
    bool prepareActiveTextResizeMeasurementForPointerUp(const SnowInputEvent& input);
    bool dispatchInput(QEvent* event, const SnowInputEvent& input);
    bool processInput(const SnowInputEvent& input);
    bool queueLiveStrokeMove(QEvent* event, const SnowInputEvent& input, bool preserveEverySample);
    void flushLiveStrokeMoves();
    bool queueEraserMove(QMouseEvent* event, const SnowInputEvent& input);
    void flushEraserMove();

    bool applyMutationResult(const snow_canvas_commands::MutationResult& result);
    enum class StateNotification {
        AutoFilterRegions,
        AngleAdjustmentTarget,
        ActiveTool,
        StyleToolbar,
        History,
        Count,
    };
    void queueStateChanges(const snow_canvas_state::Changes& changes, bool emitSignals);
    bool publishPendingStateChanges();
    bool publishStateChange(StateNotification notification);
    void retireStatePublication();

    template <typename Signal, typename... Arguments>
    bool notifyStateChange(Signal signal, Arguments... arguments) {
        if (shuttingDown) {
            return true;
        }
        const QPointer<SnowCanvasWidget> lifetime(&widget);
        (widget.*signal)(arguments...);
        return !lifetime.isNull();
    }
    void resetCursorPointer();
    void updateCursorPointer(const SnowInputEvent& input);
    void refocusWidget();

    SnowCanvasWidget& widget;
    SnowCanvasWidgetRuntimeBinding runtimeBinding;
    bool shuttingDown = false;
    std::uint64_t canvasToolRequestGeneration = 0;
    // Refresh consumes the engine snapshot; publication owns unannounced property changes
    // until they are delivered. Only retiring an attachment cancels that work.
    std::bitset<static_cast<std::size_t>(StateNotification::Count)> pendingStateNotifications;
    std::optional<std::uint64_t> activeStatePublicationEpoch;
    std::uint64_t statePublicationEpoch = 0;
    SnowCanvasCursorController cursorController;
    std::optional<QPointF> cursorPointerPosition;
    SnowModifiers cursorPointerModifiers{};
    SnowCanvasWidgetInputHandler inputHandler;
    SnowCanvasWidgetDisplayState displayState;
    SerialNumberToolbar* serialNumberToolbar = nullptr;
    QToolButton* serialNumberDecreaseButton = nullptr;
    QToolButton* serialNumberIncreaseButton = nullptr;
    QToolButton* serialNumberCreateTextButton = nullptr;
    bool canvasContentIsVisible = true;
    bool canvasClearBackgroundEnabled = true;
    std::optional<QSizeF> distanceCreationPixelScale;
    bool suppressNextTextToolCreate = false;
    bool restoredSelectionForNextTextToolPress = false;
    bool suppressMouseContextMenu = false;
    bool tabletGestureActive = false;
    bool suppressSynthesizedTabletMouse = false;
    quint64 lastTabletTimestamp = 0;
    QElapsedTimer tabletMouseSuppressionClock;
    SnowCanvasCustomRenderer* installedCustomRenderer = nullptr;
    snow_canvas_damage::ImageFootprints paintedBaseImageSamplingFootprints;
    std::optional<SnowCanvasSnapGuideTargets> snapGuideTargets;
    snow_canvas_filter_render::RenderWorkspace filterWorkspace;
    snow_canvas_pen_mask::PenMaskAtlas penMaskAtlas;
    SnowCanvasReferenceScene referenceScene;
    SnowCanvasWidgetTextInteraction textInteraction;
    std::vector<SnowInputEvent> pendingLiveStrokeMoves;
    bool liveStrokeMoveFlushScheduled = false;
    quint64 liveStrokeMoveFlushGeneration = 0;
    bool pendingLiveStrokePreservesEverySample = false;
    std::optional<SnowInputEvent> pendingEraserMove;
    bool eraserMoveFlushScheduled = false;
    std::optional<SnowCanvasWatermarkConfig> pendingWatermarkPreview;
    std::optional<WatermarkDisplayInfo> watermarkPreview;
    QTimer watermarkPreviewTimer;
    bool watermarkPreviewScheduled = false;
    std::optional<SnowCanvasSpotlightConfig> spotlightPreview;
    std::optional<SnowCanvasSpotlightConfig> pendingSpotlightPreview;
    QTimer spotlightPreviewTimer;
    bool spotlightPreviewScheduled = false;
    int textStylePopupInteractionDepth = 0;
    quint64 textStylePopupFocusRestoreGeneration = 0;
    QPointer<QWidget> textStylePopupFocusScope;
};

SnowCanvasWidget::SnowCanvasWidget(SnowCanvasRuntime& runtime, QWidget* parent)
    : QWidget(parent), m_impl(std::make_unique<Impl>(*this, runtime)) {
    m_impl->initializeWidget();
    m_impl->initializeViewport();
}

SnowCanvasWidgetInputHandler::Context SnowCanvasWidget::Impl::inputHandlerContext() {
    SnowCanvasWidgetInputHandler::Context context;
    context.hasViewport = hasViewport();
    context.processInput = [this](const SnowInputEvent& input) {
        return snow_canvas_commands::processInput(runtimeBinding.engine(),
                                                  runtimeBinding.viewportHandle(), input);
    };
    context.processInputBatch = [this](const std::vector<SnowInputEvent>& inputs) {
        return snow_canvas_commands::processPointerMoveBatch(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), inputs);
    };
    return context;
}

void SnowCanvasWidget::Impl::applyInputProcessResult(
    const SnowCanvasWidgetInputHandler::ProcessResult& result) {
    if (!result.success) {
        return;
    }
    cursorController.discardToolOverride();
    syncChangedViewports(result.changedViewports.get());
}

bool SnowCanvasWidget::Impl::applyActiveTextResizeMeasurementIfNeeded() {
    SnowCanvasWidgetTextInteraction::ActiveResizeMeasurementResult result =
        textInteraction.applyActiveResizeMeasurementIfNeeded(runtimeBinding.engine(),
                                                             runtimeBinding.viewportHandle());
    if (!result.success) {
        return false;
    }
    if (result.active) {
        if (!syncChangedViewports(result.changedViewports.get())) {
            return false;
        }
    }
    return true;
}

bool SnowCanvasWidget::Impl::prepareActiveTextResizeMeasurementForPointerUp(
    const SnowInputEvent& input) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!isPointerInput(input, SNOW_POINTER_EVENT_UP)) {
        return true;
    }

    const SnowCanvasWidgetTextInteraction::ActiveResizeMeasurementState state =
        textInteraction.activeResizeMeasurementState(runtimeBinding.engine(),
                                                     runtimeBinding.viewportHandle());
    if (!state.success) {
        return false;
    }
    const auto tool = canvasTool();
    const bool geometryTool = tool == SnowCanvasTool::Select || tool == SnowCanvasTool::Arrow ||
                              tool == SnowCanvasTool::Distance || tool == SnowCanvasTool::Bracket ||
                              tool == SnowCanvasTool::Angle || tool == SnowCanvasTool::Shape ||
                              tool == SnowCanvasTool::SpeechBubble;
    if (!state.active &&
        (!geometryTool || (tool != SnowCanvasTool::Distance && tool != SnowCanvasTool::Bracket &&
                           tool != SnowCanvasTool::Angle &&
                           snow_runtime_arrow_text_count(runtimeBinding.engine()) == 0 &&
                           snow_runtime_speech_bubble_text_count(runtimeBinding.engine()) == 0))) {
        return true;
    }

    SnowInputEvent moveInput = input;
    moveInput.pointer.event_type = SNOW_POINTER_EVENT_MOVE;
    moveInput.pointer.button = SNOW_POINTER_BUTTON_NONE;
    moveInput.pointer.buttons |= 0b0000'0001;
    SnowCanvasWidgetInputHandler::ProcessResult moveResult =
        inputHandler.process(inputHandlerContext(), moveInput);
    if (!lifetime) {
        return false;
    }
    applyInputProcessResult(moveResult);
    if (!moveResult.success) {
        return false;
    }
    // Persist the final pointer position's label metrics in the originating
    // undo command, while keeping the intermediate move unpublished.
    return measurePresentationText() && applyActiveTextResizeMeasurementIfNeeded();
}

bool SnowCanvasWidget::Impl::dispatchInput(QEvent* event, const SnowInputEvent& input) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    updateCursorPointer(input);
    if (isPointerInput(input, SNOW_POINTER_EVENT_DOWN))
        angleWheelSteps.reset();
    if (!isPointerInput(input, SNOW_POINTER_EVENT_MOVE)) {
        flushLiveStrokeMoves();
        if (!lifetime) {
            return false;
        }
        flushEraserMove();
        if (!lifetime) {
            return false;
        }
    }

    return withPresentationUpdate([&]() {
        if (!prepareActiveTextResizeMeasurementForPointerUp(input)) {
            return false;
        }
        SnowCanvasWidgetInputHandler::DispatchResult result =
            inputHandler.dispatch(event, inputHandlerContext(), input);
        if (!lifetime) {
            return false;
        }
        applyInputProcessResult(result.process);
        if (!lifetime) {
            return false;
        }
        if (result.process.success && isPointerInput(input, SNOW_POINTER_EVENT_MOVE)) {
            if (!applyActiveTextResizeMeasurementIfNeeded()) {
                return false;
            }
        }
        return result.accepted;
    });
}

bool SnowCanvasWidget::Impl::processInput(const SnowInputEvent& input) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    updateCursorPointer(input);
    return withPresentationUpdate([&]() {
        if (!prepareActiveTextResizeMeasurementForPointerUp(input)) {
            return false;
        }
        SnowCanvasWidgetInputHandler::ProcessResult result =
            inputHandler.process(inputHandlerContext(), input);
        if (!lifetime) {
            return false;
        }
        applyInputProcessResult(result);
        if (!lifetime) {
            return false;
        }
        if (result.success && isPointerInput(input, SNOW_POINTER_EVENT_MOVE)) {
            if (!applyActiveTextResizeMeasurementIfNeeded()) {
                return false;
            }
        }
        return result.success;
    });
}

void SnowCanvasWidget::Impl::noteTextInput(snow_canvas_text_render::PaintQuality quality) {
    peerTextPreview = false;
    textRefineTimer.stop();
    idleTextQuality = quality;
    textIdleTimer.start(150);
}

void SnowCanvasWidget::Impl::finishTextPreview() {
    peerTextPreview = false;
    textIdleTimer.stop();
    idleTextQuality = snow_canvas_text_render::PaintQuality::Exact;
    refineText();
}

void SnowCanvasWidget::Impl::refineText() {
    updateBackdrop(textPaintCache.takeRefinementBounds());
}

void SnowCanvasWidget::updateBackdrop(const QRectF& bounds) {
    m_impl->updateBackdrop(bounds);
}

void SnowCanvasWidget::Impl::updateBackdrop(const QRectF& bounds) {
    if (bounds.isEmpty())
        return;
    const auto view = canvasToSurfaceTransform();
    const QRegion area(view.mapRect(bounds).adjusted(-2, -2, 2, 2).toAlignedRect());
    const auto dpr = widget.devicePixelRatioF();
    const auto& cache = displayState.displayCache();
    auto damage = snow_canvas_damage::backdropDamage(cache, dpr, area);
    damage += referenceScene.invalidateCanvasRegion(bounds, view);
    damage &= surfaceRect();
    snow_canvas_filter_tile_cache::invalidateRegion(&widget, damage, dpr);
    updateSurface(damage);
}

void SnowCanvasWidget::Impl::initializeWidget() {
    textIdleTimer.setSingleShot(true);
    textRefineTimer.setSingleShot(true);
    QObject::connect(&textIdleTimer, &QTimer::timeout, &widget, [this] { finishTextPreview(); });
    QObject::connect(&textRefineTimer, &QTimer::timeout, &widget, [this] { refineText(); });
    QObject::connect(qGuiApp, &QGuiApplication::fontDatabaseChanged, &widget,
                     [this] { fontEnvironmentChanged(); });
    widget.setAttribute(Qt::WA_OpaquePaintEvent);
    widget.setAttribute(Qt::WA_InputMethodEnabled, false);
    widget.setMouseTracking(true);
    widget.setTabletTracking(true);
    widget.setFocusPolicy(Qt::StrongFocus);
    watermarkPreviewTimer.setSingleShot(true);
    QObject::connect(&watermarkPreviewTimer, &QTimer::timeout, &widget, [this]() {
        if (!pendingWatermarkPreview.has_value()) {
            watermarkPreviewScheduled = false;
            return;
        }
        const QPointer<SnowCanvasWidget> lifetime(&widget);
        applyPendingWatermarkPreview();
        if (!lifetime) {
            return;
        }
        watermarkPreviewTimer.start(watermarkPreviewFrameInterval());
    });
    spotlightPreviewTimer.setSingleShot(true);
    QObject::connect(&spotlightPreviewTimer, &QTimer::timeout, &widget, [this]() {
        if (!pendingSpotlightPreview.has_value()) {
            spotlightPreviewScheduled = false;
            return;
        }
        const QPointer<SnowCanvasWidget> lifetime(&widget);
        applyPendingSpotlightPreview();
        if (!lifetime) {
            return;
        }
        if (pendingSpotlightPreview.has_value()) {
            spotlightPreviewTimer.start(watermarkPreviewFrameInterval());
        } else {
            spotlightPreviewScheduled = false;
        }
    });
    initializeSerialNumberToolbar();
    QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged, &widget,
                     [this](Qt::ApplicationState state) { handleApplicationStateChanged(state); });
}

void SnowCanvasWidget::Impl::initializeViewport() {
    displayState.resetRetainedState();
    runtimeBinding.registerClient(*this);
    runtimeBinding.initializeAttachment(displayState);
    projectViewport(projection.degrees, widget.size(), false);
    refreshSerialNumberToolbar();
}

void SnowCanvasWidget::Impl::initializeSerialNumberToolbar() {
    serialNumberToolbar = new SerialNumberToolbar(&widget);
    serialNumberToolbar->setObjectName(QStringLiteral("snowSerialNumberToolbar"));

    auto* shadow = new QGraphicsDropShadowEffect(serialNumberToolbar);
    shadow->setBlurRadius(10.0);
    shadow->setOffset(0.0, 2.0);
    shadow->setColor(QColor(0, 0, 0, 48));
    serialNumberToolbar->setGraphicsEffect(shadow);

    serialNumberDecreaseButton = serialNumberToolbar->addButton(
        QStringLiteral("snowSerialNumberToolbarDecreaseButton"),
        snow::draw_engine::icons::toolbar::SerialDecrease(),
        QT_TRANSLATE_NOOP("SerialNumberToolbar", "Decrease sequence number"));
    serialNumberIncreaseButton = serialNumberToolbar->addButton(
        QStringLiteral("snowSerialNumberToolbarIncreaseButton"),
        snow::draw_engine::icons::toolbar::SerialIncrease(),
        QT_TRANSLATE_NOOP("SerialNumberToolbar", "Increase sequence number"));
    serialNumberCreateTextButton =
        serialNumberToolbar->addButton(QStringLiteral("snowSerialNumberToolbarCreateTextButton"),
                                       snow::draw_engine::icons::toolbar::SerialTextFields(),
                                       QT_TRANSLATE_NOOP("SerialNumberToolbar", "Create text"));

    QObject::connect(serialNumberDecreaseButton, &QToolButton::clicked, &widget, [this]() {
        adjustSelectedSerialNumbers(-1);
        refreshSerialNumberToolbar();
    });
    QObject::connect(serialNumberIncreaseButton, &QToolButton::clicked, &widget, [this]() {
        adjustSelectedSerialNumbers(1);
        refreshSerialNumberToolbar();
    });
    QObject::connect(serialNumberCreateTextButton, &QToolButton::clicked, &widget, [this]() {
        createSerialNumberText();
        refreshSerialNumberToolbar();
    });

    serialNumberToolbar->hide();
}

void SnowCanvasWidget::Impl::refreshSerialNumberToolbar() {
    if (serialNumberToolbar == nullptr) {
        return;
    }

    SnowSerialNumberToolbarState state{};
    if (!canvasContentIsVisible || !hasViewport() ||
        snow_viewport_get_serial_number_toolbar_state(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), &state) != SNOW_OK ||
        !state.visible) {
        serialNumberToolbar->hide();
        return;
    }

    const bool enabled = interactionEnabled();
    serialNumberDecreaseButton->setEnabled(enabled && state.can_decrease != 0);
    serialNumberIncreaseButton->setEnabled(enabled && state.can_increase != 0);
    serialNumberCreateTextButton->setEnabled(enabled && state.can_create_text != 0);
    QRectF toolbar(state.left, state.top, state.width, state.height);
    toolbar.moveCenter(projection.toWidget.map(toolbar.center()));
    serialNumberToolbar->setGeometry(toolbar.toAlignedRect());
    serialNumberToolbar->raise();
    serialNumberToolbar->show();
}

void SnowCanvasWidget::Impl::shutdown() {
    shuttingDown = true;
    if (pendingLiveStrokePreservesEverySample) {
        flushLiveStrokeMoves();
    }
    clearTextStylePopupInteraction();
    detachRuntime();
    runtimeBinding.unregisterClient(*this);
}

SnowCanvasWidget::~SnowCanvasWidget() {
    m_impl->shutdown();
}

SnowCanvasTool SnowCanvasWidget::Impl::canvasTool() const {
    return snow_canvas_types::toCanvasTool(displayState.snapshot().tool.active_tool);
}

SnowCanvasTool SnowCanvasWidget::canvasTool() const {
    return m_impl->canvasTool();
}

bool SnowCanvasWidget::Impl::setCanvasTool(SnowCanvasTool tool) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const auto requestGeneration = ++canvasToolRequestGeneration;
    const SnowCanvasTool previousTool = canvasTool();
    if (previousTool != tool) {
        clearStylePreview();
        if (!lifetime || canvasToolRequestGeneration != requestGeneration)
            return false;
        angleWheelSteps.reset();
        if (pendingLiveStrokePreservesEverySample) {
            flushLiveStrokeMoves();
            if (!lifetime || canvasToolRequestGeneration != requestGeneration) {
                return false;
            }
        } else {
            pendingLiveStrokeMoves.clear();
        }
        pendingEraserMove.reset();
    }
    if (textInteraction.isActive() && previousTool != tool) {
        clearTextStylePopupInteraction();
        commitText(false, false);
        if (!lifetime || canvasToolRequestGeneration != requestGeneration) {
            return false;
        }
    }

    if (!applyMutation([&]() {
            auto result = snow_canvas_commands::setActiveTool(
                runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                snow_canvas_types::toEngineTool(tool));
            // An explicit re-selection also restores the tool cursor after an override.
            if (result.success) {
                showToolCursorWhilePassive = !interactionEnabled();
                cursorController.discardToolOverride();
            }
            return result;
        })) {
        return false;
    }
    return lifetime && canvasToolRequestGeneration == requestGeneration;
}

bool SnowCanvasWidget::setCanvasTool(SnowCanvasTool tool) {
    return m_impl->setCanvasTool(tool);
}

void SnowCanvasWidget::Impl::setCursorForLayer(SnowCanvasCursorLayer layer, const QCursor& cursor) {
    if (!symbolCursorBounds.isEmpty())
        updateSurface(symbolCursorBounds);
    cursorController.setCursor(layer, cursor);
}

void SnowCanvasWidget::setCursorForLayer(SnowCanvasCursorLayer layer, const QCursor& cursor) {
    m_impl->setCursorForLayer(layer, cursor);
}

void SnowCanvasWidget::Impl::clearCursorForLayer(SnowCanvasCursorLayer layer) {
    if (!symbolCursorBounds.isEmpty())
        updateSurface(symbolCursorBounds);
    if (layer == SnowCanvasCursorLayer::CanvasTool)
        showToolCursorWhilePassive = false;
    cursorController.clearCursor(layer);
}

void SnowCanvasWidget::clearCursorForLayer(SnowCanvasCursorLayer layer) {
    m_impl->clearCursorForLayer(layer);
}

void SnowCanvasWidget::setCrosshairCursorFactory(SnowCanvasCrosshairCursorFactory factory) {
    m_impl->setCrosshairCursorFactory(std::move(factory));
}

SnowCanvasDrawingCursorMode SnowCanvasWidget::drawingCursorMode() const {
    return m_impl->drawingCursorMode();
}

void SnowCanvasWidget::setDrawingCursorMode(SnowCanvasDrawingCursorMode mode) {
    m_impl->setDrawingCursorMode(mode);
}

SnowCanvasStyleToolbarState SnowCanvasWidget::Impl::canvasStyleToolbarState() const {
    SnowCanvasStyleToolbarState state =
        snow_canvas_types::toCanvasStyleToolbarState(displayState.snapshot().styleToolbarState);
    if (textInteraction.isActive()) {
        if (!textInteraction.session().isDistanceValue() &&
            (textInteraction.session().activeDraftHasExistingElement() ||
             textInteraction.session().arrowId().generation != 0 ||
             textInteraction.session().bubbleId().generation != 0)) {
            state.source = SnowCanvasStyleToolbarSource::SelectedText;
        }
        state.textStyle = snow_canvas_types::toCanvasTextStyle(textInteraction.currentTextStyle());
        state.textStyleMixed = 0;
    }
    return state;
}

SnowCanvasStyleToolbarState SnowCanvasWidget::canvasStyleToolbarState() const {
    return m_impl->canvasStyleToolbarState();
}

bool SnowCanvasWidget::setCanvasAngleStyle(const SnowCanvasAngleStyle& style, quint32 properties) {
    return m_impl->setCanvasAngleStyle(style, properties);
}

bool SnowCanvasWidget::setCanvasBracketStyle(const SnowCanvasBracketStyle& style,
                                             quint32 properties) {
    return m_impl->setCanvasBracketStyle(style, properties);
}

bool SnowCanvasWidget::Impl::setCanvasAngleStyle(const SnowCanvasAngleStyle& style,
                                                 quint32 properties) {
    if (!snow_canvas_types::validAngleStyle(style))
        return false;
    return applyMutation([&]() {
        return snow_canvas_commands::setAngleStylePatch(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(),
            snow_canvas_types::toEngineAngleStyle(style), properties);
    });
}

bool SnowCanvasWidget::Impl::setCanvasBracketStyle(const SnowCanvasBracketStyle& style,
                                                   quint32 properties) {
    if (!snow_canvas_types::validBracketStyle(style))
        return false;
    return applyMutation([&]() {
        return snow_canvas_commands::setBracketStylePatch(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(),
            snow_canvas_types::toEngineBracketStyle(style), properties);
    });
}

bool SnowCanvasWidget::adjustAngleValue(double deltaRadians) {
    return m_impl->adjustAngleValue(deltaRadians);
}

bool SnowCanvasWidget::Impl::adjustAngleValue(double deltaRadians) {
    if (!std::isfinite(deltaRadians) || !interactionEnabled() || textInteraction.isActive())
        return false;
    return applyMutation([&]() {
        return snow_canvas_commands::adjustAngleValue(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), deltaRadians);
    });
}

bool SnowCanvasWidget::adjustMagnifierFromWheel(const QWheelEvent& event) {
    return m_impl->adjustMagnifierFromWheel(event);
}

bool SnowCanvasWidget::hasMagnifierAdjustmentTarget() const {
    return m_impl->hasMagnifierAdjustmentTarget();
}

bool SnowCanvasWidget::Impl::hasMagnifierAdjustmentTarget() const {
    if (!interactionEnabled() || textInteraction.isActive())
        return false;
    const auto tool = canvasTool();
    const auto source = displayState.snapshot().styleToolbarState.source;
    return tool != SnowCanvasTool::Angle && source != SNOW_STYLE_TOOLBAR_SOURCE_SELECTED_ANGLE &&
           (tool == SnowCanvasTool::Magnifier ||
            source == SNOW_STYLE_TOOLBAR_SOURCE_SELECTED_MAGNIFIER);
}

bool SnowCanvasWidget::Impl::adjustMagnifierFromWheel(const QWheelEvent& event) {
    if (!hasMagnifierAdjustmentTarget())
        return false;
    const auto before = canvasStyleToolbarState();

    auto input = snow_canvas_input::makeWheelInput(event);
    if ((event.modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) !=
        Qt::NoModifier) {
        // End the factor adjustment and leave modified input for the host.
        input.wheel.delta_x = 0;
        input.wheel.delta_y = 0;
        static_cast<void>(processInput(input));
        return false;
    }
    if (!dispatchInput(nullptr, input))
        return false;
    const auto after = canvasStyleToolbarState();
    if (before.magnifierStyle.factor != after.magnifierStyle.factor ||
        ((before.magnifierStyleMixed ^ after.magnifierStyleMixed) &
         SnowCanvasMagnifierStylePropertyFactor) != 0) {
        if (!notifyStateChange(&SnowCanvasWidget::styleEditCommitted,
                               SnowCanvasMagnifierEdit{
                                   after.magnifierStyle, SnowCanvasMagnifierStylePropertyFactor,
                                   before.source == SnowCanvasStyleToolbarSource::SelectedMagnifier
                                       ? SnowCanvasStyleEditTarget::Selection
                                       : SnowCanvasStyleEditTarget::Creation})) {
            return false;
        }
    }
    return true;
}

bool SnowCanvasWidget::Impl::setCanvasMagnifierStyle(const SnowCanvasMagnifierStyle& style,
                                                     quint32 properties, bool creationDefaults) {
    if (!snow_canvas_types::validMagnifierStyle(style))
        return false;
    return applyMutation([&]() {
        return snow_canvas_commands::setMagnifierStylePatch(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(),
            snow_canvas_types::toEngineMagnifierStyle(style), properties, creationDefaults);
    });
}

bool SnowCanvasWidget::setCanvasDistanceStyle(const SnowCanvasDistanceStyle& style,
                                              quint32 properties) {
    return m_impl->setCanvasDistanceStyle(style, properties);
}

bool SnowCanvasWidget::Impl::setCanvasDistanceStyle(const SnowCanvasDistanceStyle& style,
                                                    quint32 properties) {
    if (!snow_canvas_types::validDistanceStyle(style))
        return false;
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    // Finish the inline value edit when the style is committed.
    if (!stylePreviewFrame && textInteraction.session().isDistanceValue()) {
        commitText(false);
        if (!lifetime)
            return false;
    }
    return applyMutation([&]() {
        return snow_canvas_commands::setDistanceStylePatch(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(),
            snow_canvas_types::toEngineDistanceStyle(style), properties);
    });
}

bool SnowCanvasWidget::setDistanceCreationPixelScale(const QSizeF& scale) {
    return m_impl->setDistanceCreationPixelScale(scale);
}

bool SnowCanvasWidget::Impl::setDistanceCreationPixelScale(const QSizeF& scale) {
    // Calibration is captured when creation starts; changing it needs no
    // presentation update, label measurement, or focus transfer.
    if (distanceCreationPixelScale == scale && hasViewport()) {
        return true;
    }
    const bool success =
        snow_canvas_commands::setDistancePixelScale(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), scale.width(), scale.height())
            .success;
    if (success) {
        distanceCreationPixelScale = scale;
    }
    return success;
}

bool SnowCanvasWidget::Impl::setCanvasShapeStylePatch(const SnowCanvasShapeStyle& style,
                                                      quint32 properties,
                                                      SnowCanvasShapeKind kind) {
    return applyMutation([&]() {
        return snow_canvas_commands::setShapeStylePatch(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(),
            snow_canvas_types::toEngineShapeStyle(style), properties,
            snow_canvas_types::toEngineShapeKind(kind));
    });
}

SnowCanvasWatermarkConfig SnowCanvasWidget::Impl::canvasWatermarkConfig() const {
    SnowWatermarkConfig engineConfig{};
    if (snow_viewport_get_watermark_config(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                           &engineConfig) != SNOW_OK) {
        return {};
    }
    return snow_canvas_types::toCanvasWatermarkConfig(engineConfig);
}

SnowCanvasWatermarkConfig SnowCanvasWidget::canvasWatermarkConfig() const {
    return m_impl->canvasWatermarkConfig();
}

bool SnowCanvasWidget::Impl::setCanvasWatermarkConfig(const SnowCanvasWatermarkConfig& config,
                                                      bool separateUndoStep) {
    // A persistent update owns the display state from this point onward. Any
    // queued transient value must not be allowed to overwrite the synced store.
    const QRegion previousPreviewRegion = watermarkViewRenderRegion();
    pendingWatermarkPreview.reset();
    watermarkPreview.reset();
    watermarkPreviewTimer.stop();
    watermarkPreviewScheduled = false;
    const SnowWatermarkConfig engineConfig = snow_canvas_types::toEngineWatermarkConfig(config);
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const bool applied = applyMutation([&]() {
        return snow_canvas_commands::setWatermarkConfig(runtimeBinding.engine(),
                                                        runtimeBinding.viewportHandle(),
                                                        engineConfig, separateUndoStep);
    });
    if (lifetime && !previousPreviewRegion.isEmpty()) {
        updateSurface(previousPreviewRegion);
    }
    return applied;
}

bool SnowCanvasWidget::setCanvasWatermarkConfig(const SnowCanvasWatermarkConfig& config) {
    return m_impl->setCanvasWatermarkConfig(config);
}

void SnowCanvasWidget::Impl::previewCanvasWatermarkConfig(const SnowCanvasWatermarkConfig& config) {
    if ((watermarkPreview || pendingWatermarkPreview) && config == canvasWatermarkConfig()) {
        discardWatermarkPreview();
        return;
    }
    pendingWatermarkPreview = config;
    if (watermarkPreviewScheduled) {
        return;
    }
    watermarkPreviewScheduled = true;
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    applyPendingWatermarkPreview();
    if (!lifetime) {
        return;
    }
    watermarkPreviewTimer.start(watermarkPreviewFrameInterval());
}

void SnowCanvasWidget::Impl::applyPendingWatermarkPreview() {
    if (!pendingWatermarkPreview.has_value()) {
        return;
    }
    watermarkPreview =
        watermarkPreviewInfo(snow_canvas_types::toEngineWatermarkConfig(*pendingWatermarkPreview));
    pendingWatermarkPreview.reset();
    const QRegion changedRegion = watermarkViewRenderRegion();
    if (!changedRegion.isEmpty()) {
        updateSurface(changedRegion);
    }
    if (!notifyStateChange(&SnowCanvasWidget::watermarkPreviewApplied)) {
        return;
    }
}

int SnowCanvasWidget::Impl::watermarkPreviewFrameInterval() const {
    QScreen* screen = widget.windowHandle() != nullptr ? widget.windowHandle()->screen()
                                                       : QGuiApplication::primaryScreen();
    const qreal refreshRate = screen != nullptr ? screen->refreshRate() : 60.0;
    const int interval =
        refreshRate > 1.0 && std::isfinite(refreshRate) ? qRound(1000.0 / refreshRate) : 16;
    return std::clamp(interval, 4, 16);
}

void SnowCanvasWidget::previewCanvasWatermarkConfig(const SnowCanvasWatermarkConfig& config) {
    m_impl->previewCanvasWatermarkConfig(config);
}

SnowCanvasSpotlightConfig SnowCanvasWidget::Impl::canvasSpotlightConfig() const {
    SnowSpotlightConfig config{};
    if (snow_viewport_get_spotlight_config(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                           &config) != SNOW_OK) {
        return {};
    }
    return snow_canvas_types::toCanvasSpotlightConfig(config);
}

SnowCanvasSpotlightConfig SnowCanvasWidget::canvasSpotlightConfig() const {
    return m_impl->canvasSpotlightConfig();
}

bool SnowCanvasWidget::Impl::setCanvasSpotlightConfig(const SnowCanvasSpotlightConfig& config) {
    const QRegion previousPreviewRegion = spotlightViewRenderRegion();
    pendingSpotlightPreview.reset();
    spotlightPreview.reset();
    spotlightPreviewTimer.stop();
    spotlightPreviewScheduled = false;
    const bool applied = applyMutation([&]() {
        return snow_canvas_commands::setSpotlightConfig(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(),
            snow_canvas_types::toEngineSpotlightConfig(config));
    });
    if (applied && !previousPreviewRegion.isEmpty()) {
        updateSurface(repaintRegionForBackdropChange(previousPreviewRegion));
    }
    return applied;
}

bool SnowCanvasWidget::setCanvasSpotlightConfig(const SnowCanvasSpotlightConfig& config) {
    return m_impl->setCanvasSpotlightConfig(config);
}

void SnowCanvasWidget::Impl::previewCanvasSpotlightConfig(const SnowCanvasSpotlightConfig& config) {
    const SnowCanvasSpotlightConfig current =
        spotlightPreview.has_value() ? *spotlightPreview : canvasSpotlightConfig();
    if (config == current) {
        pendingSpotlightPreview.reset();
        // Keep an already scheduled refresh boundary alive so a later value
        // in the same burst remains coalesced instead of applying immediately.
        if (!spotlightPreviewScheduled) {
            spotlightPreviewTimer.stop();
        }
        return;
    }
    if (pendingSpotlightPreview.has_value() && *pendingSpotlightPreview == config) {
        return;
    }
    pendingSpotlightPreview = config;
    if (spotlightPreviewScheduled) {
        return;
    }
    spotlightPreviewScheduled = true;
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    applyPendingSpotlightPreview();
    if (!lifetime) {
        return;
    }
    spotlightPreviewTimer.start(watermarkPreviewFrameInterval());
}

void SnowCanvasWidget::Impl::applyPendingSpotlightPreview() {
    if (!pendingSpotlightPreview.has_value()) {
        return;
    }
    spotlightPreview = *pendingSpotlightPreview;
    pendingSpotlightPreview.reset();
    const QRegion changedRegion = spotlightViewRenderRegion();
    if (!changedRegion.isEmpty()) {
        updateSurface(repaintRegionForBackdropChange(changedRegion));
    }
    if (!notifyStateChange(&SnowCanvasWidget::spotlightPreviewApplied)) {
        return;
    }
}

void SnowCanvasWidget::previewCanvasSpotlightConfig(const SnowCanvasSpotlightConfig& config) {
    m_impl->previewCanvasSpotlightConfig(config);
}

void SnowCanvasWidget::Impl::discardWatermarkPreview() {
    const bool hadWatermarkPreview = watermarkPreview.has_value();
    pendingWatermarkPreview.reset();
    watermarkPreview.reset();
    watermarkPreviewTimer.stop();
    watermarkPreviewScheduled = false;
    if (hadWatermarkPreview)
        updateSurface(watermarkViewRenderRegion());
}

void SnowCanvasWidget::Impl::discardEffectPreviews() {
    discardWatermarkPreview();
    const bool hadSpotlightPreview = spotlightPreview.has_value();
    pendingSpotlightPreview.reset();
    spotlightPreview.reset();
    spotlightPreviewTimer.stop();
    spotlightPreviewScheduled = false;
    if (hadSpotlightPreview) {
        updateSurface(repaintRegionForBackdropChange(spotlightViewRenderRegion()));
    }
}

void SnowCanvasWidget::discardEffectPreviews() {
    m_impl->discardEffectPreviews();
}

bool SnowCanvasWidget::setCanvasShapeStylePatch(const SnowCanvasShapeStyle& style,
                                                quint32 properties, SnowCanvasShapeKind kind) {
    return m_impl->setCanvasShapeStylePatch(style, properties, kind);
}

bool SnowCanvasWidget::Impl::setCanvasFilterStyle(const SnowCanvasFilterStyle& style,
                                                  quint32 properties) {
    const auto engineStyle = snow_canvas_types::toEngineFilterStyle(style);
    return applyMutation([&]() {
        return snow_canvas_commands::setFilterStyle(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), engineStyle, properties);
    });
}

bool SnowCanvasWidget::setCanvasFilterStyle(const SnowCanvasFilterStyle& style,
                                            quint32 properties) {
    return m_impl->setCanvasFilterStyle(style, properties);
}

bool SnowCanvasWidget::Impl::setCanvasFilterCreationStyle(const SnowCanvasFilterStyle& style,
                                                          quint32 properties,
                                                          SnowCanvasTool filterTool) {
    if (filterTool != SnowCanvasTool::RectangleFilter && filterTool != SnowCanvasTool::PenFilter) {
        return false;
    }
    const auto engineStyle = snow_canvas_types::toEngineFilterStyle(style);
    const auto result = snow_canvas_commands::setFilterCreationStyle(
        runtimeBinding.engine(), runtimeBinding.viewportHandle(), engineStyle, properties,
        snow_canvas_types::toEngineTool(filterTool));
    if (!result.success) {
        return false;
    }
    if (!syncChangedViewports(result.changedViewports.get())) {
        return false;
    }
    return true;
}

bool SnowCanvasWidget::setCanvasFilterCreationStyle(const SnowCanvasFilterStyle& style,
                                                    quint32 properties, SnowCanvasTool filterTool) {
    return m_impl->setCanvasFilterCreationStyle(style, properties, filterTool);
}

bool SnowCanvasWidget::Impl::setCanvasBrushEraserCreationStyle(
    const SnowCanvasBrushEraserStyle& style, quint32 properties) {
    const auto result = snow_canvas_commands::setBrushEraserCreationStyle(
        runtimeBinding.engine(), runtimeBinding.viewportHandle(),
        SnowBrushEraserStyle{style.strokeWidth}, properties);
    if (!result.success) {
        return false;
    }
    if (!syncChangedViewports(result.changedViewports.get())) {
        return false;
    }
    return true;
}

bool SnowCanvasWidget::setCanvasBrushEraserCreationStyle(const SnowCanvasBrushEraserStyle& style,
                                                         quint32 properties) {
    return m_impl->setCanvasBrushEraserCreationStyle(style, properties);
}

bool SnowCanvasWidget::Impl::setCanvasTextStyle(const SnowCanvasTextStyle& style,
                                                quint32 properties, bool rememberDraftEdit) {
    bool toolbarStateChanged = false;
    const bool applied = withPresentationUpdate([&]() {
        const SnowTextStyle engineStyle = snow_canvas_types::toEngineTextStyle(style);
        SnowCanvasWidgetTextInteraction::StyleChangeResult result =
            textInteraction.applyTextStyle(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                           displayState.displayCache(), engineStyle, properties);
        if (!result.success) {
            return false;
        }

        if (rememberDraftEdit && textInteraction.isActive()) {
            auto remembered = snow_canvas_commands::rememberDraftTextStyle(
                runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                textInteraction.currentTextStyle(), properties);
            if (!remembered.success || !syncChangedViewports(remembered.changedViewports.get()))
                return false;
        }
        if (!syncChangedViewports(result.changedViewports.get())) {
            return false;
        }
        toolbarStateChanged = result.toolbarStateChanged;
        return true;
    });
    if (applied && toolbarStateChanged && !stylePreviewFrame) {
        if (!publishStateChange(StateNotification::StyleToolbar)) {
            return false;
        }
    }
    return applied;
}

bool SnowCanvasWidget::setCanvasTextStyle(const SnowCanvasTextStyle& style, quint32 properties) {
    return m_impl->setCanvasTextStyle(style, properties, true);
}

bool SnowCanvasWidget::Impl::setCanvasSerialNumberStyle(const SnowCanvasSerialNumberStyle& style) {
    return applyMutation([&]() {
        return snow_canvas_commands::setSerialNumberStyle(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(),
            snow_canvas_types::toEngineSerialNumberStyle(style));
    });
}

bool SnowCanvasWidget::setCanvasSerialNumberStyle(const SnowCanvasSerialNumberStyle& style) {
    return m_impl->setCanvasSerialNumberStyle(style);
}

SnowCanvasHistoryState SnowCanvasWidget::Impl::canvasHistoryState() const {
    return snow_canvas_types::toCanvasHistoryState(displayState.snapshot().historyState);
}

SnowCanvasHistoryState SnowCanvasWidget::canvasHistoryState() const {
    return m_impl->canvasHistoryState();
}

bool SnowCanvasWidget::Impl::setCanvasSnapGuideTargets(const SnowCanvasSnapGuideTargets& targets) {
    const auto finite = [](qreal value) { return std::isfinite(value); };
    if (!hasViewport() || targets.verticalXs.size() > 2 || targets.horizontalYs.size() > 2 ||
        !std::all_of(targets.verticalXs.cbegin(), targets.verticalXs.cend(), finite) ||
        !std::all_of(targets.horizontalYs.cbegin(), targets.horizontalYs.cend(), finite)) {
        return false;
    }
    if (snapGuideTargets && snapGuideTargets->verticalXs == targets.verticalXs &&
        snapGuideTargets->horizontalYs == targets.horizontalYs) {
        return true;
    }

    const auto result = snow_canvas_commands::setSnapGuideTargets(
        runtimeBinding.engine(), runtimeBinding.viewportHandle(), targets.verticalXs.constData(),
        static_cast<size_t>(targets.verticalXs.size()), targets.horizontalYs.constData(),
        static_cast<size_t>(targets.horizontalYs.size()));
    if (!result.success) {
        return false;
    }
    snapGuideTargets = targets;
    // Guides are viewport metadata. They cannot change text layout and must not take
    // keyboard focus from a host control whenever the pointer moves.
    if (snow_changed_viewports_count(result.changedViewports.get()) > 0) {
        runtimeBinding.syncChangedViewports(result.changedViewports.get());
    }
    return true;
}

bool SnowCanvasWidget::setCanvasSnapGuideTargets(const SnowCanvasSnapGuideTargets& targets) {
    return m_impl->setCanvasSnapGuideTargets(targets);
}

bool SnowCanvasWidget::Impl::interactionEnabled() const {
    return inputHandler.interactionEnabled();
}

bool SnowCanvasWidget::interactionEnabled() const {
    return m_impl->interactionEnabled();
}

bool SnowCanvasWidget::confirmPendingMouseDrag() {
    return m_impl->confirmPendingMouseDrag();
}

bool SnowCanvasWidget::Impl::confirmPendingMouseDrag() {
    if (QWidget::mouseGrabber() != &widget || !interactionEnabled() || !hasViewport())
        return false;
    std::uint8_t confirmed = 0;
    return snow_runtime_confirm_pending_drag(runtimeBinding.engine(),
                                             snow_canvas_input::kMousePointerId,
                                             &confirmed) == SNOW_OK &&
           confirmed != 0;
}

bool SnowCanvasWidget::hasQuickSelectionTargetAt(const QPointF& viewPosition,
                                                 Qt::MouseButton button) const {
    return m_impl->hasQuickSelectionTargetAt(m_impl->projection.toSurface.map(viewPosition),
                                             button);
}

bool SnowCanvasWidget::Impl::hasQuickSelectionTargetAt(const QPointF& viewPosition,
                                                       Qt::MouseButton button) const {
    if (!interactionEnabled() || !hasViewport() ||
        (button != Qt::LeftButton && button != Qt::RightButton)) {
        return false;
    }
    const QPointF canvasPoint = canvasToSurfaceTransform().inverted().map(viewPosition);
    SnowElementId id{};
    std::uint8_t hit = 0;
    return snow_viewport_hit_quick_selection(
               runtimeBinding.engine(), runtimeBinding.viewportHandle(), canvasPoint.x(),
               canvasPoint.y(), snow_canvas_input::mapButton(button), &id, &hit) == SNOW_OK &&
           hit != 0;
}

void SnowCanvasWidget::Impl::updateMouseContextMenuOwnership(const QMouseEvent* event,
                                                             bool handled) {
    if (event != nullptr && event->button() == Qt::RightButton) {
        // Creation and text-edit completion can consume a right press without a selection hit.
        // Keep ownership through its release, even when the operation has already finished.
        suppressMouseContextMenu = handled;
    }
}

bool SnowCanvasWidget::Impl::handleContextMenu(QContextMenuEvent* event) {
    if (event->reason() != QContextMenuEvent::Mouse || !suppressMouseContextMenu) {
        return false;
    }
    suppressMouseContextMenu = false;
    event->accept();
    return true;
}

void SnowCanvasWidget::Impl::setInteractionEnabled(bool enabled) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!enabled) {
        if (textInteraction.session().isDistanceValue()) {
            static_cast<void>(cancelActiveTextEditing());
            if (!lifetime)
                return;
        }
        if (tabletGestureActive) {
            handleFocusOut();
            if (!lifetime) {
                return;
            }
        }
        tabletGestureActive = false;
        suppressSynthesizedTabletMouse = false;
        ++liveStrokeMoveFlushGeneration;
        liveStrokeMoveFlushScheduled = false;
        pendingLiveStrokeMoves.clear();
        pendingLiveStrokePreservesEverySample = false;
        pendingEraserMove.reset();
    }
    const bool disabling = !enabled && interactionEnabled();
    inputHandler.setInteractionEnabled(enabled);
    if (!lifetime)
        return;
    if (enabled || disabling)
        showToolCursorWhilePassive = false;
    if (disabling)
        cursorController.discardToolOverride();
    refreshToolCursor();
    if (lifetime)
        refreshSerialNumberToolbar();
}

void SnowCanvasWidget::setInteractionEnabled(bool enabled) {
    m_impl->setInteractionEnabled(enabled);
}

bool SnowCanvasWidget::Impl::canvasContentVisible() const {
    return canvasContentIsVisible;
}

bool SnowCanvasWidget::canvasContentVisible() const {
    return m_impl->canvasContentVisible();
}

void SnowCanvasWidget::Impl::setCanvasContentVisible(bool visible) {
    if (canvasContentIsVisible == visible) {
        return;
    }
    canvasContentIsVisible = visible;
    snow_canvas_filter_tile_cache::invalidateNamespace(&widget);
    refreshSerialNumberToolbar();
    widget.update();
    refreshToolCursor();
}

void SnowCanvasWidget::setCanvasContentVisible(bool visible) {
    m_impl->setCanvasContentVisible(visible);
}

bool SnowCanvasWidget::Impl::clearBackgroundEnabled() const {
    return canvasClearBackgroundEnabled;
}

bool SnowCanvasWidget::clearBackgroundEnabled() const {
    return m_impl->clearBackgroundEnabled();
}

void SnowCanvasWidget::Impl::setClearBackgroundEnabled(bool enabled) {
    if (canvasClearBackgroundEnabled == enabled) {
        return;
    }
    canvasClearBackgroundEnabled = enabled;
    widget.update();
}

void SnowCanvasWidget::setClearBackgroundEnabled(bool enabled) {
    m_impl->setClearBackgroundEnabled(enabled);
}

std::uint64_t SnowCanvasWidget::Impl::viewportId() const {
    return runtimeBinding.viewportId();
}

std::uint64_t SnowCanvasWidget::Impl::runtimeViewportId() const {
    return viewportId();
}

bool SnowCanvasWidget::Impl::observesRuntimeViewport(std::uint64_t id) const {
    return id == viewportId() || (id != 0 && id == referenceScene.viewportId());
}

std::uint64_t SnowCanvasWidget::viewportId() const {
    return m_impl->viewportId();
}

bool SnowCanvasWidget::Impl::setViewportCamera(double centerX, double centerY, double zoom) {
    return setCameraAndSync(centerX, centerY, zoom);
}

snow_canvas_text_render::PaintStatistics
snow_canvas_text_render::PaintCache::viewportStatistics(const SnowCanvasWidget& widget) {
    return widget.m_impl->textPaintCache.statistics();
}

void SnowCanvasWidget::finishViewportGesture() {
    m_impl->finishTextPreview();
}

void SnowCanvasWidget::updatePointerHover(const QPointF& viewPosition,
                                          Qt::KeyboardModifiers modifiers) {
    m_impl->updatePointerHover(m_impl->projection.toSurface.map(viewPosition), modifiers);
}

void SnowCanvasWidget::Impl::updatePointerHover(const QPointF& viewPosition,
                                                Qt::KeyboardModifiers modifiers) {
    if (!interactionEnabled() || !hasViewport() || hasActiveTextEditing())
        return;
    // Enter also moves live previews, including multi-click tools between native grabs.
    std::uint8_t active = 0;
    if (snow_runtime_has_active_interaction(runtimeBinding.engine(), &active) != SNOW_OK || active)
        return;
    const auto type = QRectF(surfaceRect()).contains(viewPosition) ? SNOW_POINTER_EVENT_ENTER
                                                                   : SNOW_POINTER_EVENT_LEAVE;
    processInput(snow_canvas_input::makePointerInput(viewPosition, Qt::NoButton, Qt::NoButton,
                                                     modifiers, type));
}

void SnowCanvasWidget::Impl::projectViewport(qreal degrees, QSize size, bool emitSignals) {
    projection.configure(size, degrees);
    textInteraction.setViewProjection(projection);
    if (hasViewport())
        snow_viewport_set_interaction_angle(runtimeBinding.engine(),
                                            runtimeBinding.viewportHandle(),
                                            -projection.rotationRadians());
    setSurfaceSizeAndSync(projection.size, emitSignals);
}

void SnowCanvasWidget::setViewportRotation(qreal degrees) {
    if (!std::isfinite(degrees) || m_impl->projection.degrees == degrees)
        return;
    const QPointer<SnowCanvasWidget> guard(this);
    m_impl->projectViewport(degrees, size(), true);
    if (guard)
        update();
}

bool SnowCanvasWidget::setViewportCamera(double centerX, double centerY, double zoom) {
    return m_impl->setViewportCamera(centerX, centerY, zoom);
}

SnowCanvasDecorationRenderAreas SnowCanvasWidget::decorationRenderAreas() const {
    return m_impl->decorationAreas;
}

QRectF SnowCanvasWidget::Impl::decorationViewArea(const std::optional<QRectF>& area) const {
    if (!area)
        return QRectF(surfaceRect());
    const auto& cache = displayState.displayCache();
    if (area->isEmpty() || !displayCacheHasSynced(cache))
        return {};
    return ::canvasToSurfaceTransform(cache.sceneInfo()).mapRect(*area);
}

QRegion SnowCanvasWidget::Impl::watermarkViewRenderRegion() const {
    return decorationViewArea(decorationAreas.watermark).toAlignedRect().intersected(surfaceRect());
}

QRegion SnowCanvasWidget::Impl::spotlightViewRenderRegion() const {
    return decorationViewArea(decorationAreas.spotlight).toAlignedRect();
}

bool SnowCanvasWidget::Impl::watermarkEffectivelyVisible() const {
    const auto& info =
        watermarkPreview ? *watermarkPreview : displayState.displayCache().watermarkInfo();
    return info.watermark_text_len != 0 && info.watermark_color.a != 0 &&
           std::isfinite(info.watermark_font_size) && info.watermark_font_size > 0.0 &&
           std::isfinite(info.watermark_opacity) && info.watermark_opacity > 0.0;
}

SpotlightDisplayInfo SnowCanvasWidget::Impl::presentedSpotlight() const {
    auto info = displayState.displayCache().spotlightInfo();
    if (spotlightPreview) {
        info.color = snow_canvas_types::toEngineColor(spotlightPreview->color);
        info.opacity = spotlightPreview->opacity;
    }
    return info;
}

QRegion SnowCanvasWidget::repaintRegionForBackdropChange(const QRegion& damage) {
    const auto& projection = m_impl->projection;
    const auto surface = projection.surfaceDamage(damage);
    return projection.damage(m_impl->repaintRegionForBackdropChange(surface)).intersected(rect());
}

SnowCanvasReferenceScene::SyncResult SnowCanvasWidget::Impl::syncReferenceScene() {
    if (installedCustomRenderer != nullptr) {
        if (const auto reference = installedCustomRenderer->filterRenderReference())
            return referenceScene.sync(runtimeBinding.engine(), *reference,
                                       canvasToSurfaceTransform());
    }
    return {};
}

QRegion SnowCanvasWidget::Impl::repaintRegionForBackdropChange(
    const QRegion& damage, const snow_canvas_damage::ImageFootprints& originals) {
    if (damage.isEmpty())
        return {};
    auto sync = syncReferenceScene();
    sync.viewDamage +=
        sync.active
            ? referenceScene.backdropDamage(damage, canvasToSurfaceTransform(), originals)
            : snow_canvas_damage::backdropDamage(displayState.displayCache(),
                                                 widget.devicePixelRatioF(), damage, originals);
    return sync.viewDamage.intersected(surfaceRect());
}

void SnowCanvasWidget::Impl::setDecorationRenderAreas(SnowCanvasDecorationRenderAreas areas) {
    if (areas.watermark)
        areas.watermark = areas.watermark->normalized();
    if (areas.spotlight)
        areas.spotlight = areas.spotlight->normalized();

    const bool watermarkChanged = areas.watermark != decorationAreas.watermark;
    const bool spotlightChanged = areas.spotlight != decorationAreas.spotlight;
    if (!watermarkChanged && !spotlightChanged)
        return;

    const auto previous = std::exchange(decorationAreas, areas);
    QRegion changed;
    if (watermarkChanged && watermarkEffectivelyVisible()) {
        changed = decorationViewArea(previous.watermark).toAlignedRect().intersected(surfaceRect());
        changed += watermarkViewRenderRegion();
    }
    if (spotlightChanged && snow_canvas_spotlight_renderer::isVisible(presentedSpotlight())) {
        const QRectF before = decorationViewArea(previous.spotlight);
        const QRectF after = decorationViewArea(areas.spotlight);
        if (before != after) {
            // Keep boundary pixels even for subpixel changes with identical integer bounds.
            const QRect oldBounds = before.toAlignedRect();
            const QRect newBounds = after.toAlignedRect();
            const QRect unchangedInterior = oldBounds.intersected(newBounds).adjusted(1, 1, -1, -1);
            changed += repaintRegionForBackdropChange(
                (QRegion(oldBounds) + newBounds).subtracted(QRegion(unchangedInterior)));
        }
    }
    if (!changed.isEmpty())
        updateSurface(changed);
}

void SnowCanvasWidget::setDecorationRenderAreas(const SnowCanvasDecorationRenderAreas& areas) {
    m_impl->setDecorationRenderAreas(areas);
}

SnowCanvasCustomRenderer* SnowCanvasWidget::Impl::customRenderer() const {
    return installedCustomRenderer;
}

SnowCanvasCustomRenderer* SnowCanvasWidget::customRenderer() const {
    return m_impl->customRenderer();
}

void SnowCanvasWidget::Impl::setCustomRenderer(SnowCanvasCustomRenderer* renderer) {
    if (installedCustomRenderer == renderer) {
        return;
    }
    referenceScene.reset();
    paintedBaseImageSamplingFootprints.clear();
    installedCustomRenderer = renderer;
    snow_canvas_filter_tile_cache::invalidateNamespace(&widget);
    widget.update();
}

void SnowCanvasWidget::setCustomRenderer(SnowCanvasCustomRenderer* renderer) {
    m_impl->setCustomRenderer(renderer);
}

QTransform SnowCanvasWidget::Impl::canvasToSurfaceTransform() const {
    const SnowCanvasDisplayCache& cache = displayState.displayCache();
    return displayCacheHasSynced(cache) ? ::canvasToSurfaceTransform(cache.sceneInfo())
                                        : QTransform(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0);
}

QTransform SnowCanvasWidget::viewToSurfaceTransform() const {
    return m_impl->projection.toSurface;
}

QTransform SnowCanvasWidget::canvasToViewTransform() const {
    return m_impl->canvasToSurfaceTransform() * m_impl->projection.toWidget;
}

QRect SnowCanvasWidget::Impl::surfaceRectForCanvasRect(const QRectF& canvasRect,
                                                       int paddingPx) const {
    const QRectF normalized = canvasRect.normalized();
    if (!normalized.isValid() || normalized.isEmpty()) {
        return {};
    }

    const SnowCanvasDisplayCache& cache = displayState.displayCache();
    if (!displayCacheHasSynced(cache)) {
        return {};
    }
    return snow_canvas_render_geometry::alignedRectForBounds(
        ::canvasToSurfaceTransform(cache.sceneInfo()).mapRect(normalized), paddingPx);
}

QRect SnowCanvasWidget::viewRectForCanvasRect(const QRectF& canvasRect, int paddingPx) const {
    const auto bounds = m_impl->surfaceRectForCanvasRect(canvasRect, paddingPx);
    return m_impl->projection.toWidget.mapRect(bounds);
}

void SnowCanvasWidget::Impl::detachRuntime() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const auto attachedEngine = runtimeBinding.retainEngine();
    clearRetainedDisplayState();
    if (!lifetime || runtimeBinding.engine() != attachedEngine.get()) {
        return;
    }
    runtimeBinding.detachAttachment();
}

void SnowCanvasWidget::Impl::detachRuntimeForReplacement() {
    detachRuntime();
}

void SnowCanvasWidget::Impl::detachRuntimeOwner(SnowCanvasRuntime* owner) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!runtimeBinding.isRuntimeOwner(owner)) {
        return;
    }

    const auto attachedEngine = runtimeBinding.retainEngine();
    clearRetainedDisplayState();
    if (!lifetime || runtimeBinding.engine() != attachedEngine.get()) {
        return;
    }
    runtimeBinding.detachRuntimeOwner(owner);
}

void SnowCanvasWidget::Impl::attachRuntime(SnowRuntime runtime) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    retireStatePublication();
    draftBeforeStylePreview.reset();
    distanceCreationPixelScale.reset();
    snapGuideTargets.reset();
    runtimeBinding.attachRuntime(runtime, displayState);
    projectViewport(projection.degrees, widget.size(), false);
    if (!lifetime) {
        return;
    }
    refreshSerialNumberToolbar();
    widget.update();
}

void SnowCanvasWidget::Impl::clearRetainedDisplayState() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    retireStatePublication();
    selectionDragSample.reset();
    runtimePointerCaptured = false;
    peerTextPreview = false;
    textStylePreview.reset();
    const auto resetEpoch = statePublicationEpoch;
    distanceCreationPixelScale.reset();
    snapGuideTargets.reset();
    referenceScene.reset();
    paintedBaseImageSamplingFootprints.clear();
    if (pendingLiveStrokePreservesEverySample && hasViewport()) {
        flushLiveStrokeMoves();
        if (!lifetime) {
            return;
        }
    }
    clearTextStylePopupInteraction();
    std::vector<SnowInputEvent>().swap(pendingLiveStrokeMoves);
    pendingLiveStrokePreservesEverySample = false;
    pendingEraserMove.reset();
    pendingWatermarkPreview.reset();
    watermarkPreview.reset();
    watermarkPreviewTimer.stop();
    watermarkPreviewScheduled = false;
    pendingSpotlightPreview.reset();
    spotlightPreview.reset();
    spotlightPreviewTimer.stop();
    spotlightPreviewScheduled = false;
    const bool textSessionWasActive = textInteraction.isActive();
    const SnowCanvasWidgetTextInteraction::CancelResult cancelResult = textInteraction.cancel(
        runtimeBinding.engine(), runtimeBinding.viewportHandle(), displayState.displayCache());
    if (cancelResult.sessionEnded) {
        if (!syncChangedViewports(cancelResult.changedViewports.get())) {
            return;
        }
    }
    displayState.resetRetainedState();
    textInteraction.resetDocumentRetainedState();
    if (textSessionWasActive) {
        if (!publishStateChange(StateNotification::StyleToolbar) ||
            statePublicationEpoch != resetEpoch) {
            return;
        }
    }
    inputHandler.syncPointerCapture(false);
    if (!lifetime)
        return;
    cursorController.clearCursor(SnowCanvasCursorLayer::CanvasTool);
    if (!lifetime)
        return;
    refreshSerialNumberToolbar();
    clearRenderState();
}

void SnowCanvasWidget::Impl::clearRenderState() {
    textPaintCache.clear();
    textRefineTimer.stop();
    textIdleTimer.stop();
    idleTextQuality = snow_canvas_text_render::PaintQuality::Exact;
    referenceScene.clearRenderState();
    displayState.displayCache().clearRenderState();
    snow_canvas_filter_tile_cache::invalidateNamespace(&widget);
    filterWorkspace.clear();
    penMaskAtlas.clear();
    if (installedCustomRenderer != nullptr) {
        installedCustomRenderer->clearRenderState();
    }
}

void SnowCanvasWidget::Impl::resetDocumentRetainedState() {
    showToolCursorWhilePassive = false;
    cursorController.clearSerialNumberCursor();
    symbolCursorPath = {};
    symbolCursorBounds = {};
    resetCursorPointer();
    distanceCreationPixelScale.reset();
    snapGuideTargets.reset();
    paintedBaseImageSamplingFootprints.clear();
    displayState.resetDocumentRetainedState();
    textInteraction.resetDocumentRetainedState();
    std::vector<SnowInputEvent>().swap(pendingLiveStrokeMoves);
    clearRenderState();
}

bool SnowCanvasWidget::Impl::hasViewport() const {
    return runtimeBinding.hasViewport();
}

bool SnowCanvasWidget::Impl::undo() {
    return applyMutation([&]() { return snow_canvas_commands::undo(runtimeBinding.engine()); });
}

bool SnowCanvasWidget::undo() {
    return m_impl->undo();
}

bool SnowCanvasWidget::Impl::redo() {
    return applyMutation([&]() { return snow_canvas_commands::redo(runtimeBinding.engine()); });
}

bool SnowCanvasWidget::redo() {
    return m_impl->redo();
}

bool SnowCanvasWidget::Impl::deleteSelected() {
    return applyMutation([&]() {
        return snow_canvas_commands::deleteSelected(runtimeBinding.engine(),
                                                    runtimeBinding.viewportHandle());
    });
}

bool SnowCanvasWidget::deleteSelected() {
    return m_impl->deleteSelected();
}

bool SnowCanvasWidget::Impl::deleteAllElements() {
    return applyMutation([&]() {
        return snow_canvas_commands::deleteAllElements(runtimeBinding.engine(),
                                                       runtimeBinding.viewportHandle());
    });
}

bool SnowCanvasWidget::deleteAllElements() {
    return m_impl->deleteAllElements();
}

bool SnowCanvasWidget::Impl::clearDocument() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const SnowCanvasTool previousTool = canvasTool();
    const bool cleared = runtimeBinding.clearDocumentPreservingViewports();
    return cleared && lifetime && setCanvasTool(previousTool);
}

bool SnowCanvasWidget::clearDocument() {
    return m_impl->clearDocument();
}

bool SnowCanvasWidget::Impl::duplicateSelected(const QPointF& offset) {
    return applyMutation([&]() {
        return snow_canvas_commands::duplicateSelected(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), offset.x(), offset.y());
    });
}

bool SnowCanvasWidget::duplicateSelected(const QPointF& offset) {
    return m_impl->duplicateSelected(offset);
}

QByteArray SnowCanvasWidget::serializeSelectedDrawTemplate() const {
    return m_impl->serializeSelectedDrawTemplate();
}

QByteArray SnowCanvasWidget::Impl::serializeSelectedDrawTemplate() const {
    if (!hasViewport())
        return {};
    return snow_canvas_commands::serializeSelectedDrawTemplate(runtimeBinding.engine(),
                                                               runtimeBinding.viewportHandle());
}

bool SnowCanvasWidget::insertDrawTemplate(const QByteArray& payload, const QPointF& center) {
    return m_impl->insertDrawTemplate(payload, center);
}

bool SnowCanvasWidget::Impl::insertDrawTemplate(const QByteArray& payload, const QPointF& center) {
    return applyMutation([&]() {
        return snow_canvas_commands::insertDrawTemplate(runtimeBinding.engine(),
                                                        runtimeBinding.viewportHandle(), payload,
                                                        center.x(), center.y());
    });
}

bool SnowCanvasWidget::Impl::reorderSelected(SnowCanvasSelectionOrder order) {
    return applyMutation([&]() {
        return snow_canvas_commands::reorderSelected(runtimeBinding.engine(),
                                                     runtimeBinding.viewportHandle(),
                                                     static_cast<std::uint32_t>(order));
    });
}

bool SnowCanvasWidget::reorderSelected(SnowCanvasSelectionOrder order) {
    return m_impl->reorderSelected(order);
}

bool SnowCanvasWidget::Impl::alignSelected(SnowCanvasSelectionAlignment alignment) {
    return applyMutation([&]() {
        return snow_canvas_commands::alignSelected(runtimeBinding.engine(),
                                                   runtimeBinding.viewportHandle(),
                                                   static_cast<std::uint32_t>(alignment));
    });
}

bool SnowCanvasWidget::alignSelected(SnowCanvasSelectionAlignment alignment) {
    return m_impl->alignSelected(alignment);
}

bool SnowCanvasWidget::Impl::setSelectedOpacity(double opacity) {
    return applyMutation([&]() {
        return snow_canvas_commands::setSelectedOpacity(runtimeBinding.engine(),
                                                        runtimeBinding.viewportHandle(), opacity);
    });
}

bool SnowCanvasWidget::setSelectedOpacity(double opacity) {
    return m_impl->setSelectedOpacity(opacity);
}

bool SnowCanvasWidget::Impl::adjustSelectedSerialNumbers(qint64 delta) {
    return applyMutation([&]() {
        return snow_canvas_commands::adjustSelectedSerialNumbers(runtimeBinding.engine(),
                                                                 runtimeBinding.viewportHandle(),
                                                                 static_cast<std::int64_t>(delta));
    });
}

bool SnowCanvasWidget::adjustSelectedSerialNumbers(qint64 delta) {
    return m_impl->adjustSelectedSerialNumbers(delta);
}

bool SnowCanvasWidget::Impl::createSerialNumberText() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    SnowTextStyle style{};
    if (snow_runtime_get_text_creation_style(runtimeBinding.engine(),
                                             SNOW_TEXT_SCENARIO_SERIAL_NUMBER, &style) != SNOW_OK)
        return false;
    snow_canvas_commands::CreateSerialNumberTextResult createResult =
        textInteraction.createSerialNumberText(runtimeBinding.engine(),
                                               runtimeBinding.viewportHandle(), style);
    if (!createResult.success) {
        return false;
    }

    // The editor session must begin from the label's styled scene item, the
    // same authority the serial drag's release path uses. Sync the creation
    // into the display cache first; beginning before the sync leaves the
    // editor a style-less preview whose commit strips the label's fill,
    // color, and stroke.
    if (!syncChangedViewports(createResult.changedViewports.get())) {
        return false;
    }
    SnowCanvasWidgetTextInteraction::BeginResult beginResult =
        textInteraction.beginCreatedText(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                         createResult, displayState.displayCache());
    if (!syncChangedViewports(beginResult.firstChangedViewports.get())) {
        return false;
    }
    if (beginResult.started) {
        refocusWidget();
        if (!lifetime) {
            return false;
        }
    }
    return true;
}

bool SnowCanvasWidget::Impl::beginArrowText(const QPointF& viewPosition, bool selected) {
    if (!interactionEnabled() || textInteraction.isActive()) {
        return false;
    }
    auto result =
        textInteraction.beginArrow(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                   displayState.displayCache(), viewPosition, selected);
    if (!syncChangedViewports(result.firstChangedViewports.get())) {
        return false;
    }
    if (!syncChangedViewports(result.secondChangedViewports.get())) {
        return false;
    }
    if (result.started) {
        if (!publishStateChange(StateNotification::StyleToolbar)) {
            return false;
        }
    }
    return result.started;
}

bool SnowCanvasWidget::Impl::beginSpeechBubbleText(const QPointF& viewPosition, bool selected) {
    if (!interactionEnabled() || textInteraction.isActive()) {
        return false;
    }
    auto result =
        textInteraction.beginSpeechBubble(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                          displayState.displayCache(), viewPosition, selected);
    if (!syncChangedViewports(result.firstChangedViewports.get()) ||
        !syncChangedViewports(result.secondChangedViewports.get())) {
        return false;
    }
    if (result.started && !publishStateChange(StateNotification::StyleToolbar)) {
        return false;
    }
    return result.started;
}

bool SnowCanvasWidget::createSerialNumberText() {
    return m_impl->createSerialNumberText();
}

bool SnowCanvasWidget::Impl::prepareForImageExport() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (const auto edit = textStylePreview) {
        const auto result = clearStylePreview();
        if (!lifetime || result == StylePreviewClearResult::Failed)
            return false;
        emit widget.textStylePreviewFinishedForExport();
        if (!lifetime)
            return false;
        if (result == StylePreviewClearResult::CurrentTarget &&
            (!widget.commitStyleEdit(*edit) || !lifetime))
            return false;
    }
    if (auto sample = std::exchange(selectionDragSample, {})) {
        sample->pointer.event_type = SNOW_POINTER_EVENT_UP;
        sample->pointer.button = SNOW_POINTER_BUTTON_PRIMARY;
        sample->pointer.buttons = 0;
        if (!processInput(*sample) || !lifetime)
            return false;
        consumeExportedRelease = true;
    }
    if (textInteraction.isActive()) {
        const auto result = commitText(false, false);
        if (!lifetime || !result.success)
            return false;
    }
    finishTextPreview();
    return true;
}

bool SnowCanvasWidget::Impl::prepareForEditingReset() {
    selectionDragSample.reset();
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    tabletGestureActive = false;
    suppressSynthesizedTabletMouse = false;
    if (pendingLiveStrokePreservesEverySample) {
        flushLiveStrokeMoves();
        if (!lifetime) {
            return false;
        }
    } else {
        pendingLiveStrokeMoves.clear();
    }
    pendingEraserMove.reset();

    clearTextStylePopupInteraction();
    if (textInteraction.isActive()) {
        commitText(false, false);
        if (!lifetime) {
            return false;
        }
    }

    const QRegion previewRegion = watermarkViewRenderRegion().united(
        repaintRegionForBackdropChange(spotlightViewRenderRegion()));
    pendingWatermarkPreview.reset();
    watermarkPreview.reset();
    watermarkPreviewTimer.stop();
    watermarkPreviewScheduled = false;
    pendingSpotlightPreview.reset();
    spotlightPreviewTimer.stop();
    spotlightPreviewScheduled = false;
    spotlightPreview.reset();

    if (!previewRegion.isEmpty())
        updateSurface(previewRegion);
    resetCursorPointer();
    cursorController.discardToolOverride();
    inputHandler.syncPointerCapture(false);
    return !lifetime.isNull();
}

bool SnowCanvasWidget::Impl::resetEditingState(snow_canvas_commands::EditingReset reset) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!prepareForEditingReset() || !applyMutation([&]() {
            return snow_canvas_commands::resetEditingState(runtimeBinding.engine(),
                                                           runtimeBinding.viewportHandle(), reset);
        }))
        return false;
    clearRenderState();
    if (!lifetime)
        return false;
    refreshSerialNumberToolbar();
    return true;
}

bool SnowCanvasWidget::resetEditingState() {
    return m_impl->resetEditingState(snow_canvas_commands::EditingReset::SelectTool);
}

bool SnowCanvasWidget::resetEditingStatePreservingTool() {
    return m_impl->resetEditingState(snow_canvas_commands::EditingReset::PreserveTool);
}

void SnowCanvasWidget::clearRenderState() {
    m_impl->clearRenderState();
}

bool SnowCanvasWidget::Impl::cancelActiveTextEditing() {
    SnowCanvasWidgetTextInteraction::CancelResult result = textInteraction.cancel(
        runtimeBinding.engine(), runtimeBinding.viewportHandle(), displayState.displayCache());
    if (!result.sessionEnded) {
        return false;
    }

    clearTextStylePopupInteraction();
    if (!syncChangedViewports(result.changedViewports.get())) {
        return false;
    }
    if (!publishStateChange(StateNotification::StyleToolbar)) {
        return false;
    }
    return true;
}

bool SnowCanvasWidget::cancelActiveTextEditing() {
    return m_impl->cancelActiveTextEditing();
}

bool SnowCanvasWidget::Impl::hasActiveTextEditing() const {
    return textInteraction.isActive();
}

bool SnowCanvasWidget::hasActiveTextEditing() const {
    return m_impl->hasActiveTextEditing();
}

std::optional<QRectF> SnowCanvasWidget::Impl::textEditingBounds() const {
    return textInteraction.session().textEditingBounds();
}

std::optional<QRectF> SnowCanvasWidget::textEditingBounds() const {
    return m_impl->textEditingBounds();
}

void SnowCanvasWidget::Impl::setTextEditingBounds(const std::optional<QRectF>& bounds) {
    const auto result = textInteraction.setTextEditingBounds(bounds, runtimeBinding.engine(),
                                                             runtimeBinding.viewportHandle(),
                                                             displayState.displayCache());
    if (result.success && snow_changed_viewports_count(result.changedViewports.get()) > 0) {
        if (!syncChangedViewports(result.changedViewports.get())) {
            return;
        }
    }
}

void SnowCanvasWidget::setTextEditingBounds(const std::optional<QRectF>& bounds) {
    m_impl->setTextEditingBounds(bounds);
}

void SnowCanvasWidget::Impl::beginTextStylePopupInteraction() {
    ++textStylePopupInteractionDepth;
    ++textStylePopupFocusRestoreGeneration;
}

void SnowCanvasWidget::beginTextStylePopupInteraction() {
    m_impl->beginTextStylePopupInteraction();
}

void SnowCanvasWidget::Impl::endTextStylePopupInteraction(QWidget* focusScope) {
    if (textStylePopupInteractionDepth <= 0) {
        return;
    }

    --textStylePopupInteractionDepth;
    if (textStylePopupInteractionDepth != 0) {
        return;
    }

    textStylePopupFocusScope = focusScope;
    const quint64 generation = ++textStylePopupFocusRestoreGeneration;
    QTimer::singleShot(0, &widget, [this, generation]() {
        if (generation != textStylePopupFocusRestoreGeneration ||
            textStylePopupInteractionDepth != 0 || !textInteraction.isActive() ||
            QGuiApplication::applicationState() != Qt::ApplicationActive) {
            return;
        }

        QWidget* focusWidget = QApplication::focusWidget();
        const bool focusMayBeRestored =
            focusWidget == nullptr || !focusWidget->isVisible() ||
            focusWidgetIsWithin(focusWidget, textStylePopupFocusScope.data());
        if (focusMayBeRestored) {
            widget.setFocus(Qt::OtherFocusReason);
        }
    });
}

void SnowCanvasWidget::endTextStylePopupInteraction(QWidget* focusScope) {
    m_impl->endTextStylePopupInteraction(focusScope);
}

void SnowCanvasWidget::Impl::clearTextStylePopupInteraction() {
    textStylePopupInteractionDepth = 0;
    textStylePopupFocusScope = nullptr;
    ++textStylePopupFocusRestoreGeneration;
}

void SnowCanvasWidget::Impl::handleApplicationStateChanged(Qt::ApplicationState state) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (state == Qt::ApplicationActive) {
        return;
    }

    if (tabletGestureActive) {
        handleFocusOut();
        if (!lifetime) {
            return;
        }
    }

    clearTextStylePopupInteraction();
    if (textInteraction.isActive()) {
        commitText(false);
        if (!lifetime) {
            return;
        }
    }
}

SnowCanvasWidgetTextInteraction::CommitResult
SnowCanvasWidget::Impl::commitText(bool refocusWidget, bool restoreExistingSelection) {
    if (draftBeforeStylePreview && !stylePreviewFrame) {
        const QPointer<SnowCanvasWidget> lifetime(&widget);
        clearStylePreview();
        if (!lifetime)
            return {};
    }
    SnowCanvasWidgetTextInteraction::CommitResult result =
        textInteraction.commit(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                               hasViewport(), displayState.displayCache(), refocusWidget);
    applyTextCommitResult(result, restoreExistingSelection);
    return result;
}

void SnowCanvasWidget::Impl::applyTextCommitResult(
    SnowCanvasWidgetTextInteraction::CommitResult& result, bool restoreExistingSelection) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!syncChangedViewports(result.changedViewports.get())) {
        return;
    }
    if (restoreExistingSelection) {
        result.restoredExistingSelection =
            restoreFinishedExistingTextSelection(result.finishedExistingEdit);
        if (!lifetime) {
            return;
        }
    }
    if (result.sessionEnded) {
        clearTextStylePopupInteraction();
        if (!publishStateChange(StateNotification::StyleToolbar)) {
            return;
        }
    }
}

void SnowCanvasWidget::Impl::applyTextEditorEventResult(
    SnowCanvasWidgetTextInteraction::EditorEventResult& result) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!syncChangedViewports(result.changedViewports.get())) {
        return;
    }
    restoreFinishedExistingTextSelection(result.finishedExistingEdit);
    if (!lifetime) {
        return;
    }
    if (result.sessionEnded) {
        clearTextStylePopupInteraction();
        if (!publishStateChange(StateNotification::StyleToolbar)) {
            return;
        }
    }
}

bool SnowCanvasWidget::Impl::restoreFinishedExistingTextSelection(
    const SnowCanvasWidgetTextInteraction::FinishedExistingEdit& edit) {
    SnowCanvasWidgetTextInteraction::SelectionRestoreResult result =
        textInteraction.restoreFinishedExistingSelection(runtimeBinding.engine(),
                                                         runtimeBinding.viewportHandle(), edit);
    if (result.restored) {
        if (!syncChangedViewports(result.changedViewports.get())) {
            return false;
        }
    }
    return result.restored;
}

bool SnowCanvasWidget::Impl::beginText(const QPointF& viewPosition, bool allowCreate) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    commitText();
    if (!lifetime) {
        return false;
    }

    SnowTextStyle textStyle{};
    if (snow_runtime_get_text_creation_style(runtimeBinding.engine(), SNOW_TEXT_SCENARIO_STANDALONE,
                                             &textStyle) != SNOW_OK)
        return false;
    SnowCanvasWidgetTextInteraction::BeginResult result =
        textInteraction.beginAt(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                displayState.displayCache(), viewPosition, textStyle, allowCreate);
    if (!syncChangedViewports(result.firstChangedViewports.get())) {
        return false;
    }
    if (!syncChangedViewports(result.secondChangedViewports.get())) {
        return false;
    }
    return result.started;
}

bool SnowCanvasWidget::Impl::beginSelectedText(const QPointF& viewPosition,
                                               bool requireSerialBoundText) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    commitText();
    if (!lifetime) {
        return false;
    }
    SnowCanvasWidgetTextInteraction::BeginResult result = textInteraction.beginSelectedAt(
        runtimeBinding.engine(), runtimeBinding.viewportHandle(), displayState.displayCache(),
        viewPosition, requireSerialBoundText);
    if (!syncChangedViewports(result.firstChangedViewports.get())) {
        return false;
    }
    if (!syncChangedViewports(result.secondChangedViewports.get())) {
        return false;
    }
    return result.started;
}

void SnowCanvasWidget::Impl::refreshStateFromEngine(bool emitSignals) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const auto publicationEpoch = statePublicationEpoch;
    const auto engineLease = runtimeBinding.retainEngine();
    distanceCreationPixelScale.reset();
    if (!hasViewport()) {
        return;
    }

    snow_canvas_state::Changes changes;
    if (!displayState.refreshState(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                   &changes)) {
        return;
    }

    queueStateChanges(changes, emitSignals);
    refreshToolCursor();
    if (!lifetime || statePublicationEpoch != publicationEpoch ||
        runtimeBinding.engine() != engineLease.get()) {
        return;
    }
    if (emitSignals && !publishPendingStateChanges()) {
        return;
    }
    refreshSerialNumberToolbar();
}

void SnowCanvasWidget::Impl::syncAfterEngineMutation() {
    syncAfterEngineMutation(true);
}

void SnowCanvasWidget::Impl::syncAfterEngineMutation(bool emitSignals) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const auto publicationEpoch = statePublicationEpoch;
    const auto engineLease = runtimeBinding.retainEngine();
    distanceCreationPixelScale.reset();
    if (hasViewport() && textInteraction.session().isDistanceValue()) {
        SnowTextElementInfo info{};
        SnowTextStyle style{};
        std::uint8_t active = 0;
        if (snow_viewport_get_active_text_draft_presentation(runtimeBinding.engine(),
                                                             runtimeBinding.viewportHandle(), &info,
                                                             &style, &active) == SNOW_OK &&
            active == 0) {
            static_cast<void>(textInteraction.cancel(runtimeBinding.engine(),
                                                     runtimeBinding.viewportHandle(),
                                                     displayState.displayCache()));
            if (!lifetime || statePublicationEpoch != publicationEpoch)
                return;
        }
    }
    std::uint8_t captureActive = 0;
    if (hasViewport() &&
        snow_runtime_has_pointer_capture(runtimeBinding.engine(), &captureActive) == SNOW_OK) {
        if (!captureActive)
            selectionDragSample.reset();
        const bool released =
            std::exchange(runtimePointerCaptured, captureActive != 0) && !captureActive;
        if (released) {
            finishTextPreview();
            if (!lifetime || runtimeBinding.engine() != engineLease.get())
                return;
        }
        inputHandler.syncPointerCapture(captureActive != 0);
        if (!lifetime || statePublicationEpoch != publicationEpoch ||
            runtimeBinding.engine() != engineLease.get()) {
            return;
        }
    }
    if (auto* owner = runtimeBinding.runtimeOwner())
        snow_canvas_runtime::Access::smartErase(*owner).sync(runtimeBinding.engine());
    if (!lifetime || statePublicationEpoch != publicationEpoch ||
        runtimeBinding.engine() != engineLease.get()) {
        return;
    }
    const auto previousCameraZoom = displayState.displayCache().sceneInfo().camera_zoom;
    const auto previousCameraCenter = canvasToSurfaceTransform().map(QPointF());
    const std::uint64_t previousSceneRevision =
        displayState.displayCache().patchCursor().scene_revision;
    SnowCanvasWidgetDisplayState::SyncResult result;
    if (hasViewport()) {
        result = displayState.sync(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                                   surfaceRect(), renderFont(), textInteraction.session());
        if (result.changes)
            queueStateChanges(*result.changes, emitSignals);
    }
    const SnowCanvasDisplayCache& cache = displayState.displayCache();
    refreshToolCursor();
    if (!lifetime || statePublicationEpoch != publicationEpoch ||
        runtimeBinding.engine() != engineLease.get()) {
        return;
    }
    if (cache.patchCursor().scene_revision != previousSceneRevision) {
        textPaintCache.prune(cache.sceneItems(), cache.sceneItemCount());
        if (previousCameraZoom != cache.sceneInfo().camera_zoom ||
            previousCameraCenter != canvasToSurfaceTransform().map(QPointF()))
            noteTextInput(snow_canvas_text_render::PaintQuality::Transform);
        // Paint events can coalesce patches, so consume each patch's dirty region
        // before the next display-cache sync replaces it.
        snow_canvas_filter_tile_cache::invalidateRegion(
            &widget,
            snow_canvas_display::dirtyRectsToRegion(cache.sceneDirtyRects(),
                                                    cache.sceneDirtyRectCount(), surfaceRect()),
            widget.devicePixelRatioF());
    }
    // The live viewport owns overlays even when the reference image supplies the scene.
    const auto reference = syncReferenceScene();
    QRegion repaint = result.damage + reference.viewDamage;
    if (!reference.active && !cache.spotlightDamage().isEmpty()) {
        repaint += snow_canvas_damage::backdropDamage(cache, widget.devicePixelRatioF(),
                                                      cache.spotlightDamage())
                       .intersected(surfaceRect());
    }
    if (result.changes && emitSignals && !publishPendingStateChanges()) {
        return;
    }
    snow_canvas_widget_repaint::updateCoalesced(widget, projection.damage(repaint));
    refreshSerialNumberToolbar();
}

bool SnowCanvasWidget::Impl::measurePresentationText() {
    auto* runtime = runtimeBinding.runtimeOwner();
    if (!runtime || !snow_canvas_runtime::Access::measureArrowText(*runtime))
        return false;
    const auto serial = textInteraction.measureSerialLabelLayout(runtimeBinding.engine(),
                                                                 runtimeBinding.viewportHandle());
    const auto bubbles = textInteraction.measureSpeechBubbleText(runtimeBinding.engine(),
                                                                 runtimeBinding.viewportHandle());
    return serial.success && bubbles.success;
}

bool SnowCanvasWidget::Impl::withPresentationUpdate(const std::function<bool()>& update,
                                                    bool previewFrame) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const auto publicationEpoch = statePublicationEpoch;
    const auto engineLease = runtimeBinding.retainEngine();
    bool finishPreviewFrame = false;
    const auto finishPreview = qScopeGuard([&] {
        if (finishPreviewFrame)
            static_cast<void>(snow_runtime_end_style_preview_frame(engineLease.get()));
    });
    ScopedPresentationUpdate scope(engineLease.get());
    if (!scope.isActive()) {
        return false;
    }
    if (previewFrame) {
        if (snow_viewport_begin_style_preview_frame(engineLease.get(),
                                                    runtimeBinding.viewportHandle()) != SNOW_OK)
            return false;
        finishPreviewFrame = true;
    }
    ScopedChangedViewportList changedViewports;
    bool succeeded = false;
    {
        const auto previousDepth = presentationUpdateDepth++;
        const auto depth = qScopeGuard([lifetime, previousDepth] {
            if (lifetime) {
                lifetime->m_impl->presentationUpdateDepth = previousDepth;
            }
        });
        const bool updated = update();
        if (!lifetime || statePublicationEpoch != publicationEpoch ||
            runtimeBinding.engine() != engineLease.get()) {
            return false;
        }
        const bool measured = presentationUpdateDepth != 1 || measurePresentationText();
        const bool published = scope.finish(changedViewports);
        succeeded = updated && measured && published;
    }
    if (previewFrame) {
        const bool restored = snow_runtime_end_style_preview_frame(engineLease.get()) == SNOW_OK;
        finishPreviewFrame = false;
        succeeded = succeeded && restored;
    }
    if (previewFrame || !stylePreviewFrame)
        runtimeBinding.syncChangedViewports(changedViewports.get());
    return succeeded && lifetime && statePublicationEpoch == publicationEpoch &&
           runtimeBinding.engine() == engineLease.get();
}

bool SnowCanvasWidget::Impl::applyMutation(
    const std::function<snow_canvas_commands::MutationResult()>& mutate) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const bool applied = withPresentationUpdate([&]() { return mutate().success; });
    if (applied && !stylePreviewFrame) {
        refocusWidget();
        if (!lifetime) {
            return false;
        }
    }
    return applied && !lifetime.isNull();
}

bool SnowCanvasWidget::Impl::syncChangedViewports(SnowChangedViewportList changedViewports) {
    if (presentationUpdateDepth != 0) {
        return true;
    }
    // External runtime callers retain their immediate publication contract.
    // Group all additional host measurements before synchronizing the widget.
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const auto publicationEpoch = statePublicationEpoch;
    const auto engineLease = runtimeBinding.retainEngine();
    if (!withPresentationUpdate([]() { return true; }) || !lifetime) {
        return false;
    }
    runtimeBinding.syncChangedViewports(changedViewports);
    return lifetime && statePublicationEpoch == publicationEpoch &&
           runtimeBinding.engine() == engineLease.get();
}

void SnowCanvasWidget::Impl::fontEnvironmentChanged() {
    if (auto* owner = runtimeBinding.runtimeOwner())
        snow_canvas_runtime::Access::fontEnvironmentChanged(*owner, *this);
}

void SnowCanvasWidget::Impl::refreshTextMetrics() {
    if (shuttingDown || !hasViewport())
        return;
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    clearRenderState();
    if (!lifetime || !hasViewport())
        return;
    widget.update();
    cursorController.invalidateFontMetrics();
    textInteraction.invalidateTextMetrics();
    withPresentationUpdate([&] {
        return textInteraction
            .refreshActiveDraftMetrics(runtimeBinding.engine(), runtimeBinding.viewportHandle())
            .success;
    });
}

bool SnowCanvasWidget::Impl::applyMutationResult(
    const snow_canvas_commands::MutationResult& result) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!result.success) {
        return false;
    }

    if (!syncChangedViewports(result.changedViewports.get())) {
        return false;
    }
    refocusWidget();
    if (!lifetime) {
        return false;
    }
    return true;
}

void SnowCanvasWidget::Impl::queueStateChanges(const snow_canvas_state::Changes& changes,
                                               bool emitSignals) {
    const auto queue = [&](StateNotification notification, bool changed) {
        if (emitSignals && changed) {
            pendingStateNotifications.set(static_cast<std::size_t>(notification));
        }
    };
    const auto generation = widget.autoFilterGeneration();
    queue(StateNotification::AutoFilterRegions, autoFilterGeneration != generation);
    autoFilterGeneration = generation;
    const auto target = snow_runtime_angle_adjustment_target_revision(runtimeBinding.engine());
    const bool targetChanged = target != angleAdjustmentTarget;
    if (targetChanged) {
        angleAdjustmentTarget = target;
        angleWheelSteps.reset();
    }
    queue(StateNotification::AngleAdjustmentTarget, targetChanged);
    if (changes.activeToolChanged && interactionEnabled())
        cursorController.discardToolOverride();
    queue(StateNotification::ActiveTool, changes.activeToolChanged);
    queue(StateNotification::StyleToolbar, changes.styleToolbarChanged);
    queue(StateNotification::History, changes.historyChanged);
}

bool SnowCanvasWidget::Impl::publishPendingStateChanges() {
    // Refreshes of this attachment join its drain. A replacement attachment owns a new
    // drain even while an observer of the retired attachment is still on the stack.
    if (activeStatePublicationEpoch == statePublicationEpoch || shuttingDown) {
        return true;
    }
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const auto publicationEpoch = statePublicationEpoch;
    const auto engineLease = runtimeBinding.retainEngine();
    const auto previousPublicationEpoch = activeStatePublicationEpoch;
    activeStatePublicationEpoch = publicationEpoch;
    const auto publication = qScopeGuard([lifetime, publicationEpoch, previousPublicationEpoch] {
        if (lifetime && lifetime->m_impl->activeStatePublicationEpoch == publicationEpoch) {
            lifetime->m_impl->activeStatePublicationEpoch = previousPublicationEpoch;
        }
    });
    while (pendingStateNotifications.any()) {
        for (std::size_t index = 0; index < pendingStateNotifications.size(); ++index) {
            if (!pendingStateNotifications.test(index)) {
                continue;
            }
            // A nested refresh can queue this property again or merge other properties.
            // Signals expose current state through getters, so superseded values coalesce.
            pendingStateNotifications.reset(index);
            bool alive = false;
            switch (static_cast<StateNotification>(index)) {
            case StateNotification::AutoFilterRegions:
                alive = notifyStateChange(&SnowCanvasWidget::autoFilterRegionsChanged);
                break;
            case StateNotification::AngleAdjustmentTarget:
                alive = notifyStateChange(&SnowCanvasWidget::angleAdjustmentTargetChanged);
                break;
            case StateNotification::ActiveTool:
                alive = notifyStateChange(&SnowCanvasWidget::activeToolChanged);
                break;
            case StateNotification::StyleToolbar:
                alive = notifyStateChange(&SnowCanvasWidget::styleToolbarStateChanged);
                break;
            case StateNotification::History:
                alive = notifyStateChange(&SnowCanvasWidget::historyStateChanged);
                break;
            case StateNotification::Count:
                break;
            }
            if (!alive || statePublicationEpoch != publicationEpoch ||
                runtimeBinding.engine() != engineLease.get()) {
                return false;
            }
            break;
        }
    }
    return true;
}

bool SnowCanvasWidget::Impl::publishStateChange(StateNotification notification) {
    pendingStateNotifications.set(static_cast<std::size_t>(notification));
    return publishPendingStateChanges();
}

void SnowCanvasWidget::Impl::retireStatePublication() {
    ++statePublicationEpoch;
    pendingStateNotifications.reset();
}

void SnowCanvasWidget::Impl::resetCursorPointer() {
    pointerInsideCanvas = false;
    pointerButtonsDown = false;
    cursorPointerPosition.reset();
    cursorPointerModifiers = {};
}

void SnowCanvasWidget::Impl::updateCursorPointer(const SnowInputEvent& input) {
    if (input.kind == SNOW_INPUT_EVENT_POINTER) {
        pointerInsideCanvas = input.pointer.event_type != SNOW_POINTER_EVENT_LEAVE &&
                              input.pointer.event_type != SNOW_POINTER_EVENT_CANCEL;
        const bool wasDown = pointerButtonsDown;
        pointerButtonsDown =
            input.pointer.buttons != 0 && input.pointer.event_type != SNOW_POINTER_EVENT_CANCEL;
        if (wasDown && !pointerButtonsDown)
            finishTextPreview();
        cursorPointerPosition = QPointF(input.pointer.position_x, input.pointer.position_y);
        cursorPointerModifiers = input.pointer.modifiers;
    } else if (input.kind == SNOW_INPUT_EVENT_WHEEL) {
        pointerInsideCanvas = true;
        cursorPointerPosition = QPointF(input.wheel.position_x, input.wheel.position_y);
        cursorPointerModifiers = input.wheel.modifiers;
    } else if (input.kind == SNOW_INPUT_EVENT_KEY) {
        cursorPointerModifiers = input.key.modifiers;
    }
}

void SnowCanvasWidget::Impl::refreshToolCursor() {
    if (!hasViewport())
        return;
    const auto hover = updateSymbolCursor();
    refreshSerialNumberCursor();
    const bool showTool = interactionEnabled() || showToolCursorWhilePassive;
    cursorController.syncToolCursor(showTool ? displayState.snapshot().tool : SnowToolState{},
                                    displayState.displayCache().sceneInfo().camera_zoom, hover);
}

std::optional<SnowCursorStyle> SnowCanvasWidget::Impl::updateSymbolCursor() {
    QPainterPath path;
    QPen pen;
    std::optional<SnowCursorStyle> hoverCursor;
    if (hasViewport() && interactionEnabled() && canvasContentIsVisible &&
        displayState.snapshot().tool.active_tool == SNOW_ACTIVE_TOOL_BRACKET &&
        !textInteraction.isActive() && !pointerButtonsDown && pointerInsideCanvas &&
        cursorPointerPosition && QRectF(surfaceRect()).contains(*cursorPointerPosition)) {
        const QPointF pos = *cursorPointerPosition;
        const auto transform = canvasToSurfaceTransform();
        SnowSymbolCursorPreview preview{};
        if (snow_viewport_get_symbol_cursor_preview(
                runtimeBinding.engine(), runtimeBinding.viewportHandle(), pos.x(), pos.y(),
                cursorPointerModifiers, &preview) == SNOW_OK &&
            preview.has_cursor) {
            if (preview.symbol_type != SNOW_SYMBOL_BRACKET && preview.stroke.a != 0 &&
                (!contentClip || contentClip->contains(transform.inverted().map(pos)))) {
                const auto point = [&](int i) {
                    return transform.map(QPointF(preview.points[i][0], preview.points[i][1]));
                };
                path.moveTo(point(0));
                path.lineTo(point(1));
                if (preview.symbol_type == SNOW_SYMBOL_CROSS)
                    path.moveTo(point(2));
                path.lineTo(point(3));
                pen = QPen(
                    QColor(preview.stroke.r, preview.stroke.g, preview.stroke.b, preview.stroke.a),
                    preview.stroke_width * displayState.displayCache().sceneInfo().camera_zoom,
                    Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
                hoverCursor = SNOW_CURSOR_STYLE_HIDDEN;
            } else {
                hoverCursor = preview.cursor;
            }
        }
    }
    if (symbolCursorPath == path && (path.isEmpty() || symbolCursorPen == pen))
        return hoverCursor;
    const double pad = pen.widthF() * 0.5 + 1.0;
    const QRect bounds = path.isEmpty()
                             ? QRect{}
                             : path.boundingRect().adjusted(-pad, -pad, pad, pad).toAlignedRect();
    updateSurface(QRegion(symbolCursorBounds) | bounds);
    symbolCursorPath = path;
    symbolCursorPen = pen;
    symbolCursorBounds = bounds;
    return hoverCursor;
}

void SnowCanvasWidget::Impl::refreshSerialNumberCursor() {
    if (!hasViewport() || !interactionEnabled() ||
        displayState.snapshot().tool.active_tool != SNOW_ACTIVE_TOOL_SERIAL_NUMBER) {
        cursorController.clearSerialNumberCursor();
        return;
    }
    const QPointF position = cursorPointerPosition.value_or(
        projection.toSurface.map(widget.mapFromGlobal(QCursor::pos())));
    SnowCanvasSceneItem preview;
    const auto copyPreview = [](void* context, const SnowSceneDisplayItem* item) {
        *static_cast<SnowCanvasSceneItem*>(context) = *item;
    };
    if (snow_viewport_visit_serial_number_cursor_preview(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), position.x(), position.y(),
            cursorPointerModifiers, copyPreview, &preview) != SNOW_OK) {
        cursorController.clearSerialNumberCursor();
        return;
    }
    // The native cursor is painted outside the widget's projected painter.
    // Cache the orientation the badge will have on screen.
    preview.rotation += projection.rotationRadians();
    cursorController.stageSerialNumberCursor(preview, renderFont(),
                                             displayState.displayCache().sceneInfo().camera_zoom);
}

void SnowCanvasWidget::Impl::refocusWidget() {
    widget.setFocus(Qt::OtherFocusReason);
}

bool SnowCanvasWidget::Impl::setSurfaceSizeAndSync(const QSize& size, bool emitSignals) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!hasViewport()) {
        return false;
    }
    if (surfaceSizeMatches(displayState.displayCache(), size)) {
        return true;
    }
    if (!snow_canvas_lifecycle::setSurfaceSize(runtimeBinding.engine(), runtimeBinding.viewport(),
                                               size)) {
        return false;
    }

    syncAfterEngineMutation(emitSignals);
    if (!lifetime) {
        return false;
    }
    return true;
}

bool SnowCanvasWidget::Impl::setCameraAndSync(double centerX, double centerY, double zoom) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!hasViewport()) {
        return false;
    }
    if (cameraMatches(displayState.displayCache(), centerX, centerY, zoom)) {
        return true;
    }
    if (!snow_canvas_lifecycle::setCamera(runtimeBinding.engine(), runtimeBinding.viewport(),
                                          centerX, centerY, zoom)) {
        return false;
    }

    syncAfterEngineMutation(true);
    if (!lifetime) {
        return false;
    }
    return true;
}

void SnowCanvasWidget::Impl::paintEvent(QPaintEvent* event) {
    const QRegion exposedRegion = event != nullptr ? event->region() : QRegion(widget.rect());
    if (!hasExposedRect(exposedRegion, widget.rect())) {
        return;
    }

    QPainter painter(&widget);
    paint(painter, exposedRegion);
}

bool SnowCanvasWidget::Impl::paint(QPainter& painter, const QRegion& widgetRegion,
                                   SnowCanvasRenderContext::Purpose purpose) {
    const auto exposedRegion = projection.surfaceDamage(widgetRegion);
    painter.setTransform(projection.toWidget, true);
    if (!hasExposedRect(exposedRegion, surfaceRect())) {
        return false;
    }

    const SnowCanvasDisplayCache& cache = displayState.displayCache();

    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRegion(exposedRegion);
    painter.save();
    painter.setFont(renderFont());
    if (contentClip)
        painter.setClipRect(::canvasToSurfaceTransform(cache.sceneInfo()).mapRect(*contentClip),
                            Qt::IntersectClip);
    const auto clearBackground = [&] {
        if (canvasClearBackgroundEnabled)
            snow_canvas_renderer::clearSurface(
                painter, surfaceRect(), cache.sceneInfo().clear_color, installedCustomRenderer);
    };
    bool complete = true;
    if (canvasContentIsVisible) {
        const SnowCanvasRenderContext tileContext = renderContext(painter, exposedRegion, purpose);
        const QList<SnowCanvasBaseImageSource> baseImageSources =
            installedCustomRenderer != nullptr ? installedCustomRenderer->baseImageSources()
                                               : QList<SnowCanvasBaseImageSource>{};
        paintedBaseImageSamplingFootprints =
            snow_canvas_damage::baseImageSamplingFootprints(baseImageSources);
        const auto reference = installedCustomRenderer != nullptr
                                   ? installedCustomRenderer->filterRenderReference()
                                   : std::nullopt;
        const auto spotlight = presentedSpotlight();
        snow_canvas_renderer::SceneRenderRequest sceneRequest;
        sceneRequest.painter = &painter;
        sceneRequest.displayInfo = &cache.sceneInfo();
        sceneRequest.sceneItems = cache.sceneItems();
        sceneRequest.sceneItemCount = cache.sceneItemCount();
        sceneRequest.exposedRegion = exposedRegion;
        sceneRequest.backgroundRenderer = installedCustomRenderer;
        sceneRequest.backgroundContext = &tileContext;
        sceneRequest.displayCache = &cache;
        sceneRequest.workspace = &filterWorkspace;
        sceneRequest.cacheNamespace = &widget;
        sceneRequest.penMaskAtlas = &penMaskAtlas;
        sceneRequest.enableFilterTileCache = true;
        sceneRequest.clearBackgroundEnabled = canvasClearBackgroundEnabled;
        auto textQuality = idleTextQuality;
        if (textStylePreview)
            textQuality = snow_canvas_text_render::PaintQuality::Edit;
        else if (pointerButtonsDown || runtimePointerCaptured)
            textQuality = snow_canvas_text_render::PaintQuality::Transform;
        if (purpose == SnowCanvasRenderContext::Purpose::Widget) {
            textPaintCache.beginFrame(textQuality, &textInteraction.session());
            sceneRequest.textPaintCache = &textPaintCache;
        }
        if (auto* owner = runtimeBinding.runtimeOwner())
            sceneRequest.smartErase = owner->smartEraseSnapshot();
        sceneRequest.baseImageSources = &baseImageSources;
        sceneRequest.spotlightInfo = &spotlight;
        sceneRequest.spotlightCutouts = cache.spotlightCutouts();
        sceneRequest.spotlightCutoutCount = cache.spotlightCutoutCount();
        sceneRequest.spotlightRenderArea = decorationAreas.spotlight.value_or(QRectF());
        sceneRequest.hasSpotlightRenderArea = decorationAreas.spotlight.has_value();
        if (!reference.has_value())
            referenceScene.reset();
        using RenderResult = SnowCanvasReferenceScene::RenderResult;
        const auto result =
            reference ? referenceScene.render(runtimeBinding.engine(), *reference, sceneRequest,
                                              tileContext.canvasToViewTransform)
                      : RenderResult::NotUsed;
        if (result == RenderResult::NotUsed) {
            sceneRequest.filterTileContentKey = sceneCacheContentKey(
                cache.sceneInfo(), installedCustomRenderer, canvasClearBackgroundEnabled,
                painterDevicePixelRatio(painter, widget), surfaceRect().size(), purpose);
            if (!hasFilter(sceneRequest.sceneItems, sceneRequest.sceneItemCount)) {
                clearBackground();
                renderBeforeCanvas(painter, tileContext);
                sceneRequest.backgroundRenderer = nullptr;
                sceneRequest.backgroundContext = nullptr;
            }
            complete = snow_canvas_renderer::renderSceneItemsTiled(sceneRequest);
        } else {
            complete = result == RenderResult::Complete;
        }
        if (sceneRequest.textPaintCache &&
            textQuality == snow_canvas_text_render::PaintQuality::Exact &&
            textPaintCache.hasPendingRefinement() && !textRefineTimer.isActive())
            textRefineTimer.start(0);
        painter.save();
        snow_canvas_renderer::renderWatermark(
            painter, presentedWatermark(),
            decorationAreas.watermark
                ? std::optional<QRectF>(decorationViewArea(decorationAreas.watermark))
                : std::nullopt,
            snow_canvas_renderer::WatermarkRenderPurpose::Widget);
        painter.restore();
    } else {
        const SnowCanvasRenderContext context = renderContext(painter, exposedRegion, purpose);
        clearBackground();
        renderBeforeCanvas(painter, context);
    }
    painter.restore();
    // The image bounds constrain document pixels, while selection controls and
    // inline editing affordances must remain visible beyond those bounds.
    if (canvasContentIsVisible && purpose == SnowCanvasRenderContext::Purpose::Widget) {
        painter.save();
        snow_canvas_renderer::renderOverlayItems(
            painter, cache.overlayInfo(), cache.overlayItems(), cache.overlayItemCount(),
            painter.clipRegion(), &cache.sceneInfo(), cache.sceneItems(), cache.sceneItemCount());
        textInteraction.renderEditorOverlay(painter, cache);
        if (!symbolCursorPath.isEmpty() && !cursorController.hasHostCursor()) {
            if (contentClip)
                painter.setClipRect(canvasToSurfaceTransform().mapRect(*contentClip),
                                    Qt::IntersectClip);
            painter.strokePath(symbolCursorPath, symbolCursorPen);
        }
        painter.restore();
    }
    const SnowCanvasRenderContext context = renderContext(painter, exposedRegion, purpose);
    renderAfterCanvas(painter, context);

    return complete;
}

WatermarkDisplayInfo SnowCanvasWidget::Impl::presentedWatermark() const {
    const auto& frame = displayState.displayCache().watermarkInfo();
    if (!watermarkPreview)
        return frame;
    auto preview = *watermarkPreview;
    preview.surface_width = frame.surface_width;
    preview.surface_height = frame.surface_height;
    preview.camera_center_x = frame.camera_center_x;
    preview.camera_center_y = frame.camera_center_y;
    preview.camera_zoom = frame.camera_zoom;
    return preview;
}

SnowCanvasRenderContext
SnowCanvasWidget::Impl::renderContext(QPainter& painter, const QRegion& exposedRegion,
                                      SnowCanvasRenderContext::Purpose purpose) const {
    const SceneDisplayInfo& sceneInfo = displayState.displayCache().sceneInfo();
    return SnowCanvasRenderContext{
        surfaceRect(),
        exposedRegion.intersected(surfaceRect()),
        ::canvasToSurfaceTransform(sceneInfo),
        painterDevicePixelRatio(painter, widget),
        purpose,
    };
}

void SnowCanvasWidget::Impl::renderBeforeCanvas(QPainter& painter,
                                                const SnowCanvasRenderContext& context) const {
    if (installedCustomRenderer == nullptr) {
        return;
    }
    painter.save();
    installedCustomRenderer->renderBeforeCanvas(painter, context);
    painter.restore();
}

void SnowCanvasWidget::Impl::renderAfterCanvas(QPainter& painter,
                                               const SnowCanvasRenderContext& context) const {
    if (installedCustomRenderer == nullptr) {
        return;
    }
    painter.save();
    installedCustomRenderer->renderAfterCanvas(painter, context);
    painter.restore();
}

void SnowCanvasWidget::paintEvent(QPaintEvent* event) {
    m_impl->paintEvent(event);
}

QImage SnowCanvasWidget::renderContentToImage(const QSize& physicalSize) {
    if (physicalSize.isEmpty() || size().isEmpty() || !m_impl->hasViewport())
        return {};
    QImage image = snowCanvasAllocateZeroedImage(physicalSize, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    const qreal scaleX = qreal(physicalSize.width()) / width();
    const qreal scaleY = qreal(physicalSize.height()) / height();
    const qreal dpr = qMax(scaleX, scaleY);
    image.setDevicePixelRatio(dpr);
    {
        QPainter painter(&image);
        painter.scale(scaleX / dpr, scaleY / dpr);
        if (!m_impl->paint(painter, QRegion(rect()),
                           SnowCanvasRenderContext::Purpose::ContentSnapshot))
            return {};
    }
    image.setDevicePixelRatio(1.0);
    return image;
}

bool SnowCanvasWidget::event(QEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl) {
        m_impl->handleTabletCaptureLoss(event->type());
        if (!lifetime) {
            return true;
        }
    }
    if (m_impl && event->type() == QEvent::ContextMenu &&
        m_impl->handleContextMenu(static_cast<QContextMenuEvent*>(event))) {
        return true;
    }
    if (!lifetime) {
        return true;
    }
    const bool handled = QWidget::event(event);
    if (!lifetime) {
        return handled;
    }
    if (m_impl &&
        (event->type() == QEvent::UngrabMouse || event->type() == QEvent::WindowDeactivate)) {
        m_impl->selectionDragSample.reset();
        m_impl->pointerButtonsDown = false;
        m_impl->finishTextPreview();
    }
    if (m_impl && event->type() == QEvent::NativeGesture &&
        static_cast<QNativeGestureEvent*>(event)->gestureType() == Qt::EndNativeGesture)
        finishViewportGesture();
    if (m_impl && event->type() == QEvent::DevicePixelRatioChange &&
        (!m_impl->hasViewport() || !m_impl->interactionEnabled())) {
        m_impl->refreshCursorDevicePixelRatio();
        if (!lifetime)
            return handled;
    }
    if (m_impl && m_impl->hasViewport() &&
        (event->type() == QEvent::FontChange || event->type() == QEvent::ApplicationFontChange ||
         event->type() == QEvent::DevicePixelRatioChange ||
         event->type() == QEvent::ScreenChangeInternal)) {
        m_impl->fontEnvironmentChanged();
    }
    return handled;
}

bool SnowCanvasWidget::eventFilter(QObject* watched, QEvent* event) {
    return QWidget::eventFilter(watched, event);
}

bool SnowCanvasWidget::Impl::canBeginPointerInteraction(const QMouseEvent& event) const {
    if (!contentClip ||
        contentClip->contains(canvasToSurfaceTransform().inverted().map(event.position()))) {
        return true;
    }
    // Only existing editor affordances can own a press beyond the image.
    return event.button() == Qt::LeftButton &&
           (textInteraction.editorContains(displayState.displayCache(), event.position()) ||
            ((!textInteraction.isActive() || textInteraction.hasSelectionInteraction()) &&
             snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteraction(
                 displayState.displayCache(), event.position())));
}

bool SnowCanvasWidget::Impl::handleMousePress(QMouseEvent* event,
                                              const SnowInputEvent* pointerInput) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }
    if (event->button() == Qt::LeftButton) {
        consumeExportedRelease = false;
        selectionDragSample.reset();
    }
    if (!canBeginPointerInteraction(*event)) {
        event->accept();
        return true;
    }
    if (canvasTool() == SnowCanvasTool::AutoFilter && event->button() == Qt::LeftButton) {
        emit widget.autoFilterInteractionStarting();
        if (!lifetime) {
            return true;
        }
    }
    clearTextStylePopupInteraction();
    const bool rightQuickSelectionEligible =
        event->button() == Qt::RightButton &&
        hasQuickSelectionTargetAt(event->position(), Qt::RightButton);

    const bool textEditorActive = textInteraction.isActive();
    const bool pointerInsideTextEditor =
        textInteraction.editorContains(displayState.displayCache(), event->position());
    const auto selectionTarget = snow_canvas_widget_selection_hit_testing::selectionInteractionAt(
        displayState.displayCache(), event->position());
    using snow_canvas_widget_selection_hit_testing::SelectionInteractionTarget;
    const bool pointerOverSelectionInteraction =
        selectionTarget != SelectionInteractionTarget::None &&
        (!textEditorActive || textInteraction.hasSelectionInteraction());
    const bool pointerHitsSelectedText =
        snow_canvas_widget_pointer_flow::isSelectedTextCopyGesture(event->button(),
                                                                   event->modifiers()) &&
        selectionTarget != SelectionInteractionTarget::Handle &&
        hitsSelectedText(runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                         canvasToSurfaceTransform().inverted().map(event->position()));
    const snow_canvas_widget_pointer_flow::PressPlan plan =
        snow_canvas_widget_pointer_flow::planPress(snow_canvas_widget_pointer_flow::PressRequest{
            true,
            textEditorActive,
            pointerInsideTextEditor,
            canvasTool(),
            event->button(),
            event->modifiers(),
            pointerOverSelectionInteraction,
            suppressNextTextToolCreate,
            restoredSelectionForNextTextToolPress,
            pointerHitsSelectedText,
            selectionTarget,
            rightQuickSelectionEligible,
        });
    if (plan.shouldHandleEditorPress) {
        return textInteraction.handleEditorMousePress(event, displayState.displayCache());
    }
    if (!plan.shouldFocusWidget) {
        return false;
    }

    widget.setFocus(Qt::MouseFocusReason);
    if (!lifetime) {
        return false;
    }
    suppressNextTextToolCreate = false;
    restoredSelectionForNextTextToolPress = false;
    bool canDispatchAfterTextCommit = true;
    if (plan.shouldCommitTextEditor) {
        const bool dismissSelection =
            event->button() == Qt::LeftButton && !plan.shouldRestoreSelectionOnCommit &&
            displayState.snapshot().styleToolbarState.selected_element_count != 0;
        const SnowCanvasWidgetTextInteraction::CommitResult commitResult =
            commitText(true, plan.shouldRestoreSelectionOnCommit);
        if (!lifetime) {
            return false;
        }
        // Bound-label commits retain selection for keyboard and focus workflows.
        // An outside click also dismisses the selection that existed before the
        // commit, without overriding automatic selection of newly created text.
        if (dismissSelection && !applyMutation([&]() {
                return snow_canvas_commands::clearSelection(runtimeBinding.engine(),
                                                            runtimeBinding.viewportHandle());
            })) {
            return false;
        }
        if (plan.dispatchAfterCommitRequiresRestoredSelection) {
            canDispatchAfterTextCommit = commitResult.restoredExistingSelection ||
                                         plan.suppressedTextCreateRestoredSelection;
        }
    }

    if (plan.shouldBeginText) {
        if (plan.allowCreateText && (beginSpeechBubbleText(event->position(), false) ||
                                     beginArrowText(event->position(), false))) {
            event->accept();
            return true;
        }
        if (!lifetime) {
            return false;
        }
        if (beginText(event->position(), false)) {
            event->accept();
            return true;
        }
        if (!lifetime) {
            return false;
        }
    }
    if (plan.shouldBeginSelectedText && !pointerOverSelectionInteraction &&
        beginSelectedText(event->position(), canvasTool() == SnowCanvasTool::SerialNumber)) {
        event->accept();
        return true;
    }
    if (!lifetime) {
        return false;
    }
    if (plan.shouldAcceptIfTextBeginFails) {
        if (canvasTool() == SnowCanvasTool::SerialNumber && event->button() == Qt::RightButton) {
            // Committing a label must still let the same blank press reset its sequence.
            static_cast<void>(dispatchInput(
                event, snow_canvas_input::makePointerInput(*event, SNOW_POINTER_EVENT_DOWN)));
        }
        event->accept();
        return true;
    }
    if (plan.shouldAcceptSuppressedTextCreate) {
        event->accept();
        return true;
    }
    if (!plan.shouldDispatchToEngine) {
        return false;
    }
    if (!canDispatchAfterTextCommit) {
        event->accept();
        return true;
    }
    const auto down = pointerInput
                          ? *pointerInput
                          : snow_canvas_input::makePointerInput(*event, SNOW_POINTER_EVENT_DOWN);
    const bool selectionPress =
        event->button() == Qt::LeftButton &&
        (pointerOverSelectionInteraction || canvasTool() == SnowCanvasTool::Select);
    const bool handled = dispatchInput(event, down);
    if (!lifetime)
        return handled;
    std::uint8_t captured = 0;
    if (handled && selectionPress &&
        snow_runtime_has_pointer_capture(runtimeBinding.engine(), &captured) == SNOW_OK && captured)
        selectionDragSample = down;
    if (handled && event->button() == Qt::LeftButton) {
        auto draft = textInteraction.beginRequestedDistanceValue(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), displayState.displayCache(),
            event);
        if (!syncChangedViewports(draft.firstChangedViewports.get()))
            return false;
        if (draft.started) {
            static_cast<void>(publishStateChange(StateNotification::StyleToolbar));
            return true;
        }
    }
    if (handled && plan.shouldBeginText && plan.allowCreateText) {
        SnowTextStyle textStyle{};
        if (snow_runtime_get_text_creation_style(
                runtimeBinding.engine(), SNOW_TEXT_SCENARIO_STANDALONE, &textStyle) != SNOW_OK)
            return false;
        SnowCanvasWidgetTextInteraction::BeginResult draft =
            textInteraction.beginRequestedNewTextDraft(
                runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                displayState.displayCache(), event->position(), textStyle);
        if (!syncChangedViewports(draft.firstChangedViewports.get())) {
            return false;
        }
        if (!syncChangedViewports(draft.secondChangedViewports.get())) {
            return false;
        }
    }
    return handled;
}

void SnowCanvasWidget::setUnhandledMouseHandler(std::function<bool(QMouseEvent*)> handler) {
    m_impl->unhandledMouse = std::move(handler);
}

void SnowCanvasWidget::mousePressEvent(QMouseEvent* event) {
    SnowCanvasSurfaceMouseEvent mapped(event, m_impl->projection);
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl->suppressTabletMouseEvent(event)) {
        return;
    }
    const bool handled = m_impl->handleMousePress(event);
    if (!lifetime) {
        return;
    }
    m_impl->updateMouseContextMenuOwnership(event, handled);
    if (handled) {
        return;
    }
    if (m_impl->unhandledMouse && m_impl->unhandledMouse(event)) {
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

bool SnowCanvasWidget::Impl::handleMouseMove(QMouseEvent* event,
                                             const SnowInputEvent* pointerInput) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }
    if (consumeExportedRelease && event->buttons().testFlag(Qt::LeftButton)) {
        event->accept();
        return true;
    }
    if (textInteraction.handleEditorMouseMove(event, displayState.displayCache())) {
        return true;
    }
    const SnowInputEvent input =
        pointerInput != nullptr
            ? *pointerInput
            : snow_canvas_input::makePointerInput(*event, SNOW_POINTER_EVENT_MOVE);
    if ((canvasTool() == SnowCanvasTool::FreeDraw || canvasTool() == SnowCanvasTool::PenFilter ||
         canvasTool() == SnowCanvasTool::BrushEraser) &&
        (event->buttons() & Qt::LeftButton) != 0) {
        return queueLiveStrokeMove(event, input, canvasTool() != SnowCanvasTool::FreeDraw);
    }
    if (canvasTool() == SnowCanvasTool::Eraser && (event->buttons() & Qt::LeftButton) != 0) {
        return queueEraserMove(event, input);
    }
    flushLiveStrokeMoves();
    if (!lifetime) {
        return false;
    }
    flushEraserMove();
    if (!lifetime) {
        return false;
    }
    const bool handled = dispatchInput(event, input);
    if (lifetime && handled && selectionDragSample &&
        input.pointer.pointer_id == selectionDragSample->pointer.pointer_id)
        selectionDragSample = input;
    return handled;
}

bool SnowCanvasWidget::Impl::queueEraserMove(QMouseEvent* event, const SnowInputEvent& input) {
    pendingEraserMove = input;
    if (!eraserMoveFlushScheduled) {
        eraserMoveFlushScheduled = true;
        QTimer::singleShot(0, &widget, [this]() { flushEraserMove(); });
    }
    event->accept();
    return true;
}

void SnowCanvasWidget::Impl::flushEraserMove() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    eraserMoveFlushScheduled = false;
    if (!pendingEraserMove.has_value()) {
        return;
    }
    const SnowInputEvent input = *pendingEraserMove;
    pendingEraserMove.reset();
    static_cast<void>(processInput(input));
    if (!lifetime) {
        return;
    }
    if (!notifyStateChange(&SnowCanvasWidget::eraserMoveFrameProcessed)) {
        return;
    }
}

bool SnowCanvasWidget::Impl::handleMouseDoubleClick(QMouseEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }
    if (contentClip &&
        !contentClip->contains(canvasToSurfaceTransform().inverted().map(event->position()))) {
        // Outside the document, a double click may operate existing controls,
        // but must never enter the engine's blank-area creation path.
        return handleMousePress(event);
    }
    if (event->button() == Qt::RightButton &&
        hasQuickSelectionTargetAt(event->position(), Qt::RightButton)) {
        return handleMousePress(event);
    }
    if (textInteraction.isActive()) {
        event->accept();
        return true;
    }
    flushLiveStrokeMoves();
    if (!lifetime) {
        return false;
    }
    flushEraserMove();
    if (!lifetime) {
        return false;
    }
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier &&
        (beginSpeechBubbleText(event->position(), false) ||
         beginArrowText(event->position(), false))) {
        event->accept();
        return true;
    }
    if (!lifetime) {
        return false;
    }
    return dispatchInput(
        event, snow_canvas_input::makePointerInput(*event, SNOW_POINTER_EVENT_DOUBLE_CLICK));
}

void SnowCanvasWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    SnowCanvasSurfaceMouseEvent mapped(event, m_impl->projection);
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl->suppressTabletMouseEvent(event)) {
        return;
    }
    const bool handled = m_impl->handleMouseDoubleClick(event);
    if (!lifetime) {
        return;
    }
    m_impl->updateMouseContextMenuOwnership(event, handled);
    if (handled) {
        return;
    }
    if (m_impl->unhandledMouse && m_impl->unhandledMouse(event)) {
        event->accept();
        return;
    }
    // QWidget would replay an unhandled double click as a new drawing press.
    if (event != nullptr && event->button() == Qt::LeftButton) {
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

bool SnowCanvasWidget::Impl::queueLiveStrokeMove(QEvent* event, const SnowInputEvent& input,
                                                 bool preserveEverySample) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (!pendingLiveStrokeMoves.empty() &&
        pendingLiveStrokePreservesEverySample != preserveEverySample) {
        flushLiveStrokeMoves();
        if (!lifetime) {
            return false;
        }
    }
    pendingLiveStrokePreservesEverySample = preserveEverySample;
    pendingLiveStrokeMoves.push_back(input);
    if (!liveStrokeMoveFlushScheduled) {
        liveStrokeMoveFlushScheduled = true;
        const quint64 generation = ++liveStrokeMoveFlushGeneration;
        QTimer::singleShot(8, &widget, [this, generation]() {
            if (generation == liveStrokeMoveFlushGeneration) {
                flushLiveStrokeMoves();
            }
        });
    }
    event->accept();
    return true;
}

void SnowCanvasWidget::Impl::flushLiveStrokeMoves() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    ++liveStrokeMoveFlushGeneration;
    liveStrokeMoveFlushScheduled = false;
    if (pendingLiveStrokeMoves.empty()) {
        return;
    }
    const bool preserveEverySample = pendingLiveStrokePreservesEverySample;
    pendingLiveStrokePreservesEverySample = false;
    constexpr std::size_t kMaximumSamplesPerFrame = 96;
    const std::size_t pendingCount = pendingLiveStrokeMoves.size();
    const std::size_t dispatchCount =
        preserveEverySample ? pendingCount : std::min(pendingCount, kMaximumSamplesPerFrame);
    if (dispatchCount < pendingCount) {
        for (std::size_t outputIndex = 0; outputIndex < dispatchCount; ++outputIndex) {
            const std::size_t inputIndex =
                dispatchCount == 1 ? pendingCount - 1
                                   : outputIndex * (pendingCount - 1) / (dispatchCount - 1);
            if (outputIndex != inputIndex) {
                pendingLiveStrokeMoves[outputIndex] = pendingLiveStrokeMoves[inputIndex];
            }
        }
        pendingLiveStrokeMoves.resize(dispatchCount);
    }
    const SnowCanvasWidgetInputHandler::ProcessResult result =
        inputHandler.processBatch(inputHandlerContext(), pendingLiveStrokeMoves);
    if (!lifetime) {
        return;
    }
    if (result.success) {
        cursorController.discardToolOverride();
        runtimeBinding.syncChangedViewports(result.changedViewports.get());
        if (!lifetime) {
            return;
        }
    }
    if (!preserveEverySample) {
        if (!notifyStateChange(&SnowCanvasWidget::freeDrawMoveBatchProcessed,
                               static_cast<quint32>(pendingCount),
                               static_cast<quint32>(dispatchCount))) {
            return;
        }
    }
    pendingLiveStrokeMoves.clear();
}

void SnowCanvasWidget::mouseMoveEvent(QMouseEvent* event) {
    SnowCanvasSurfaceMouseEvent mapped(event, m_impl->projection);
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl->suppressTabletMouseEvent(event)) {
        return;
    }
    if (m_impl->handleMouseMove(event) || !lifetime) {
        return;
    }
    if (m_impl->unhandledMouse && m_impl->unhandledMouse(event)) {
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

bool SnowCanvasWidget::Impl::handleMouseRelease(QMouseEvent* event,
                                                const SnowInputEvent* pointerInput) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }
    if (event->button() == Qt::LeftButton) {
        selectionDragSample.reset();
        if (std::exchange(consumeExportedRelease, false)) {
            event->accept();
            return true;
        }
    }
    if (textInteraction.handleEditorMouseRelease(event)) {
        return true;
    }
    flushLiveStrokeMoves();
    if (!lifetime) {
        return false;
    }
    flushEraserMove();
    if (!lifetime) {
        return false;
    }
    const bool handled = dispatchInput(
        event, pointerInput != nullptr
                   ? *pointerInput
                   : snow_canvas_input::makePointerInput(*event, SNOW_POINTER_EVENT_UP));
    if (handled && event->button() == Qt::LeftButton) {
        auto result = textInteraction.beginRequestedTextEdit(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), displayState.displayCache());
        if (!syncChangedViewports(result.firstChangedViewports.get())) {
            return false;
        }
        if (!syncChangedViewports(result.secondChangedViewports.get())) {
            return false;
        }
        if (result.started) {
            refocusWidget();
            if (!lifetime) {
                return false;
            }
            if (!publishStateChange(StateNotification::StyleToolbar)) {
                return false;
            }
        }
    }
    return handled;
}

void SnowCanvasWidget::mouseReleaseEvent(QMouseEvent* event) {
    SnowCanvasSurfaceMouseEvent mapped(event, m_impl->projection);
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl->suppressTabletMouseEvent(event)) {
        return;
    }
    const bool handled = m_impl->handleMouseRelease(event);
    if (!lifetime || handled) {
        return;
    }
    if (m_impl->unhandledMouse && m_impl->unhandledMouse(event)) {
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

bool SnowCanvasWidget::Impl::suppressTabletMouseEvent(QMouseEvent* event) {
    if (event == nullptr || !suppressSynthesizedTabletMouse) {
        return false;
    }
    if (event->source() != Qt::MouseEventSynthesizedByQt &&
        event->source() != Qt::MouseEventSynthesizedBySystem) {
        suppressSynthesizedTabletMouse = false;
        return false;
    }
    if (!tabletGestureActive && canvasTool() != SnowCanvasTool::FreeDraw) {
        suppressSynthesizedTabletMouse = false;
        return false;
    }
    const auto* device = event->pointingDevice();
    const bool touchFallback =
        device != nullptr && (device->type() == QInputDevice::DeviceType::TouchScreen ||
                              device->type() == QInputDevice::DeviceType::TouchPad);
    constexpr quint64 kTabletMouseDuplicateWindowMs = 64;
    const bool expired =
        event->timestamp() != 0 && lastTabletTimestamp != 0
            ? event->timestamp() > lastTabletTimestamp &&
                  event->timestamp() - lastTabletTimestamp > kTabletMouseDuplicateWindowMs
            : tabletMouseSuppressionClock.hasExpired(
                  static_cast<qint64>(kTabletMouseDuplicateWindowMs));
    if (touchFallback || (!tabletGestureActive && expired)) {
        // Later mouse-only stylus or touch input must retain the normal fallback route.
        suppressSynthesizedTabletMouse = false;
        return false;
    }
    event->accept();
    return true;
}

void SnowCanvasWidget::tabletEvent(QTabletEvent* event) {
    if (m_impl->handleTablet(event)) {
        return;
    }
    QWidget::tabletEvent(event);
}

bool SnowCanvasWidget::Impl::handleTablet(QTabletEvent* event) {
    if (event == nullptr || !interactionEnabled() ||
        (canvasTool() != SnowCanvasTool::FreeDraw && !tabletGestureActive)) {
        return false;
    }
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    const bool ownedGesture = tabletGestureActive;
    const bool barrelButtonChange =
        ownedGesture && event->button() != Qt::LeftButton &&
        event->buttons().testFlag(Qt::LeftButton) &&
        (event->type() == QEvent::TabletPress || event->type() == QEvent::TabletRelease);
    const auto pointerType = barrelButtonChange                       ? SNOW_POINTER_EVENT_MOVE
                             : event->type() == QEvent::TabletPress   ? SNOW_POINTER_EVENT_DOWN
                             : event->type() == QEvent::TabletRelease ? SNOW_POINTER_EVENT_UP
                                                                      : SNOW_POINTER_EVENT_MOVE;
    const auto mouseType = barrelButtonChange                       ? QEvent::MouseMove
                           : event->type() == QEvent::TabletPress   ? QEvent::MouseButtonPress
                           : event->type() == QEvent::TabletRelease ? QEvent::MouseButtonRelease
                                                                    : QEvent::MouseMove;
    QMouseEvent mouse(mouseType, projection.toSurface.map(event->position()),
                      event->globalPosition(), barrelButtonChange ? Qt::NoButton : event->button(),
                      event->buttons(), event->modifiers(), event->pointingDevice());
    mouse.setTimestamp(event->timestamp());
    SnowInputEvent input = snow_canvas_input::makePointerInput(*event, pointerType);
    input.pointer.position_x = mouse.position().x();
    input.pointer.position_y = mouse.position().y();
    if (barrelButtonChange) {
        input.pointer.button = SNOW_POINTER_BUTTON_NONE;
    }
    bool handled = false;
    if (pointerType == SNOW_POINTER_EVENT_DOWN) {
        handled = handleMousePress(&mouse, &input);
        if (lifetime && handled) {
            tabletGestureActive = true;
            updateMouseContextMenuOwnership(&mouse, true);
        }
    } else if (pointerType == SNOW_POINTER_EVENT_UP) {
        tabletGestureActive = false;
        handled = handleMouseRelease(&mouse, &input);
    } else {
        handled = handleMouseMove(&mouse, &input);
    }
    if (!lifetime) {
        return true;
    }
    if (handled || ownedGesture) {
        // Accepting the native event prevents Qt from generating another mouse stroke.
        suppressSynthesizedTabletMouse = true;
        lastTabletTimestamp = event->timestamp();
        tabletMouseSuppressionClock.start();
        event->accept();
        return true;
    }
    return false;
}

void SnowCanvasWidget::Impl::handleTabletCaptureLoss(QEvent::Type type) {
    if (tabletGestureActive && (type == QEvent::UngrabMouse || type == QEvent::Hide)) {
        handleFocusOut();
    }
}

bool SnowCanvasWidget::Impl::handleEnter(QEnterEvent* event) {
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }
    return dispatchInput(
        event, snow_canvas_input::makePointerInput(projection.toSurface.map(event->position()),
                                                   Qt::NoButton, QGuiApplication::mouseButtons(),
                                                   QGuiApplication::keyboardModifiers(),
                                                   SNOW_POINTER_EVENT_ENTER));
}

void SnowCanvasWidget::enterEvent(QEnterEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl->handleEnter(event) || !lifetime) {
        return;
    }
    QWidget::enterEvent(event);
}

bool SnowCanvasWidget::Impl::handleLeave(QEvent* event) {
    if (!interactionEnabled()) {
        return false;
    }
    return dispatchInput(event,
                         snow_canvas_input::makePointerInput(
                             projection.toSurface.map(widget.mapFromGlobal(QCursor::pos())),
                             Qt::NoButton, QGuiApplication::mouseButtons(),
                             QGuiApplication::keyboardModifiers(), SNOW_POINTER_EVENT_LEAVE));
}

void SnowCanvasWidget::leaveEvent(QEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl->handleLeave(event) || !lifetime) {
        return;
    }
    QWidget::leaveEvent(event);
}

bool SnowCanvasWidget::Impl::handleWheel(QWheelEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }

    const auto modifiers = event->modifiers();
    const bool angleTarget =
        canvasTool() == SnowCanvasTool::Angle ||
        canvasStyleToolbarState().source == SnowCanvasStyleToolbarSource::SelectedAngle;
    if (!textInteraction.isActive() && angleTarget &&
        (modifiers == Qt::NoModifier || modifiers == Qt::ShiftModifier)) {
        if (angleWheelModifiers != modifiers)
            angleWheelSteps.reset();
        angleWheelModifiers = modifiers;
        const int steps = angleWheelSteps.consume(*event);
        if (steps != 0) {
            constexpr double radiansPerDegree = 0.017453292519943295;
            static_cast<void>(adjustAngleValue(steps * radiansPerDegree *
                                               (modifiers == Qt::ShiftModifier ? 0.1 : 1.0)));
        }
        event->accept();
        return true;
    }
    angleWheelSteps.reset();

    const int symbolDelta = snow_canvas_wheel::usesPreciseDelta(*event) ? event->pixelDelta().y()
                                                                        : event->angleDelta().y();
    if (modifiers == Qt::NoModifier && symbolDelta &&
        widget.stepSymbolWidth(symbolDelta > 0 ? 1 : -1)) {
        event->accept();
        return true;
    }
    if (adjustMagnifierFromWheel(*event)) {
        event->accept();
        return true;
    }
    if (!lifetime) {
        return false;
    }

    if (const auto handled = handleFontSizeWheel(*event)) {
        if (*handled)
            event->accept();
        return *handled;
    }

    // Snow Shot owns the camera. Consume any wheel input left over by drawing tools.
    event->accept();
    return true;
}

void SnowCanvasWidget::wheelEvent(QWheelEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    const bool handled = m_impl->handleWheel(event);
    if (lifetime && event->phase() == Qt::ScrollEnd)
        finishViewportGesture();
    if (handled || !lifetime) {
        return;
    }
    QWidget::wheelEvent(event);
}

bool SnowCanvasWidget::handleFontSizeWheel(const QWheelEvent& event) {
    return m_impl->handleFontSizeWheel(event).value_or(false);
}

std::optional<bool> SnowCanvasWidget::Impl::handleFontSizeWheel(const QWheelEvent& event) {
    const auto plan = snow_canvas_text_editor_input::planFontSizeWheel({
        true,
        textInteraction.session().isDistanceValue() ? SnowCanvasTool::Distance
        : textInteraction.isActive()                ? SnowCanvasTool::Text
                                                    : canvasTool(),
        event.modifiers(),
        event.pixelDelta().y(),
        event.angleDelta().y(),
    });
    if (!plan.matchedToolWheel)
        return std::nullopt;
    return plan.shouldStepFontSize && stepFontSize(plan.increase ? 1 : -1);
}

// Font-size wheel steps follow the style toolbar source so the wheel and the
// toolbar agree: an active text draft, selected text, or selected serial
// badges. With no text or badge selected, that source is the active tool's
// default style. Other selected kinds fall back to the active font tool.
SnowCanvasWidget::Impl::FontWheelTarget SnowCanvasWidget::Impl::fontWheelTarget() const {
    if (textInteraction.isActive()) {
        return FontWheelTarget::Text;
    }
    switch (displayState.snapshot().styleToolbarState.source) {
    case SNOW_STYLE_TOOLBAR_SOURCE_SELECTED_TEXT:
    case SNOW_STYLE_TOOLBAR_SOURCE_DEFAULT_TEXT:
        return FontWheelTarget::Text;
    case SNOW_STYLE_TOOLBAR_SOURCE_SELECTED_SERIAL_NUMBER:
    case SNOW_STYLE_TOOLBAR_SOURCE_DEFAULT_SERIAL_NUMBER:
        return FontWheelTarget::SerialNumber;
    default:
        break;
    }
    return canvasTool() == SnowCanvasTool::SerialNumber ? FontWheelTarget::SerialNumber
                                                        : FontWheelTarget::Text;
}

bool SnowCanvasWidget::Impl::stepSerialNumberFontSize(bool increase) {
    auto style = widget.canvasStyleToolbarState().serialNumberStyle;
    const double next = std::clamp(style.fontSize + (increase ? 1.0 : -1.0),
                                   snow_canvas_style_limits::minimumFontSize,
                                   snow_canvas_style_limits::maximumBadgeFontSize);
    if (next == style.fontSize && (widget.canvasStyleToolbarState().serialNumberStyleMixed &
                                   SnowCanvasSerialNumberStyleMixedFontSize) == 0)
        return true;
    style.fontSize = next;
    return widget.commitStyleEdit(
        SnowCanvasSerialNumberEdit{style, SnowCanvasSerialNumberStyleMixedFontSize});
}

bool SnowCanvasWidget::Impl::stepTextFontSize(bool increase) {
    auto style = widget.canvasStyleToolbarState().textStyle;
    const double next = snow_canvas_text_measurement::steppedFontSize(style.fontSize, increase);
    if (next == style.fontSize &&
        (widget.canvasStyleToolbarState().textStyleMixed & SnowCanvasTextStyleMixedFontSize) == 0)
        return true;
    style.fontSize = next;
    return widget.commitStyleEdit(SnowCanvasTextEdit{style, SnowCanvasTextStyleMixedFontSize});
}

bool SnowCanvasWidget::stepSymbolWidth(int direction) {
    if (direction == 0 || !interactionEnabled() || hasActiveTextEditing() ||
        canvasTool() != SnowCanvasTool::Bracket)
        return false;
    const auto state = canvasStyleToolbarState();
    auto style = state.bracketStyle;
    if (style.symbolType == SnowCanvasSymbolType::Bracket)
        return false;
    const auto next = snowCanvasSteppedSymbolWidth(style.symbolWidth, direction);
    if (!next)
        return true;
    const auto width = static_cast<quint32>(SnowCanvasBracketStyleProperty::Width);
    if (*next == style.symbolWidth && !(state.bracketStyleMixed & width))
        return true;
    style.symbolWidth = *next;
    const auto target = state.source == SnowCanvasStyleToolbarSource::SelectedBracket
                            ? SnowCanvasStyleEditTarget::Selection
                            : SnowCanvasStyleEditTarget::Creation;
    return commitStyleEdit(SnowCanvasBracketStyleEdit{style, width, target});
}

bool SnowCanvasWidget::stepFontSize(int direction) {
    return m_impl->stepFontSize(direction);
}

bool SnowCanvasWidget::applyStyleEdit(const SnowCanvasStyleEdit& edit) {
    return m_impl->applyStyleEdit(edit, false);
}

bool SnowCanvasWidget::setTextAndArrowCreationStyles(const SnowCanvasStyleDefaults& defaults) {
    return m_impl->setTextAndArrowCreationStyles(defaults);
}

bool SnowCanvasWidget::Impl::setTextAndArrowCreationStyles(
    const SnowCanvasStyleDefaults& defaults) {
    auto* runtime = runtimeBinding.runtimeOwner();
    return runtime && runtime->setTextAndArrowCreationStyles(defaults);
}

bool SnowCanvasWidget::setSharedCreationColor(const std::optional<QColor>& color) {
    return m_impl->setSharedCreationColor(color);
}

bool SnowCanvasWidget::Impl::setSharedCreationColor(const std::optional<QColor>& color) {
    auto* runtime = runtimeBinding.runtimeOwner();
    return runtime != nullptr && runtime->setSharedCreationColor(color);
}

bool SnowCanvasWidget::Impl::stepFontSize(int direction) {
    if (direction == 0 || !interactionEnabled())
        return false;
    return fontWheelTarget() == FontWheelTarget::SerialNumber
               ? stepSerialNumberFontSize(direction > 0)
               : stepTextFontSize(direction > 0);
}

bool SnowCanvasWidget::Impl::applyStyleEdit(const SnowCanvasStyleEdit& edit,
                                            bool rememberDraftEdit) {
    return std::visit(
        [this, rememberDraftEdit](const auto& patch) -> bool {
            if (patch.properties == 0)
                return false;
            using T = std::decay_t<decltype(patch)>;
            if constexpr (std::is_same_v<T, SnowCanvasShapeEdit>) {
                return setCanvasShapeStylePatch(patch.style, patch.properties, patch.kind);
            } else if constexpr (std::is_same_v<T, SnowCanvasDistanceEdit>) {
                return widget.setCanvasDistanceStyle(patch.style, patch.properties);
            } else if constexpr (std::is_same_v<T, SnowCanvasAngleStyleEdit>) {
                const bool editsSelection =
                    canvasStyleToolbarState().source == SnowCanvasStyleToolbarSource::SelectedAngle;
                // A delayed editor patch must still target the same kind of style.
                if ((patch.target == SnowCanvasStyleEditTarget::Selection) != editsSelection)
                    return false;
                return widget.setCanvasAngleStyle(patch.style, patch.properties);
            } else if constexpr (std::is_same_v<T, SnowCanvasBracketStyleEdit>) {
                const bool editsSelection = canvasStyleToolbarState().source ==
                                            SnowCanvasStyleToolbarSource::SelectedBracket;
                // A delayed editor patch must still target the same kind of style.
                if ((patch.target == SnowCanvasStyleEditTarget::Selection) != editsSelection)
                    return false;
                return widget.setCanvasBracketStyle(patch.style, patch.properties);
            } else if constexpr (std::is_same_v<T, SnowCanvasMagnifierEdit>) {
                if (patch.target == SnowCanvasStyleEditTarget::Selection &&
                    canvasStyleToolbarState().source !=
                        SnowCanvasStyleToolbarSource::SelectedMagnifier)
                    return false;
                return setCanvasMagnifierStyle(patch.style, patch.properties,
                                               patch.target == SnowCanvasStyleEditTarget::Creation);
            } else if constexpr (std::is_same_v<T, SnowCanvasTextEdit>) {
                return setCanvasTextStyle(patch.style, patch.properties, rememberDraftEdit);
            } else if constexpr (std::is_same_v<T, SnowCanvasSerialNumberEdit>) {
                auto style = widget.canvasStyleToolbarState().serialNumberStyle;
                snowCanvasMergeStyle(style, patch.style, patch.properties);
                return applyMutation([&]() {
                    return snow_canvas_commands::setSerialNumberStylePatch(
                        runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                        snow_canvas_types::toEngineSerialNumberStyle(style), patch.properties);
                });
            } else if constexpr (std::is_same_v<T, SnowCanvasFilterEdit>) {
                return setCanvasFilterStyle(patch.style, patch.properties);
            } else if constexpr (std::is_same_v<T, SnowCanvasBrushEraserEdit>) {
                return setCanvasBrushEraserCreationStyle(patch.style, patch.properties);
            } else if constexpr (std::is_same_v<T, SnowCanvasWatermarkEdit>) {
                auto style = canvasWatermarkConfig();
                snowCanvasMergeStyle(style, patch.style, patch.properties);
                return setCanvasWatermarkConfig(style, patch.separateUndoStep);
            } else {
                auto style = canvasSpotlightConfig();
                snowCanvasMergeStyle(style, patch.style, patch.properties);
                return setCanvasSpotlightConfig(style);
            }
        },
        edit);
}

bool SnowCanvasWidget::Impl::resolveCreationTargets(SnowCanvasStyleEdit& edit) const {
    auto* text = std::get_if<SnowCanvasTextEdit>(&edit);
    auto* shape = std::get_if<SnowCanvasShapeEdit>(&edit);
    if (text || (shape && shape->kind == SnowCanvasShapeKind::Arrow)) {
        const auto query = shape                        ? SNOW_CREATION_STYLE_ARROW
                           : textInteraction.isActive() ? SNOW_CREATION_STYLE_TEXT_DRAFT
                                                        : SNOW_CREATION_STYLE_TEXT_SELECTION;
        auto& targets = text ? text->scenarios : shape->scenarios;
        return snow_viewport_get_creation_style_targets(runtimeBinding.engine(),
                                                        runtimeBinding.viewportHandle(), query,
                                                        &targets) == SNOW_OK;
    }
    return true;
}

bool SnowCanvasWidget::Impl::previewStyleEdit(const SnowCanvasStyleEdit& edit) {
    if (!interactionEnabled() || !hasViewport() || stylePreviewFrame ||
        presentationUpdateDepth != 0)
        return false;
    if (std::holds_alternative<SnowCanvasTextEdit>(edit) && textInteraction.isActive() &&
        !draftBeforeStylePreview) {
        draftBeforeStylePreview = textInteraction.currentTextStyle();
    }
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (auto* text = std::get_if<SnowCanvasTextEdit>(&edit))
        textStylePreview = *text;
    else
        textStylePreview.reset();
    stylePreviewFrame = true;
    const bool ok = withPresentationUpdate([&] { return applyStyleEdit(edit, false); }, true);
    if (!lifetime)
        return false;
    stylePreviewFrame = false;
    if (!ok)
        clearStylePreview();
    return ok;
}

SnowCanvasWidget::Impl::StylePreviewClearResult SnowCanvasWidget::Impl::clearStylePreview() {
    if (!hasViewport() || stylePreviewFrame)
        return StylePreviewClearResult::Failed;
    if (std::exchange(textStylePreview, {}))
        finishTextPreview();
    if (const auto draft = std::exchange(draftBeforeStylePreview, {});
        draft && textInteraction.isActive()) {
        auto& session = textInteraction.session();
        const auto& scene = displayState.displayCache().sceneInfo();
        updateSurface(session.applyTextStyle(*draft, renderFont(), scene));
    }
    ScopedChangedViewportList changed;
    std::uint8_t targetCurrent = 0;
    if (snow_viewport_clear_style_preview_ex(runtimeBinding.engine(),
                                             runtimeBinding.viewportHandle(), &targetCurrent,
                                             changed.outParam()) != SNOW_OK)
        return StylePreviewClearResult::Failed;
    if (snow_changed_viewports_count(changed.get()) > 0)
        runtimeBinding.syncChangedViewports(changed.get());
    return targetCurrent ? StylePreviewClearResult::CurrentTarget
                         : StylePreviewClearResult::NoCurrentTarget;
}

bool SnowCanvasWidget::previewStyleEdit(const SnowCanvasStyleEdit& edit) {
    return m_impl->previewStyleEdit(edit);
}

bool SnowCanvasWidget::clearStylePreview() {
    return m_impl->clearStylePreview() == Impl::StylePreviewClearResult::CurrentTarget;
}

bool SnowCanvasWidget::commitStyleEdit(const SnowCanvasStyleEdit& edit) {
    auto committedEdit = edit;
    if (!m_impl->resolveCreationTargets(committedEdit))
        return false;
    if (auto* filter = std::get_if<SnowCanvasFilterEdit>(&committedEdit)) {
        const auto state = canvasStyleToolbarState();
        if (state.source == SnowCanvasStyleToolbarSource::SelectedPenFilter ||
            state.source == SnowCanvasStyleToolbarSource::SelectedRectangleFilter) {
            filter->pen = state.source == SnowCanvasStyleToolbarSource::SelectedPenFilter;
            filter->bothFamilies =
                (state.filterStyleMixed & SnowCanvasFilterStyleMixedContainsBothFamilies) != 0;
            if (!filter->pen && !filter->bothFamilies)
                filter->properties &= ~SnowCanvasFilterStylePropertyStrokeWidth;
        } else {
            filter->pen = canvasTool() == SnowCanvasTool::PenFilter;
            filter->bothFamilies = false;
        }
    }
    if (!interactionEnabled() || !m_impl->applyStyleEdit(committedEdit, true))
        return false;
    emit styleEditCommitted(committedEdit);
    return true;
}

bool SnowCanvasWidget::Impl::handleKeyPress(QKeyEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }
    if (textInteraction.isActive()) {
        SnowCanvasWidgetTextInteraction::EditorEventResult result = textInteraction.handleKeyPress(
            event, runtimeBinding.engine(), runtimeBinding.viewportHandle(), hasViewport(),
            displayState.displayCache(), deleteTextAfterCursor);
        if (result.handled) {
            if (result.sessionEnded)
                finishTextPreview();
            else if (result.changedViewports.get())
                noteTextInput(snow_canvas_text_render::PaintQuality::Edit);
            applyTextEditorEventResult(result);
            return true;
        }
    }

    if (!event->isAutoRepeat() && event->modifiers() == Qt::NoModifier &&
        (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        (beginSpeechBubbleText(QPointF(), true) || beginArrowText(QPointF(), true))) {
        event->accept();
        return true;
    }
    if (!lifetime) {
        return false;
    }
    auto input = snow_canvas_input::makeKeyInput(*event, SNOW_KEY_EVENT_DOWN);
    if (commandKeyResolver) {
        // Engine characters represent commands here; text editing was handled
        // above with the original text. Never dispatch a layout character as Z.
        const QString commandText = event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z
                                        ? QString(QChar(static_cast<ushort>(event->key())))
                                        : QString();
        QKeyEvent command(event->type(), event->key(), event->modifiers(), commandText,
                          event->isAutoRepeat(), static_cast<quint16>(event->count()));
        input = snow_canvas_input::makeKeyInput(command, SNOW_KEY_EVENT_DOWN);
    }
    return dispatchInput(event, input);
}

void SnowCanvasWidget::setCommandKeyResolver(CommandKeyResolver resolver) {
    m_impl->commandKeyResolver = std::move(resolver);
}

bool SnowCanvasWidget::deleteTextAfterCursor() const {
    return m_impl->deleteTextAfterCursor;
}

void SnowCanvasWidget::setDeleteTextAfterCursor(bool enabled) {
    m_impl->deleteTextAfterCursor = enabled;
}

void SnowCanvasWidget::keyPressEvent(QKeyEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    const auto resolver = m_impl->commandKeyResolver;
    if (resolver) {
        const int commandKey = resolver(*event);
        if (!lifetime) {
            return;
        }
        QKeyEvent command(event->type(), commandKey, event->modifiers(), event->nativeScanCode(),
                          event->nativeVirtualKey(), event->nativeModifiers(), event->text(),
                          event->isAutoRepeat(), static_cast<quint16>(event->count()));
        if (m_impl->handleKeyPress(&command) || !lifetime) {
            event->accept();
            return;
        }
        QWidget::keyPressEvent(event);
        return;
    }
    if (m_impl->handleKeyPress(event) || !lifetime) {
        return;
    }
    QWidget::keyPressEvent(event);
}

bool SnowCanvasWidget::Impl::handleKeyRelease(QKeyEvent* event) {
    if (event == nullptr || !interactionEnabled()) {
        return false;
    }
    if (textInteraction.handleKeyRelease(event)) {
        return true;
    }

    auto input = snow_canvas_input::makeKeyInput(*event, SNOW_KEY_EVENT_UP);
    if (commandKeyResolver) {
        // Engine characters represent commands here; text editing was handled
        // above with the original text. Never dispatch a layout character as Z.
        const QString commandText = event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z
                                        ? QString(QChar(static_cast<ushort>(event->key())))
                                        : QString();
        QKeyEvent command(event->type(), event->key(), event->modifiers(), commandText,
                          event->isAutoRepeat(), static_cast<quint16>(event->count()));
        input = snow_canvas_input::makeKeyInput(command, SNOW_KEY_EVENT_UP);
    }
    return dispatchInput(event, input);
}

void SnowCanvasWidget::keyReleaseEvent(QKeyEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    const auto resolver = m_impl->commandKeyResolver;
    if (resolver) {
        const int commandKey = resolver(*event);
        if (!lifetime) {
            return;
        }
        QKeyEvent command(event->type(), commandKey, event->modifiers(), event->nativeScanCode(),
                          event->nativeVirtualKey(), event->nativeModifiers(), event->text(),
                          event->isAutoRepeat(), static_cast<quint16>(event->count()));
        if (m_impl->handleKeyRelease(&command) || !lifetime) {
            event->accept();
            return;
        }
        QWidget::keyReleaseEvent(event);
        return;
    }
    if (m_impl->handleKeyRelease(event) || !lifetime) {
        return;
    }
    QWidget::keyReleaseEvent(event);
}

bool SnowCanvasWidget::Impl::handleInputMethodEvent(QInputMethodEvent* event) {
    if (!interactionEnabled()) {
        return false;
    }
    SnowCanvasWidgetTextInteraction::InputMethodEventResult result =
        textInteraction.handleInputMethodEvent(event, runtimeBinding.engine(),
                                               runtimeBinding.viewportHandle(),
                                               displayState.displayCache());
    if (result.changedViewports.get())
        noteTextInput(snow_canvas_text_render::PaintQuality::Edit);
    if (!syncChangedViewports(result.changedViewports.get())) {
        return false;
    }
    if (result.handled) {
        return true;
    }
    return false;
}

void SnowCanvasWidget::inputMethodEvent(QInputMethodEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    if (m_impl->handleInputMethodEvent(event) || !lifetime) {
        return;
    }
    QWidget::inputMethodEvent(event);
}

QVariant SnowCanvasWidget::Impl::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (!interactionEnabled()) {
        return widget.QWidget::inputMethodQuery(query);
    }
    QVariant value = textInteraction.inputMethodQuery(query, displayState.displayCache());
    if (value.isValid()) {
        if (projection.degrees != 0 &&
            (query == Qt::ImCursorRectangle || query == Qt::ImAnchorRectangle))
            return projection.toWidget.mapRect(value.toRectF());
        return value;
    }
    return widget.QWidget::inputMethodQuery(query);
}

QVariant SnowCanvasWidget::inputMethodQuery(Qt::InputMethodQuery query) const {
    return m_impl->inputMethodQuery(query);
}

void SnowCanvasWidget::Impl::handleFocusOut() {
    const QPointer<SnowCanvasWidget> lifetime(&widget);
    tabletGestureActive = false;
    suppressSynthesizedTabletMouse = false;
    if (pendingLiveStrokePreservesEverySample) {
        flushLiveStrokeMoves();
        if (!lifetime) {
            return;
        }
    } else {
        pendingLiveStrokeMoves.clear();
    }
    pendingEraserMove.reset();
    const bool retainTextEditing = textStylePopupInteractionDepth > 0;
    if (textInteraction.isActive() && !retainTextEditing) {
        commitText(false);
        if (!lifetime) {
            return;
        }
    }
    if (!retainTextEditing) {
        SnowInputEvent input{};
        input.kind = SNOW_INPUT_EVENT_FOCUS_LOST;
        processInput(input);
    }
}

void SnowCanvasWidget::focusOutEvent(QFocusEvent* event) {
    const QPointer<SnowCanvasWidget> lifetime(this);
    m_impl->handleFocusOut();
    if (!lifetime) {
        return;
    }
    QWidget::focusOutEvent(event);
}

void SnowCanvasWidget::Impl::handleResize(const QSize& size) {
    snow_canvas_filter_tile_cache::invalidateNamespace(&widget);
    projectViewport(projection.degrees, size, true);
}

void SnowCanvasWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);

    m_impl->handleResize(event->size());
}

namespace {
SnowAutoFilterBounds autoFilterBounds(const QRectF& r) {
    return {r.left(), r.top(), r.right(), r.bottom()};
}
QRectF autoFilterRect(const SnowAutoFilterBounds& r) {
    return QRectF(QPointF(r.left, r.top), QPointF(r.right, r.bottom));
}
} // namespace
quint64 SnowCanvasWidget::Impl::readAutoFilterGeneration() const {
    uint64_t generation = 0;
    uint8_t identified = 0;
    SnowAutoFilterBounds bounds{};
    size_t count = 0;
    snow_runtime_get_auto_filter_regions(runtimeBinding.engine(), &generation, &identified, &bounds,
                                         nullptr, 0, &count);
    return generation;
}
std::optional<SnowCanvasAutoFilterRecord> SnowCanvasWidget::Impl::autoFilterRegions() const {
    uint64_t generation = 0;
    uint8_t identified = 0;
    SnowAutoFilterBounds bounds{};
    size_t count = 0;
    const auto runtime = runtimeBinding.engine();
    if (snow_runtime_get_auto_filter_regions(runtime, &generation, &identified, &bounds, nullptr, 0,
                                             &count) != SNOW_OK ||
        !identified) {
        return std::nullopt;
    }
    std::vector<SnowAutoFilterRegion> regions(count);
    if (snow_runtime_get_auto_filter_regions(runtime, &generation, &identified, &bounds,
                                             regions.data(), regions.size(), &count) != SNOW_OK) {
        return std::nullopt;
    }
    SnowCanvasAutoFilterRecord record;
    record.sourceBounds = autoFilterRect(bounds);
    for (const auto& region : regions) {
        record.regions.append(
            {region.id, autoFilterRect(region.bounds),
             QString::fromUtf8(reinterpret_cast<const char*>(region.category),
                               static_cast<qsizetype>(
                                   strnlen(reinterpret_cast<const char*>(region.category), 128)))});
    }
    return record;
}
bool SnowCanvasWidget::Impl::setAutoFilterRegions(
    const std::optional<SnowCanvasAutoFilterRecord>& record) {
    std::vector<SnowAutoFilterRegion> regions;
    SnowAutoFilterBounds bounds{};
    if (record) {
        bounds = autoFilterBounds(record->sourceBounds);
        for (const auto& region : record->regions) {
            SnowAutoFilterRegion value{};
            value.id = region.id;
            value.bounds = autoFilterBounds(region.bounds);
            const QByteArray category = region.category.toUtf8();
            if (category.size() > 127) {
                return false;
            }
            std::memcpy(value.category, category.constData(), static_cast<size_t>(category.size()));
            regions.push_back(value);
        }
    }
    SnowChangedViewportList changed = nullptr;
    snow_canvas_commands::MutationResult result;
    result.success =
        snow_viewport_set_auto_filter_regions(
            runtimeBinding.engine(), runtimeBinding.viewportHandle(), record ? &bounds : nullptr,
            regions.data(), regions.size(), &changed) == SNOW_OK;
    result.changedViewports.reset(changed);
    return applyMutationResult(std::move(result));
}
bool SnowCanvasWidget::Impl::fillAutoFilterCategory(const QString& category) {
    const QByteArray bytes = category.toUtf8();
    SnowChangedViewportList changed = nullptr;
    snow_canvas_commands::MutationResult result;
    result.success = snow_viewport_fill_auto_filter_category(
                         runtimeBinding.engine(), runtimeBinding.viewportHandle(),
                         reinterpret_cast<const uint8_t*>(bytes.constData()),
                         static_cast<size_t>(bytes.size()), &changed) == SNOW_OK;
    result.changedViewports.reset(changed);
    return applyMutationResult(std::move(result));
}

quint64 SnowCanvasWidget::autoFilterGeneration() const {
    return m_impl->readAutoFilterGeneration();
}
std::optional<SnowCanvasAutoFilterRecord> SnowCanvasWidget::autoFilterRegions() const {
    return m_impl->autoFilterRegions();
}
bool SnowCanvasWidget::setAutoFilterRegions(
    const std::optional<SnowCanvasAutoFilterRecord>& record) {
    return m_impl->setAutoFilterRegions(record);
}
bool SnowCanvasWidget::fillAutoFilterCategory(const QString& category) {
    return m_impl->fillAutoFilterCategory(category);
}

void SnowCanvasWidget::Impl::setBaseImageSources(const QList<SnowCanvasBaseImageSource>& sources,
                                                 const QRegion& damage, bool partialDamage) {
    if (auto* owner = runtimeBinding.runtimeOwner()) {
        auto& coordinator = snow_canvas_runtime::Access::smartErase(*owner);
        coordinator.setSources(this, sources, !partialDamage);
        coordinator.sync(runtimeBinding.engine());
        if (!partialDamage)
            smartEraseChanged();
        else {
            widget.updateBaseImageContent(damage);
        }
    }
}

void SnowCanvasWidget::setBaseImageSources(const QList<SnowCanvasBaseImageSource>& sources) {
    m_impl->setBaseImageSources(sources);
}

void SnowCanvasWidget::setBaseImageSources(const QList<SnowCanvasBaseImageSource>& sources,
                                           const QRegion& damage) {
    m_impl->setBaseImageSources(sources, damage, true);
}

void SnowCanvasWidget::updateBaseImageContent(const QRegion& damage) {
    m_impl->updateBaseImageContent(m_impl->projection.surfaceDamage(damage));
}

void SnowCanvasWidget::Impl::updateBaseImageContent(const QRegion& damage) {
    // A magnifier can feed later filters far from the changed original pixels.
    // Invalidate both replay and filter tile caches before repainting that lens.
    clearRenderState();
    if (damage.isEmpty()) {
        widget.update();
        return;
    }
    // A removed or replaced layer can have a different sampling footprint.
    auto originals = paintedBaseImageSamplingFootprints;
    if (installedCustomRenderer != nullptr) {
        const auto current = snow_canvas_damage::baseImageSamplingFootprints(
            installedCustomRenderer->baseImageSources());
        originals.insert(originals.end(), current.begin(), current.end());
    }
    updateSurface(repaintRegionForBackdropChange(damage, originals));
}

void SnowCanvasWidget::setContentClip(std::optional<QRectF> canvasRect) {
    if (m_impl->contentClip == canvasRect)
        return;
    m_impl->contentClip = canvasRect;
    setTextEditingBounds(canvasRect);
    update();
    m_impl->refreshToolCursor();
}
