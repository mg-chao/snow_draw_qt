#include "../../test-support/canvas_quick_selection_test_support.h"
#include "snow_draw_qt/snow_canvas_runtime.h"

#include <QPixmap>
#include <QtMath>
#include <algorithm>
#include <optional>

namespace {
using canvas_quick_selection_test::mouse;
using canvas_quick_selection_test::require;

// The channel spread excludes both black and white outlines in partially covered rows.
int colorCoverage(const QColor& color) {
    const auto [low, high] = std::minmax({color.red(), color.green(), color.blue()});
    return qRound((high - low) * color.alpha() / 255.0);
}

int columnCoverage(const QImage& image, int x, int end) {
    int coverage = 0;
    for (int y = 0; y < end; ++y)
        coverage += colorCoverage(image.pixelColor(x, y));
    return coverage;
}

class Canvas final : public SnowCanvasWidget {
  public:
    Canvas(SnowCanvasRuntime& runtime, QWidget& host,
           std::optional<QCursor> hostCursor = std::nullopt)
        : SnowCanvasWidget(runtime, &host) {
        resize(640, 480);
        if (hostCursor)
            setCursorForLayer(SnowCanvasCursorLayer::Host, *hostCursor);
        setCrosshairCursorFactory([this](qreal dpr, SnowCanvasCrosshairArtwork request) {
            if (request == SnowCanvasCrosshairArtwork::CompositableBitmap)
                ++previewRequests;
            QPixmap artwork(qCeil(9 * dpr), qCeil(9 * dpr));
            artwork.setDevicePixelRatio(dpr);
            artwork.fill(Qt::white);
            return QCursor(artwork, 4, 4);
        });
        require(setViewportCamera(320, 240, 1), "initialize cursor test camera");
    }

    int changes = 0;
    int previewRequests = 0;

    void stroke(QColor color, double width,
                SnowCanvasShapeKind kind = SnowCanvasShapeKind::Rectangle) {
        auto style = canvasStyleToolbarState().shapeStyle;
        style.stroke = color;
        style.strokeWidth = width;
        quint32 properties =
            SnowCanvasShapeStylePropertyStrokeColor | SnowCanvasShapeStylePropertyStrokeWidth;
        if (kind == SnowCanvasShapeKind::Line) {
            style.arrowType = SnowCanvasArrowType::Straight;
            properties |= SnowCanvasShapeStylePropertyArrowType;
        }
        require(setCanvasShapeStylePatch(style, properties, kind), "set creation stroke");
    }

    void checkSample(QColor color, double width) const {
        const auto image = cursor().pixmap().toImage();
        const auto dpr = image.devicePixelRatio();
        const int left = qRound((cursor().hotSpot().x() + 8) * dpr);
        const int center = left + qRound(10 * dpr);
        const int top = qRound((cursor().hotSpot().y() + 8) * dpr);
        const auto pixels = width * dpr;
        require(image.rect().contains(center, top + qCeil(pixels) - 1),
                "cursor must contain the entire sample");
        require(columnCoverage(image, left - 1, image.height()) == 0 &&
                    columnCoverage(image, left, image.height()) > 0,
                "the stroke sample must start 8 logical pixels to the right of the hotspot");
        for (int y = top; y < top + qFloor(pixels); ++y)
            require(image.pixelColor(center, y) == color, "sample must match the creation stroke");
        const int coverage = columnCoverage(image, center, image.height());
        require(qAbs(coverage - pixels * colorCoverage(color)) <= 3,
                "the colored sample must match the projected stroke width");
    }

    void drag(QPointF from, QPointF to) {
        mouse(*this, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        mouse(*this, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
        mouse(*this, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
    }

    void selectAt(QPointF point) {
        mouse(*this, QEvent::MouseMove, point, Qt::NoButton, Qt::NoButton);
        mouse(*this, QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton);
        mouse(*this, QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton);
        require(canvasStyleToolbarState().selectedElementCount == 1, "quick-select the element");
    }

  protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::CursorChange)
            ++changes;
        return SnowCanvasWidget::event(event);
    }
};

// Use a child widget so each native cursor assignment produces one CursorChange event.
struct Fixture {
    SnowCanvasRuntime runtime;
    QWidget host;
    Canvas canvas{runtime, host};

    Fixture() {
        host.resize(canvas.size());
        host.show();
        QApplication::processEvents();
        require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate rectangle tool");
    }
};

void attachedViewsUseTheCurrentToolWithoutPointerInput() {
    SnowCanvasRuntime runtime;
    QWidget host;
    Canvas canvas(runtime, host);
    require(canvas.canvasTool() == SnowCanvasTool::Shape, "the default tool is a rectangle");
    canvas.stroke(Qt::blue, 4);
    canvas.checkSample(Qt::blue, 4);
    Canvas peer(runtime, host);
    peer.checkSample(Qt::blue, 4);
    require(canvas.setCanvasTool(SnowCanvasTool::Text), "activate text");
    Canvas textView(runtime, host);
    require(textView.cursor().shape() == Qt::IBeamCursor, "a new view inherits the shared tool");
}

void stationaryHoverFollowsHistoryAndCamera() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas.stroke(Qt::blue, 4);
    canvas.drag({40, 60}, {180, 160});
    QWidget host;
    Canvas peer(fixture.runtime, host);
    mouse(canvas, QEvent::MouseMove, {40, 100}, Qt::NoButton, Qt::NoButton);
    require(canvas.cursor().shape() == Qt::SizeAllCursor, "hover the edge of the rectangle");
    peer.checkSample(Qt::blue, 4);
    const int before = canvas.changes;
    require(peer.undo(), "remove the hovered rectangle from a different view");
    canvas.checkSample(Qt::blue, 4);
    require(peer.redo(), "restore the hovered rectangle");
    require(canvas.cursor().shape() == Qt::SizeAllCursor && canvas.changes == before + 2,
            "undo and redo must each resolve the stationary pointer once");
    require(canvas.setViewportCamera(600, 240, 1), "pan away from the rectangle");
    canvas.checkSample(Qt::blue, 4);
    require(canvas.setViewportCamera(320, 240, 1) && canvas.cursor().shape() == Qt::SizeAllCursor,
            "pan the rectangle back under the pointer");
    peer.checkSample(Qt::blue, 4);
}

void sharedResetsPublishOnlyTheFinalCursor() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    QWidget host;
    Canvas peer(fixture.runtime, host);
    canvas.stroke(Qt::red, 4);
    canvas.drag({40, 60}, {180, 160});
    canvas.selectAt({40, 100});
    mouse(canvas, QEvent::MouseMove, {300, 260}, Qt::NoButton, Qt::NoButton);
    int toolChanges = 0;
    QObject::connect(&peer, &SnowCanvasWidget::activeToolChanged, [&] { ++toolChanges; });
    const auto first = canvas.changes;
    const auto second = peer.changes;
    require(canvas.resetEditingStatePreservingTool(), "reset selection without switching tools");
    require(canvas.canvasStyleToolbarState().selectedElementCount == 0 && toolChanges == 0 &&
                canvas.changes == first && peer.changes == second,
            "preserving the tool must leave both native cursors untouched");
    canvas.checkSample(Qt::red, 4);
    peer.checkSample(Qt::red, 4);
    require(fixture.runtime.clearDocumentPreservingViewports(), "clear the shared document");
    require(canvas.canvasTool() == SnowCanvasTool::Select &&
                peer.canvasTool() == SnowCanvasTool::Select &&
                canvas.cursor().shape() == Qt::ArrowCursor &&
                peer.cursor().shape() == Qt::ArrowCursor && canvas.changes == first + 1 &&
                peer.changes == second + 1 && toolChanges == 1,
            "clearing the document must publish Select only once in each view");
}

void hostHoverLeavesMultiClickConstructionAlone() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas_quick_selection_test::beginLinearCreation(canvas, SnowCanvasTool::Line);
    mouse(canvas, QEvent::MouseMove, {240, 170}, Qt::NoButton, Qt::NoButton);
    const auto preview = canvas.grab().toImage();
    canvas.updatePointerHover({400, 250}, Qt::NoModifier);
    require(canvas.grab().toImage() == preview,
            "resuming hover between clicks must leave the line preview untouched");
    mouse(canvas, QEvent::MouseMove, {400, 250}, Qt::NoButton, Qt::NoButton);
    require(canvas.grab().toImage() != preview, "the next real move must still update the line");
}

void brushOpacityMatchesPaintAndContinuation() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setCanvasTool(SnowCanvasTool::FreeDraw), "activate free draw");
    auto style = canvas.canvasStyleToolbarState().shapeStyle;
    const auto brush = [&](QColor color, double opacity) {
        style.stroke = color;
        style.strokeWidth = 10;
        style.opacity = opacity;
        require(canvas.setCanvasShapeStylePatch(style,
                                                SnowCanvasShapeStylePropertyStrokeWidth |
                                                    SnowCanvasShapeStylePropertyStrokeColor |
                                                    SnowCanvasShapeStylePropertyOpacity,
                                                SnowCanvasShapeKind::FreeDraw),
                "set free draw color and opacity");
    };
    const auto cursorColor = [&] {
        const auto pixmap = canvas.cursor().pixmap();
        require(!pixmap.isNull(), "a brush must have a bitmap");
        return pixmap.toImage().pixelColor(pixmap.rect().center());
    };
    brush(Qt::red, 0.25);
    const auto preview = cursorColor();
    require(preview == QColor(255, 0, 0, 64), "the brush must include creation opacity");
    canvas.drag({50, 200}, {450, 200});
    require(canvas.renderContentToImage(canvas.size()).pixelColor(200, 200) == preview,
            "the brush must match the committed stroke over a transparent background");
    brush(Qt::green, 1);
    mouse(canvas, QEvent::MouseMove, {450, 200}, Qt::NoButton, Qt::NoButton, Qt::ControlModifier);
    require(cursorColor() == preview, "continuation must use the original stroke opacity");
    mouse(canvas, QEvent::MouseMove, {510, 200}, Qt::NoButton, Qt::NoButton);
    require(cursorColor() == Qt::green, "leaving the endpoint restores the active brush");
    canvas.updatePointerHover({450, 200}, Qt::ControlModifier);
    require(cursorColor() == preview, "resuming hover must use the host's current modifiers");
    canvas.updatePointerHover({-1, 200}, Qt::ControlModifier);
    require(canvas.cursor().shape() == Qt::ArrowCursor, "releasing outside must clear hover");
    canvas.updatePointerHover({510, 200}, Qt::NoModifier);
    brush(QColor(255, 0, 0, 128), 0.25);
    require(cursorColor().alpha() == 32, "combine stroke alpha with brush opacity");
}

void sampleMatchesPaintedStroke() {
    for (const double zoom : {0.25, 0.5, 0.75, 1.0, 1.5}) {
        Fixture fixture;
        auto& canvas = fixture.canvas;
        canvas.setClearBackgroundEnabled(false);
        require(canvas.setViewportCamera(320, 240, zoom), "zoom the stroke comparison");
        canvas.stroke(Qt::red, 3);
        const auto cursor = canvas.cursor();
        const auto sample = cursor.pixmap().toImage();
        const auto dpr = sample.devicePixelRatio();
        canvas.drag({100, 120}, {500, 360});
        const auto scene = canvas.renderContentToImage(canvas.size() * dpr);
        require(!scene.isNull(), "render the rectangle without selection handles");

        const int x = qRound((cursor.hotSpot().x() + 18) * dpr);
        const int preview = columnCoverage(sample, x, sample.height());
        const int stroke = columnCoverage(scene, scene.width() / 2, scene.height() / 2);
        require(stroke > 0 && qAbs(preview - stroke) <= 5,
                "the cursor fill must cover as many pixels as the painted rectangle edge");
    }
}

void selectionDoesNotSupplyTheCreationStroke() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas.stroke(Qt::red, 2);
    canvas.drag({40, 60}, {180, 160});
    canvas.stroke(Qt::blue, 8);
    canvas.selectAt({40, 100});
    mouse(canvas, QEvent::MouseMove, {300, 260}, Qt::NoButton, Qt::NoButton);
    const auto selected = canvas.canvasStyleToolbarState().shapeStyle;
    require(selected.stroke == Qt::red && selected.strokeWidth == 2,
            "toolbar still reflects the selected rectangle");
    canvas.checkSample(Qt::blue, 8);
    const auto preview = canvas.cursor();
    canvas.drag({300, 260}, {420, 360});
    require(canvas.cursor() == preview, "starting the next rectangle must preserve its preview");
    canvas.selectAt({300, 300});
    const auto created = canvas.canvasStyleToolbarState().shapeStyle;
    require(created.stroke == Qt::blue && created.strokeWidth == 8,
            "the new rectangle matches the stroke previewed before the press");
}

void sharedPreferencesRespectGestureColors() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas.stroke(Qt::red, 3);
    mouse(canvas, QEvent::MouseButtonPress, {460, 140}, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, {562, 233}, Qt::NoButton, Qt::LeftButton);
    const auto gesture = canvas.cursor();
    require(canvas.setSharedCreationColor(QColor(Qt::blue)), "change future creation color");
    mouse(canvas, QEvent::MouseMove, {565, 240}, Qt::NoButton, Qt::LeftButton);
    require(canvas.cursor() == gesture, "changing preferences must not replace an active sample");
    canvas.checkSample(Qt::red, 3);
    mouse(canvas, QEvent::MouseButtonRelease, {565, 240}, Qt::LeftButton, Qt::NoButton);
    canvas.checkSample(Qt::blue, 3);
}

void endpointEditingUsesPlainCrosshair() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas.setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::CrossCursor));
    const auto plain = canvas.cursor();
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    require(canvas.setCanvasTool(SnowCanvasTool::Line), "activate line tool");
    canvas.stroke(Qt::magenta, 5, SnowCanvasShapeKind::Line);
    canvas.drag({100, 120}, {300, 120});
    canvas.selectAt({200, 120});
    mouse(canvas, QEvent::MouseMove, {100, 120}, Qt::NoButton, Qt::NoButton);
    mouse(canvas, QEvent::MouseButtonPress, {100, 120}, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, {100, 220}, Qt::NoButton, Qt::LeftButton);
    require(canvas.cursor() == plain, "editing an endpoint must use the plain precision cursor");
    mouse(canvas, QEvent::MouseButtonRelease, {100, 220}, Qt::LeftButton, Qt::NoButton);
    mouse(canvas, QEvent::MouseMove, {450, 310}, Qt::NoButton, Qt::NoButton);
    canvas.checkSample(Qt::magenta, 5);
}

void changesArePublishedOncePerViewport() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    QWidget host;
    Canvas peer(fixture.runtime, host);
    canvas.stroke(Qt::blue, 8);
    for (const auto tool : {SnowCanvasTool::FreeDraw, SnowCanvasTool::Shape, SnowCanvasTool::Text,
                            SnowCanvasTool::Line, SnowCanvasTool::Arrow}) {
        const int original = canvas.changes;
        const int other = peer.changes;
        Canvas& source = tool == SnowCanvasTool::Arrow ? peer : canvas;
        require(source.setCanvasTool(tool), "switch active tools");
        require(canvas.canvasTool() == tool && peer.canvasTool() == tool,
                "both canvases must report the same active tool");
        if (tool != SnowCanvasTool::Arrow)
            require(canvas.changes == original + 1 && peer.changes == other + 1,
                    "each canvas must switch directly to the new tool cursor once");
        else
            require(canvas.changes <= original + 1 && peer.changes <= other + 1,
                    "identical line and arrow previews may reuse the native cursor");
    }
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "restore shape");
    require(peer.setViewportCamera(320, 240, 0.5), "give the second canvas its own zoom");
    canvas.checkSample(Qt::blue, 8);
    peer.checkSample(Qt::blue, 4);
    const int changes = canvas.changes;
    const auto preview = canvas.cursor();
    require(canvas.setViewportCamera(300, 220, 1.0), "pan without changing the stroke");
    require(canvas.changes == changes && canvas.cursor() == preview,
            "panning must reuse the native cursor");
    require(canvas.setViewportCamera(320, 240, 1.25), "zoom to a visibly wider stroke");
    require(canvas.changes == changes + 1, "a new pixel height requires exactly one cursor update");
    canvas.checkSample(Qt::blue, 10);
}

void drawingCursorModeFollowsPreferenceWithoutPointerInput() {
    using Mode = SnowCanvasDrawingCursorMode;
    SnowCanvasRuntime runtime;
    QWidget host;
    Canvas canvas(runtime, host, QCursor(Qt::CrossCursor));
    const auto plain = canvas.cursor();
    require(canvas.drawingCursorMode() == Mode::StrokePreview,
            "drawing crosshairs default to a stroke preview");
    canvas.setDrawingCursorMode(Mode::Plain);
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    canvas.stroke(Qt::blue, 4);
    require(canvas.cursor() == plain && canvas.previewRequests == 0,
            "a disabled preview must reuse the plain crosshair without requesting artwork");

    canvas.setDrawingCursorMode(Mode::StrokePreview);
    canvas.checkSample(Qt::blue, 4);
    canvas.setDrawingCursorMode(Mode::Plain);
    require(canvas.cursor() == plain,
            "disabling a visible sample immediately restores the crosshair");
    const int before = canvas.changes;
    canvas.stroke(Qt::red, 10);
    require(canvas.setViewportCamera(320, 240, 2.0), "zoom to a numeric width preview");
    require(canvas.cursor() == plain && canvas.changes == before,
            "stroke and zoom changes must not show a sample or numeric width while disabled");
    canvas.setDrawingCursorMode(Mode::StrokePreview);
    require(canvas.cursor() != plain, "restore the wide stroke label");
    require(canvas.setViewportCamera(320, 240, 1.0), "return to a color sample");
    canvas.checkSample(Qt::red, 10);

    require(canvas.setCanvasTool(SnowCanvasTool::FreeDraw), "activate brush cursor");
    const auto brush = canvas.cursor();
    canvas.setDrawingCursorMode(Mode::Plain);
    require(canvas.cursor() == brush, "the preview setting must not replace the brush cursor");
}

void brushTipUsesTheActiveStroke() {
    using Mode = SnowCanvasDrawingCursorMode;
    Fixture fixture;
    auto& canvas = fixture.canvas;
    const QColor blue(0, 0, 255, 128);
    require(canvas.setCanvasTool(SnowCanvasTool::FreeDraw), "activate Brush for comparison");
    canvas.stroke(blue, 4, SnowCanvasShapeKind::FreeDraw);
    const auto brush = canvas.cursor();
    canvas.stroke(Qt::red, 16, SnowCanvasShapeKind::FreeDraw);
    require(canvas.cursor() != brush, "leave Brush with a different color and width");
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "switch back to Rectangle");
    canvas.stroke(blue, 4);
    canvas.setDrawingCursorMode(Mode::BrushTipPreview);
    const auto tip = canvas.cursor();
    require(canvas.canvasTool() == SnowCanvasTool::Shape && tip.hotSpot() == brush.hotSpot() &&
                tip.pixmap().toImage() == brush.pixmap().toImage(),
            "the tip must match Brush at the rectangle's width and color, including alpha");
    require(canvas.setViewportCamera(320, 240, 2.0) && canvas.cursor().hotSpot() == QPoint(16, 16),
            "the brush tip must scale with canvas zoom");
    canvas.setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::CrossCursor));
    const auto plain = canvas.cursor();
    canvas.stroke(Qt::transparent, 10);
    require(canvas.cursor() == plain, "host crosshairs must stay plain");
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    const auto hollow = canvas.cursor();
    const auto image = hollow.pixmap().toImage();
    require(hollow.hotSpot() == QPoint(22, 22) &&
                image.pixelColor(image.rect().center()).alpha() == 0,
            "a transparent rectangle stroke must retain a hollow brush tip");
    canvas.setDrawingCursorMode(Mode::StrokePreview);
    require(canvas.cursor() == plain, "a transparent stroke has no stroke sample");
    canvas.setDrawingCursorMode(Mode::BrushTipPreview);
    require(canvas.cursor() == hollow, "the hollow tip returns without moving the pointer");
}

void hostOverridesDeferRendering() {
    SnowCanvasRuntime runtime;
    QWidget host;
    Canvas canvas(runtime, host, QCursor(Qt::WaitCursor));
    const auto changes = canvas.changes;
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate a hidden drawing cursor");
    canvas.stroke(Qt::green, 6);
    require(canvas.setViewportCamera(320, 240, 1.5), "zoom while the host owns the cursor");
    require(canvas.previewRequests == 0 && canvas.changes == changes,
            "a hidden preview must not request artwork or replace the host cursor");
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    require(canvas.previewRequests == 1 && canvas.changes == changes + 1,
            "clearing the host must render the current preview once");
    canvas.checkSample(Qt::green, 9);
    canvas.setCursorForLayer(SnowCanvasCursorLayer::CanvasTool, QCursor(Qt::IBeamCursor));
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "reselect the current tool");
    canvas.checkSample(Qt::green, 9);
}

void resumingInteractionRespectsToolCursorOverrides() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas.setInteractionEnabled(false);
    canvas.setCursorForLayer(SnowCanvasCursorLayer::CanvasTool, QCursor(Qt::IBeamCursor));
    const int changes = canvas.changes;
    canvas.setInteractionEnabled(true);
    require(canvas.cursor().shape() == Qt::IBeamCursor && canvas.changes == changes,
            "resuming interaction must preserve an explicit tool cursor without replacing it");

    canvas.setInteractionEnabled(false);
    canvas.setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::WaitCursor));
    canvas.stroke(Qt::blue, 6);
    const int hostChanges = canvas.changes;
    canvas.setInteractionEnabled(true);
    require(canvas.cursor().shape() == Qt::WaitCursor && canvas.changes == hostChanges,
            "resuming interaction must leave the host cursor in place");
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    canvas.checkSample(Qt::blue, 6);
}

void passiveViewsReleaseToolCursorsOnReset() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    canvas.setInteractionEnabled(false);
    require(canvas.setCanvasTool(SnowCanvasTool::Text), "activate a passive tool cursor");
    const int before = canvas.changes;
    require(canvas.resetEditingStatePreservingTool() &&
                canvas.cursor().shape() == Qt::IBeamCursor && canvas.changes == before,
            "preserving the tool keeps a passive cursor stable");
    require(canvas.resetEditingState() && canvas.cursor().shape() == Qt::ArrowCursor &&
                canvas.changes == before + 1,
            "returning to Select releases the passive tool cursor once");

    canvas.setCursorForLayer(SnowCanvasCursorLayer::CanvasTool, QCursor(Qt::IBeamCursor));
    canvas.setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::WaitCursor));
    const int hostChanges = canvas.changes;
    require(fixture.runtime.clearDocumentPreservingViewports() &&
                canvas.cursor().shape() == Qt::WaitCursor && canvas.changes == hostChanges,
            "clearing the document preserves the host cursor");
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    require(canvas.cursor().shape() == Qt::ArrowCursor,
            "clearing the host cursor must not restore a discarded tool override");
}

void resumingInteractionUsesTheCurrentSharedTool() {
    Fixture fixture;
    QWidget host;
    Canvas peer(fixture.runtime, host);
    fixture.canvas.stroke(Qt::red, 4);
    peer.setInteractionEnabled(false);
    require(peer.setCanvasTool(SnowCanvasTool::Text) && peer.cursor().shape() == Qt::IBeamCursor,
            "activate the text tool on the disabled canvas");
    require(fixture.canvas.setCanvasTool(SnowCanvasTool::Shape),
            "switch back to drawing from the other canvas");
    peer.setInteractionEnabled(true);
    peer.checkSample(Qt::red, 4);
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    attachedViewsUseTheCurrentToolWithoutPointerInput();
    stationaryHoverFollowsHistoryAndCamera();
    sharedResetsPublishOnlyTheFinalCursor();
    hostHoverLeavesMultiClickConstructionAlone();
    brushOpacityMatchesPaintAndContinuation();
    sampleMatchesPaintedStroke();
    selectionDoesNotSupplyTheCreationStroke();
    sharedPreferencesRespectGestureColors();
    endpointEditingUsesPlainCrosshair();
    changesArePublishedOncePerViewport();
    drawingCursorModeFollowsPreferenceWithoutPointerInput();
    brushTipUsesTheActiveStroke();
    hostOverridesDeferRendering();
    resumingInteractionRespectsToolCursorOverrides();
    passiveViewsReleaseToolCursorsOnReset();
    resumingInteractionUsesTheCurrentSharedTool();
    return 0;
}
